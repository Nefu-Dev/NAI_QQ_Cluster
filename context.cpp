// ============================================================================
// context.cpp — Vocabulary, PhraseMiner, ContextCompressor
// ============================================================================
#include "context.h"
#include "tokens.h"
#include "utils.h"

#include <algorithm>
#include <cstdint>
#include <limits>

namespace nai {

// ---------------------------------------------------------------------------
// Vocabulary
// ---------------------------------------------------------------------------
void Vocabulary::observe(const std::string& phrase) {
    if (phrase.empty()) return;
    auto it = map_.find(phrase);
    if (it != map_.end()) {
        it->second.freq += 1;
        it->second.last_hit = 0; // touch
        return;
    }
    // New phrase: insert if room, else evict lowest-score before inserting.
    if (map_.size() >= max_entries_) {
        // Evict the single lowest-score entry, unless it is already free.
        evict_if_full();
        if (map_.size() >= max_entries_) return; // no room at all
    }
    VocabEntry e;
    e.text = phrase;
    e.freq = 1;
    e.length = static_cast<int>(StringUtils::count_cjk(phrase) +
                                StringUtils::count_words(phrase));
    map_.emplace(phrase, std::move(e));
    order_.push_back(phrase);
}

void Vocabulary::evict_if_full() {
    while (map_.size() > max_entries_) {
        double worst_score = std::numeric_limits<double>::max();
        std::string worst;
        for (const auto& kv : map_) {
            if (kv.second.score() < worst_score) {
                worst_score = kv.second.score();
                worst = kv.first;
            }
        }
        if (worst.empty()) break;
        map_.erase(worst);
        auto it = std::find(order_.begin(), order_.end(), worst);
        if (it != order_.end()) order_.erase(it);
    }
}

int Vocabulary::id_of(const std::string& phrase) const {
    auto it = map_.find(phrase);
    if (it == map_.end()) return -1;
    auto oit = std::find(order_.begin(), order_.end(), phrase);
    return (oit == order_.end()) ? -1 : static_cast<int>(oit - order_.begin());
}

std::string Vocabulary::text_of(int id) const {
    if (id < 0 || static_cast<size_t>(id) >= order_.size()) return std::string();
    return order_[static_cast<size_t>(id)];
}

void Vocabulary::clear() {
    map_.clear();
    order_.clear();
}

std::vector<std::string> Vocabulary::top(int n) const {
    // Copy top-n by score.
    std::vector<std::pair<std::string, double>> scored;
    scored.reserve(map_.size());
    for (const auto& kv : map_) scored.emplace_back(kv.first, kv.second.score());
    std::sort(scored.begin(), scored.end(),
              [](const auto& a, const auto& b) { return a.second > b.second; });
    std::vector<std::string> out;
    out.reserve(static_cast<size_t>(std::max(0, n)));
    for (int i = 0; i < n && static_cast<size_t>(i) < scored.size(); ++i)
        out.push_back(scored[static_cast<size_t>(i)].first);
    return out;
}

// ---------------------------------------------------------------------------
// PhraseMiner
// ---------------------------------------------------------------------------
PhraseMiner::PhraseMiner(PhraseMinerConfig cfg, Vocabulary* vocab)
    : cfg_(cfg), vocab_(vocab) {}

// Build n-gram candidates over a text. For CJK, sliding windows over
// consecutive CJK chars (n = min_len..max_len). For ASCII, single words.
static void collect_candidates(const std::string& text, int min_len, int max_len,
                                std::vector<std::string>& out) {
    // 1) CJK sliding n-grams.
    std::vector<size_t> cjk_pos;
    for (size_t i = 0; i < text.size(); ++i) {
        if (StringUtils::is_cjk(text, i)) { cjk_pos.push_back(i); i += 2; }
    }
    for (size_t start = 0; start < cjk_pos.size(); ++start) {
        std::string cand;
        for (size_t len = 1; start + len <= cjk_pos.size(); ++len) {
            size_t begin = cjk_pos[start];
            size_t end = cjk_pos[start + len - 1] + 3;
            cand = text.substr(begin, end - begin);
            if (static_cast<int>(len) >= min_len && static_cast<int>(len) <= max_len)
                out.push_back(cand);
        }
    }
    // 2) ASCII word n-grams (keep up to max_len consecutive words).
    std::vector<std::string> words;
    std::string cur;
    for (char c : text) {
        bool w = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                 (c >= '0' && c <= '9');
        if (w) cur.push_back(c);
        else { if (!cur.empty()) { words.push_back(cur); cur.clear(); } }
    }
    if (!cur.empty()) words.push_back(cur);
    for (size_t start = 0; start < words.size(); ++start) {
        std::string cand;
        for (size_t len = 1; len <= static_cast<size_t>(max_len) && start + len <= words.size(); ++len) {
            if (len > 1) cand += " ";
            cand += words[start + len - 1];
            if (static_cast<int>(len) >= min_len && static_cast<int>(len) <= max_len)
                out.push_back(cand);
        }
    }
}

std::vector<std::string> PhraseMiner::mine(const std::vector<TwoLineEntry>& turns) {
    std::vector<std::string> mined;

    // Cooldown gate.
    auto now = std::chrono::steady_clock::now();
    if (ever_mined_) {
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_mine_).count();
        if (elapsed < cfg_.cooldown_s) return mined;
    }

