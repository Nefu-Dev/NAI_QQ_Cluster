// ============================================================================
// rate.cpp — RateLimiter
// ============================================================================
#include "rate.h"

#include <algorithm>

namespace nai {

bool RateLimiter::allow(const std::string& user_key) {
    auto now = std::chrono::steady_clock::now();

    std::lock_guard<std::mutex> lock(m_);

    // Global cap: prune window older than 60s, then check.
    auto cutoff = now - std::chrono::seconds(60);
    global_window_.erase(
        std::remove_if(global_window_.begin(), global_window_.end(),
                       [&](const auto& t) { return t < cutoff; }),
        global_window_.end());
    if (global_window_.size() >= static_cast<size_t>(global_cap_.load(std::memory_order_relaxed)))
        return false;

    // Per-user cooldown.
    auto it = last_by_user_.find(user_key);
    if (it != last_by_user_.end()) {
        auto since = std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second).count();
        if (since < user_cd_.load(std::memory_order_relaxed)) return false;
    }

    // Record and accept.
    last_by_user_[user_key] = now;
    global_window_.push_back(now);
    return true;
}

} // namespace nai
