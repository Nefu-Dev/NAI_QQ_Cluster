// ============================================================================
// chat.cpp — MessagePipeline
// ============================================================================
#include "chat.h"
#include "json_min.h"
#include "llm.h"
#include "solo.h"
#include "utils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <random>
#include <sstream>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace nai {

using nlohmann::json;

static const char* kTag = "pipeline";

// Random integer in [lo, hi] (thread-local so it is safe from any caller).
static int rand_range_st(int lo, int hi) {
    static thread_local std::mt19937 rng(static_cast<unsigned>(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    if (hi <= lo) return lo;
    std::uniform_int_distribution<int> d(lo, hi);
    return d(rng);
}

// Numeric / boolean fields of a JSON argument object (function-calling args
// arrive as a JSON string; json_arg above only understands strings).
static double json_num_arg(const std::string& args, const char* key, double def) {
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains(key)) {
            if (j[key].is_number()) return j[key].get<double>();
            if (j[key].is_string()) return std::stod(j[key].get<std::string>());
        }
    } catch (...) {}
    return def;
}

static bool json_bool_arg(const std::string& args, const char* key, bool def) {
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains(key)) {
            if (j[key].is_boolean()) return j[key].get<bool>();
            if (j[key].is_string()) {
                std::string v = j[key].get<std::string>();
                return v == "true" || v == "1" || v == "yes";
            }
        }
    } catch (...) {}
    return def;
}

// Cut a UTF-8 string on a character boundary (never emit half a hanzi).
static std::string utf8_cut(const std::string& s, size_t max_bytes) {
    if (s.size() <= max_bytes) return s;
    size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
    return s.substr(0, n);
}

// Extract a string field from a JSON argument object (AI function-calling).
static std::string json_arg(const std::string& args, const char* key) {
    try {
        json j = json::parse(args);
        if (j.is_object() && j.contains(key) && j[key].is_string())
            return j[key].get<std::string>();
    } catch (...) {}
    return std::string();
}

// ---------------------------------------------------------------------------
// DSML tool-call recovery
// ---------------------------------------------------------------------------
// Some model turns emit the tool call as PLAIN TEXT instead of a real
// tool_calls array (DeepSeek DSML markup:
//   <|DSML| calls><|DSML| invoke name="browser_fetch">
//   <|DSML| parameter name="url" string="true">http://x</|DSML| parameter>
//   </|DSML| invoke></|DSML| calls>
// ). Two things must happen: the markup must NEVER reach the user, and those
// calls should actually RUN. These helpers scrub tags and parse invocations.
static std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default: o += c;
        }
    }
    return o;
}

// True when this '<'..'>' tag is a tool-call marker (full-width bars included).
static bool is_markup_tag(const std::string& tag) {
    std::string low;
    low.reserve(tag.size());
    for (char c : tag) low += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (low.find("dsml") != std::string::npos) return true;
    if (low.find("invoke") != std::string::npos) return true;
    if (low.find("parameter") != std::string::npos) return true;
    if (tag.find("\xEF\xBD\x9C") != std::string::npos) return true;  // U+FF5C ｜
    return false;
}

// Remove every tool-call marker tag from visible text (defensive: whatever the
// model leaks, the user never sees raw markup).
static std::string strip_tool_markup(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '<') {
            size_t e = s.find('>', i);
            if (e != std::string::npos && e - i < 200) {
                std::string tag = s.substr(i, e - i + 1);
                if (is_markup_tag(tag)) { i = e + 1; continue; }
            }
        }
        out.push_back(s[i]);
        ++i;
    }
    // Tidy: collapse the blank runs a removed block usually leaves behind.
    std::string tidy;
    tidy.reserve(out.size());
    int blank = 0;
    for (size_t k = 0; k < out.size(); ++k) {
        if (out[k] == '\n') { if (++blank > 2) continue; }
        else if (out[k] != ' ' && out[k] != '\t' && out[k] != '\r') blank = 0;
        tidy.push_back(out[k]);
    }
    if (tidy.find_first_not_of(" \t\r\n") == std::string::npos) return std::string();
    return StringUtils::trim(tidy);
}

// Parse text-embedded invocations into real tool calls (empty when none).
static std::vector<LLMToolCall> parse_text_tool_calls(const std::string& text) {
    std::vector<LLMToolCall> out;
    size_t pos = 0;
    int idx = 0;
    while (pos < text.size()) {
        size_t p = text.find("invoke name=", pos);
        if (p == std::string::npos) break;
        size_t q1 = text.find('"', p);
        if (q1 == std::string::npos) break;
        size_t q2 = text.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        std::string name = StringUtils::trim(text.substr(q1 + 1, q2 - q1 - 1));
        if (name.empty() || name.find(' ') != std::string::npos) { pos = q2 + 1; continue; }
        size_t body_beg = text.find('>', q2);
        if (body_beg == std::string::npos) break;
        size_t block_end = text.find("invoke>", body_beg);
        if (block_end == std::string::npos) block_end = text.size();
        std::string body = text.substr(body_beg + 1, block_end - (body_beg + 1));
        // Parameters: name="k" ...>value</...parameter>
        std::string args = "{";
        bool first = true;
        size_t bp = 0;
        while (bp < body.size()) {
            size_t pp = body.find("parameter name=", bp);
            if (pp == std::string::npos) break;
            size_t a1 = body.find('"', pp);
            if (a1 == std::string::npos) break;
            size_t a2 = body.find('"', a1 + 1);
            if (a2 == std::string::npos) break;
            std::string key = body.substr(a1 + 1, a2 - a1 - 1);
            size_t vbeg = body.find('>', a2);
            if (vbeg == std::string::npos) break;
            size_t vend = body.find("parameter>", vbeg);
            if (vend == std::string::npos) vend = body.size();
            std::string val = StringUtils::trim(body.substr(vbeg + 1, vend - vbeg - 1));
            if (!first) args += ",";
            args += "\"" + json_escape(key) + "\":\"" + json_escape(val) + "\"";
            first = false;
            bp = vend + 10;
        }
        args += "}";
        if (!first) {
            out.push_back(LLMToolCall{"dsml_" + std::to_string(++idx), name, args});
        }
        pos = (block_end == text.size()) ? text.size() : block_end + 7;
    }
    return out;
}

MessagePipeline::MessagePipeline(AppConfig& cfg)
    : cfg_(cfg),
      session_(),
      quota_(),
      rate_(cfg.rate.user_cooldown_ms, cfg.rate.global_per_minute),
      vision_(),
      desktop_mcp_(cfg.desktop_mcp_enabled),
      browser_mcp_(cfg.browser_enabled) {
    // Apply config to subsystems.
    session_.set_persona(cfg.persona);
    session_.configure(cfg.ctx_token_threshold, cfg.keep_recent_turns,
                       cfg.vocab_max_entries, cfg.phrase_min_freq,
                       cfg.phrase_min_len, cfg.phrase_max_len,
                       cfg.phrase_mining_cooldown_sec);
    quota_.set_limit(cfg.quota.token_limit);
    quota_.add_tokens(cfg.quota.consumed_tokens);
    rate_.configure(cfg.rate.user_cooldown_ms, cfg.rate.global_per_minute);
    tts_.set_config(cfg.tts);
    browser_mcp_.configure(cfg.browser_enabled, cfg.browser_fetch_timeout_ms,
                           cfg.browser_max_chars, cfg.browser_search_max);
    // Random voice cadence: pick the first threshold inside [min, max].
    int lo = std::max(1, cfg.random_voice_min_msgs);
    int hi = std::max(lo, cfg.random_voice_max_msgs);
    random_voice_next_ = rand_range_st(lo, hi);

    // Restore the last conversation target so timed messages can fire on a
    // freshly restarted bot without waiting for an incoming message first.
    load_persisted_target();

    // 节假日日历：开机预热当年（会先读 cache，缺了才联网，失败用内置 2026 表）。
    holiday_.load("cache");

    remote_ = std::make_unique<DeepSeekClient>(cfg);
    local_ = std::make_unique<LocalModel>(cfg);

    // Vision result (description) replaces the image. The bot replies DIRECTLY
    // with the image content description (zero LLM round-trip, instant, and
    // multi-line by nature), and the description is recorded in history so
    // follow-up questions keep the image context.
    vision_.set_on_result([this](const std::string& desc, const std::string& target, bool is_private) {
        if (desc.empty()) return;
        session_.append_user("[图片内容] " + desc);
        session_.append_assistant(desc, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, desc);
    });
}

MessagePipeline::~MessagePipeline() = default;

void MessagePipeline::update_llm_config() {
    if (remote_) remote_->update_config(cfg_);
    if (local_) local_->update_config(cfg_);
    desktop_mcp_.set_enabled(cfg_.desktop_mcp_enabled);
    browser_mcp_.set_enabled(cfg_.browser_enabled);
    browser_mcp_.configure(cfg_.browser_enabled, cfg_.browser_fetch_timeout_ms,
                           cfg_.browser_max_chars, cfg_.browser_search_max);
    Logger::info(kTag, "LLM config refreshed from GUI");
}

