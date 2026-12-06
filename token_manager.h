// ============================================================================
// token_manager.h — SessionStore (history + compression + binary persistence)
// ----------------------------------------------------------------------------
// Owns the per-session conversation state:
//   * persona, [S:] summary, and the two-line turn list
//   * the dynamic phrase Vocabulary + PhraseMiner + ContextCompressor
//   * binary persistence to the local token-cache file (TokenCache)
//
// The daily reset (driven by Scheduler) clears turns + summary + vocabulary
// while PRESERVING the persona, and zeroes the quota counter.
// ============================================================================
#ifndef NAI_TOKEN_MANAGER_H
#define NAI_TOKEN_MANAGER_H

#include <string>
#include <vector>

#include "cache.h"
#include "context.h"
#include "quota.h"

namespace nai {

class SessionStore {
public:
    SessionStore();

    void configure(size_t token_threshold, size_t keep_recent_turns,
                   size_t vocab_max, int min_freq, int min_len, int max_len,
                   int cooldown_sec);

    void set_persona(const std::string& p) { persona_ = p; }
    const std::string& persona() const { return persona_; }
    const std::string& summary() const { return summary_; }

    void append_user(const std::string& text);
    void append_assistant(const std::string& text, bool scheduled = false);

    // Run the offline compression chain (summary roll + phrase compaction).
    void compress();

    // Daily 00:00 emotion-preserving compression: folds older turns into an
    // [S:] summary that ALSO keeps the emotional state, retains the most
    // recent N turns raw. NOT a reset — persona, vocabulary and summary
    // persist across this event.
    void compress_daily();

    // 用本地 NAI 模型写出的摘要替换 [S:] 摘要（00:00 压缩走这条；不花远端 token）。
    void override_summary(const std::string& text);

    // Packed two-line context: persona + summary + turns (single user.content).
    std::string build_context() const;
    size_t token_cost() const;

    // Daily reset: clear turns/summary/vocab, keep persona, zero quota.
    void daily_reset(QuotaManager& quota);

    // Binary cache persistence.
    bool persist(const std::string& path) const;
    bool restore(const std::string& path);

    // --- plain-text context persistence (feeds the compression pipeline) ---
    // Dump the current packed two-line context to a plain-text file. This is
    // the "waiting to be compressed" readable snapshot the offline chain (and
    // the user) can inspect.
    bool dump_context(const std::string& path) const;
    // Append a compressed snapshot (rolled summary + emotional state) to a
    // history file with a timestamp — the archive of past compressions.
    bool append_compressed_history(const std::string& path,
                                   const std::string& summary) const;

    // Diagnostics.
    size_t turn_count() const { return turns_.size(); }
    size_t vocab_size() const { return vocab_.size(); }
    Vocabulary& vocab() { return vocab_; }
    const std::vector<TwoLineEntry>& turns() const { return turns_; }

private:
    std::string persona_;
    std::string summary_;
    std::vector<TwoLineEntry> turns_;

    Vocabulary vocab_;
    PhraseMiner miner_;
    ContextCompressor compressor_;
};

} // namespace nai
#endif // NAI_TOKEN_MANAGER_H
