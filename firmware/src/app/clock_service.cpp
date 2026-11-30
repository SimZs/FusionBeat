#include "app/clock_service.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <sys/time.h>

#include "app/event_bus.h"
#include "app/time_zone.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "fusionbeat_clock";
constexpr std::time_t kValidEpoch = 1609459200; // 2021-01-01 UTC
constexpr int kTaskCore = 0;
constexpr int kTaskPriority = 2;
constexpr int kTaskStackBytes = 4096;
constexpr int64_t kRtcRefreshUs = 6LL * 60 * 60 * 1000000;
}

namespace app {

bool ClockService::begin() {
    const net::DeviceSettingsSnapshot settings = settings_.snapshot();
    applySettings(settings);

#if FUSIONBEAT_HAS_RTC
    const esp_err_t rtc_status = rtc_.begin();
    rtc_available_ = rtc_status == ESP_OK;
    if (rtc_available_ && std::time(nullptr) < kValidEpoch) {
        std::time_t rtc_epoch = 0;
        if (rtc_.readUtc(rtc_epoch) && rtc_epoch >= kValidEpoch) {
            const timeval system_time{.tv_sec = rtc_epoch, .tv_usec = 0};
            if (settimeofday(&system_time, nullptr) == 0) {
                ESP_LOGI(kTag, "system clock restored from DS3231 UTC");
            }
        } else {
            ESP_LOGW(kTag, "DS3231 time unavailable or oscillator-stop flag is set");
        }
    } else if (!rtc_available_) {
        ESP_LOGI(kTag, "DS3231 not present; NTP-only clock (%s)", esp_err_to_name(rtc_status));
    }
#else
    ESP_LOGI(kTag, "RTC disabled in myhardware.h; NTP-only clock");
#endif
    publishClock(settings, true);
    return xTaskCreatePinnedToCore(taskEntry, "clock_service", kTaskStackBytes, this,
                                   kTaskPriority, nullptr, kTaskCore) == pdPASS;
}

void ClockService::taskEntry(void* context) {
    static_cast<ClockService*>(context)->run();
}

void ClockService::applySettings(const net::DeviceSettingsSnapshot& settings) {
    const TimeZoneDefinition* zone = findTimeZone(settings.time_zone);
    if (!zone) zone = findTimeZone(kDefaultTimeZone);
    if (zone) {
        setenv("TZ", zone->posix, 1);
        tzset();
        ESP_LOGI(kTag, "time zone applied: %s (%s)", zone->id, zone->posix);
    }
    if (std::strcmp(active_server_, settings.ntp_server) != 0) {
        restartSntp(settings.ntp_server);
    }
    applied_revision_ = settings.revision;
}

void ClockService::restartSntp(const char* server) {
    if (sntp_started_) {
        esp_netif_sntp_deinit();
        sntp_started_ = false;
    }
    ntp_confirmed_ = false;
    std::snprintf(active_server_, sizeof(active_server_), "%s",
                  net::validNtpServer(server) ? server : kDefaultNtpServer);
}

bool ClockService::useTwelveHourClock(const net::DeviceSettingsSnapshot& settings) const {
    if (settings.clock_format == ui_contract::ClockFormat::TwelveHour) return true;
    if (settings.clock_format == ui_contract::ClockFormat::TwentyFourHour) return false;
    const LanguageInfo* language = languages_.at(settings.language_index);
    // LocaleDefault stays predictable without a large locale database. English
    // defaults to AM/PM; every format remains explicitly selectable in WebUI.
    return language && std::strncmp(language->code, "en", 2) == 0;
}

void ClockService::publishClock(const net::DeviceSettingsSnapshot& settings, bool force) {
    char value[9] = "--:--";
    const std::time_t now = std::time(nullptr);
    if (now >= kValidEpoch) {
        std::tm local{};
        if (localtime_r(&now, &local)) {
            if (useTwelveHourClock(settings)) {
                int hour = local.tm_hour % 12;
                if (hour == 0) hour = 12;
                std::snprintf(value, sizeof(value), "%02d:%02d %s", hour, local.tm_min,
                              local.tm_hour < 12 ? "AM" : "PM");
            } else {
                std::snprintf(value, sizeof(value), "%02d:%02d", local.tm_hour, local.tm_min);
            }
        }
    }
    if (!force && std::strcmp(value, shown_clock_) == 0) return;
    std::snprintf(shown_clock_, sizeof(shown_clock_), "%s", value);
    UiEvent event{};
    event.kind = UiEventKind::ClockChanged;
    std::snprintf(event.text, sizeof(event.text), "%s", value);
    post_ui(event);
}

void ClockService::run() {
    int64_t next_sntp_check = 0;
#if FUSIONBEAT_HAS_RTC
    int64_t next_rtc_refresh = esp_timer_get_time() + kRtcRefreshUs;
#endif
    while (true) {
        const net::DeviceSettingsSnapshot settings = settings_.snapshot();
        if (settings.revision != applied_revision_) {
            applySettings(settings);
            publishClock(settings, true);
        }

        if (!sntp_started_ && wifi_.connected()) {
            esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(active_server_);
            const esp_err_t result = esp_netif_sntp_init(&config);
            sntp_started_ = result == ESP_OK;
            if (sntp_started_) ESP_LOGI(kTag, "SNTP started: %s", active_server_);
            else ESP_LOGW(kTag, "SNTP start failed: %s", esp_err_to_name(result));
            next_sntp_check = esp_timer_get_time();
        }

        const int64_t now_us = esp_timer_get_time();
        if (sntp_started_ && !ntp_confirmed_ && now_us >= next_sntp_check) {
            if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(100)) == ESP_OK) {
                ntp_confirmed_ = true;
                const std::time_t now = std::time(nullptr);
                ESP_LOGI(kTag, "NTP synchronized: epoch=%lld",
                         static_cast<long long>(now));
#if FUSIONBEAT_HAS_RTC
                if (rtc_available_ && rtc_.writeUtc(now)) {
                    ESP_LOGI(kTag, "DS3231 updated from NTP (UTC)");
                    next_rtc_refresh = now_us + kRtcRefreshUs;
                }
#endif
                publishClock(settings, true);
            }
            next_sntp_check = now_us + 5000000;
        }

#if FUSIONBEAT_HAS_RTC
        if (rtc_available_ && ntp_confirmed_ && now_us >= next_rtc_refresh) {
            const std::time_t now = std::time(nullptr);
            if (now >= kValidEpoch && !rtc_.writeUtc(now)) {
                ESP_LOGW(kTag, "periodic DS3231 update failed");
            }
            next_rtc_refresh = now_us + kRtcRefreshUs;
        }
#endif
        publishClock(settings);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

} // namespace app