// Execute an "@desktop <tool> [args]" command through DesktopMCP. Returns a
// short result string for the A: reply. Spends zero LLM tokens.
static std::string run_desktop_cmd(const std::string& user_text, DesktopMCP& mcp,
                                   const std::string& capture_dir) {
    std::vector<std::string> t = split_ws(user_text);
    // t[0] == "@desktop"; t[1] = tool; the rest = args.
    if (t.size() < 2) {
        return "usage: @desktop <tool> [args]  tools: screenshot move click "
               "dblclick scroll type key hotkey";
    }
    std::string tool = t[1];
    std::string args;
    for (size_t i = 2; i < t.size(); ++i) {
        if (i > 2) args += " ";
        args += t[i];
    }
    if (tool == "screenshot" && args.empty()) args = capture_dir + "/desktop.png";
    return mcp.call(tool, args);
}

// Last conversation target persisted across restarts (timed messages / random
// voice need a destination even before the user says anything).
static const char* kLastTargetFile = "cache/last_target.txt";

void MessagePipeline::persist_target(const std::string& id, bool is_private) {
    if (id.empty() || (id == saved_target_ && is_private == saved_private_)) return;
    saved_target_ = id;
    saved_private_ = is_private;
    StringUtils::ensure_dir("cache");
    std::ofstream ofs(kLastTargetFile, std::ios::trunc);
    if (ofs.is_open()) {
        ofs << (is_private ? "1" : "0") << "\n" << id << "\n";
    }
}

void MessagePipeline::load_persisted_target() {
    std::ifstream ifs(kLastTargetFile);
    if (!ifs.is_open()) return;
    std::string flag, id;
    std::getline(ifs, flag);
    std::getline(ifs, id);
    id = StringUtils::trim(id);
    if (id.empty()) return;
    bool priv = (StringUtils::trim(flag) == "1");
    if (last_target_.empty()) { last_target_ = id; last_private_ = priv; }
    saved_target_ = id;
    saved_private_ = priv;
    Logger::info(kTag, "restored last conversation target: " + id +
                       (priv ? " (private)" : ""));
}

void MessagePipeline::note_user_activity() {
    last_user_activity_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool MessagePipeline::timed_allowed() const {
    if (!cfg_.timed_message_enabled) return false;
    if (last_user_activity_ms_ == 0) return true;
    auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    long long silence_ms = static_cast<long long>(cfg_.timed_silence_after_user_sec) * 1000;
    return (now - last_user_activity_ms_) > silence_ms; // auto-silence
}

std::string MessagePipeline::today_calendar_line() {
    return holiday_.describe(today_date_str());
}

void MessagePipeline::note_llm_result(bool ok) {
    if (ok) return;
    llm_peak_ms_.store(std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::steady_clock::now().time_since_epoch()).count());
    // 失败只用于把模型降级到本地（quota_.degraded），不再当作“高峰”去改定时档位：
    // 高峰是官方的时间窗口，由 deepseek_peak_ranges 判定。
    Logger::warn(kTag, "deepseek call failed -> local-model fallback window (" +
                       std::to_string(cfg_.deepseek_peak_window_sec) + "s)");
}

// 解析 "09:00-12:00,14:00-18:00" 这类时间窗：HH:MM 24 小时制，区间左闭右开；
// a>b 表示跨零点（如 23:00-01:00）。写错的分段直接跳过，不让配置把档位搞坏。
static bool hhmm_in_ranges(const std::string& spec, int hh, int mm) {
    if (spec.empty()) return false;
    int cur = hh * 60 + mm;
    size_t pos = 0;
    while (pos <= spec.size()) {
        size_t comma = spec.find(',', pos);
        std::string token = spec.substr(pos, comma == std::string::npos ? std::string::npos
                                                                       : comma - pos);
        pos = (comma == std::string::npos) ? spec.size() + 1 : comma + 1;
        while (!token.empty() && (token.front() == ' ' || token.front() == '\t'))
            token.erase(token.begin());
        while (!token.empty() && (token.back() == ' ' || token.back() == '\t'))
            token.pop_back();
        if (token.empty()) continue;
        int h1 = -1, m1 = -1, h2 = -1, m2 = -1;
        if (std::sscanf(token.c_str(), "%d:%d-%d:%d", &h1, &m1, &h2, &m2) != 4) {
            Logger::warn(kTag, "bad deepseek_peak_ranges token: " + token);
            continue;
        }
        if (h1 < 0 || h1 > 24 || h2 < 0 || h2 > 24 || m1 < 0 || m1 > 59 || m2 < 0 || m2 > 59)
            continue;
        int a = h1 * 60 + m1;
        int b = h2 * 60 + m2;
        bool hit = (a <= b) ? (cur >= a && cur < b) : (cur >= a || cur < b);
        if (hit) return true;
    }
    return false;
}

// DeepSeek 官方峰谷定价（2026-08 起生效）：北京时间周一至周五（不含中国法定
// 节假日）9:00-12:00、14:00-18:00 是高峰，其余时段（周末/节假日全天）空闲。
// 所以这里按“日期 + 时刻 + 节假日表”判，而不是看上一次调用失败没失败。
bool MessagePipeline::deepseek_peak_active(const std::string& date, int hh, int mm) const {
    if (cfg_.deepseek_peak_ranges.empty()) return false;

    std::string day = date.empty() ? today_date_str() : date;
    if (hh < 0 || mm < 0) {
        std::time_t now = std::time(nullptr);
        std::tm tm{};
#if defined(_WIN32)
        localtime_s(&tm, &now);
#else
        localtime_r(&now, &tm);
#endif
        hh = tm.tm_hour;
        mm = tm.tm_min;
    }

    if (cfg_.deepseek_peak_weekdays_only) {
        std::string wd = weekday_cn(day);
        if (wd == "星期六" || wd == "星期日") return false;   // 周末全天空闲
        if (holiday_.day_info(day).statutory) return false;    // 法定节假日全天空闲
    }
    return hhmm_in_ranges(cfg_.deepseek_peak_ranges, hh, mm);
}

// 定时消息节奏，按优先级：
//   1) DeepSeek API 高峰（官方峰谷时段：工作日 9:00-12:00 / 14:00-18:00）
//      → 30 分钟-4 小时，节假日/周一也不提速（避开排队与高价）；
//   2) 节假日（法定节假日/调休放假日，含落在周末或周一的日子；普通周末按配置）
//      → 3-8 分钟；
//   3) 周一（配置 timed_monday_as_holiday，默认开）→ 3-8 分钟；
//   4) 其他时间（工作日/调休补班）→ 30 分钟-4 小时。
TimedInterval MessagePipeline::timed_interval_profile(const std::string& date, int hh, int mm) {
    std::string day0 = date.empty() ? today_date_str() : date;

    TimedInterval slow;
    slow.min_sec = cfg_.timed_min_interval_sec > 0 ? cfg_.timed_min_interval_sec : 1800;
    slow.max_sec = cfg_.timed_max_interval_sec >= slow.min_sec ? cfg_.timed_max_interval_sec
                                                               : slow.min_sec + 3600;
    slow.reason = "workday/normal";

    auto make_fast = [&](const std::string& reason) {
        TimedInterval fast;
        fast.min_sec = cfg_.timed_holiday_min_interval_sec > 0
                           ? cfg_.timed_holiday_min_interval_sec : 180;
        fast.max_sec = cfg_.timed_holiday_max_interval_sec >= fast.min_sec
                           ? cfg_.timed_holiday_max_interval_sec : fast.min_sec + 300;
        fast.reason = reason;
        return fast;
    };

    if (deepseek_peak_active(day0, hh, mm)) {
        slow.reason = "api peak " + cfg_.deepseek_peak_ranges + " (30min-4h)";
        return slow;
    }

    if (!cfg_.timed_holiday_enabled) {
        slow.reason = "normal (holiday detection off)";
        return slow;
    }

    HolidayCalendar::DayInfo day = holiday_.day_info(day0);
    if (!day.rest) {
        // 调休补班日哪怕落在周末也按工作日算。
        if (day.make_up_workday) {
            slow.reason = "make-up workday";
            return slow;
        }
        // 周一单独提档：默认按节假日档跑，让周末连着的氛围不断档。
        if (cfg_.timed_monday_as_holiday && weekday_cn(day0) == "星期一") {
            return make_fast("monday (3-8min)");
        }
        slow.reason = "workday";
        return slow;
    }
    if (!day.statutory && !cfg_.timed_weekend_as_holiday) {
        slow.reason = "weekend (weekend_as_holiday=off)";
        return slow;
    }

    return make_fast(day.statutory ? ("holiday " + day.name + " (3-8min)")
                                   : "weekend (3-8min)");
}

