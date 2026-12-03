#pragma once

#include "lunar_date.h"
#include "solar_term_dates.h"

#include <string_view>

namespace calendar_events {
struct Festival {
    int month;
    int day;
    const char* name;
};

inline std::string_view SolarTerm(const std::tm& local) {
    const int year = local.tm_year + 1900;
    if (year < solar_terms::FirstYear || year > solar_terms::LastYear) return {};
    constexpr const char* names[] = {
        "小寒", "大寒", "立春", "雨水", "惊蛰", "春分", "清明", "谷雨",
        "立夏", "小满", "芒种", "夏至", "小暑", "大暑", "立秋", "处暑",
        "白露", "秋分", "寒露", "霜降", "立冬", "小雪", "大雪", "冬至",
    };
    const auto& row = solar_terms::Days[year - solar_terms::FirstYear];
    const int first = local.tm_mon * 2;
    if (row[first] == local.tm_mday) return names[first];
    if (row[first + 1] == local.tm_mday) return names[first + 1];
    return {};
}

inline std::string_view GregorianFestival(const std::tm& local) {
    constexpr Festival festivals[] = {
        {1, 1, "元旦"}, {5, 1, "劳动节"}, {6, 1, "儿童节"}, {10, 1, "国庆节"},
    };
    for (const auto& festival : festivals) {
        if (local.tm_mon + 1 == festival.month && local.tm_mday == festival.day)
            return festival.name;
    }
    return {};
}

inline std::string_view LunarFestival(const lunar_calendar::Date& date) {
    if (date.leap) return {};
    // The last day of the twelfth month can be the 29th or 30th.
    if (date.month == 12 && date.day == date.month_length) return "除夕";
    constexpr Festival festivals[] = {
        {1, 1, "春节"}, {1, 15, "元宵"}, {5, 5, "端午"}, {7, 7, "七夕"},
        {8, 15, "中秋"}, {9, 9, "重阳"}, {12, 8, "腊八"},
    };
    for (const auto& festival : festivals) {
        if (date.month == festival.month && date.day == festival.day) return festival.name;
    }
    return {};
}

inline std::string Format(const std::tm& local) {
    const auto lunar = lunar_calendar::FromLocalDate(local);
    const auto traditional = LunarFestival(lunar);
    const auto gregorian = GregorianFestival(local);
    const auto term = SolarTerm(local);
    const auto events = {!traditional.empty(), !gregorian.empty(), !term.empty()};
    int count = 0;
    for (bool event : events) count += event;
    // The 240-pixel display fits multiple events when the lunar prefix is omitted.
    std::string result = lunar_calendar::Format(lunar, count < 2);
    for (const auto event : {traditional, gregorian, term}) {
        if (event.empty()) continue;
        if (!result.empty()) result += ' ';
        result += event;
    }
    return result;
}
} // namespace calendar_events
