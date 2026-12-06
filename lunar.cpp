// ============================================================================
// lunar.cpp — 农历 / 节气天文计算
// ----------------------------------------------------------------------------
// 只用数学，不用数据表：
//   · 朔：Meeus 49 章（main periodic terms，误差 ~1 分钟）
//   · 太阳视黄经：Meeus 25 章低精度级数（误差 ~0.01°，时间上 ~15 分钟）
//   · 农历建月：冬至所在月为十一月；两个十一月之间有 13 个月时，
//     第一个不含中气的月为闰月
// 各瞬时先由 TT 换到 UT（ΔT 近似），再加 8 小时取北京时间日期，
// 与官方日历口径一致。
// ============================================================================
#include "lunar.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace nai {
namespace {

constexpr double kPi = 3.14159265358979323846;

double rad(double deg) { return deg * kPi / 180.0; }
double wrap360(double d) {
    d = std::fmod(d, 360.0);
    if (d < 0.0) d += 360.0;
    return d;
}
// 归到 (-180, 180]，用于迭代求黄经差
double wrap180(double d) {
    d = std::fmod(d, 360.0);
    if (d > 180.0) d -= 360.0;
    if (d <= -180.0) d += 360.0;
    return d;
}

// ---- 日期 <-> 天数（1970-01-01 为 0），Howard Hinnant 算法 ----------------
int64_t days_from_civil(int y, int m, int d) {
    y -= (m <= 2);
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const int64_t yoe = static_cast<int64_t>(y - era * 400);
    const int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

void civil_from_days(int64_t z, int* yy, int* mm, int* dd) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const int64_t doe = z - era * 146097;
    const int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const int64_t mp = (5 * doy + 2) / 153;
    const int64_t d = doy - (153 * mp + 2) / 5 + 1;
    const int64_t m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2);
    *yy = static_cast<int>(y);
    *mm = static_cast<int>(m);
    *dd = static_cast<int>(d);
}

std::string date_from_days(int64_t days) {
    int y = 0, m = 0, d = 0;
    civil_from_days(days, &y, &m, &d);
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
    return std::string(buf);
}

// ΔT = TT - UT（秒）。Espenak & Meeus 近似，判定“哪一天”完全够用。
double delta_t_seconds(double jd) {
    double y = 2000.0 + (jd - 2451545.0) / 365.25;
    if (y >= 1986.0 && y < 2005.0) {
        double t = y - 2000.0;
        return 63.86 + 0.3345 * t - 0.060374 * t * t + 0.0017275 * t * t * t +
               0.000651814 * t * t * t * t + 0.00002373599 * t * t * t * t * t;
    }
    if (y >= 2005.0 && y < 2050.0) {
        double t = y - 2000.0;
        return 62.92 + 0.32217 * t + 0.005589 * t * t;
    }
    double u = (y - 1820.0) / 100.0;
    if (y >= 2050.0) return -20.0 + 32.0 * u * u - 0.5628 * (2150.0 - y);
    return -20.0 + 32.0 * u * u;
}

// TT 瞬时 -> 北京时间那一天的“1970 天数”
int64_t beijing_day_of_jde(double jde) {
    double jd_ut = jde - delta_t_seconds(jde) / 86400.0;
    double jd_bj = jd_ut + 8.0 / 24.0;
    return static_cast<int64_t>(std::floor(jd_bj + 0.5)) - 2440588;
}