void MessagePipeline::manual_reset() {
    // Lock-equivalent: the scheduler locks the queue; a manual reset runs the
    // same clearing path (history + vocab cleared, persona kept, quota zeroed).
    // Before clearing, archive the current summary so nothing is lost.
    if (cfg_.context_dump_enabled) {
        session_.append_compressed_history(cfg_.context_history_file, session_.summary());
    }
    session_.daily_reset(quota_);
    cfg_.quota.consumed_tokens = 0;
    if (cfg_.context_dump_enabled) session_.dump_context(cfg_.context_dump_file);
    Logger::info(kTag, "manual daily reset done");
}

void MessagePipeline::daily_compress() {
    // Scheduler 00:00 event: emotion-preserving compression, NOT a reset.
    // 1) 先留住压缩前的上下文（本地 NAI 要拿它当输入）和情绪线。
    std::string before = session_.build_context();
    std::string emo = ContextCompressor::emotion_summary(session_.turns());
    // 2) 原有离线链路先保底折叠（模型不可用时也不能丢历史）。
    session_.compress_daily();
    // 3) 本地 NAI 写两三句摘要，替换离线抽取式摘要。全程只用本机模型，
    //    不花 DeepSeek 的 token —— 零点压缩不该给远端接口冲高峰。
    std::string ai = local_daily_summary(before);
    if (!ai.empty()) {
        std::string s = ai;
        if (!emo.empty()) s += "（今日情绪：" + emo + "）";
        session_.override_summary(s);
    } else {
        Logger::warn(kTag, "local NAI daily summary unavailable; keeping offline summary");
    }
    session_.persist(cfg_.cache_file_path());
    if (cfg_.context_dump_enabled) {
        session_.dump_context(cfg_.context_dump_file);
        // Archive the compressed snapshot (rolled summary + emotional state).
        session_.append_compressed_history(cfg_.context_history_file, session_.summary());
    }
    Logger::info(kTag, "daily emotion-preserving compression done");
}

// 本地 NAI（llama-server 上的小模型）压缩：把今天的对话折成两三句话。
// 任何失败都返回空串，由调用方回落到离线摘要，绝不阻塞零点任务。
std::string MessagePipeline::local_daily_summary(const std::string& ctx) {
    if (ctx.empty()) return std::string();
    if (!local_) return std::string();
    std::string sys = "你是对话归档器。只做压缩总结，不复述、不评价、不发散。";
    std::string prompt =
        "下面是你和用户今天的一段两行格式对话（【U:】=用户说的，【A:】=你说的，"
        "[S:] 开头是更早的摘要）。请压缩成两三句话：\n"
        "1) 今天主要聊了什么（具体的人/事/东西，不要写“进行了愉快的交流”这种空话）；\n"
        "2) 对方情绪如何；\n"
        "3) 还有什么没说完、下次可以接上的事。\n"
        "要求：不超过 120 字，只用陈述句，不要引号，不要分点符号，直接输出这段话。\n\n"
        "【对话】\n" + ctx;
    LLMResult r = local_->chat(sys, prompt);
    if (!r.ok) {
        Logger::warn(kTag, "local NAI daily summary failed (ok=0, text_len=" +
                           std::to_string(r.text.size()) + ")");
        return std::string();
    }
    std::string t = strip_tool_markup(r.text);
    t = StringUtils::trim(t);
    // 只保留前 3 行有意义的内容，去掉可能的标签/引号。
    std::istringstream iss(t);
    std::string ln, out;
    int n = 0;
    while (std::getline(iss, ln) && n < 3) {
        ln = StringUtils::trim(ln);
        if (ln.empty()) continue;
        if (!out.empty()) out += " ";
        out += ln;
        ++n;
    }
    while (!out.empty() && (out.front() == '"' || out.front() == '“')) out.erase(out.begin());
    while (!out.empty() && (out.back() == '"' || out.back() == '”')) out.pop_back();
    if (out.size() > 300) out = utf8_cut(out, 298) + "…";
    Logger::info(kTag, "local NAI daily summary ok (" + std::to_string(out.size()) +
                       " chars, tokens=" + std::to_string(r.total_tokens) + ")");
    return out;
}

void MessagePipeline::handle(const IncomingMessage& msg) {
    // Top-level guard: a single bad message must NEVER crash the process and
    // kill every later conversation. All per-message work runs inside try/catch
    // so an exception is isolated to this one message.
    try {
    // Visible breadcrumb: confirms the message entered the pipeline.
    Logger::info(kTag, "handle msg private=" + std::string(msg.is_private ? "1" : "0") +
                       " target=" + (msg.is_private ? msg.sender_id : msg.group_id) +
                       " len=" + std::to_string(msg.content.size()));
    // Rate limiting gate (single-user cooldown + global cap).
    if (!rate_.allow(msg.sender_id)) {
        Logger::debug(kTag, "rate-limited, skipped reply to " + msg.sender_id);
        return;
    }
    note_user_activity();
    std::string target = msg.is_private ? msg.sender_id : msg.group_id;
    bool is_private = msg.is_private;
    // Remember the most recent conversation target so timed messages / voice
    // have somewhere to go (fix: default_target was never set before).
    note_target(target, is_private);

    // Image shunt: remember the media for later commands (and auto_reply if
    // enabled), then hand the raw image to VisionManager (cloud/local YOLO) for
    // semantic understanding. Emoji were already converted to text upstream and
    // never reach this path. Reply target/private are carried along so the
    // description is answered DIRECTLY to the same channel.
    if (msg.has_image) {
        media_.receive(msg.image_bytes, target, is_private);
        vision_.process_image(msg.image_bytes, target, is_private);
        return; // reply arrives asynchronously via the vision callback
    }
    // Ignore empty non-image messages.
    if (msg.content.empty()) return;

    // Web-page recognition: if the message carries http(s):// links, fetch the
    // page and append its visible text so the LLM can answer about the content.
    if (cfg_.web_fetch_enabled) {
        std::string enriched = msg.content;
        auto urls = WebReader::extract_urls(msg.content, 3);
        for (size_t i = 0; i < urls.size(); ++i) {
            std::string err;
            std::string text = web_.fetch_text(urls[i], cfg_.web_fetch_timeout_ms,
                                               cfg_.web_max_chars, &err);
            if (!text.empty()) {
                enriched += "\n[网页 " + std::to_string(i + 1) + " 内容] " + text;
                Logger::info(kTag, "web fetched: " + urls[i] + " (" +
                                   std::to_string(text.size()) + " chars)");
            } else {
                Logger::debug(kTag, "web fetch failed: " + urls[i] + " " + err);
            }
        }
        append_and_dispatch(target, is_private, enriched);
        return;
    }
    append_and_dispatch(target, is_private, msg.content);
    } catch (const std::exception& e) {
        Logger::error(kTag, "handle() exception isolated: " + std::string(e.what()));
    } catch (...) {
        Logger::error(kTag, "handle() unknown exception isolated");
    }
}

// Normalize an @media command into a SOLO operation token; empty -> default.
static std::string media_op_from_cmd(const std::string& cmd, const std::string& def) {
    std::string rest = cmd;
    if (rest.rfind("@media", 0) == 0) rest.erase(0, 6);
    while (!rest.empty() && (rest.front() == ' ' || rest.front() == '\t')) rest.erase(0, 1);
    while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\t')) rest.pop_back();
    for (auto& ch : rest) ch = static_cast<char>(::tolower(static_cast<unsigned char>(ch)));
    if (rest.empty()) return def;
    if (rest == "resize" || rest == "scale" || rest == "zoomsmall" || rest == "缩放") return "resize";
    if (rest == "gray" || rest == "grayscale" || rest == "灰度") return "grayscale";
    if (rest == "flip" || rest == "fliph" || rest == "翻转") return "flip";
    if (rest == "wm" || rest == "watermark" || rest == "水印" || rest == "加水印") return "watermark";
    if (rest == "none" || rest == "pass" || rest == "回发" || rest == "原样") return "none";
    return def; // unrecognized -> default op
}

void MessagePipeline::handle_media_cmd(const std::string& cmd, const std::string& target,
                                       bool is_private) {
    if (!media_.has_last()) {
        send_reply(target, is_private, "没有最近的图片/动态可处理，请先给我发一张图。");
        return;
    }
    std::string op = media_op_from_cmd(cmd, cfg_.media.process_op);
    media_.process_command(op, target, is_private);
    std::string label = (op == "none") ? "原样回发" : "已处理回发";
    send_reply(target, is_private, "收到，正在本地" + label + "最近一张媒体。");
}

