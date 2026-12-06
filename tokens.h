// ============================================================================
// tokens.h — TokenEstimator (approximate DeepSeek token budget)
// ----------------------------------------------------------------------------
// The context compression chain must decide when to roll older turns into a
// [S:] summary without spending DeepSeek tokens. A deterministic local token
// estimator provides the budget; it is intentionally approximate and cheap:
//   * every CJK codepoint        -> 1 token
//   * every ASCII word           -> 1 token
//   * remaining ASCII runs       -> ceil(len / 3)
// This mirrors Chinese LLM tokenization closely enough for budget purposes.
// ============================================================================
#ifndef NAI_TOKENS_H
#define NAI_TOKENS_H

#include <cstddef>
#include <string>

namespace nai {

struct TokenEstimator {
    // Estimate the token count of a two-line / message text.
    static size_t estimate(const std::string& text);

    // Convenience: account for both the label line and content of an entry.
    static size_t entry_cost(const std::string& marker, const std::string& content);
};

// A mutable per-session token budget (used by ContextCompressor).
class TokenBudget {
public:
    explicit TokenBudget(size_t threshold) : threshold_(threshold) {}
    void set_threshold(size_t t) { threshold_ = t; }
    size_t threshold() const { return threshold_; }
private:
    size_t threshold_ = 3200;
};

} // namespace nai
#endif // NAI_TOKENS_H