// ---- 朔（新月）：Meeus 第 49 章 -------------------------------------------
double new_moon_jde(double k) {
    double T = k / 1236.85;
    double jde = 2451550.09766 + 29.530588861 * k + 0.00015437 * T * T -
                 0.000000150 * T * T * T + 0.00000000073 * T * T * T * T;

    double E = 1.0 - 0.002516 * T - 0.0000074 * T * T;
    double M = rad(2.5534 + 29.10535670 * k - 0.0000014 * T * T -
                   0.00000011 * T * T * T);
    double Mp = rad(201.5643 + 385.81693528 * k + 0.0107582 * T * T +
                    0.00001238 * T * T * T - 0.000000058 * T * T * T * T);
    double F = rad(160.7108 + 390.67050284 * k - 0.0016118 * T * T -
                   0.00000227 * T * T * T + 0.000000011 * T * T * T * T);
    double Om = rad(124.7746 - 1.56375588 * k + 0.0020672 * T * T +
                    0.00000215 * T * T * T);

    jde += -0.40720 * std::sin(Mp)
         +  0.17241 * E * std::sin(M)
         +  0.01608 * std::sin(2.0 * Mp)
         +  0.01039 * std::sin(2.0 * F)
         +  0.00739 * E * std::sin(Mp - M)
         -  0.00514 * E * std::sin(Mp + M)
         +  0.00208 * E * E * std::sin(2.0 * M)
         -  0.00111 * std::sin(Mp - 2.0 * F)
         -  0.00057 * std::sin(Mp + 2.0 * F)
         +  0.00056 * E * std::sin(2.0 * Mp + M)
         -  0.00042 * std::sin(3.0 * Mp)
         +  0.00042 * E * std::sin(M + 2.0 * F)
         +  0.00038 * E * std::sin(M - 2.0 * F)
         -  0.00024 * E * std::sin(2.0 * Mp - M)
         -  0.00017 * std::sin(Om)
         -  0.00007 * std::sin(Mp + 2.0 * M)
         +  0.00004 * std::sin(2.0 * Mp - 2.0 * F)
         +  0.00004 * std::sin(3.0 * M)
         +  0.00003 * std::sin(Mp + M - 2.0 * F)
         +  0.00003 * std::sin(2.0 * Mp + 2.0 * F)
         -  0.00003 * std::sin(Mp + M + 2.0 * F)
         +  0.00003 * std::sin(Mp - M + 2.0 * F)
         -  0.00002 * std::sin(Mp - M - 2.0 * F)
         -  0.00002 * std::sin(3.0 * Mp + M)
         +  0.00002 * std::sin(4.0 * Mp);
    return jde;
}

int64_t new_moon_day(double k) { return beijing_day_of_jde(new_moon_jde(k)); }

// ---- 太阳视黄经：Meeus 第 25 章 -------------------------------------------
double sun_apparent_longitude(double jde) {
    double T = (jde - 2451545.0) / 36525.0;
    double L0 = 280.46646 + 36000.76983 * T + 0.0003032 * T * T;
    double M = rad(357.52911 + 35999.05029 * T - 0.0001537 * T * T);
    double C = (1.914602 - 0.004817 * T - 0.000014 * T * T) * std::sin(M)
             + (0.019993 - 0.000101 * T) * std::sin(2.0 * M)
             + 0.000289 * std::sin(3.0 * M);
    double omega = rad(125.04 - 1934.136 * T);
    return wrap360(L0 + C - 0.00569 - 0.00478 * std::sin(omega));
}

// 公历年内太阳黄经等于 target_deg 的那一天（1970 天数）
int64_t solar_term_day(int year, double target_deg) {
    // 该年 1 月 1 日附近做起点，向后推进到目标黄经（一年内必然经过一次）
    double jde = 2451545.0 + (static_cast<double>(year) - 2000.0) * 365.2422;
    double advance = wrap360(target_deg - sun_apparent_longitude(jde));
    jde += advance * 365.2422 / 360.0;
    for (int i = 0; i < 8; ++i) {
        double diff = wrap180(target_deg - sun_apparent_longitude(jde));
        jde += diff * 365.2422 / 360.0;
        if (std::fabs(diff) < 1e-8) break;
    }
    return beijing_day_of_jde(jde);
}

// ---- 农历建月 -------------------------------------------------------------
struct Month {
    int64_t start = 0;
    int     number = 0;
    bool    leap = false;
};