void MessagePipeline::append_and_dispatch(const std::string& target, bool is_private,
                                          const std::string& user_text) {
    // 1) Normalize into two-line U: entry.
    session_.append_user(user_text);

    // 1b) Desktop MCP command branch: let the AI screenshot / control the local
    //     desktop directly (zero LLM tokens). Reply with the tool result.
    if (cfg_.desktop_mcp_enabled && user_text.rfind("@desktop", 0) == 0) {
        std::string resp = run_desktop_cmd(user_text, desktop_mcp_, cfg_.desktop_capture_dir);
        session_.append_assistant(resp, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, resp);
        return;
    }

    // 1b2) Browser command branch: full browsing toolset (search / fetch /
    //     shot / download / read / save), zero LLM tokens. browser_shot PNGs
    //     are auto-forwarded to the user.
    if (cfg_.browser_enabled && user_text.rfind("@browser", 0) == 0) {
        std::vector<std::string> t = split_ws(user_text);
        std::string resp;
        if (t.size() < 2) {
            resp = "usage: @browser <tool> [args]\n工具: ";
            for (const auto& s : browser_mcp_.list_tools()) resp += s.name + " ";
        } else {
            std::string tool = t[1];
            std::string args;
            for (size_t i = 2; i < t.size(); ++i) {
                if (i > 2) args += " ";
                args += t[i];
            }
            resp = browser_mcp_.call(tool, args);
            // Auto-forward browser_shot screenshots to the user as a picture.
            if (on_send_media_ && tool == "browser_shot" &&
                resp.rfind("saved:", 0) == 0) {
                std::string file = resp.substr(6);
                size_t sp = file.find(" size:");
                if (sp != std::string::npos) file = file.substr(0, sp);
                on_send_media_(target, is_private, file, "image/png");
            }
        }
        session_.append_assistant(resp, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, resp);
        return;
    }

    // 1b3) Moment command branch: post a QQ moment (空间动态/说说) via the
    //     configured bridge endpoint. Zero LLM tokens.
    if (user_text.rfind("@moment", 0) == 0) {
        std::string content = user_text.substr(7);
        content = StringUtils::trim(content);
        std::string resp;
        if (content.empty()) {
            resp = "usage: @moment <内容>";
        } else if (on_send_moment_) {
            resp = on_send_moment_(content);
        } else {
            resp = "ERR:动态发布功能未接线";
        }
        session_.append_assistant(resp, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, resp);
        return;
    }

    // 1b4) MCP capability listing: tell the FRONTEND (the chatting user) exactly
    //      which MCP tools this bot expose — desktop control + browser env.
    //      Zero LLM tokens, always up to date with the live tool sets.
    if (user_text.rfind("@mcp", 0) == 0) {
        // UTF-8-safe short description: cut on a character boundary so the
        // listing can never emit a broken multi-byte sequence to QQ.
        auto cut = [](const std::string& s, size_t max_bytes) {
            if (s.size() <= max_bytes) return s;
            size_t n = max_bytes;
            while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
            return s.substr(0, n) + "…";
        };
        std::string resp = "MCP 工具清单：\n";
        int listed = 0, total = 0;
        if (cfg_.desktop_mcp_enabled) {
            for (const auto& s : desktop_mcp_.list_tools()) {
                ++total;
                if (resp.size() > 1400) continue;
                resp += "- " + s.name + "：" + cut(s.description, 60) + "\n";
                ++listed;
            }
        }
        if (cfg_.browser_enabled) {
            for (const auto& s : browser_mcp_.list_tools()) {
                ++total;
                if (resp.size() > 1400) continue;
                resp += "- " + s.name + "：" + cut(s.description, 60) + "\n";
                ++listed;
            }
        }
        // Built-in (non-MCP) action tools are also part of the surface the AI
        // sees, so list them here too — otherwise the front end cannot tell that
        // speaking / posting a moment are real, callable capabilities.
        {
            ++total;
            resp += "- qq_voice：把一句话合成语音发到当前聊天（用户要求“发语音/念一下”时用）\n";
            resp += "- qq_moment：发布一条QQ空间动态/说说（文字）\n";
            ++listed;
            ++total;
        }
        if (total == 0) {
            resp += "(当前未启用任何 MCP 工具集：desktop_mcp_enabled / browser_enabled 均为 false)";
        } else {
            if (listed < total) resp += "…（共 " + std::to_string(total) + " 个，此处列出 " +
                                        std::to_string(listed) + " 个）\n";
            resp += "共 " + std::to_string(total) + " 个工具。直接说需求我就会自己调用；"
                    "也可用 @browser <工具> <参数> 手动调用浏览器工具。";
        }
        session_.append_assistant(resp, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, resp);
        return;
    }

    // 1b5) Auto-message trigger: fire one autonomous (scheduled-style) message
    //      into THIS conversation right now, so the timed-message chain can be
    //      verified without waiting for the scheduler interval.
    if (user_text.rfind("@auto", 0) == 0) {
        std::string line = compose_timed_reply();
        std::string resp = "（已触发一条自动消息）" + line;
        session_.append_assistant(resp, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, resp);
        if (cfg_.tts.enabled && cfg_.tts.send_mode == "text" &&
            TTSManager::should_voice(line) && line.size() >= 4 && line.size() <= 160) {
            tts_.synthesize_async(line, target, is_private);
        }
        Logger::info(kTag, "auto message triggered manually -> " + target);
        return;
    }

    // 1b7) Voice-colour command: inspect / set the speaking voice with zero
        //      LLM tokens, so the owner can verify the AI's own adjustments.
    if (user_text.rfind("@声音", 0) == 0 || user_text.rfind("@tts", 0) == 0) {
        std::vector<std::string> t = split_ws(user_text);
        std::string resp;
        if (t.size() < 2) {
            resp = "current voice: " + tts_.style_state() +
                   "\n用法: @声音 <音色> [rate 0.6~1.6] [pitch -50~50] [volume 0~100]"
                   "\n在线神经音色（推荐，真人不同声音）: xiaoxiao 温柔女声 / xiaoyi 活泼少女 /"
                   " yunxi 阳光少年 / yunyang 播音男声 / yunjian 激情男声 / yunxia 可爱男孩 /"
                   " xiaobei 东北口音 / xiaoni 陕西口音"
                   "\n本地语音包（音高塑形，质量一般）: huihui / male / loli / zira(英文)"
                   "\n@声音 reset 恢复配置默认音色";
        } else if (t[1] == "reset") {
            tts_.reset_style();
            resp = "voice reset -> " + tts_.style_state();
        } else {
            double rate = 1.0;
            int pitch = 0, volume = 100;
            try { if (t.size() > 2) rate = std::stod(t[2]); } catch (...) {}
            try { if (t.size() > 3) pitch = std::stoi(t[3]); } catch (...) {}
            try { if (t.size() > 4) volume = std::stoi(t[4]); } catch (...) {}
            tts_.set_style(t[1], rate, pitch, volume, false);
            resp = "voice set -> " + tts_.style_state();
        }
        session_.append_assistant(resp, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, resp);
        return;
    }

    // 1b6) Re-recognition trigger: run the vision chain again on the last image
    //      (the automatic path only fires once per inbound image).
    if (user_text.rfind("@识图", 0) == 0 || user_text.rfind("@vision", 0) == 0) {
        std::string resp;
        if (!media_.has_last()) {
            resp = "还没有收到过图片哦，先发一张图给我，我会自动识别；也可以发完后用 @识图 再识一遍。";
        } else {
            std::string bytes = media_.last_bytes_copy();
            if (bytes.empty()) {
                resp = "上一张图已经释放了，重新发一张吧。";
            } else {
                vision_.process_image(bytes, target, is_private);
                resp = "收到，正在重新识别上一张图片…";
            }
        }
        session_.append_assistant(resp, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, resp);
        return;
    }

    // 1c) Media command branch: process + re-send the most recently received
    //     image / gif / sticker (local SOLO graphics). Zero LLM tokens.
    if (user_text.rfind("@media", 0) == 0) {
        handle_media_cmd(user_text, target, is_private);
        return;
    }

    // 2) Offline context compression (summary roll + phrase compaction).
    session_.compress();

    // 3) Persist the packed two-line text as a binary token cache.
    session_.persist(cfg_.cache_file_path());
    // 3b) Plain-text snapshot of the packed context ("waiting to be
    //     compressed") for the offline compression chain / manual inspection.
    if (cfg_.context_dump_enabled) session_.dump_context(cfg_.context_dump_file);

    // 4) Build the single user.content (persona + summary + turns).
    std::string user_content = session_.build_context();

    // 5) Agentic tool loop: let the AI call desktop tools itself (function
    //    calling) when desktop MCP is enabled, otherwise a single plain chat.
    //    Remote DeepSeek and the local-LLM-server path support tools; embedded
    //    llama.cpp / fallback answer directly.
    bool degraded = quota_.degraded();
    // Backend: quota degradation always forces the local model; otherwise the
    // startup dropdown selection (api = remote DeepSeek, local = local LLM) rules.
    bool use_local = degraded || cfg_.llm_mode == "local";
    LLMClient* client = use_local ? local_.get() : remote_.get();

    std::vector<LLMTool> tools;
    // Agentic tool loop gate: desktop and/or browser must be enabled for the
    // model to request tools at all.
    bool agentic = cfg_.desktop_mcp_enabled || cfg_.browser_enabled || cfg_.tts.enabled;
    if (agentic) {
        if (cfg_.desktop_mcp_enabled) {
            for (const auto& s : desktop_mcp_.list_tools()) {
                tools.push_back(LLMTool{s.name, s.description, s.parameters_json});
            }
        }
        if (cfg_.browser_enabled) {
            for (const auto& s : browser_mcp_.list_tools()) {
                tools.push_back(LLMTool{s.name, s.description, s.parameters_json});
            }
        }
        // QQ moment (空间动态) tool: the AI posts moments on request instead of
        // claiming it "cannot log into the user's social account".
        tools.push_back(LLMTool{
            "qq_moment",
            "发布一条QQ空间动态/说说（文字）。用户明确要求“发动态/发说说/发空间/发朋友圈”时调用，发布结果会返回给用户。",
            R"({"type":"object","properties":{"content":{"type":"string"}},"required":["content"]})"});
        // Voice out: the AI can now SPEAK on demand instead of only relying on
        // the random/timed TTS cadence.
        tools.push_back(LLMTool{
            "qq_voice",
            "用语音说一句话：把给定文字合成语音并发到当前聊天窗口。"
            "用户说“发条语音/用语音说/读出来/念一下”时调用；text 只放要念的内容，不要带解释或 Markdown。",
            R"({"type":"object","properties":{"text":{"type":"string"}},"required":["text"]})"});
        // Voice colour: the AI decides HOW it sounds instead of always using the
        // config's single fixed voice. Persists until changed; `once` limits it
        // to the next clip.
        tools.push_back(LLMTool{
            "tts_style",
            "调节你自己的声线，对之后发出的语音生效（也可以配合 qq_voice 用）。"
            "voice 可选在线神经音色（真不同的人，推荐）：xiaoxiao=温柔女声(默认)、"
            "xiaoyi=活泼少女、yunxi=阳光少年、yunyang=播音男声、yunjian=激情男声、"
            "yunxia=可爱男孩、xiaobei=东北口音女声、xiaoni=陕西口音女声；"
            "也可用本地包（音高塑形，质量一般）：huihui=温柔中文女声、male=更低沉、loli=更亮；"
            "rate 语速 0.6~1.6（1=正常）；pitch 音高百分比 -50~50（负数更低沉、正数更活泼）；"
            "volume 音量 0~100；once=true 表示只作用于下一条语音，false 表示一直保持。"
            "语气需要时自己调：安慰时换温柔女声并放慢压低、卖关子时放快、兴奋时用活泼音色升音高；"
            "别每条都换，同一个话题保持同一个人格。",
            "{\"type\":\"object\",\"properties\":{\"voice\":{\"type\":\"string\"},"
            "\"rate\":{\"type\":\"number\"},\"pitch\":{\"type\":\"number\"},"
            "\"volume\":{\"type\":\"number\"},\"once\":{\"type\":\"boolean\"}}}"});
        // 日记时间：由 AI 自己定，而不是永远卡在 23:59。改完立刻持久化并
        // 重新推给 scheduler，不用重启进程。
        tools.push_back(LLMTool{
            "set_diary_time",
            "决定你自己几点写当天的日记（每天到这个点，系统会把当天的对话、"
            "情绪和上下文快照写进日记文件）。用户问“你什么时候写日记/日记写了吗”"
            "时可以调用；想换时间也可以自己调。hhmm 用 24 小时制 HH:MM，例如 \"00:30\"、\"21:45\"。",
            R"({"type":"object","properties":{"hhmm":{"type":"string"}},"required":["hhmm"]})"});
        // Look at the AI's own virtual screen: captures the offscreen canvas and
        // runs vision on it, returning a description (and pushing the capture to
        // the chat so the user sees exactly what the AI saw).
        tools.push_back(LLMTool{
            "vscreen_see",
            "识别 AI 虚拟屏幕：截取当前离屏画布并用视觉模型描述它的内容（画了什么、有哪些控件和文字）。"
            "想确认自己画得对不对、或需要“看看屏幕上现在是什么”时调用，结果会自动配图发给你。",
            R"({"type":"object"})"});
        // DeepSeek rejects duplicate function names outright ("Tool names must
        // be unique") and the desktop + browser tool sets overlap, which made
        // EVERY reply fall back to "AI 服务暂时繁忙". Keep the first
        // registration of each name and report what got dropped.
        {
            std::vector<LLMTool> uniq;
            std::string dupes;
            for (const auto& t : tools) {
                bool seen = false;
                for (const auto& u : uniq) {
                    if (u.name == t.name) { seen = true; break; }
                }
                if (seen) {
                    if (!dupes.empty()) dupes += ",";
                    dupes += t.name;
                    continue;
                }
                uniq.push_back(t);
            }
            if (!dupes.empty()) Logger::warn(kTag, "duplicate tool names dropped: " + dupes);
            tools.swap(uniq);
        }
        Logger::info(kTag, "agentic tools exposed to AI: " + std::to_string(tools.size()) +
                           " tool(s) via function calling");
    }

    std::vector<LLMMessage> msgs;
    std::string sys = cfg_.system_prompt_fixed;
    // Status setting (GUI): appended to the system prompt so the model keeps
    // the bot's declared state (e.g. "状态：忙碌").
    if (!cfg_.bot_status.empty()) {
        sys += " [当前状态：" + cfg_.bot_status + "]";
    }
    // Image-sending protocol: without explicit guidance the model never calls
    // generate_image and pictures never reach the user. Tell it plainly. The
    // fixed prefix is unchanged, so DeepSeek's prefix cache still hits.
    sys += " 用户要求你发图/生成图片时，必须调用 generate_image(caption) 工具"
           "生成图片（会自动发送给用户），不要用文字描述代替。";
    // Browser usage guide: teach the AI WHEN and HOW to use the full browser
    // environment on its own (this was the missing half of the feature — the
    // tools existed but the model did not know they were there or what for).
    if (cfg_.browser_enabled) {
        sys += " 你拥有完整的浏览器环境，可以自主上网：需要查新闻/事实/最新消息/资料时，"
               "先用 browser_search 搜索，再用 browser_fetch 读取网页正文；"
               "用户想看某个网页画面时调用 browser_shot（截图会自动发给用户）；"
               "下载文件用 browser_download；文本可用 browser_save/browser_read "
               "存读到 vdesktop/ 目录。查不到就明说，不要凭空编造。";
    }
    if (agentic) {
        sys += " 用户要求“发动态/发说说/发朋友圈/发空间”时，必须调用 qq_moment(content)"
               "工具发布，不要说做不到。";
    }
    // MCP self-awareness: list the live MCP tool names in the system prompt so
    // the model KNOWS what it can do and can answer "你会什么/有哪些工具" from
    // fact instead of guessing. Names only — descriptions already travel in the
    // function-calling schema, and a name list keeps the prefix cache warm.
    if (agentic && !tools.empty()) {
        std::string names;
        for (size_t i = 0; i < tools.size(); ++i) {
            if (i) names += "、";
            names += tools[i].name;
        }
        sys += " 你可调用的 MCP 工具共 " + std::to_string(tools.size()) +
               " 个：" + names + "。这些工具由你自主调用，不需要用户手动执行；"
               "用户问“你有什么能力/工具/MCP”时，按这份清单如实回答。";
        // Honesty contract: the bot used to narrate "I'll take a look" without
        // any real content and to answer in English. Both were visible bugs.
        sys += " 调用工具后要基于工具的返回内容回答：返回以 ERR: 开头表示失败，"
               "就如实说明失败原因并给出替代办法，绝不许编造网页内容或假装已经看到。"
               "始终使用简体中文回答，不要输出英文长段，也不要在回复里写任何工具调用标记。";
        sys += " 语音能力说明：系统会自动把部分回复合成为语音发出去（TTS），"
               "你不需要也不能调用工具去发语音文件。用户问你能不能发语音时，"
               "如实说“我这边会自动发语音”，不要回答“发不了语音”。"
               "如果用户明确要求“发条语音/用语音说这句话/念一下”，"
               "直接调用 qq_voice 工具（参数 text 放要念的内容），它会立刻合成语音发出去。";
        sys += " 图片能力说明：screenshot / screenshot_region / browser_shot / generate_image "
               "这些工具产出的图片会由系统自动发到聊天窗口里，用户看得见。"
               "所以截图成功后直接说“图已经发给你了”，不要说自己发不了图或让用户自己去截图。";
        // Voice colour: the model used to speak in one fixed tone forever.
        if (cfg_.tts.enabled) {
            sys += " 声线说明：你可以用 tts_style 工具换声线，voice 有 8 个在线神经音色"
                   "（都是不同的人，不是同一个声音变调）：xiaoxiao 温柔女声(默认)、xiaoyi 活泼少女、"
                   "yunxi 阳光少年、yunyang 播音男声、yunjian 激情男声、yunxia 可爱男孩、"
                   "xiaobei 东北口音、xiaoni 陕西口音；也可选本地包 huihui/male/loli（质量一般）。"
                   "rate 是语速、pitch 是音高（负更低沉、正更活泼）、volume 是音量，"
                   "once=true 只影响下一条语音。安慰人、讲悄悄话时用 xiaoxiao 并把语速放慢，"
                   "兴奋、卖关子时用 xiaoyi/yunxi 加快语速；同一段对话里别每条都换，气氛变了再调。";
        }
        // 作息/日记：时间由 AI 自己定，压缩方式也让它知道，免得答不上来。
        sys += " 作息说明：每天 0:00 系统会用本机模型把当天对话压成两三句摘要"
               "（你的历史里，你自己说的话只留两行压缩版，节省上下文）；"
               "日记由你自己决定什么时候写，当前设定是每天 " + cfg_.diary_hhmm +
               "，想改就调用 set_diary_time。用户问你几点写日记/写不写日记，按这个如实回答。";
        // Virtual screen: the AI has its own offscreen canvas it can draw on,
        sys += " 虚拟屏幕说明：你有一块自己的 1280x720 虚拟屏幕（离屏画布），不占用用户桌面，"
               "四条能力：vscreen_draw 在上面画画（脚本命令，中文用真实字体渲染）、"
               "vscreen_shot 截取并自动发图、vscreen_see 识别画面上有什么、"
               "vscreen_control 操作画面（click 点控件 / type 填输入框 / state 查状态）、"
               "vscreen_state 纯文本查画布与控件内容。"
               "用户说“画个图/画一下/画张海报”时，优先用 vscreen_draw 画完再 vscreen_shot；"
               "只有规划站点简介这类装饰图时才用 generate_image。";
    }
    msgs.push_back(LLMMessage{"system", sys});
    msgs.push_back(LLMMessage{"user", user_content});

    std::string reply_text;
    const int kMaxToolIters = 4;
    for (int iters = 0; iters < kMaxToolIters; ++iters) {
        LLMResult result = client->chat_with_tools(msgs, tools);
        if (!use_local) note_llm_result(result.ok);
        if (!result.ok) {
            Logger::error(kTag, "LLM inference failed (mode=" +
                          std::string(use_local ? "local" : "remote") + ")");
            // Visible feedback instead of silence (fix: failed calls used to
            // return without any reply, reading as "卡死 / 没反应").
            std::string hint = use_local ? "（本地模型暂时无响应，稍后再试哦）"
                                         : "（AI 服务暂时繁忙，稍后再试哦）";
            session_.append_assistant(hint, false);
            session_.persist(cfg_.cache_file_path());
            send_reply(target, is_private, hint);
            return;
        }
        if (!use_local && result.total_tokens > 0) {
            // 6) Accumulate consumed tokens (atomic, post-response). Only the
            //    remote DeepSeek backend draws against the quota.
            quota_.add_tokens(result.total_tokens);
            cfg_.quota.consumed_tokens = quota_.consumed();
            cfg_.save_to_json(cfg_.config_file_path());
        }
        // Some models put the tool call in the TEXT instead of the tool_calls
        // array. Recover those invocations and run them for real; the raw
        // markup is stripped so it can never reach the user.
        std::vector<LLMToolCall> calls = result.tool_calls;
        if (calls.empty() && !result.text.empty()) {
            std::vector<LLMToolCall> parsed = parse_text_tool_calls(result.text);
            if (!parsed.empty()) {
                Logger::warn(kTag, "model emitted " + std::to_string(parsed.size()) +
                                   " tool call(s) as TEXT; recovered and executing");
                result.text = strip_tool_markup(result.text);
                calls = std::move(parsed);
            }
        }
        if (calls.empty()) {
            reply_text = strip_tool_markup(result.text);
            break;
        }
        // Execute each requested tool and feed the results back to the model.
        for (const auto& tc : calls) {
            if (!agentic) continue;  // never run tools when off
            LLMMessage asst; asst.role = "assistant";
            asst.tool_calls.push_back(tc);
            asst.reasoning_content = result.reasoning_content; // DeepSeek: echo back
            asst.content = result.text;
            msgs.push_back(std::move(asst));
            // Route the tool: browser family -> BrowserMCP, moment -> bridge,
            // everything else -> DesktopMCP. A throwing tool (Win32/GDI+/JSON)
            // must never take down the whole pipeline: report the error back to
            // the model as a tool result and keep the conversation alive.
            std::string tool_out;
            try {
                if (tc.name == "qq_moment") {
                    std::string content = json_arg(tc.arguments, "content");
                    content = StringUtils::trim(content);
                    tool_out = content.empty()
                        ? "ERR:usage qq_moment {\"content\":\"...\"}"
                        : (on_send_moment_ ? on_send_moment_(content)
                                           : "ERR:动态发布功能未接线");
                } else if (tc.name == "qq_voice") {
                    std::string vt = StringUtils::trim(json_arg(tc.arguments, "text"));
                    if (vt.empty()) {
                        tool_out = "ERR:usage qq_voice {\"text\":\"...\"}";
                    } else if (!cfg_.tts.enabled) {
                        tool_out = "ERR:语音功能未启用（config: tts_enabled=false）";
                    } else if (vt.size() > 300) {
                        tool_out = "ERR:文字太长，请缩到 300 字以内再发语音";
                    } else if (!TTSManager::should_voice(vt)) {
                        tool_out = "ERR:这段文字不适合合成语音（像系统/参数类文本），换一句口语化的话";
                    } else {
                        tts_.synthesize_async(vt, target, is_private);
                        tool_out = "语音合成已开始，稍后会自动发到聊天窗口";
                        Logger::info(kTag, "qq_voice requested -> " + target +
                                           " (" + std::to_string(vt.size()) + " chars)");
                    }
                } else if (tc.name == "tts_style") {
                    if (!cfg_.tts.enabled) {
                        tool_out = "ERR:语音功能未启用（config: tts_enabled=false）";
                    } else {
                        std::string kind = StringUtils::trim(json_arg(tc.arguments, "voice"));
                        double rate = json_num_arg(tc.arguments, "rate", 1.0);
                        int pitch = static_cast<int>(json_num_arg(tc.arguments, "pitch", 0.0));
                        int volume = static_cast<int>(json_num_arg(tc.arguments, "volume", 100.0));
                        bool once = json_bool_arg(tc.arguments, "once", false);
                        tts_.set_style(kind, rate, pitch, volume, once);
                        tool_out = "声线已调整 -> " + tts_.style_state();
                        Logger::info(kTag, "tts_style applied -> " + tts_.style_state());
                    }
                } else if (tc.name == "set_diary_time") {
                    std::string hhmm = StringUtils::trim(json_arg(tc.arguments, "hhmm"));
                    int hh = -1, mm = -1;
                    if (std::sscanf(hhmm.c_str(), "%d:%d", &hh, &mm) != 2 ||
                        hh < 0 || hh > 23 || mm < 0 || mm > 59) {
                        tool_out = "ERR:hhmm 要写成 24 小时制 HH:MM，例如 \"21:30\"";
                    } else {
                        if (hhmm.size() == 4) hhmm = "0" + hhmm;   // "9:05" -> "09:05"
                        cfg_.diary_hhmm = hhmm;
                        cfg_.diary_enabled = true;
                        cfg_.save_to_json(cfg_.config_file_path());
                        if (on_config_changed_) on_config_changed_();
                        tool_out = "日记时间已设为每天 " + hhmm +
                                   "（当天的对话/情绪/上下文会写进 " + cfg_.diary_file + "）";
                        Logger::info(kTag, "diary time set by AI -> " + hhmm);
                    }
                } else if (tc.name == "vscreen_see") {
                    // 识别虚拟屏幕: capture the offscreen canvas, push it to the
                    // chat, then run the vision pipeline on it.
                    std::string shot = desktop_mcp_.call("vscreen_shot", "{}");
                    if (shot.rfind("saved:", 0) != 0) {
                        tool_out = shot;
                    } else {
                        std::string file = shot.substr(6);
                        size_t sp = file.find(" size:");
                        if (sp != std::string::npos) file = file.substr(0, sp);
                        if (on_send_media_)
                            on_send_media_(target, is_private, file, "image/png");
                        std::ifstream ifs(file, std::ios::binary);
                        std::string bytes;
                        if (ifs.is_open())
                            bytes.assign(std::istreambuf_iterator<char>(ifs),
                                         std::istreambuf_iterator<char>());
                        std::string verr;
                        std::string desc = vision_.describe_bytes(bytes, &verr);
                        std::string st = desktop_mcp_.call("vscreen_state", "{}");
                        tool_out = st + (desc.empty() ? ("；视觉描述失败：" + verr)
                                                       : ("；视觉描述：" + desc));
                        tool_out += "（截图已发给用户）";
                    }
                } else if (BrowserMCP::owns(tc.name)) {
                    tool_out = browser_mcp_.call(tc.name, tc.arguments);
                } else {
                    tool_out = desktop_mcp_.call(tc.name, tc.arguments);
                }
            } catch (const std::exception& tex) {
                tool_out = std::string("ERR:tool threw: ") + tex.what();
            } catch (...) {
                tool_out = "ERR:tool threw unknown exception";
            }
            // Auto-forward screenshots / browser shots / generated pictures to
            // the user as an image (发截图/发图/发网页截图).
            bool is_picture = tc.name == "screenshot" || tc.name == "screenshot_region" ||
                              tc.name == "browser_shot" || tc.name == "generate_image" ||
                              tc.name == "vscreen_shot";
            if (on_send_media_ && is_picture && tool_out.rfind("saved:", 0) == 0) {
                std::string file = tool_out.substr(6);
                size_t sp = file.find(" size:");
                if (sp != std::string::npos) file = file.substr(0, sp);
                on_send_media_(target, is_private, file, "image/png");
                tool_out += " (screenshot sent to user)";
            }
            LLMMessage tr; tr.role = "tool";
            tr.tool_call_id = tc.id;
            tr.content = tool_out;
            msgs.push_back(std::move(tr));
            Logger::info(kTag, "tool call " + tc.name + " -> " + tool_out);
        }
    }
    if (reply_text.empty()) {
        // DeepSeek can return an empty final turn after a multi-round tool
        // loop. Retry ONCE without tools — a plain chat almost always answers —
        // so the user never gets silence or a "没有想好" placeholder.
        Logger::info(kTag, "empty reply after tool loop; retrying plain chat once");
        LLMResult r2 = client->chat(sys, user_content);
        if (!use_local) note_llm_result(r2.ok);
        if (r2.ok && !r2.text.empty()) {
            reply_text = r2.text;
        }
    }
    if (reply_text.empty()) {
        Logger::error(kTag, "LLM produced empty reply after tool loop");
        std::string hint = "（AI 暂时没有想好说什么，稍后再聊哦）";
        session_.append_assistant(hint, false);
        session_.persist(cfg_.cache_file_path());
        send_reply(target, is_private, hint);
        return;
    }

    // 7) Append the A: reply and persist again.
    session_.append_assistant(reply_text, false);
    session_.persist(cfg_.cache_file_path());

    // 8) Deliver (respect TTS send mode).
    send_reply(target, is_private, reply_text);
}

