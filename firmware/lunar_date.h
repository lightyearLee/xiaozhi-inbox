#pragma once

#include <cstdint>
#include <ctime>
#include <string>

namespace lunar_calendar {
struct Year {
    uint16_t long_months; // A set bit marks a 30-day month, in chronological order.
    uint8_t new_year_yday; // Zero-based Gregorian day of year.
    uint8_t leap_month; // 0 for an ordinary year.
};

// Month lengths and Chinese New Year dates generated with lunar-python 1.4.9.
constexpr int FirstYear = 2023;
constexpr Year Years[] = {
    {0x15b2, 21, 2}, // 2023
    {0x06d2, 40, 0}, // 2024
    {0x0ea5, 28, 6}, // 2025
    {0x0725, 47, 0}, // 2026
    {0x064b, 36, 0}, // 2027
    {0x0c97, 25, 5}, // 2028
    {0x0cab, 43, 0}, // 2029
    {0x055a, 33, 0}, // 2030
    {0x0ad6, 22, 3}, // 2031
    {0x0b69, 41, 0}, // 2032
    {0x1752, 30, 11}, // 2033
    {0x0b52, 49, 0}, // 2034
    {0x0b25, 38, 0}, // 2035
    {0x1a4b, 27, 6}, // 2036
    {0x0a4b, 45, 0}, // 2037
    {0x04ab, 34, 0}, // 2038
    {0x055b, 23, 5}, // 2039
    {0x05ad, 42, 0}, // 2040
    {0x0b6a, 31, 0}, // 2041
    {0x1b52, 21, 2}, // 2042
    {0x0d92, 40, 0}, // 2043
    {0x1d25, 29, 7}, // 2044
    {0x0d25, 47, 0}, // 2045
    {0x0a55, 36, 0}, // 2046
    {0x14ad, 25, 5}, // 2047
    {0x04b6, 44, 0}, // 2048
    {0x05b5, 32, 0}, // 2049
    {0x0daa, 22, 3}, // 2050
    {0x0ec9, 41, 0}, // 2051
    {0x1e92, 31, 8}, // 2052
    {0x0e92, 49, 0}, // 2053
    {0x0d26, 38, 0}, // 2054
    {0x0a56, 27, 6}, // 2055
    {0x0a57, 45, 0}, // 2056
    {0x04d6, 34, 0}, // 2057
    {0x06d5, 23, 4}, // 2058
    {0x0755, 42, 0}, // 2059
    {0x0749, 32, 0}, // 2060
    {0x0e93, 20, 3}, // 2061
    {0x0693, 39, 0}, // 2062
    {0x152b, 28, 7}, // 2063
    {0x052b, 47, 0}, // 2064
    {0x0a5b, 35, 0}, // 2065
    {0x155a, 25, 5}, // 2066
    {0x056a, 44, 0}, // 2067
    {0x0b65, 33, 0}, // 2068
    {0x174a, 22, 4}, // 2069
    {0x0b4a, 41, 0}, // 2070
    {0x1a95, 30, 8}, // 2071
    {0x0a95, 49, 0}, // 2072
    {0x052d, 37, 0}, // 2073
    {0x0aad, 26, 6}, // 2074
    {0x0ab5, 45, 0}, // 2075
    {0x05aa, 35, 0}, // 2076
    {0x0ba5, 23, 4}, // 2077
    {0x0da5, 42, 0}, // 2078
    {0x0d4a, 32, 0}, // 2079
    {0x1c95, 21, 3}, // 2080
    {0x0c96, 39, 0}, // 2081
    {0x194e, 28, 7}, // 2082
    {0x0556, 47, 0}, // 2083
    {0x0ab5, 36, 0}, // 2084
    {0x15b2, 25, 5}, // 2085
    {0x06d2, 44, 0}, // 2086
    {0x0ea5, 33, 0}, // 2087
    {0x0e4a, 23, 4}, // 2088
    {0x068b, 40, 0}, // 2089
    {0x0c97, 29, 8}, // 2090
    {0x04ab, 48, 0}, // 2091
    {0x055b, 37, 0}, // 2092
    {0x0ad6, 26, 6}, // 2093
    {0x0b6a, 45, 0}, // 2094
    {0x0752, 35, 0}, // 2095
    {0x1725, 24, 4}, // 2096
    {0x0b45, 42, 0}, // 2097
    {0x0a8b, 31, 0}, // 2098
    {0x149b, 20, 2}, // 2099
    {0x04ab, 39, 0}, // 2100
};

struct Date {
    int month = 0;
    int day = 0;
    int month_length = 0;
    bool leap = false;
};

inline Date FromLocalDate(const std::tm& local) {
    int year = local.tm_year + 1900;
    if (year < FirstYear || year >= FirstYear + static_cast<int>(sizeof(Years) / sizeof(Year))) return {};
    int day = local.tm_yday;
    if (day < Years[year - FirstYear].new_year_yday) {
        if (--year < FirstYear) return {};
        const bool leap_year = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
        day += leap_year ? 366 : 365;
    }
    const Year& lunar = Years[year - FirstYear];
    day -= lunar.new_year_yday;
    const int count = lunar.leap_month ? 13 : 12;
    for (int slot = 0; slot < count; ++slot) {
        const int length = 29 + ((lunar.long_months >> slot) & 1);
        if (day < length) {
            const bool after_regular = lunar.leap_month && slot >= lunar.leap_month;
            return {slot + 1 - (after_regular ? 1 : 0), day + 1, length,
                    after_regular && slot == lunar.leap_month};
        }
        day -= length;
    }
    return {};
}

inline std::string Format(const Date& date, bool show_prefix = true) {
    if (!date.month) return {};
    constexpr const char* months[]{"正月","二月","三月","四月","五月","六月","七月","八月","九月","十月","十一月","腊月"};
    constexpr const char* days[]{"初一","初二","初三","初四","初五","初六","初七","初八","初九","初十",
        "十一","十二","十三","十四","十五","十六","十七","十八","十九","二十",
        "廿一","廿二","廿三","廿四","廿五","廿六","廿七","廿八","廿九","三十"};
    std::string result = show_prefix ? "农历" : "";
    if (date.leap) result += "闰";
    result += months[date.month - 1];
    result += days[date.day - 1];
    return result;
}
} // namespace lunar_calendar
