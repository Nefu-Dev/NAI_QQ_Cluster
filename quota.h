// ============================================================================
// quota.h — QuotaManager (token-quota auto-degradation module)
// ----------------------------------------------------------------------------
// * atomically tracks cumulative DeepSeek token consumption; each token is
//   added immediately after a remote API response returns.
// * when the cumulative total reaches the user-defined limit, the pipeline
//   switches to the embedded local small model and stops calling the remote
//   DeepSeek API.
// * on daily reset the counter is zeroed and remote API is restored.
// * the degradation state is surfaced to the GUI; all two-line / compression /
//   phrase-mining chains keep running unchanged during degradation.
// ============================================================================
#ifndef NAI_QUOTA_H
#define NAI_QUOTA_H

#include <atomic>
#include <cstdint>

namespace nai {

enum class InferenceMode : int { RemoteDeepSeek = 0, LocalEmbedded = 1 };

class QuotaManager {
public:
    QuotaManager() = default;

    void set_limit(long long limit) {
        if (limit < 0) limit = 0;
        limit_.store(limit, std::memory_order_relaxed);
    }
    long long limit() const { return limit_.load(std::memory_order_relaxed); }

    // Add consumed tokens (called after each remote API response).
    void add_tokens(long long n) {
        if (n <= 0) return;
        auto cur = consumed_.load(std::memory_order_relaxed);
        while (true) {
            long long next = cur + n;
            if (consumed_.compare_exchange_weak(cur, next, std::memory_order_relaxed))
                break;
        }
    }

    long long consumed() const { return consumed_.load(std::memory_order_relaxed); }

    // True when the cumulative total has reached the limit.
    bool degraded() const {
        long long lim = limit_.load(std::memory_order_relaxed);
        return lim > 0 && consumed_.load(std::memory_order_relaxed) >= lim;
    }

    InferenceMode mode() const {
        return degraded() ? InferenceMode::LocalEmbedded : InferenceMode::RemoteDeepSeek;
    }

    // Called by the scheduler's daily reset to zero the counter and restore
    // the remote API.
    void reset_day() { consumed_.store(0, std::memory_order_relaxed); }

private:
    std::atomic<long long> limit_{0};
    std::atomic<long long> consumed_{0};
};

} // namespace nai
#endif // NAI_QUOTA_H