    // Gather ONLY normal user/assistant content (exclude scheduled/config/
    // reset/persona). Document frequency per candidate.
    std::unordered_map<std::string, int> df;
    std::vector<std::string> docs;
    for (const auto& e : turns) {
        if (e.kind == EntryKind::Scheduled) continue;         // timed msgs excluded
        if (e.kind != EntryKind::User && e.kind != EntryKind::Assistant) continue;
        std::string text = StringUtils::to_lower(e.content);
        std::vector<std::string> cands;
        collect_candidates(text, cfg_.min_len, cfg_.max_len, cands);
        std::vector<std::string> uniq;
        for (auto& c : cands) {
            // deduplicate within this doc
            if (std::find(uniq.begin(), uniq.end(), c) == uniq.end()) uniq.push_back(c);
        }
        for (auto& c : uniq) df[c] += 1;
        docs.push_back(text);
    }

    for (const auto& kv : df) {
        if (kv.second >= cfg_.min_freq) mined.push_back(kv.first);
    }

    // Feed mined phrases into the vocabulary.
    for (auto& p : mined) vocab_->observe(p);

    ever_mined_ = true;
    last_mine_ = now;
    return mined;
}

// ---------------------------------------------------------------------------
// ContextCompressor
// ---------------------------------------------------------------------------
ContextCompressor::ContextCompressor(size_t threshold, size_t keep_recent,
                                     PhraseMiner* miner)
    : token_threshold_(threshold), keep_recent_turns_(keep_recent), miner_(miner) {}

TwoLineEntry ContextCompressor::make_user_entry(const std::string& text) {
    return TwoLineEntry(EntryKind::User, std::string("【U:】"), StringUtils::trim(text));
}
TwoLineEntry ContextCompressor::make_assistant_entry(const std::string& text, bool scheduled) {
    EntryKind k = scheduled ? EntryKind::Scheduled : EntryKind::Assistant;
    std::string m = scheduled ? std::string("【A:scheduled】") : std::string("【A:】");
    return TwoLineEntry(k, m, StringUtils::trim(text));
}

