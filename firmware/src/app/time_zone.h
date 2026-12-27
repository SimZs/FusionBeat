#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <cstring>

namespace app {

struct TimeZoneDefinition {
    const char* id;
    const char* label;
    const char* posix;
    uint8_t region;
    uint8_t rule;
};

struct ZoneTransition {
    uint8_t month, week, weekday;
    int16_t minutes;
};
struct ZoneRule {
    int16_t standard, daylight;
    ZoneTransition start, end;
};

#include "time_zone_data.inc"

// Convert a POSIX M.m.w.d local transition to UTC minutes since Jan 1.
// Rendering the list must never change TZ for the clock, alarms or other tasks.
inline int transitionMinute(const tm& utc, ZoneTransition t, int before) {
    const int year = utc.tm_year + 1900;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    constexpr int days[] = {0,31,59,90,120,151,181,212,243,273,304,334,365};
    const int first = days[t.month - 1] + (leap && t.month > 2);
    const int next = days[t.month] + (leap && t.month >= 2);
    const int weekday = (utc.tm_wday + 371 - utc.tm_yday + first) % 7;
    int day = first + (7 + t.weekday - weekday) % 7 + 7 * (t.week - 1);
    if (day >= next) day -= 7;
    return day * 1440 + t.minutes - before;
}

inline int zoneMinutes(const TimeZoneDefinition& zone, const tm& utc) {
    const auto& r = kZoneRules[zone.rule];
    if (!r.start.month || utc.tm_year < 120) return r.standard;
    const int start = transitionMinute(utc, r.start, r.standard);
    const int end = transitionMinute(utc, r.end, r.daylight);
    const int now = utc.tm_yday * 1440 + utc.tm_hour * 60 + utc.tm_min;
    const bool summer = start < end ? now >= start && now < end
                                    : now >= start || now < end;
    return summer ? r.daylight : r.standard;
}

inline void zoneLabel(char (&out)[48], const TimeZoneDefinition& zone, const tm& utc) {
    const int offset = zoneMinutes(zone, utc);
    const int magnitude = offset < 0 ? -offset : offset;
    std::snprintf(out, sizeof(out), "%s (UTC%c%02d:%02d)", zone.label,
                  offset < 0 ? '-' : '+', magnitude / 60, magnitude % 60);
}

inline constexpr const char* kDefaultTimeZone = "Europe/Budapest";
inline constexpr const char* kDefaultNtpServer = "pool.ntp.org";

inline const TimeZoneDefinition* findTimeZone(const char* id) {
    if (!id) return nullptr;
    for (const auto& zone : kTimeZones) {
        if (std::strcmp(zone.id, id) == 0) return &zone;
    }
    return nullptr;
}

inline constexpr size_t timeZoneCount() {
    return sizeof(kTimeZones) / sizeof(kTimeZones[0]);
}

} // namespace app