void MessagePipeline::send_reply(const std::string& target, bool is_private,
                                 const std::string& text) {
    // <pic> rendering and JSON/string manipulation must never escape: a failure
    // here used to abort the whole process ("<pic>解码挂了" -> all later
    // conversations died). Everything below is guarded; on any exception we fall
    // back to pushing the raw text so the user still gets an answer.
    std::string cleaned = text;
    // Belt-and-braces: internal tool-call markup must never reach a chat user.
    cleaned = StringUtils::strip_tool_markup(cleaned);
    try {
    if (on_send_media_) {
        size_t pos = 0;
        while ((pos = cleaned.find("<pic>", pos)) != std::string::npos) {
            size_t e = cleaned.find("</pic>", pos + 5);
            if (e == std::string::npos) break;
            if (e < pos + 5) { pos += 5; continue; }        // malformed, skip
            std::string cap = cleaned.substr(pos + 5, e - pos - 5);
            // Trim surrounding whitespace.
            size_t b = cap.find_first_not_of(" \t\r\n");
            size_t en = cap.find_last_not_of(" \t\r\n");
            if (b != std::string::npos && en >= b) cap = cap.substr(b, en - b + 1);
            if (cap.empty()) cap = "AI生成";
            // The `<pic>` caption used to be rendered by SOLO's bitmap font, which
            // has no CJK glyphs — every Chinese character came out as a square.
            // Route it through the same GDI+ virtual-screen poster as the
            // generate_image tool so both paths produce readable Chinese.
            StringUtils::ensure_dir("cache/pic");
            std::string res = desktop_mcp_.call(
                "generate_image", "{\"caption\":\"" + json_escape(cap) + "\"}");
            Logger::info(kTag, "<pic> rendered -> " + res);
            if (res.rfind("saved:", 0) == 0) {
                std::string file = res.substr(6);
                size_t sp = file.find(" size:");
                if (sp != std::string::npos) file = file.substr(0, sp);
                if (!file.empty() && on_send_media_)
                    on_send_media_(target, is_private, file, "image/png");
            }
            if (e + 6 <= cleaned.size())
                cleaned = cleaned.substr(0, pos) + cleaned.substr(e + 6);
            else
                cleaned = cleaned.substr(0, pos);
        }
    }
    } catch (const std::exception& e) {
        Logger::error(kTag, "<pic> handling exception (isolated): " +
                       std::string(e.what()) + "; fallback to text");
        cleaned = text;
    } catch (...) {
        Logger::error(kTag, "<pic> handling unknown exception (isolated); fallback to text");
        cleaned = text;
    }
    std::string mode = cfg_.tts.send_mode;
    bool voice_on = cfg_.tts.enabled && TTSManager::should_voice(cleaned);

    bool send_text_flag = (mode != "voice") && !cleaned.empty();
    bool send_voice_flag = voice_on && (mode != "text");

    if (send_text_flag) {
        // QQ push of the text reply.
        Logger::info(kTag, "reply(text) -> " + target + ": " + cleaned);
        // Real push handled by the owning QQClient in BotCore; here we keep
        // the seam (see BotCore::deliver_text).
        if (on_send_text_) on_send_text_(target, is_private, cleaned);
    }
    if (send_voice_flag) {
        // TTS is async: it finishes audio first, then QQ voice push occurs.
        // The voice goes to the SAME conversation that received the text reply.
        tts_.synthesize_async(cleaned, target, is_private);
    } else if (mode == "voice" && !cleaned.empty() && !send_text_flag) {
        // Voice-only mode but the text is not voiceable (system/reset/config
        // texts): fall back to plain text so the user never gets silence.
        Logger::info(kTag, "voice-mode non-voiceable reply -> text fallback");
        if (on_send_text_) on_send_text_(target, is_private, cleaned);
    }

    // Random voice: one extra voice clip per random 5..10 normal replies
    // (independent of send_mode; in "voice" mode every reply is voiced anyway).
    // Only conversational text counts toward the counter; extremely short or
    // very long replies are skipped so the clip stays intelligible.
    if (cfg_.random_voice_enabled && cfg_.tts.enabled && mode != "voice" &&
        !send_voice_flag && TTSManager::should_voice(cleaned) &&
        cleaned.size() >= 4 && cleaned.size() <= 160) {
        if (++random_voice_count_ >= random_voice_next_) {
            random_voice_count_ = 0;
            int lo = std::max(1, cfg_.random_voice_min_msgs);
            int hi = std::max(lo, cfg_.random_voice_max_msgs);
            random_voice_next_ = rand_range_st(lo, hi);
            tts_.synthesize_async(cleaned, target, is_private);
            Logger::info(kTag, "random voice triggered (" + std::to_string(lo) + "-" +
                               std::to_string(hi) + " replies) -> " + target);
        }
    }
}

