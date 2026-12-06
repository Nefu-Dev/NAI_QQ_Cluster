// ============================================================================
// rate.h — RateLimiter (per-user cooldown + global request cap)
// ----------------------------------------------------------------------------
// Prevents excessive token consumption:
//   * per-user cooldown: the bot will not send to the same user more often
//     than user_cooldown_ms.
//   * global cap: at most global_per_minute outbound LLM requests per minute.
// ============================================================================
#ifndef NAI_RATE_H
#define NAI_RATE_H

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace nai {

class RateLimiter {
public:
    explicit RateLimiter(int user_cooldown_ms = 800, int global_per_minute = 60)
        : user_cd_(user_cooldown_ms), global_cap_(global_per_minute) {}

    void configure(int user_cooldown_ms, int global_per_minute) {
        user_cd_.store(user_cooldown_ms, std::memory_order_relaxed);
        global_cap_.store(global_per_minute, std::memory_order_relaxed);
    }

    // Returns true if an outbound reply to `user_key` is allowed right now.
    bool allow(const std::string& user_key);

private:
    std::atomic<int> user_cd_;
    std::atomic<int> global_cap_;
    std::mutex m_;
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> last_by_user_;
    std::vector<std::chrono::steady_clock::time_point> global_window_;
};

} // namespace nai
#endif // NAI_RATE_H
