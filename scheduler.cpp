// ============================================================================
// scheduler.cpp — Scheduler
// ============================================================================
#include "scheduler.h"
#include "utils.h"

#include <cstdio>
#include <ctime>
#include <random>

namespace nai {

static const char* kTag = "scheduler";

Scheduler::Scheduler() {
    next_timed_ = std::chrono::steady_clock::now();
}
Scheduler::~Scheduler() { stop(); }

void Scheduler::configure(bool dr_enabled, const std::string& dr_hhmm,
                          bool t_enabled, int min_sec, int max_sec,
                          bool dc_enabled, const std::string& dc_hhmm,
                          bool di_enabled, const std::string& di_hhmm) {
    std::lock_guard<std::mutex> lock(m_);
    daily_reset_enabled_ = dr_enabled;
    daily_reset_hhmm_ = dr_hhmm;
    daily_compress_enabled_ = dc_enabled;
    daily_compress_hhmm_ = dc_hhmm;
    diary_enabled_ = di_enabled;
    diary_hhmm_ = di_hhmm;
    timed_enabled_ = t_enabled;
    if (min_sec <= 0) min_sec = 600;
    if (max_sec < min_sec) max_sec = min_sec + 1200;
    min_interval_sec_ = min_sec;
    max_interval_sec_ = max_sec;
}

TimedInterval Scheduler::pick_interval() {
    // provider 可能读配置/查日历，绝不能握着 m_ 调它（会与定时回调互锁）。
    TimedInterval iv;
    {
        std::lock_guard<std::mutex> lock(m_);
        iv.min_sec = min_interval_sec_;
        iv.max_sec = max_interval_sec_;
        iv.reason = "config";
    }
    if (cb_.timed_interval) {
        TimedInterval got = cb_.timed_interval();
        if (got.min_sec > 0 && got.max_sec >= got.min_sec) {
            iv = got;
        } else {
            Logger::warn(kTag, "timed_interval provider returned an invalid range (min=" +
                               std::to_string(got.min_sec) + ", max=" +
                               std::to_string(got.max_sec) + "); using config range");
        }
    }
    if (iv.max_sec < iv.min_sec) iv.max_sec = iv.min_sec;
    return iv;
}

int Scheduler::arm_next(const TimedInterval& iv, const char* why) {
    std::mt19937 rng{static_cast<unsigned>(std::chrono::steady_clock::now()
                       .time_since_epoch().count())};
    std::uniform_int_distribution<int> dist(iv.min_sec, iv.max_sec);
    int sec = dist(rng);
    {
        std::lock_guard<std::mutex> lock(m_);
        next_timed_ = std::chrono::steady_clock::now() + std::chrono::seconds(sec);
    }
    Logger::info(kTag, std::string(why ? why : "next timed message") + " in " +
                       std::to_string(sec) + "s (range " + std::to_string(iv.min_sec) +
                       "-" + std::to_string(iv.max_sec) + "s, reason=" +
                       (iv.reason.empty() ? "config" : iv.reason) + ")");
    return sec;
}

bool Scheduler::timed_allowed_now() {
    std::lock_guard<std::mutex> lock(m_);
    if (!timed_enabled_) return false;
    if (cb_.timed_allowed) return cb_.timed_allowed();
    return true;
}

void Scheduler::start() {
    if (running_.exchange(true)) return;
    // 首条自主消息也按当天的档位（节假日 3-8 分钟 / 平时 30 分钟-4 小时）随机：
    // 开机不该一秒后就冒一条，也不该在假期里干等四小时。
    {
        TimedInterval iv = pick_interval();
        arm_next(iv, "first timed message");
    }
    thread_ = std::thread(&Scheduler::loop, this);
}

void Scheduler::stop() {
    if (!running_.exchange(false)) return;
    if (thread_.joinable()) thread_.join();
}

static std::string today_str() {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return std::string(buf);
}

static int now_hhmm() {
    std::time_t now = std::time(nullptr);
    std::tm tm{};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    return tm.tm_hour * 100 + tm.tm_min;
}

void Scheduler::maybe_daily_reset() {
    std::lock_guard<std::mutex> lock(m_);
    if (!daily_reset_enabled_) return;
    // Parse configured HH:MM.
    int hh = 0, mm = 0;
    if (std::sscanf(daily_reset_hhmm_.c_str(), "%d:%d", &hh, &mm) != 2) return;
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59) return;
    int target = hh * 100 + mm;
    int cur = now_hhmm();
    std::string date = today_str();
    // Fire only once per day, at the configured time.
    if (cur == target && last_reset_date_ != date) {
        last_reset_date_ = date;
        Logger::info(kTag, "daily reset triggered at " + daily_reset_hhmm_);
        // Queue is locked by the reset critical section via callback below;
        // the pipeline callback clears history + vocab and zeroes the quota.
        if (cb_.on_daily_reset) cb_.on_daily_reset();
    }
}

