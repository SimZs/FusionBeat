#pragma once

#include <cstddef>
#include <cstring>

namespace app {

struct TimeZoneDefinition {
    const char* id;
    const char* label;
    const char* posix;
};

// ESP-IDF/newlib applies POSIX TZ rules locally without a network-side time-zone
// database. The stored ID is stable; only this table owns the rule string.
inline constexpr TimeZoneDefinition kTimeZones[] = {
    {"UTC", "UTC", "UTC0"},
    {"Europe/Budapest", "Europe / Budapest", "CET-1CEST,M3.5.0/2,M10.5.0/3"},
    {"Europe/London", "Europe / London", "GMT0BST,M3.5.0/1,M10.5.0/2"},
    {"America/New_York", "America / New York", "EST5EDT,M3.2.0/2,M11.1.0/2"},
    {"America/Chicago", "America / Chicago", "CST6CDT,M3.2.0/2,M11.1.0/2"},
    {"America/Denver", "America / Denver", "MST7MDT,M3.2.0/2,M11.1.0/2"},
    {"America/Los_Angeles", "America / Los Angeles", "PST8PDT,M3.2.0/2,M11.1.0/2"},
    {"Asia/Tokyo", "Asia / Tokyo", "JST-9"},
    {"Australia/Sydney", "Australia / Sydney", "AEST-10AEDT,M10.1.0/2,M4.1.0/3"},
};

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