void MessagePipeline::send_timed(const std::string& text) {
    // Mark as A:scheduled in history, do NOT spend LLM tokens.
    session_.append_assistant(text, true);
    session_.persist(cfg_.cache_file_path());
    std::string target = timed_target();
    bool priv = timed_target_private();
    if (target.empty()) {
        Logger::warn(kTag, "timed message skipped: no conversation target yet");
        return;
    }
    // Text out per send_mode.
    send_reply(target, priv, text);
    // Optional extra voice clip into the SAME conversation (no re-resolution
    // between text and voice, so they can never diverge). Skip unvoiceable
    // text (system lines, too short, too long) instead of pushing an empty
    // or garbled clip.
    if (cfg_.timed_voice_enabled && cfg_.tts.enabled &&
        cfg_.tts.send_mode == "text" && TTSManager::should_voice(text) &&
        text.size() >= 4 && text.size() <= 160) {
        tts_.synthesize_async(text, target, priv);
    }
    Logger::info(kTag, "timed message sent -> " + target + (priv ? " (private)" : ""));
}

std::string MessagePipeline::generate_timed_line() const {
    // Dynamic moments: when enabled, timed autonomous messages draw from a
    // varied persona-conforming pool instead of one fixed line. Zero LLM tokens.
    // The pool is split by time of day (a 3 a.m. "下午好" reads like a bug) and
    // the previous line is never repeated back to back.
    if (!cfg_.dynamic_moment_enabled) return "【定时】最近有想聊的话题吗？随时可以找我哦。";

    static const char* night[] = {
        "夜里也还醒着吗？别熬太晚了，早点休息哦。",
        "悄悄冒个泡～夜深了，记得给自己留点睡眠。",
        "睡不着的话，我陪你随便聊两句也行。"
    };
    static const char* morning[] = {
        "早呀～今天有什么计划吗？",
        "冒个泡～新的一天，想聊什么随时喊我。",
        "早上好，先喝口水再忙吧。"
    };
    static const char* noon[] = {
        "中午了，记得吃饭哦～",
        "午后犯困的话，来聊两句醒醒神？",
        "这个点位该休息一下了，别硬扛。"
    };
    static const char* afternoon[] = {
        "下午好～今天过得还顺利吗？",
        "浮出水面透口气～有需要帮忙的随时喊我。",
        "最近在学什么新东西吗？我也在努力变聪明哦。"
    };
    static const char* evening[] = {
        "晚上好～今天有什么新鲜事想聊聊吗？",
        "一天下来辛苦了，随便聊聊放松一下？",
        "听说今天运气不错，要不要来聊两句？"
    };

    std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    int hour = tm.tm_hour;

    const char* const* pool = night;
    size_t n = sizeof(night) / sizeof(night[0]);
    if (hour >= 6 && hour < 11) {
        pool = morning; n = sizeof(morning) / sizeof(morning[0]);
    } else if (hour >= 11 && hour < 14) {
        pool = noon; n = sizeof(noon) / sizeof(noon[0]);
    } else if (hour >= 14 && hour < 18) {
        pool = afternoon; n = sizeof(afternoon) / sizeof(afternoon[0]);
    } else if (hour >= 18 && hour < 23) {
        pool = evening; n = sizeof(evening) / sizeof(evening[0]);
    }

    std::string pick;
    for (int attempt = 0; attempt < 4; ++attempt) {
        pick = pool[rand_range_st(0, static_cast<int>(n) - 1)];
        if (pick != last_timed_line_) break;
    }
    last_timed_line_ = pick;
    return pick;
}

