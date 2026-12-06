// ============================================================================
// holiday.cpp — 中国法定节假日 / 调休日历
// ----------------------------------------------------------------------------
// 数据源：https://raw.githubusercontent.com/NateScarlet/holiday-cn/master/<year>.json
// 每条 {"name","date","isOffDay"}：isOffDay=true 是放假日，=false 是调休补班日。
// 内置的 2026 年表就是照这个格式抄的（春节/清明/劳动/端午/中秋/国庆/元旦全），
// 所以断网 + 无缓存时依旧判断正确；年份没数据时退化成“周末算休息日”。
// ============================================================================
#include "holiday.h"

#include "http.h"
#include "json_min.h"
#include "lunar.h"
#include "utils.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>

namespace nai {

static const char* kTag = "holiday";

// 公历日期加减天数（只用于拼连续假期，用中午 12 点规避时区/夏令时边界）
static std::string date_plus(const std::string& date, int days) {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(date.c_str(), "%d-%d-%d", &y, &m, &d) != 3) return date;
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d + days;
    tm.tm_hour = 12;
    tm.tm_isdst = -1;
    if (std::mktime(&tm) == static_cast<std::time_t>(-1)) return date;
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return std::string(buf);
}

// ---- 编译期内置日历（官方发布，2026 年）----------------------------------
struct EmbeddedDay {
    const char* date;
    const char* name;
    bool off;
};

static const EmbeddedDay kEmbedded2026[] = {
    {"2026-01-01", "元旦", true},
    {"2026-01-02", "元旦", true},
    {"2026-01-03", "元旦", true},
    {"2026-01-04", "元旦调休上班", false},

    {"2026-02-14", "春节调休上班", false},
    {"2026-02-15", "春节", true},
    {"2026-02-16", "春节", true},
    {"2026-02-17", "春节", true},
    {"2026-02-18", "春节", true},
    {"2026-02-19", "春节", true},
    {"2026-02-20", "春节", true},
    {"2026-02-21", "春节", true},
    {"2026-02-22", "春节", true},
    {"2026-02-23", "春节", true},
    {"2026-02-28", "春节调休上班", false},

    {"2026-04-04", "清明节", true},
    {"2026-04-05", "清明节", true},
    {"2026-04-06", "清明节", true},

    {"2026-05-01", "劳动节", true},
    {"2026-05-02", "劳动节", true},
    {"2026-05-03", "劳动节", true},
    {"2026-05-04", "劳动节", true},
    {"2026-05-05", "劳动节", true},
    {"2026-05-09", "劳动节调休上班", false},

    {"2026-06-19", "端午节", true},
    {"2026-06-20", "端午节", true},
    {"2026-06-21", "端午节", true},

    {"2026-09-20", "国庆节调休上班", false},
    {"2026-09-25", "中秋节", true},
    {"2026-09-26", "中秋节", true},
    {"2026-09-27", "中秋节", true},

    {"2026-10-01", "国庆节", true},
    {"2026-10-02", "国庆节", true},
    {"2026-10-03", "国庆节", true},
    {"2026-10-04", "国庆节", true},
    {"2026-10-05", "国庆节", true},
    {"2026-10-06", "国庆节", true},
    {"2026-10-07", "国庆节", true},
    {"2026-10-10", "国庆节调休上班", false},
};

