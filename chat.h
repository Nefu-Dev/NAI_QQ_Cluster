// ============================================================================
// chat.h — MessagePipeline (main orchestration of the message flow)
// ----------------------------------------------------------------------------
// Wires the whole chain for each incoming message:
//   incoming -> two-line U: entry -> offline context compression ([S:] summary
//   roll + [phrase] compaction) -> persist binary token cache -> single
//   user.content API call (remote DeepSeek or embedded local model per quota)
//   -> accumulate tokens -> append A: reply -> TTS (text/voice modes) -> push.
//
// Image messages are shunted to VisionManager (cloud/local YOLO); emoji are
// resolved upstream by EmojiTable and never reach the image path.
// ============================================================================
#ifndef NAI_CHAT_H
#define NAI_CHAT_H

#include <atomic>
#include <functional>
#include <memory>
#include <string>

#include "config.hpp"
#include "browser.h"
#include "desktop.h"
#include "media.h"
#include "qq.h"
#include "quota.h"
#include "rate.h"
#include "token_manager.h"
#include "tts.h"
#include "vision.h"
#include "web.h"

#include "holiday.h"
#include "scheduler.h"

namespace nai {

class LLMClient;

class MessagePipeline {
public:
    explicit MessagePipeline(AppConfig& cfg);
    ~MessagePipeline();

    // Main entry: handle one inbound message (from QQClient / vision).
    void handle(const IncomingMessage& msg);
    // Send a timed / autonomous message (A:scheduled) to a default target.
    void send_timed(const std::string& text);
    // Manual daily reset (GUI one-click button).
    void manual_reset();
    // Daily 00:00 emotion-preserving compression (scheduler-driven).
    void daily_compress();
    // Daily auto-diary (scheduler-driven): reads the dumped context snapshot
    // and appends a daily diary entry (local, zero LLM tokens).
    void write_diary();

    void set_default_target(const std::string& id, bool is_private) {
        default_target_ = id; default_private_ = is_private;
        persist_target(id, is_private);
    }
    // Remember the most recent conversation target so timed messages / voice
    // always have somewhere to go (fix: default_target was never set before).
    void note_target(const std::string& id, bool is_private) {
        last_target_ = id; last_private_ = is_private;
        persist_target(id, is_private);
    }
    const std::string& default_target() const { return default_target_; }
    bool default_private() const { return default_private_; }
    // Effective timed-message target: default (config) else most recent chat.
    std::string timed_target() const {
        return !default_target_.empty() ? default_target_ : last_target_;
    }
    bool timed_target_private() const {
        return !default_target_.empty() ? default_private_ : last_private_;
    }

    // Outbound text delivery seam (wired to QQClient in BotCore).
    using SendTextFn = std::function<void(const std::string&, bool, const std::string&)>;
    void set_on_send_text(SendTextFn cb) { on_send_text_ = std::move(cb); }

    // Accessors for GUI status.
    QuotaManager& quota() { return quota_; }
    SessionStore& session() { return session_; }
    TTSManager&   tts() { return tts_; }
    VisionManager& vision() { return vision_; }
    MediaManager& media() { return media_; }

    // Outbound media seam: emit a processed media file for re-send (wired to
    // QQClient::send_media in BotCore).
    using SendMediaFn = std::function<void(const std::string&, bool,
                                           const std::string&, const std::string&)>;
    void set_on_send_media(SendMediaFn cb) { on_send_media_ = std::move(cb); }

    // Timer for auto-silence (timed messages suppressed after user activity).
    void note_user_activity();

    // 配置被 AI 自己改过之后（例如 diary 时间）：让 core 重新 apply_config，
    // 把新值推进 scheduler，不用重启进程。
    using ConfigChangedFn = std::function<void()>;
    void set_on_config_changed(ConfigChangedFn cb) { on_config_changed_ = std::move(cb); }

    // True when timed sending is allowed: switch on AND the user has not
    // messaged within the silence window.
    bool timed_allowed() const;

    // Produce a short persona-conforming timed line (local, zero LLM tokens).
    std::string generate_timed_line() const;
    // Ask the AI itself what to say right now (sees the live context), falling
    // back to generate_timed_line() when the model is unavailable or answers
    // with something unusable. This is what makes timed messages non-robotic.
    std::string compose_timed_reply();