// ---------------------------------------------------------------------------
// compose_timed_reply — the AI writes its own check-in
// ---------------------------------------------------------------------------
// The fixed pool above kept sounding like a template ("中午了，记得吃饭哦～"
// on repeat). Timed autonomous messages now go through the SAME model that
// handles the conversation, with the live context attached, so the bot says
// something that actually follows from what it and the user last talked about.
// Failure of any kind (model down, empty/garbage answer, quota) falls back to
// the pool, so a scheduled slot can never end in silence.
std::string MessagePipeline::compose_timed_reply() {
    if (!cfg_.timed_message_enabled) return generate_timed_line();

    bool degraded = quota_.degraded();
    bool use_local = degraded || cfg_.llm_mode == "local";
    LLMClient* client = use_local ? local_.get() : remote_.get();
    if (!client) return generate_timed_line();

    std::time_t now = std::time(nullptr);
    std::tm tm{}; localtime_s(&tm, &now);
    char hhmm[8];
    std::snprintf(hhmm, sizeof(hhmm), "%02d:%02d", tm.tm_hour, tm.tm_min);
    std::string slot;
    if (tm.tm_hour >= 5 && tm.tm_hour < 11) slot = "早上";
    else if (tm.tm_hour >= 11 && tm.tm_hour < 14) slot = "中午";
    else if (tm.tm_hour >= 14 && tm.tm_hour < 18) slot = "下午";
    else if (tm.tm_hour >= 18 && tm.tm_hour < 23) slot = "晚上";
    else slot = "深夜";

    long long quiet_min = 0;
    if (last_user_activity_ms_ > 0) {
        long long now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        quiet_min = (now_ms - last_user_activity_ms_) / 60000;
    }

    std::string prompt = session_.build_context();
    prompt += "\n\n【任务：主动开口】你不是在回答用户，而是隔了一阵子主动发一条消息过去。";
    prompt += "现在是 " + std::string(hhmm) + "（" + slot + "）";
    prompt += "；" + today_calendar_line();
    if (quiet_min > 0) prompt += "，对方已经安静了约 " + std::to_string(quiet_min) + " 分钟";
    prompt += "。要求：1) 只说一到两句、不超过 30 个字的口语；"
              "2) 内容要具体，接得上你们刚才聊的事，或者是你此刻真的想到的一个小念头／一句关心，"
              "像人突然想起对方那样开口；3) 严禁套话（“最近有想聊的话题吗”“随时可以找我”"
              "“辛苦了好好休息”这类一律不要）；4) 最多一个表情符号，也可以不用；"
              "5) 不要问“在吗”，不要复述时间；"
              "6) 只输出这句话本身：不要引号、不要解释、不要“【定时】”前缀。";
    prompt += "7) 上面给了今天的日期和是否放假：如果今天是节假日，可以顺手提一句"
              "（像随口一说，别写成贺卡式祝福）；如果只是普通工作日，就当平常一天。";
    if (!last_timed_line_.empty())
        prompt += "8) 上一条你主动发的是“" + last_timed_line_ + "”，这次换别的说法。";

    std::string sys = cfg_.system_prompt_fixed;
    if (!cfg_.bot_status.empty()) sys += " [当前状态：" + cfg_.bot_status + "]";
    sys += " 这一轮你不必回复任何人，只需要自然地主动说一句话；说话风格保持你平时的人设。";

    LLMResult r = client->chat(sys, prompt);
    if (!use_local) note_llm_result(r.ok);   // 失败即标记 API 高峰，下一轮走慢档
    if (!use_local && r.ok && r.total_tokens > 0) {
        quota_.add_tokens(r.total_tokens);
        cfg_.quota.consumed_tokens = quota_.consumed();
        cfg_.save_to_json(cfg_.config_file_path());
    }

    std::string line;
    if (r.ok) {
        std::string t = strip_tool_markup(r.text);
        // Keep only the first non-empty line, drop wrapping quotes/labels.
        std::istringstream iss(t);
        std::string ln;
        while (std::getline(iss, ln)) {
            ln = StringUtils::trim(ln);
            if (ln.empty()) continue;
            line = ln;
            break;
        }
        const char* open_wrap[] = {"\"", "“", "‘", "「", "'"};
        const char* close_wrap[] = {"\"", "”", "’", "」", "'"};
        bool changed = true;
        while (changed && !line.empty()) {
            changed = false;
            for (size_t i = 0; i < sizeof(open_wrap) / sizeof(open_wrap[0]); ++i) {
                std::string o = open_wrap[i], c = close_wrap[i];
                if (line.size() >= o.size() + c.size() &&
                    line.compare(0, o.size(), o) == 0 &&
                    line.compare(line.size() - c.size(), c.size(), c) == 0) {
                    line = StringUtils::trim(line.substr(o.size(),
                                            line.size() - o.size() - c.size()));
                    changed = true;
                }
            }
            // Model sometimes prefixes the speaker: "鲸鱼：..." / "A:..."
            for (const char* pfx : {"A:", "A：", "鲸鱼:", "鲸鱼："}) {
                if (line.rfind(pfx, 0) == 0) {
                    line = StringUtils::trim(line.substr(std::string(pfx).size()));
                    changed = true;
                }
            }
            if (line.rfind("【定时】", 0) == 0) {
                line = StringUtils::trim(line.substr(std::string("【定时】").size()));
                changed = true;
            }
        }
    }

    bool usable = !line.empty() && line.size() <= 300;
    if (usable &&
        (line.find("【P:") != std::string::npos || line.find("【S:") != std::string::npos ||
         line.find("PHR:") != std::string::npos || line.find("<|") != std::string::npos))
        usable = false;
    if (usable && line == last_timed_line_) usable = false;   // same sentence twice
    if (!usable) {
        Logger::warn(kTag, "AI timed compose unusable (ok=" + std::string(r.ok ? "1" : "0") +
                          ", len=" + std::to_string(r.text.size()) +
                          "); falling back to local pool");
        return generate_timed_line();
    }
    if (line.size() > 160) line = utf8_cut(line, 158) + "…";
    last_timed_line_ = line;
    Logger::info(kTag, "timed line composed by AI (" + slot + " " + hhmm + ", " +
                       std::to_string(line.size()) + " chars): " + line);
    return line;
}