// Local extractive summarizer: score the dropped turns' sentences by term
// frequency and pick the highest-scoring pieces until the char budget is
// filled. Never spends LLM tokens.
std::string ContextCompressor::extractive_summary(const std::vector<TwoLineEntry>& dropped,
                                                  size_t max_chars) {
    // 1) Term frequencies over the whole dropped content (CJK unigrams).
    std::string blob;
    for (const auto& e : dropped) blob += e.content + " ";
    std::unordered_map<std::string, int> tf;
    for (size_t i = 0; i < blob.size(); ++i) {
        if (StringUtils::is_cjk(blob, i)) {
            std::string uni = blob.substr(i, 3);
            tf[uni] += 1;
            i += 2;
        }
    }
    auto score_sent = [&](const std::string& s) -> int {
        int sc = 0;
        for (size_t i = 0; i < s.size(); ++i) {
            if (StringUtils::is_cjk(s, i)) {
                auto it = tf.find(s.substr(i, 3));
                if (it != tf.end()) sc += it->second;
                i += 2;
            }
        }
        return sc;
    };

    // 2) Split each dropped entry into sentence candidates. Splitting per
    // entry (rather than over the whole blob) keeps candidates short enough
    // to fit the summary budget.
    static const char* kCjkPunct[] = { "\xE3\x80\x82", "\xEF\xBC\x81", "\xEF\xBC\x9F" }; // 。 ！ ？
    std::vector<std::pair<int, std::string>> scored;
    for (const auto& e : dropped) {
        if (e.kind != EntryKind::User && e.kind != EntryKind::Assistant) continue;
        const std::string& text = e.content;
        std::string cur;
        size_t i = 0;
        auto flush = [&]() {
            std::string s = StringUtils::trim(cur);
            if (!s.empty()) scored.emplace_back(score_sent(s), s);
            cur.clear();
        };
        while (i < text.size()) {
            unsigned char c = static_cast<unsigned char>(text[i]);
            size_t clen = 1;
            if (c >= 0xF0) clen = 4;
            else if (c >= 0xE0) clen = 3;
            else if (c >= 0xC0) clen = 2;
            if (i + clen > text.size()) clen = 1;

            bool is_punct = false;
            if (clen == 3) {
                for (auto p : kCjkPunct) if (text.compare(i, 3, p) == 0) { is_punct = true; break; }
            } else if (clen == 1) {
                char cc = text[i];
                if (cc == '.' || cc == '!' || cc == '?') is_punct = true;
            }
            cur.append(text, i, clen);
            if (is_punct) flush();
            i += clen;
        }
        flush(); // flush the remainder of this entry
    }

    // 3) Sort by score, fill the budget. The budget is in TOKENS (CJK ~1
    // token/char), so measure with TokenEstimator, not byte length.
    std::sort(scored.begin(), scored.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string out;
    size_t used = 0;
    for (auto& kv : scored) {
        size_t cost = TokenEstimator::estimate(kv.second);
        if (cost > max_chars) continue;
        if (used + cost > max_chars) break;
        out += kv.second;
        used += cost;
    }
    return StringUtils::trim(out);
}

CompressResult ContextCompressor::compress(std::vector<TwoLineEntry> turns) {
    CompressResult res;

    // Total cost of the current packed context.
    size_t total = 0;
    for (const auto& e : turns) total += TokenEstimator::entry_cost(e.marker, e.content);

    // Phrase mining runs regardless of threshold to keep the vocabulary fresh.
    std::vector<std::string> phrases;
    if (miner_) phrases = miner_->mine(turns);

    if (total <= token_threshold_ || turns.size() <= keep_recent_turns_) {
        res.entries = std::move(turns);
        return res; // nothing to roll
    }

    // Over threshold: keep the most recent N turns, drop the rest.
    size_t keep = std::min(keep_recent_turns_, turns.size() - 1);
    std::vector<TwoLineEntry> dropped(turns.begin(), turns.end() - static_cast<long>(keep));
    std::vector<TwoLineEntry> kept(turns.end() - static_cast<long>(keep), turns.end());

    res.summary = extractive_summary(dropped, token_threshold_ / 4);
    res.compressed = !res.summary.empty();

    // Compact repeated mined phrases into [phrase:id] tags to save LLM tokens.
    // First occurrence stays full (defines the term); later occurrences are
    // replaced by the compact tag. Only over normal U/A content.
    for (auto& e : kept) {
        if (e.kind != EntryKind::User && e.kind != EntryKind::Assistant) continue;
        std::unordered_map<int, bool> seen;
        for (auto& p : phrases) {
            int id = -1;
            // id lookup only meaningful if the phrase is actually present.
            size_t pos = e.content.find(p);
            if (pos == std::string::npos) continue;
            if (miner_) id = miner_->vocabulary()->id_of(p);
            bool already = seen[std::max(id, -1)];
            if (already && id >= 0) {
                e.content = StringUtils::replace_all(e.content, p, "[phrase:" + std::to_string(id) + "]");
            }
            if (id >= 0) seen[id] = true;
        }
    }

    // Build a compact phrase table (once) appended to the summary.
    if (!phrases.empty()) {
        std::string table = "PHR:";
        for (size_t i = 0; i < phrases.size(); ++i) {
            int id = miner_->vocabulary()->id_of(phrases[i]);
            if (id >= 0) {
                if (i > 0) table += ",";
                table += std::to_string(id) + "=" + phrases[i];
            }
        }
        res.phrase_table = table;
    }

    res.entries = std::move(kept);
    return res;
}

// ---------------------------------------------------------------------------
// Emotion-preserving daily summary. Keyword/emoji dictionary over the recent
// conversation (user + assistant turns; scheduled/config lines excluded) yields
// the dominant emotion tags plus a polarity. The daily 00:00 compression keeps
// this line in [S:] so the model remembers HOW the user felt — not a reset.
// ---------------------------------------------------------------------------
std::string ContextCompressor::emotion_summary(const std::vector<TwoLineEntry>& turns) {
    if (turns.empty()) return std::string();
    struct Emo { const char* kw; const char* tag; };
    // CJK keywords + a few common emoji (UTF-8 byte sequences).
    static const Emo kEmo[] = {
        {"开心", "开心"}, {"高兴", "开心"}, {"快乐", "开心"}, {"哈哈", "开心"},
        {"嘻嘻", "开心"}, {"棒", "开心"}, {"好耶", "开心"}, {"笑死", "开心"},
        {"爽", "开心"}, {"太好了", "开心"}, {"6", "开心"},
        {"喜欢", "喜欢"}, {"可爱", "喜欢"}, {"爱你", "喜欢"}, {"爱了", "喜欢"},
        {"难过", "难过"}, {"伤心", "难过"}, {"委屈", "难过"}, {"哭", "难过"},
        {"呜呜", "难过"}, {"emo", "难过"}, {"崩溃", "难过"},
        {"生气", "生气"}, {"愤怒", "生气"}, {"气死", "生气"}, {"火大", "生气"},
        {"累", "疲惫"}, {"疲惫", "疲惫"}, {"困", "疲惫"}, {"撑不住", "疲惫"},
        {"焦虑", "焦虑"}, {"担心", "焦虑"}, {"紧张", "焦虑"}, {"慌", "焦虑"},
        {"期待", "期待"}, {"希望", "期待"},
        {"无语", "无语"}, {"离谱", "无语"}, {"服了", "无语"},
        {"惊讶", "惊讶"}, {"震惊", "惊讶"}, {"天哪", "惊讶"}, {"哇", "惊讶"},
        {"谢谢", "感激"}, {"感谢", "感激"},
        {"无聊", "无聊"}, {"没意思", "无聊"},
        {"\xF0\x9F\x98\x80", "开心"}, // 😀
        {"\xF0\x9F\x98\x82", "开心"}, // 😂
        {"\xF0\x9F\x98\x8D", "喜欢"}, // 😍
        {"\xF0\x9F\x98\xA2", "难过"}, // 😢
        {"\xF0\x9F\x98\xAD", "难过"}, // 😭
        {"\xF0\x9F\x98\xA1", "生气"}, // 😡
        {"\xF0\x9F\x98\xB4", "疲惫"}, // 😴
        {"\xF0\x9F\x98\xB3", "无语"}, // 😳
        {"\xF0\x9F\x98\xAF", "惊讶"}, // 😯
    };
    std::unordered_map<std::string, int> counts;
    for (const auto& e : turns) {
        if (e.kind != EntryKind::User && e.kind != EntryKind::Assistant) continue;
        for (const auto& kv : kEmo) {
            if (e.content.find(kv.kw) != std::string::npos) counts[kv.tag] += 1;
        }
    }
    if (counts.empty()) return std::string();
    std::vector<std::pair<int, std::string>> ranked;
    for (const auto& kv : counts) ranked.emplace_back(kv.second, kv.first);
    std::sort(ranked.begin(), ranked.end(),
              [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string tags;
    int n = 0;
    for (auto& r : ranked) {
        if (n >= 3) break;
        if (n > 0) tags += "、";
        tags += r.second;
        ++n;
    }
    // Polarity: positive (开心/喜欢/期待/感激) > negative (难过/生气/焦虑/
    // 疲惫/无语) > neutral (无聊/惊讶).
    int pos = 0, neg = 0;
    auto pol = [](const std::string& t) -> int {
        static const char* kPos[] = {"开心", "喜欢", "期待", "感激"};
        static const char* kNeg[] = {"难过", "生气", "焦虑", "疲惫", "无语"};
        for (auto p : kPos) if (t == p) return 1;
        for (auto p : kNeg) if (t == p) return -1;
        return 0;
    };
    for (auto& r : ranked) { int p = pol(r.second); if (p > 0) pos += r.first; else if (p < 0) neg += r.first; }
    std::string pol_s = (pos > neg) ? "积极" : (neg > pos) ? "消极" : "中性";
    return "近期情绪状态：" + tags + "（" + pol_s + "）";
}

} // namespace nai