// 冬至所在的那个月（十一月）的朔日：冬至当天或之前最近的朔
int64_t month11_start(int winter_year) {
    int64_t ws = solar_term_day(winter_year, 270.0);
    double k0 = std::floor((static_cast<double>(winter_year) - 2000.0) * 12.3685) - 2.0;
    int64_t best = 0;
    for (double k = k0; k < k0 + 20.0; k += 1.0) {
        int64_t d = new_moon_day(k);
        if (d <= ws) {
            if (d > best) best = d;
        } else {
            break;   // 之后的朔都在冬至之后了
        }
    }
    return best;
}

bool build_lunar_months(int winter_year, std::vector<Month>* out) {
    int64_t start_prev = month11_start(winter_year);
    int64_t start_next = month11_start(winter_year + 1);
    if (start_prev <= 0 || start_next <= start_prev) return false;

    std::vector<int64_t> starts;
    double k0 = std::floor((static_cast<double>(winter_year) - 2000.0) * 12.3685) - 2.0;
    for (double k = k0; k < k0 + 32.0; k += 1.0) {
        int64_t d = new_moon_day(k);
        if (d >= start_prev && d < start_next) starts.push_back(d);
        if (d >= start_next) break;
    }
    std::sort(starts.begin(), starts.end());
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    if (starts.size() != 12 && starts.size() != 13) return false;

    // 区间内的 12 个中气（黄经 270, 300, 330, 0, 30 ... 240）
    std::vector<int64_t> zhongqi;
    for (int i = 0; i < 12; ++i) {
        double lon = std::fmod(270.0 + 30.0 * i, 360.0);
        // 只有第 0 个（冬至 270°）落在 winter_year 的 12 月；
        // 大寒 300°、雨水 330°、春分 0° … 小雪 240° 全在次年。
        int y = (i == 0) ? winter_year : winter_year + 1;
        zhongqi.push_back(solar_term_day(y, lon));
    }

    int leap_i = -1;
    if (starts.size() == 13) {
        for (size_t i = 0; i < starts.size(); ++i) {
            int64_t s = starts[i];
            int64_t e = (i + 1 < starts.size()) ? starts[i + 1] : start_next;
            bool has = false;
            for (int64_t z : zhongqi) {
                if (z >= s && z < e) { has = true; break; }
            }
            if (!has) { leap_i = static_cast<int>(i); break; }
        }
        if (leap_i < 0) return false;   // 13 个月却没有“无中气”月，说明算歪了
    }

    out->clear();
    int number = 11;
    for (size_t i = 0; i < starts.size(); ++i) {
        if (i > 0 && static_cast<int>(i) != leap_i) number = number % 12 + 1;
        Month m;
        m.start = starts[i];
        m.number = number;
        m.leap = (static_cast<int>(i) == leap_i);
        out->push_back(m);
    }
    return true;
}

} // namespace

LunarYear lunar_year(int gregorian_year) {
    LunarYear res;
    if (gregorian_year < 1900 || gregorian_year > 2100) return res;

    std::vector<Month> months;
    if (!build_lunar_months(gregorian_year - 1, &months)) return res;

    const Month* m1 = nullptr;
    const Month* m5 = nullptr;
    const Month* m8 = nullptr;
    for (const auto& m : months) {
        if (m.leap) continue;                  // 闰月不承担节名
        if (m.number == 1 && !m1) m1 = &m;
        else if (m.number == 5 && !m5) m5 = &m;
        else if (m.number == 8 && !m8) m8 = &m;
    }
    if (!m1 || !m5 || !m8) return res;

    res.spring_festival = date_from_days(m1->start);
    res.duanwu = date_from_days(m5->start + 4);          // 初五
    res.mid_autumn = date_from_days(m8->start + 14);     // 十五
    res.qingming = date_from_days(solar_term_day(gregorian_year, 15.0));
    res.winter_solstice = date_from_days(solar_term_day(gregorian_year, 270.0));
    res.ok = true;
    return res;
}

std::string solar_term_date(int gregorian_year, double longitude_deg) {
    if (gregorian_year < 1900 || gregorian_year > 2100) return std::string();
    return date_from_days(solar_term_day(gregorian_year, longitude_deg));
}

} // namespace nai