void Scheduler::maybe_daily_compress() {
    std::lock_guard<std::mutex> lock(m_);
    if (!daily_compress_enabled_) return;
    int hh = 0, mm = 0;
    if (std::sscanf(daily_compress_hhmm_.c_str(), "%d:%d", &hh, &mm) != 2) return;
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59) return;
    int target = hh * 100 + mm;
    int cur = now_hhmm();
    std::string date = today_str();
    if (cur == target && last_compress_date_ != date) {
        last_compress_date_ = date;
        Logger::info(kTag, "daily emotion-preserving compression at " + daily_compress_hhmm_);
        if (cb_.on_daily_compress) cb_.on_daily_compress();
    }
}

void Scheduler::maybe_daily_diary() {
    std::lock_guard<std::mutex> lock(m_);
    if (!diary_enabled_) return;
    int hh = 0, mm = 0;
    if (std::sscanf(diary_hhmm_.c_str(), "%d:%d", &hh, &mm) != 2) return;
    if (hh < 0 || hh > 23 || mm < 0 || mm > 59) return;
    int target = hh * 100 + mm;
    int cur = now_hhmm();
    std::string date = today_str();
    if (cur == target && last_diary_date_ != date) {
        last_diary_date_ = date;
        Logger::info(kTag, "daily diary at " + diary_hhmm_);
        if (cb_.on_daily_diary) cb_.on_daily_diary();
    }
}

void Scheduler::maybe_timed_message() {
    {
        std::lock_guard<std::mutex> lock(m_);
        if (!timed_enabled_) return;
        if (std::chrono::steady_clock::now() < next_timed_) return;
    }

    // Ask whether timed sending is currently allowed (switch + auto-silence).
    // If not, retry shortly instead of burning a whole 10-30 min interval.
    if (!timed_allowed_now()) {
        std::lock_guard<std::mutex> lock(m_);
        next_timed_ = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        return;
    }

    std::string text;
    if (cb_.on_timed_message) text = cb_.on_timed_message();
    if (text.empty()) {
        // 生成失败（模型/API 高峰限流、无目标…）。第一次 2 分钟后再试，
        // 连续失败两次就直接退回慢档，避免对着高峰接口每两分钟怼一次。
        int streak = 0;
        {
            std::lock_guard<std::mutex> lock(m_);
            streak = ++timed_fail_streak_;
        }
        if (streak >= 2) {
            TimedInterval slow;
            {
                std::lock_guard<std::mutex> lock(m_);
                slow.min_sec = min_interval_sec_;
                slow.max_sec = max_interval_sec_;
            }
            slow.reason = "api-peak backoff (streak=" + std::to_string(streak) + ")";
            arm_next(slow, "timed message skipped, retry");
            return;
        }
        {
            std::lock_guard<std::mutex> lock(m_);
            next_timed_ = std::chrono::steady_clock::now() + std::chrono::seconds(120);
        }
        Logger::warn(kTag, "timed message empty; retry in 120s");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_);
        timed_fail_streak_ = 0;
    }
    if (cb_.on_send_timed) cb_.on_send_timed(text);

    // 只有真的发出去之后才排下一次，并且现算档位（跨过零点会换档）。
    TimedInterval iv = pick_interval();
    arm_next(iv, "next timed message");
}

void Scheduler::loop() {
    Logger::info(kTag, "scheduler thread started");
    while (running_.load()) {
        maybe_daily_reset();
        maybe_daily_compress();
        maybe_daily_diary();
        maybe_timed_message();
        // Low resource: 1s tick granularity is more than enough here.
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    Logger::info(kTag, "scheduler thread stopped");
}

} // namespace nai
