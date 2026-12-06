// ============================================================================
// tokens.cpp — TokenEstimator
// ============================================================================
#include "tokens.h"
#include "utils.h"

namespace nai {

size_t TokenEstimator::estimate(const std::string& text) {
    size_t cjk = StringUtils::count_cjk(text);
    size_t words = StringUtils::count_words(text);
    size_t other = text.size() - (cjk * 3);          // non-CJK bytes
    // Approximate ASCII tokens as ceil(non-CJK-bytes / 3).
    size_t ascii_tokens = (other + 2) / 3;
    return cjk + words + ascii_tokens;
}

size_t TokenEstimator::entry_cost(const std::string& marker, const std::string& content) {
    // marker line (U:/A:/... plus optional scheduled tag) + content line.
    return estimate(marker) + estimate(content) + 1;
}

} // namespace nai
