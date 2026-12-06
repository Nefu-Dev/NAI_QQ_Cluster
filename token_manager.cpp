// ============================================================================
// token_manager.cpp — SessionStore
// ============================================================================
#include "token_manager.h"
#include "tokens.h"
#include "utils.h"

#include <cstdio>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>

namespace nai {

static const char* kTag = "session";

SessionStore::SessionStore()
    : vocab_(512),
      miner_(PhraseMinerConfig{}, &vocab_),
      compressor_(3200, 8, &miner_) {}

void SessionStore::configure(size_t threshold, size_t keep_recent, size_t vocab_max,
                             int min_freq, int min_len, int max_len, int cooldown_sec) {
    vocab_.set_max_entries(vocab_max);
    compressor_.set_threshold(threshold);
    compressor_.set_keep_recent(keep_recent);
    PhraseMinerConfig mc;
    mc.min_freq = min_freq;
    mc.min_len = min_len;
    mc.max_len = max_len;
    mc.cooldown_s = cooldown_sec;
    miner_.set_config(mc);
}

void SessionStore::append_user(const std::string& text) {
    if (text.empty()) return;
    turns_.push_back(ContextCompressor::make_user_entry(text));
}

// 一天之内“他自己说的话”只留两行：历史里最多保留前两行有意义的内容，
// 超长再从尾部截断。既保持了对话脉络，又不会让语气词、长段解释把上下文撑爆。
static std::string two_line_compact(const std::string& text, size_t max_chars = 140) {
    std::vector<std::string> lines;
    std::string cur;
    for (char c : text) {
        if (c == '\n' || c == '\r') {
            std::string t = StringUtils::trim(cur);
            if (!t.empty()) lines.push_back(t);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    std::string last = StringUtils::trim(cur);
    if (!last.empty()) lines.push_back(last);
    if (lines.empty()) return StringUtils::trim(text);

    std::string out;
    for (size_t i = 0; i < lines.size() && i < 2; ++i) {
        if (i) out += " / ";
        out += lines[i];
    }
    if (out.size() > max_chars) {
        // 粗粒度按 UTF-8 边界截断（CJK 3 字节，避免切出半个字）。
        size_t cut = max_chars;
        while (cut > 0 && (out[cut] & 0xC0) == 0x80) --cut;
        out = out.substr(0, cut) + "…";
    } else if (lines.size() > 2) {
        out += "…";
    }
    return out;
}

void SessionStore::append_assistant(const std::string& text, bool scheduled) {
    if (text.empty()) return;
    turns_.push_back(ContextCompressor::make_assistant_entry(two_line_compact(text), scheduled));
}

void SessionStore::compress() {
    CompressResult res = compressor_.compress(turns_);
    if (res.compressed) summary_ = res.summary;
    // Merge the phrase table into the summary block so the LLM sees the
    // compact [phrase] legend exactly once.
    if (!res.phrase_table.empty()) {
        if (!summary_.empty()) summary_ += " ";
        summary_ += res.phrase_table;
    }
    turns_ = std::move(res.entries);
}

void SessionStore::compress_daily() {
    // 1) Emotion-preserving line over the whole conversation (user + assistant).
    std::string emo = ContextCompressor::emotion_summary(turns_);
    // 2) Fold older turns into an extractive summary (same offline chain).
    CompressResult res = compressor_.compress(turns_);
    if (!res.phrase_table.empty()) {
        if (!res.summary.empty()) res.summary += " ";
        res.summary += res.phrase_table;
    }
    // 3) Append the emotional state so the model keeps HOW the user felt.
    if (!emo.empty()) {
        if (res.summary.empty()) res.summary = emo;
        else res.summary += "，" + emo;
    }
    if (!res.summary.empty()) summary_ = res.summary;
    turns_ = std::move(res.entries);
}

void SessionStore::override_summary(const std::string& text) {
    if (text.empty()) return;
    summary_ = text;
    Logger::info(kTag, "summary replaced by local-NAI compression (" +
                       std::to_string(text.size()) + " chars)");
}

std::string SessionStore::build_context() const {
    return TwoLineFormatter::build_context(persona_, summary_, turns_);
}

size_t SessionStore::token_cost() const {
    return TokenEstimator::estimate(build_context());
}

void SessionStore::daily_reset(QuotaManager& quota) {
    Logger::info(kTag, "daily reset: clearing history + vocabulary, keeping persona");
    turns_.clear();
    summary_.clear();
    vocab_.clear();
    miner_.reset_cooldown();
    quota.reset_day();
}

bool SessionStore::persist(const std::string& path) const {
    SessionSnapshot snap;
    snap.persona = persona_;
    snap.summary = summary_;
    snap.turns = turns_;
    bool ok = TokenCache::save_file(path, snap);
    Logger::info(kTag, std::string("session persisted: ") + (ok ? "ok" : "failed") + " -> " + path);
    return ok;
}

bool SessionStore::restore(const std::string& path) {
    SessionSnapshot snap;
    if (!TokenCache::load_file(path, snap)) return false;
    persona_ = snap.persona;
    summary_ = snap.summary;
    turns_ = snap.turns;
    Logger::info(kTag, "session restored from cache: " + path);
    return true;
}

// Write the current packed two-line context as plain text (the "waiting to be
// compressed" snapshot; also handy for manual inspection / auditing).
bool SessionStore::dump_context(const std::string& path) const {
    if (path.empty()) return false;
    StringUtils::ensure_dir(path.substr(0, path.find_last_of("/\\")));
    std::ofstream ofs(path, std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs << build_context();
    bool ok = ofs.good();
    ofs.close();
    if (ok) Logger::debug(kTag, "context dumped to " + path);
    return ok;
}

// Append a compressed snapshot (rolled summary + emotional state) to a history
// file, timestamped — the archive of past daily compressions.
bool SessionStore::append_compressed_history(const std::string& path,
                                             const std::string& summary) const {
    if (path.empty()) return false;
    StringUtils::ensure_dir(path.substr(0, path.find_last_of("/\\")));
    std::ofstream ofs(path, std::ios::app);
    if (!ofs.is_open()) return false;
    // Local timestamp "YYYY-MM-DD HH:MM:SS".
    time_t now = ::time(nullptr);
    std::tm tm{}; localtime_s(&tm, &now);
    char ts[32];
    std::snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    ofs << "\n=== " << ts << " ===\n" << summary << "\n";
    bool ok = ofs.good();
    ofs.close();
    if (ok) Logger::info(kTag, "compressed history appended: " + path);
    return ok;
}

} // namespace nai
