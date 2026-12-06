// ============================================================================
// scheduler.h — Scheduler (daily reset + timed random messages)
// ----------------------------------------------------------------------------
// Runs an independent background thread guarded by a mutex.
//   * daily reset  : at the configured HH:MM the callback clears conversation
//                    history and the dynamic phrase vocabulary, preserves the
//                    persona, and zeroes the quota counter. The message queue
//                    is locked for the duration of the reset.
//   * timed random messages: switch-controlled, random interval drawn in
//                    [min_interval, max_interval] (kept short per spec), and
//                    suppressed when the user has messaged recently
//                    (auto-silence) or the timed switch is off.
//   * auto-reply switch is exposed here for GUI control (handled by pipeline).
// ============================================================================
#ifndef NAI_SCHEDULER_H
#define NAI_SCHEDULER_H

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace nai {

// 定时消息的节奏档位。由上层（pipeline）按“今天是不是节假日 / 是不是 API 高峰”
// 现算现给，而不是开机时定死一组 min/max。
struct TimedInterval {
    int min_sec = 600;
    int max_sec = 1800;
    std::string reason;   // "holiday 中秋节" / "weekend" / "workday" ...
};

struct SchedulerCallbacks {
    // Called inside the reset critical section (queue already locked).
    std::function<void()> on_daily_reset;
    // Daily 00:00 emotion-preserving compression (NOT a reset). The pipeline
    // rolls older turns into an [S:] summary that keeps the emotional state.
    std::function<void()> on_daily_compress;
    // Daily auto-diary: the pipeline reads the dumped context snapshot and
    // appends a daily diary entry to the diary file.
    std::function<void()> on_daily_diary;
    // Produce the text for a timed message; return empty to skip sending.
    std::function<std::string()> on_timed_message;
    // Ask whether timed sending is currently allowed (switch + auto-silence).
    std::function<bool()> timed_allowed;
    // Deliver a generated timed message to the target channel.
    std::function<void(const std::string&)> on_send_timed;
    // 每次排下一次定时消息前调用：返回本轮该用的随机区间。
    // 放在最后一个字段，聚合初始化（core.cpp 里的顺序列表）不受影响。
    std::function<TimedInterval()> timed_interval;
};

class Scheduler {
public:
    Scheduler();
    ~Scheduler();

    // Apply GUI-configurable parameters.
    void configure(bool daily_reset_enabled, const std::string& daily_reset_hhmm,
                   bool timed_enabled, int min_interval_sec, int max_interval_sec,
                   bool daily_compress_enabled = true,
                   const std::string& daily_compress_hhmm = "00:00",
                   bool diary_enabled = true,
                   const std::string& diary_hhmm = "23:59");

    void set_callbacks(SchedulerCallbacks cb) { cb_ = std::move(cb); }

    // Thread lifecycle.
    void start();
    void stop();

    // Returns true if timed sending is allowed at this moment.
    bool timed_allowed_now();

private:
    void loop();
    void maybe_daily_reset();
    void maybe_daily_compress();
    void maybe_daily_diary();
    void maybe_timed_message();

    // 取本轮区间（有 provider 用 provider，否则用 configure 的静态区间）。
    TimedInterval pick_interval();
    // 按区间随机排下一次；返回值便于日志。
    int arm_next(const TimedInterval& iv, const char* why);

    std::thread thread_;
    std::atomic<bool> running_{false};
    std::mutex m_;                  // guards reset / state transitions

    bool daily_reset_enabled_ = true;
    std::string daily_reset_hhmm_ = "03:00";
    bool daily_compress_enabled_ = true;
    std::string daily_compress_hhmm_ = "00:00";
    bool diary_enabled_ = true;
    std::string diary_hhmm_ = "23:59";
    bool timed_enabled_ = true;
    int  min_interval_sec_ = 600;
    int  max_interval_sec_ = 1800;

    std::chrono::steady_clock::time_point next_timed_;
    bool timed_armed_ = false;
    // 连续生成失败（多为模型/API 高峰限流）：第 2 次起直接退回慢档，别再 2 分钟
    // 一次地怼接口。
    int timed_fail_streak_ = 0;
    std::string last_reset_date_;   // "YYYY-MM-DD" to fire once per day
    std::string last_compress_date_;
    std::string last_diary_date_;

    SchedulerCallbacks cb_;
};

} // namespace nai
#endif // NAI_SCHEDULER_H