    // 本轮定时消息该用的随机区间：节假日 3-8 分钟，平时（含 API 高峰）30 分钟-4 小时。
    // 判定全过程现算，跨零点/跨假期自动换档。date 传空 = 今天（探针可注入日期）；
    // hh/mm 传 -1 = 用当前时刻（探针可注入时刻，用来验证高峰时间窗）。
    TimedInterval timed_interval_profile(const std::string& date = "",
                                         int hh = -1, int mm = -1);

    // 今天是不是节假日，给模型看的描述（"2026-09-25 星期五，中秋节（法定节假日）"）。
    std::string today_calendar_line();

    // DeepSeek API 高峰观测：每次模型调用把结果登记进来，最近 window 内失败过
    // 就认为接口正忙（限流/5xx/超时），定时消息一律退回 30 分钟-4 小时慢档。
    void note_llm_result(bool ok);
    // DeepSeek 官方峰谷时段：北京时间周一至周五（不含法定节假日）
    // 9:00-12:00 / 14:00-18:00 为高峰，按配置的时间窗判定（不是看调用失败）。
    bool deepseek_peak_active(const std::string& date = "",
                              int hh = -1, int mm = -1) const;

    // Re-apply LLM config (DeepSeek + local AI) after GUI edits.
    void update_llm_config();

    // Desktop control tools (screenshot / mouse / keyboard).
    DesktopMCP& desktop_mcp() { return desktop_mcp_; }

    // Full browser environment (search / fetch / links / shot / download /
    // read / save). Exposed to the AI as function-calling tools and as the
    // zero-token `@browser <tool>` manual commands. browser_shot PNGs are
    // auto-forwarded to the user.
    BrowserMCP& browser_mcp() { return browser_mcp_; }

    // QQ moment (空间动态) posting seam (wired to QQClient::send_moment).
    using SendMomentFn = std::function<std::string(const std::string&)>;
    void set_on_send_moment(SendMomentFn cb) { on_send_moment_ = std::move(cb); }

    // Web page reader (URL -> visible text into the context).
    WebReader& web() { return web_; }

private:
    void send_reply(const std::string& target, bool is_private, const std::string& text);
    // 00:00 压缩：让本机 NAI 模型把今天折成两三句（失败返回空串，走离线摘要）。
    std::string local_daily_summary(const std::string& ctx);
    void append_and_dispatch(const std::string& target, bool is_private,
                             const std::string& user_text);
    void handle_media_cmd(const std::string& cmd, const std::string& target,
                          bool is_private);
    // Persist / restore the most recent conversation target so autonomous timed
    // messages survive a restart instead of dying with "no conversation target".
    void persist_target(const std::string& id, bool is_private);
    void load_persisted_target();

    AppConfig& cfg_;
    SessionStore session_;
    QuotaManager quota_;
    RateLimiter rate_;
    TTSManager tts_;
    VisionManager vision_;
    MediaManager media_;
    DesktopMCP desktop_mcp_;
    BrowserMCP browser_mcp_;
    WebReader web_;
    std::unique_ptr<LLMClient> remote_;
    std::unique_ptr<LLMClient> local_;
    std::string default_target_;
    bool default_private_ = true;
    std::string last_target_;
    bool last_private_ = true;
    // Copy of the target last written to disk (skip redundant rewrites).
    std::string saved_target_;
    bool saved_private_ = true;
    int64_t last_user_activity_ms_ = 0;
    SendTextFn on_send_text_;
    SendMediaFn on_send_media_;
    SendMomentFn on_send_moment_;
    ConfigChangedFn on_config_changed_;
    // Random voice state: one voice clip per random 5..10 normal replies.
    int random_voice_count_ = 0;
    int random_voice_next_ = 0;
    // Last autonomous line sent, so two timed messages never repeat back to back.
    mutable std::string last_timed_line_;
    // 节假日日历（自动识别法定节假日/调休，缓存 + 内置兜底）。
    HolidayCalendar holiday_;
    // 最近一次 DeepSeek 调用失败的时刻（steady_clock ms），0 = 没失败过。
    std::atomic<int64_t> llm_peak_ms_{0};
};

} // namespace nai
#endif // NAI_CHAT_H