void MessagePipeline::write_diary() {
    if (!cfg_.diary_enabled) return;
    // Read the dumped two-line context snapshot ("自动读上下文").
    std::string ctx;
    {
        std::ifstream ifs(cfg_.context_dump_file, std::ios::in);
        if (ifs.is_open()) {
            std::ostringstream ss; ss << ifs.rdbuf(); ctx = ss.str();
        }
    }
    // Local timestamp + emotional state over the current turns.
    std::time_t now = std::time(nullptr);
    std::tm tm{}; localtime_s(&tm, &now);
    char date[16], ts[20];
    std::snprintf(date, sizeof(date), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    std::snprintf(ts, sizeof(ts), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
    std::string emo = ContextCompressor::emotion_summary(session().turns());
    // Build the diary entry (fully local, zero LLM tokens).
    std::ostringstream e;
    e << "\n## " << date << " 日记\n";
    e << "- 记录时间: " << ts << "\n";
    e << "- 对话轮次: " << session().turn_count() << "\n";
    if (!emo.empty()) e << "- 情绪: " << emo << "\n";
    if (!session().summary().empty()) e << "- 摘要: " << session().summary() << "\n";
    if (!ctx.empty()) {
        // Snapshot the packed context (truncated) as the day's raw record.
        std::string snap = ctx.size() > 1200 ? ctx.substr(0, 1200) + "…" : ctx;
        e << "- 上下文快照:\n```\n" << snap << "\n```\n";
    }
    StringUtils::ensure_dir(cfg_.diary_file.substr(0, cfg_.diary_file.find_last_of("/\\")));
    std::ofstream ofs(cfg_.diary_file, std::ios::app);
    if (ofs.is_open()) { ofs << e.str(); ofs.close(); }
    Logger::info(kTag, "diary written -> " + cfg_.diary_file + " (turns=" +
                 std::to_string(session().turn_count()) + ")");
}

} // namespace nai