std::string today_date_str() {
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

// 0=周日 ... 6=周六
static int weekday_index(const std::string& date) {
    int y = 0, m = 0, d = 0;
    if (std::sscanf(date.c_str(), "%d-%d-%d", &y, &m, &d) != 3) return 1;
    if (y < 1970 || m < 1 || m > 12 || d < 1 || d > 31) return 1;
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = m - 1;
    tm.tm_mday = d;
    tm.tm_hour = 12;               // 中午避免夏令时/时区边界把日期挪一天
    tm.tm_isdst = -1;
    std::time_t t = std::mktime(&tm);  // 只用于取星期，失败也不致命
    if (t == static_cast<std::time_t>(-1)) return 1;
    return tm.tm_wday;
}

std::string weekday_cn(const std::string& date) {
    static const char* kNames[] = {"星期日", "星期一", "星期二", "星期三",
                                   "星期四", "星期五", "星期六"};
    int w = weekday_index(date);
    if (w < 0 || w > 6) return "";
    return kNames[w];
}

static std::string year_of(const std::string& date) {
    if (date.size() < 4) return "";
    return date.substr(0, 4);
}

bool HolidayCalendar::apply_embedded(int year) {
    if (year != 2026) return false;
    std::lock_guard<std::mutex> lk(m_);
    for (const auto& e : kEmbedded2026) {
        if (e.off) off_days_[e.date] = e.name;
        else workdays_.insert(e.date);
    }
    return true;
}

// 解析 holiday-cn 的 JSON：{"days":[{"name","date","isOffDay"}]}
bool HolidayCalendar::apply_json(const std::string& text, int year) {
    nlohmann::json j;
    try { j = nlohmann::json::parse(text); }
    catch (const std::exception& e) {
        Logger::warn(kTag, "holiday json parse failed: " + std::string(e.what()));
        return false;
    }
    if (!j.contains("days") || !j.at("days").is_array()) return false;
    int off = 0, work = 0;
    {
        std::lock_guard<std::mutex> lk(m_);
        for (const auto& d : j.at("days")) {
            if (!d.contains("date") || !d.at("date").is_string()) continue;
            std::string date = d.at("date").get<std::string>();
            if (year_of(date) != std::to_string(year)) continue;
            std::string name = (d.contains("name") && d.at("name").is_string())
                                   ? d.at("name").get<std::string>()
                                   : std::string("节假日");
            bool is_off = d.contains("isOffDay") && d.at("isOffDay").is_boolean()
                              ? d.at("isOffDay").get<bool>()
                              : true;
            if (is_off) { off_days_[date] = name; ++off; }
            else { workdays_.insert(date); ++work; }
        }
    }
    Logger::info(kTag, "holiday calendar " + std::to_string(year) + " applied: " +
                       std::to_string(off) + " off-days, " + std::to_string(work) +
                       " make-up workdays");
    return off > 0;
}

// 农历天文算法现算：不依赖任何数据文件，任何年份都能出结果。
// 覆盖《全国年节及纪念日放假办法》的法定天数：
//   元旦 1 天、春节 3 天（正月初一至初三）、清明 1 天、劳动节 1 天、
//   端午 1 天、中秋 1 天、国庆 3 天。
// 说明：官方的“调休补班/连休 7 天”不是天象能推出来的，只能等 holiday-cn
// 联网数据；拿不到时就按法定天数算（普通周末由 weekend 规则补上）。
bool HolidayCalendar::apply_computed(int year) {
    LunarYear ly = lunar_year(year);
    if (!ly.ok) {
        Logger::warn(kTag, "lunar computation failed for " + std::to_string(year));
        return false;
    }
    std::lock_guard<std::mutex> lk(m_);
    auto add = [&](const std::string& date, const char* name) {
        if (date.size() == 10) off_days_[date] = name;
    };
    char d[16];
    std::snprintf(d, sizeof(d), "%04d-01-01", year);
    add(d, "元旦");
    for (int i = 0; i < 3; ++i) add(date_plus(ly.spring_festival, i), "春节");   // 初一~初三
    add(ly.qingming, "清明节");
    std::snprintf(d, sizeof(d), "%04d-05-01", year);
    add(d, "劳动节");
    add(ly.duanwu, "端午节");
    add(ly.mid_autumn, "中秋节");
    for (int i = 0; i < 3; ++i) {
        std::snprintf(d, sizeof(d), "%04d-10-%02d", year, 1 + i);
        add(d, "国庆节");
    }
    Logger::info(kTag, "holiday calendar " + std::to_string(year) +
                       " computed from lunar calendar (春节=" + ly.spring_festival +
                       ", 端午=" + ly.duanwu + ", 中秋=" + ly.mid_autumn +
                       ", 清明=" + ly.qingming + ")");
    return true;
}

void HolidayCalendar::ensure_year(int year) const {
    {
        std::lock_guard<std::mutex> lk(m_);
        if (year_ready_.count(year)) return;
        year_ready_.insert(year);   // 防重复：同一年只尝试一次
    }
    HolidayCalendar* self = const_cast<HolidayCalendar*>(this);
    if (year < 2000 || year > 2100) return;

    // 1) 内置表先垫底
    bool have = self->apply_embedded(year);

    std::string path = cache_dir_ + "/holidays_" + std::to_string(year) + ".json";
    bool need_fetch = true;
    try {
        if (std::filesystem::exists(path)) {
            std::ifstream ifs(path, std::ios::binary);
            std::string text((std::istreambuf_iterator<char>(ifs)),
                             std::istreambuf_iterator<char>());
            if (!text.empty() && self->apply_json(text, year)) {
                have = true;
                self->source_ = "cache";
                // 7 天内不重复联网
                auto now = std::filesystem::file_time_type::clock::now();
                auto mtime = std::filesystem::last_write_time(path);
                auto age = std::chrono::duration_cast<std::chrono::hours>(now - mtime).count();
                need_fetch = age > 24 * 7;
            }
        }
    } catch (const std::exception& e) {
        Logger::warn(kTag, "holiday cache read failed: " + std::string(e.what()));
    }

    // 2) 缓存缺失/过期：联网刷一次（失败就用手上有的）
    if (need_fetch) {
        std::string url = "https://raw.githubusercontent.com/NateScarlet/holiday-cn/"
                          "master/" + std::to_string(year) + ".json";
        HttpResponse resp;
        std::string err;
        HttpOptions opt;
        opt.timeout_ms = 5000;
        if (HttpClient::get(url, opt, resp, &err) && resp.ok() && !resp.body.empty()) {
            if (self->apply_json(resp.body, year)) {
                try {
                    std::filesystem::create_directories(cache_dir_);
                    std::ofstream ofs(path, std::ios::binary);
                    ofs.write(resp.body.data(), static_cast<std::streamsize>(resp.body.size()));
                    ofs.close();
                    self->source_ = "network";
                } catch (const std::exception& e) {
                    Logger::warn(kTag, "holiday cache write failed: " + std::string(e.what()));
                }
            }
        } else {
            Logger::warn(kTag, "holiday calendar " + std::to_string(year) +
                                " fetch failed (" + (err.empty() ? "empty body" : err) +
                                "); using " + (have ? "local data" : "lunar computation"));
        }
    }

    // 3) 官方数据/缓存/内置都没有：按农历天文算法现算（春节/端午/中秋…）
    if (!have) {
        if (self->apply_computed(year)) {
            have = true;
            self->source_ = "computed-lunar";
        }
    }

    Logger::info(kTag, "holiday calendar " + std::to_string(year) + " ready (source=" +
                       (have ? source_ : std::string("weekend-fallback")) +
                       ", total off-days=" + std::to_string(off_day_count()) + ")");
}

void HolidayCalendar::load(const std::string& cache_dir) {
    cache_dir_ = cache_dir.empty() ? "cache" : cache_dir;
    int year = 0;
    std::sscanf(today_date_str().c_str(), "%d", &year);
    ensure_year(year);
    ensure_year(year + 1);   // 跨年那晚也不用等第一次查询
}

HolidayCalendar::DayInfo HolidayCalendar::day_info(const std::string& date) const {
    int year = 0;
    std::sscanf(date.c_str(), "%d", &year);
    ensure_year(year);

    DayInfo info;
    {
        std::lock_guard<std::mutex> lk(m_);
        auto w = workdays_.find(date);
        if (w != workdays_.end()) {          // 调休上班日：周末也不算休息
            info.make_up_workday = true;
            info.name = "调休上班";
            return info;
        }
        auto o = off_days_.find(date);
        if (o != off_days_.end()) {
            info.rest = true;
            info.statutory = true;
            info.name = o->second;
            return info;
        }
    }
    int wd = weekday_index(date);
    if (wd == 0 || wd == 6) {
        info.rest = true;
        info.statutory = false;
        info.name = "周末";
    }
    return info;
}

std::string HolidayCalendar::describe(const std::string& date) const {
    DayInfo d = day_info(date);
    std::string line = date + " " + weekday_cn(date);
    if (d.make_up_workday) line += "，调休补班（工作日）";
    else if (d.statutory) line += "，" + d.name + "（法定节假日，放假）";
    else if (d.rest) line += "，周末（休息日）";
    else line += "，工作日";
    return line;
}

std::string HolidayCalendar::source() const {
    std::lock_guard<std::mutex> lk(m_);
    return source_;
}

int HolidayCalendar::off_day_count() const {
    std::lock_guard<std::mutex> lk(m_);
    return static_cast<int>(off_days_.size());
}

} // namespace nai
