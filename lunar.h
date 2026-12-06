// ============================================================================
// lunar.h — 农历 / 节气天文计算（不依赖任何外部数据表）
// ----------------------------------------------------------------------------
// 为什么要有它：春节(正月初一)、端午(五月初五)、中秋(八月十五)、清明(黄经 15°)
// 每年都不一样，写死一张表只能管一年。这里按天文算法逐年现算：
//   · 朔（new moon）：Meeus《Astronomical Algorithms》第 49 章级数；
//   · 节气：太阳视黄经反解（第 25 章低精度级数，秒级误差足够判断日期）；
//   · 农历月序：冬至所在月为十一月，两个十一月之间有 13 个月时，
//     第一个“无中气”的月为闰月。
// 时间全部换算到北京时间（UTC+8）后再取日期，和官方日历口径一致。
// ============================================================================
#ifndef NAI_LUNAR_H
#define NAI_LUNAR_H

#include <string>

namespace nai {

struct LunarYear {
    bool        ok = false;
    std::string spring_festival;   // 正月初一 "YYYY-MM-DD"
    std::string duanwu;            // 五月初五
    std::string mid_autumn;        // 八月十五
    std::string qingming;          // 清明（太阳黄经 15°）
    std::string winter_solstice;   // 冬至（用于校验/日志）
};

// 给公历年算当年的农历大节（春节/端午/中秋）与清明。
LunarYear lunar_year(int gregorian_year);

// 公历年内某个太阳黄经对应的日期（15=清明、270=冬至）。
// 失败返回空串。
std::string solar_term_date(int gregorian_year, double longitude_deg);

} // namespace nai
#endif // NAI_LUNAR_H
