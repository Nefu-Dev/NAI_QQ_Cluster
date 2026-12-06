// ============================================================================
// context.h — Vocabulary, PhraseMiner, ContextCompressor
// ----------------------------------------------------------------------------
// The ENTIRE context-compression chain runs locally offline — it never spends
// DeepSeek tokens.
//
//   [1] Vocabulary : dynamic phrase dictionary with low-score eviction when
//                    full. Cleared on daily reset (persona is preserved).
//   [2] PhraseMiner: mines continuous high-frequency phrases (n-grams over
//                    CJK runs + words) from normal user/assistant turns.
//                    Config, reset, scheduled and persona text are NEVER added
//                    to the vocabulary.
//   [3] ContextCompressor: rolls older turns into a local extractive [S:]
//                    summary, keeps the most recent N raw turns, and marks
//                    repeated mined phrases as compact [phrase] tags to cut
//                    LLM token cost.
// ============================================================================
#ifndef NAI_CONTEXT_H
#define NAI_CONTEXT_H

#include <string>
#include <vector>
#include <unordered_map>
#include <chrono>

#include "format.h"

namespace nai {

// ---------------------------------------------------------------------------
// Vocabulary
// ---------------------------------------------------------------------------
struct VocabEntry {
    std::string text;
    int         freq   = 0;   // cumulative hit frequency
    int         length = 0;   // char count (CJK units + words)
    int64_t     last_hit = 0; // monotonic clock ms
    double      score() const { return static_cast<double>(freq) * length; }
};

class Vocabulary {
public:
    explicit Vocabulary(size_t max_entries = 512) : max_entries_(max_entries) {}

    void set_max_entries(size_t n) { max_entries_ = n; evict_if_full(); }
    size_t max_entries() const { return max_entries_; }

    // Record a phrase hit; inserts (if allowed) or bumps frequency.
    void observe(const std::string& phrase);

    // Stable numeric id for a phrase; -1 if absent.
    int id_of(const std::string& phrase) const;

    // Phrase text for an id; empty if unknown.
    std::string text_of(int id) const;

    // Clear everything (daily reset). Persona/config are not stored here.
    void clear();

    size_t size() const { return map_.size(); }

    // Small read view for diagnostics / GUI.
    std::vector<std::string> top(int n) const;

private:
    void evict_if_full();
    size_t max_entries_;
    std::unordered_map<std::string, VocabEntry> map_;
    std::vector<std::string> order_; // insertion order for stable id assignment
};

// ---------------------------------------------------------------------------
// PhraseMiner
// ---------------------------------------------------------------------------
struct PhraseMinerConfig {
    int min_freq   = 3;   // document frequency threshold
    int min_len    = 2;   // min phrase length (characters/words)
    int max_len    = 5;
    int cooldown_s = 120; // minimum seconds between mining passes
};

class PhraseMiner {
public:
    PhraseMiner(PhraseMinerConfig cfg, Vocabulary* vocab);

    // Mine over normal user/assistant turns (scheduled/config/reset/persona
    // excluded). Applies the cooldown; returns mined phrase list.
    std::vector<std::string> mine(const std::vector<TwoLineEntry>& turns);

    void set_config(const PhraseMinerConfig& cfg) { cfg_ = cfg; }
    void reset_cooldown() { last_mine_ = std::chrono::steady_clock::now(); }

    Vocabulary* vocabulary() const { return vocab_; }

private:
    PhraseMinerConfig cfg_;
    Vocabulary* vocab_;
    std::chrono::steady_clock::time_point last_mine_{};
    bool ever_mined_ = false;
};

// ---------------------------------------------------------------------------
// ContextCompressor
// ---------------------------------------------------------------------------
struct CompressResult {
    std::string summary;                 // extractive [S:] summary
    std::vector<TwoLineEntry> entries;   // kept turns, phrases compacted
    std::string phrase_table;            // e.g. "PHR:短语1,短语2" appended to summary
    bool compressed = false;             // true if summary generation ran
};

class ContextCompressor {
public:
    ContextCompressor(size_t token_threshold, size_t keep_recent_turns,
                      PhraseMiner* miner);

    // Normalize a raw incoming message into a two-line user entry (marker U:).
    static TwoLineEntry make_user_entry(const std::string& text);

    // Normalize a raw assistant reply into a two-line assistant entry (A:).
    static TwoLineEntry make_assistant_entry(const std::string& text, bool scheduled);

    // Run the compression chain over accumulated turns.
    CompressResult compress(std::vector<TwoLineEntry> turns);

    // Emotion-preserving daily summary (00:00 compression, NOT a reset):
    // scans user/assistant turns for emotion keywords and emoji, returns a
    // short line like "近期情绪状态：开心（积极）". Empty when no signal.
    static std::string emotion_summary(const std::vector<TwoLineEntry>& turns);

    void set_threshold(size_t t) { token_threshold_ = t; }
    void set_keep_recent(size_t n) { keep_recent_turns_ = n; }

private:
    // Local extractive summarizer over dropped older turns (no LLM tokens).
    static std::string extractive_summary(const std::vector<TwoLineEntry>& dropped,
                                          size_t max_chars);

    size_t token_threshold_;
    size_t keep_recent_turns_;
    PhraseMiner* miner_;
};

} // namespace nai
#endif // NAI_CONTEXT_H
