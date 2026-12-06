// ============================================================================
// holiday.h — 中国法定节假日 / 调休日历（自动识别）
// ----------------------------------------------------------------------------
// 定时消息的节奏要跟着“今天是不是假”走：节假日 3-8 分钟说一句，平时
// 30 分钟-4 小时。判断依据不写死，而是：
//   1) 编译期内置一年的官方日历（断网也能用，含调休）；
//   2) 运行时读 cache/holidays_<year>.json；
//   3) 缓存缺失或过期时自动从 holiday-cn 数据集拉一次并落盘；
//   4) 以上都没有时按农历天文算法现算（lunar.h）：春节/端午/中秋按农历、
//      清明按节气、元旦/劳动/国庆按公历——任何一年都不用提前录数据。
// 周末算不算假由配置决定（timed_weekend_as_holiday），调休上班日永远不算假。
// ============================================================================
#ifndef NAI_HOLIDAY_H
#define NAI_HOLIDAY_H

#include <map>
#include <mutex>
#include <set>
#include <string>

namespace nai {

class HolidayCalendar {
public:
    struct DayInfo {
        bool rest = false;            // 今天按“休息日”处理（可用高频节奏）
        bool statutory = false;       // 来自法定节假日/调休表，而不是普通周末
        bool make_up_workday = false; // 调休上班日（周末被征用上班）
        std::string name;             // "中秋节" / "周末" / "调休上班"
    };

    // 预热当年日历（会尝试读缓存、必要时联网刷新）。失败不抛异常。
    void load(const std::string& cache_dir = "cache");

    // date 必须是 "YYYY-MM-DD"；非法输入按工作日处理。
    DayInfo day_info(const std::string& date) const;

    // 给模型看的一句话描述，例如：
    //   "2026-11-09 星期一，工作日"
    //   "2026-09-25 星期五，中秋节（法定节假日）"
    std::string describe(const std::string& date) const;

    // "embedded" / "cache" / "network" —— 用于日志自证数据从哪来。
    std::string source() const;
    int off_day_count() const;

private:
    void ensure_year(int year) const;
    bool apply_json(const std::string& text, int year);
    bool apply_embedded(int year);
    bool apply_computed(int year);   // 农历天文算法现算（任何年份）

    mutable std::mutex m_;
    std::map<std::string, std::string> off_days_;  // date -> 节日名
    std::set<std::string> workdays_;               // 调休上班日
    mutable std::set<int> year_ready_;
    std::string cache_dir_ = "cache";
    std::string source_ = "embedded";
};

// "YYYY-MM-DD" / "星期一" 这类小工具，定时链路共用。
std::string today_date_str();
std::string weekday_cn(const std::string& date);

} // namespace nai
#endif // NAI_HOLIDAY_H
