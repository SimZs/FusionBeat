#include "audio/bluetooth_output_trim.h"
#include "net/device_settings.h"

#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>

#include "app/country_codes.h"
#include "app/time_zone.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "hal/hardware_config.h"
#include "net/edge_storage.h"

namespace {
constexpr char kTag[] = "fusionbeat_settings";
constexpr char kVolumeNamespace[] = "fb_volume";
constexpr char kVolumeKey[] = "percent";
constexpr char kSettingsFile[] = "/edgefs/data/fusionbeat_settings.tsv";
constexpr char kTemporaryFile[] = "/edgefs/data/fusionbeat_settings.tsv.tmp";

const char* themeCode(app::ThemeMode theme) {
    return theme == app::ThemeMode::Light ? "light" : "dark";
}

bool parseTheme(const char* code, app::ThemeMode& theme) {
    if (std::strcmp(code, "dark") == 0) {
        theme = app::ThemeMode::Dark;
        return true;
    }
    if (std::strcmp(code, "light") == 0) {
        theme = app::ThemeMode::Light;
        return true;
    }
    return false;
}

const char* audioOutputCode(app::ui_contract::AudioOutput output) {
    switch (output) {
    case app::ui_contract::AudioOutput::DacAndBluetooth: return "both";
    case app::ui_contract::AudioOutput::DacOnly: return "dac";
    case app::ui_contract::AudioOutput::BluetoothOnly: return "bluetooth";
    case app::ui_contract::AudioOutput::Count: break;
    }
    return "both";
}

bool parseAudioOutput(const char* code, app::ui_contract::AudioOutput& output) {
    if (!code) return false;
    if (std::strcmp(code, "both") == 0) {
        output = app::ui_contract::AudioOutput::DacAndBluetooth;
        return true;
    }
    if (std::strcmp(code, "dac") == 0) {
        output = app::ui_contract::AudioOutput::DacOnly;
        return true;
    }
    if (std::strcmp(code, "bluetooth") == 0) {
        output = app::ui_contract::AudioOutput::BluetoothOnly;
        return true;
    }
    return false;
}
} // namespace

namespace net {

const char* clockFormatCode(app::ui_contract::ClockFormat format) {
    switch (format) {
    case app::ui_contract::ClockFormat::TwentyFourHour: return "24";
    case app::ui_contract::ClockFormat::TwelveHour: return "12";
    case app::ui_contract::ClockFormat::LocaleDefault: return "locale";
    }
    return "locale";
}

const char* powerButtonActionCode(app::PowerButtonAction action) {
    switch (action) {
    case app::PowerButtonAction::Standby: return "standby";
    case app::PowerButtonAction::Shutdown: return "shutdown";
    case app::PowerButtonAction::Count: break;
    }
    return "standby";
}

bool parsePowerButtonAction(const char* code, app::PowerButtonAction& action) {
    if (!code) return false;
    if (std::strcmp(code, "standby") == 0) {
        action = app::PowerButtonAction::Standby;
        return true;
    }
    if (std::strcmp(code, "shutdown") == 0) {
        action = app::PowerButtonAction::Shutdown;
        return true;
    }
    return false;
}

bool parseClockFormat(const char* code, app::ui_contract::ClockFormat& format) {
    if (!code) return false;
    if (std::strcmp(code, "locale") == 0) {
        format = app::ui_contract::ClockFormat::LocaleDefault;
        return true;
    }
    if (std::strcmp(code, "24") == 0) {
        format = app::ui_contract::ClockFormat::TwentyFourHour;
        return true;
    }
    if (std::strcmp(code, "12") == 0) {
        format = app::ui_contract::ClockFormat::TwelveHour;
        return true;
    }
    return false;
}

bool validNtpServer(const char* server) {
    if (!server) return false;
    const size_t length = std::strlen(server);
    if (!length || length >= 64 || server[0] == '.' || server[length - 1] == '.') return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(server); *p; ++p) {
        if (!std::isalnum(*p) && *p != '.' && *p != '-' && *p != ':') return false;
    }
    return true;
}

bool validWeatherQuery(const char* query) {
    if (!query) return false;
    const size_t length = std::strlen(query);
    if (length < 2 || length >= 64) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(query);
         *p; ++p) {
        if (*p < 0x20 || *p == 0x7f || *p == '\t') return false;
    }
    return true;
}

bool validDisplaySettings(uint8_t brightness_percent,
                          uint8_t dim_percent,
                          uint16_t dim_timeout_seconds,
                          uint16_t screensaver_timeout_seconds) {
    if (brightness_percent < 10 || brightness_percent > 100 ||
        dim_percent < 1 || dim_percent > brightness_percent) return false;
    if (dim_timeout_seconds != 0 &&
        (dim_timeout_seconds < 10 || dim_timeout_seconds > 3600)) return false;
    if (screensaver_timeout_seconds != 0 &&
        (screensaver_timeout_seconds < 10 ||
         screensaver_timeout_seconds > 7200)) return false;
    return true;
}

bool validLedStripSettings(const app::LedStripSettings& settings) {
    if (settings.effect >= app::LedStripEffect::Count ||
        settings.brightness_percent > 100 || settings.led_count < 1) return false;
#if FUSIONBEAT_HAS_LED_STRIP
    return settings.led_count <= board::kLedStripMaxCount;
#else
    return settings.led_count <= 144;
#endif
}

bool validClockTtsSettings(const app::ClockTtsSettings& settings) {
    const bool valid_interval = settings.interval_minutes == 15 ||
                                settings.interval_minutes == 30 ||
                                settings.interval_minutes == 60;
    return valid_interval &&
           settings.quiet_from_minutes < 24 * 60 &&
           settings.quiet_to_minutes < 24 * 60;
}

bool validWeatherText(const char* text, size_t capacity) {
    if (!text || !text[0] || std::strlen(text) >= capacity) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text);
         *p; ++p) {
        if (*p < 0x20 || *p == 0x7f || *p == '\t') return false;
    }
    return true;
}

DeviceSettings::~DeviceSettings() {
    if (mutex_) vSemaphoreDelete(mutex_);
}

const char* DeviceSettings::languageCode() const {
    const app::LanguageInfo* language = languages_.at(languageIndex());
    return language ? language->code : "hu";
}

const char* DeviceSettings::themeCode() const { return ::themeCode(theme()); }

DeviceSettingsSnapshot DeviceSettings::snapshot() const {
    DeviceSettingsSnapshot result{};
    if (mutex_) xSemaphoreTake(mutex_, portMAX_DELAY);
    result.language_index = language_index_.load(std::memory_order_relaxed);
    result.theme = theme_.load(std::memory_order_relaxed);
    result.automatic_theme = automatic_theme_;
    result.automatic_brightness = automatic_brightness_;
    result.namedays_enabled = namedays_enabled_;
    result.clock_tts = clock_tts_;
    result.bt_trim_db = bt_trim_db_;
    result.volume_percent = volume_percent_.load(std::memory_order_relaxed);
    result.audio_output = audio_output_.load(std::memory_order_relaxed);
    result.clock_format = clock_format_;
    result.weather_units = weather_units_;
    result.weather_region = weather_region_;
    result.display_brightness_percent = display_brightness_percent_;
    result.display_dim_percent = display_dim_percent_;
    result.display_dim_timeout_seconds = display_dim_timeout_seconds_;
    result.screensaver_timeout_seconds = screensaver_timeout_seconds_;
    result.screensaver_idle_only = screensaver_idle_only_;
    result.screensaver_move = screensaver_move_;
    result.screensaver_font = screensaver_font_;
    result.display_rotation_180 = display_rotation_180_;
    result.display_inverted = display_inverted_;
    result.power_button_action = power_button_action_;
    result.led_strip = led_strip_;
    result.equalizer = equalizer_;
    std::snprintf(result.ntp_server, sizeof(result.ntp_server), "%s", ntp_server_);
    std::snprintf(result.time_zone, sizeof(result.time_zone), "%s", time_zone_);
    result.weather_configured = weather_configured_;
    result.weather_latitude_e6 = weather_latitude_e6_;
    result.weather_longitude_e6 = weather_longitude_e6_;
    std::snprintf(result.weather_query, sizeof(result.weather_query), "%s",
                  weather_query_);
    std::snprintf(result.weather_country_code,
                  sizeof(result.weather_country_code), "%s",
                  weather_country_code_);
    std::snprintf(result.weather_location, sizeof(result.weather_location), "%s",
                  weather_location_);
    std::snprintf(result.weather_time_zone, sizeof(result.weather_time_zone), "%s",
                  weather_time_zone_);
    result.revision = revision_.load(std::memory_order_relaxed);
    if (mutex_) xSemaphoreGive(mutex_);
    return result;
}

void DeviceSettings::publish(const DeviceSettingsSnapshot& settings) {
    if (mutex_) xSemaphoreTake(mutex_, portMAX_DELAY);
    language_index_.store(settings.language_index, std::memory_order_relaxed);
    theme_.store(settings.theme, std::memory_order_relaxed);
    automatic_theme_ = settings.automatic_theme;
    automatic_brightness_ = settings.automatic_brightness;
    namedays_enabled_ = settings.namedays_enabled;
    clock_tts_ = settings.clock_tts;
    bt_trim_db_ = settings.bt_trim_db;
    volume_percent_.store(settings.volume_percent, std::memory_order_relaxed);
    audio_output_.store(settings.audio_output, std::memory_order_relaxed);
    clock_format_ = settings.clock_format;
    weather_units_ = settings.weather_units;
    weather_region_ = settings.weather_region;
    display_brightness_percent_ = settings.display_brightness_percent;
    display_dim_percent_ = settings.display_dim_percent;
    display_dim_timeout_seconds_ = settings.display_dim_timeout_seconds;
    screensaver_timeout_seconds_ = settings.screensaver_timeout_seconds;
    screensaver_idle_only_ = settings.screensaver_idle_only;
    screensaver_move_ = settings.screensaver_move;
    screensaver_font_ = settings.screensaver_font;
    display_rotation_180_ = settings.display_rotation_180;
    display_inverted_ = settings.display_inverted;
    power_button_action_ = settings.power_button_action;
    led_strip_ = settings.led_strip;
    equalizer_ = settings.equalizer;
    std::snprintf(ntp_server_, sizeof(ntp_server_), "%s", settings.ntp_server);
    std::snprintf(time_zone_, sizeof(time_zone_), "%s", settings.time_zone);
    weather_configured_ = settings.weather_configured;
    weather_latitude_e6_ = settings.weather_latitude_e6;
    weather_longitude_e6_ = settings.weather_longitude_e6;
    std::snprintf(weather_query_, sizeof(weather_query_), "%s",
                  settings.weather_query);
    std::snprintf(weather_country_code_, sizeof(weather_country_code_), "%s",
                  settings.weather_country_code);
    std::snprintf(weather_location_, sizeof(weather_location_), "%s",
                  settings.weather_location);
    std::snprintf(weather_time_zone_, sizeof(weather_time_zone_), "%s",
                  settings.weather_time_zone);
    revision_.fetch_add(1, std::memory_order_release);
    if (mutex_) xSemaphoreGive(mutex_);
}

bool DeviceSettings::persist(const DeviceSettingsSnapshot& settings) const {
    const app::LanguageInfo* language = languages_.at(settings.language_index);
    const bool weather_valid = !settings.weather_configured ||
        (validWeatherQuery(settings.weather_query) &&
         app::validWeatherCountryCode(settings.weather_country_code) &&
         validWeatherText(settings.weather_location,
                          sizeof(settings.weather_location)) &&
         validWeatherText(settings.weather_time_zone,
                          sizeof(settings.weather_time_zone)) &&
         settings.weather_latitude_e6 >= -90000000 &&
         settings.weather_latitude_e6 <= 90000000 &&
         settings.weather_longitude_e6 >= -180000000 &&
         settings.weather_longitude_e6 <= 180000000);
    if (!language || !validNtpServer(settings.ntp_server) ||
        !app::findTimeZone(settings.time_zone) || settings.volume_percent > 100 ||
        settings.audio_output == app::ui_contract::AudioOutput::Count ||
        settings.power_button_action == app::PowerButtonAction::Count ||
        !validDisplaySettings(settings.display_brightness_percent,
                              settings.display_dim_percent,
                              settings.display_dim_timeout_seconds,
                              settings.screensaver_timeout_seconds) ||
        !validLedStripSettings(settings.led_strip) ||
        !validClockTtsSettings(settings.clock_tts) ||
        !app::validEqualizerSettings(settings.equalizer) ||
        ((settings.automatic_theme || settings.automatic_brightness) &&
         !settings.weather_configured) ||
        !weather_valid) return false;
    FILE* file = std::fopen(kTemporaryFile, "wb");
    if (!file) return false;
    const char* language_slot = settings.language_index == app::kEnglishLanguage
        ? "english" : "user";
    bool okay = std::fprintf(file,
        "language\t%s\ntheme\t%s\ntheme_automatic\t%u\nbrightness_automatic\t%u\nnamedays_enabled\t%u\ntts_enabled\t%u\ntts_interval\t%u\ntts_quiet_enabled\t%u\ntts_quiet_from\t%u\ntts_quiet_to\t%u\nbt_trim_db\t%d\nvolume\t%u\naudio_output\t%s\nntp_server\t%s\ntime_zone\t%s\nclock_format\t%s\ndisplay_brightness\t%u\ndisplay_dim_percent\t%u\ndisplay_dim_timeout\t%u\nscreensaver_timeout\t%u\nscreensaver_idle_only\t%u\nscreensaver_move\t%u\nscreensaver_font\t%u\ndisplay_rotation_180\t%u\ndisplay_driver\t%s\ndisplay_inverted\t%u\npower_button_action\t%s\nequalizer_preset\t%u\nequalizer_bands\t%d,%d,%d,%d,%d\nequalizer_custom_bands\t%d,%d,%d,%d,%d\nled_enabled\t%u\nled_screensaver\t%u\nled_effect\t%u\nled_brightness\t%u\nled_count\t%u\nweather_configured\t%u\nweather_query\t%s\nweather_units\t%s\nweather_region\t%s\nweather_country\t%s\nweather_location\t%s\nweather_latitude_e6\t%ld\nweather_longitude_e6\t%ld\nweather_time_zone\t%s\n",
        language_slot, ::themeCode(settings.theme),
        settings.automatic_theme ? 1U : 0U,
        settings.automatic_brightness ? 1U : 0U,
        settings.namedays_enabled ? 1U : 0U,
        settings.clock_tts.enabled ? 1U : 0U,
        static_cast<unsigned>(settings.clock_tts.interval_minutes),
        settings.clock_tts.quiet_hours_enabled ? 1U : 0U,
        static_cast<unsigned>(settings.clock_tts.quiet_from_minutes),
        static_cast<unsigned>(settings.clock_tts.quiet_to_minutes),
        settings.bt_trim_db, static_cast<unsigned>(settings.volume_percent),
        audioOutputCode(settings.audio_output), settings.ntp_server,
        settings.time_zone, clockFormatCode(settings.clock_format),
        static_cast<unsigned>(settings.display_brightness_percent),
        static_cast<unsigned>(settings.display_dim_percent),
        static_cast<unsigned>(settings.display_dim_timeout_seconds),
        static_cast<unsigned>(settings.screensaver_timeout_seconds),
        settings.screensaver_idle_only ? 1U : 0U,
        settings.screensaver_move ? 1U : 0U,
        static_cast<unsigned>(settings.screensaver_font),
        settings.display_rotation_180 ? 1U : 0U,
        board::kDisplaySettingsProfile,
        settings.display_inverted ? 1U : 0U,
        powerButtonActionCode(settings.power_button_action),
        static_cast<unsigned>(settings.equalizer.preset),
        settings.equalizer.bands_db[0], settings.equalizer.bands_db[1],
        settings.equalizer.bands_db[2], settings.equalizer.bands_db[3],
        settings.equalizer.bands_db[4],
        settings.equalizer.custom_bands_db[0],
        settings.equalizer.custom_bands_db[1],
        settings.equalizer.custom_bands_db[2],
        settings.equalizer.custom_bands_db[3],
        settings.equalizer.custom_bands_db[4],
        settings.led_strip.enabled ? 1U : 0U,
        settings.led_strip.screensaver_enabled ? 1U : 0U,
        static_cast<unsigned>(settings.led_strip.effect),
        static_cast<unsigned>(settings.led_strip.brightness_percent),
        static_cast<unsigned>(settings.led_strip.led_count),
        settings.weather_configured ? 1U : 0U, settings.weather_query,
        app::ui_contract::weatherUnitsCode(settings.weather_units),
        app::ui_contract::weatherUnitsCode(settings.weather_region),
        settings.weather_country_code,
        settings.weather_location,
        static_cast<long>(settings.weather_latitude_e6),
        static_cast<long>(settings.weather_longitude_e6),
        settings.weather_time_zone) > 0;
    if (okay && std::fflush(file) != 0) okay = false;
    if (std::fclose(file) != 0) okay = false;
    if (!okay || std::rename(kTemporaryFile, kSettingsFile) != 0) {
        std::remove(kTemporaryFile);
        return false;
    }
    return true;
}

esp_err_t DeviceSettings::begin() {
    if (!mutex_) mutex_ = xSemaphoreCreateMutex();
    if (!mutex_) return ESP_ERR_NO_MEM;
    const esp_err_t mounted = mountEdgeStorage();
    if (mounted != ESP_OK) return mounted;

    DeviceSettingsSnapshot loaded{};
    loaded.display_rotation_180 = board::kDefaultDisplayRotation180;
    loaded.display_inverted = board::kLcdInvertColors;
#if FUSIONBEAT_HAS_LED_STRIP
    loaded.led_strip.enabled = board::kLedStripDefaultEnabled;
    loaded.led_strip.screensaver_enabled = true;
    loaded.led_strip.brightness_percent = board::kLedStripDefaultBrightness;
    loaded.led_strip.led_count = board::kLedStripDefaultCount;
#endif
    FILE* file = std::fopen(kSettingsFile, "r");
    bool repair = false;
    bool volume_seen = false;
    bool audio_output_seen = false;
    bool equalizer_preset_seen = false;
    bool equalizer_bands_seen = false;
    bool equalizer_custom_bands_seen = false;
    bool namedays_seen = false;
    bool clock_tts_seen = false;
    bool display_inverted_seen = false;
    bool display_driver_seen = false;
    // Settings written before multi-panel support always belonged to ST7796.
    bool display_driver_matches =
        std::strcmp(board::kDisplaySettingsProfile, "st7796") == 0;
    bool power_button_action_seen = false;
    if (file) {
        char line[160]{};
        while (std::fgets(line, sizeof(line), file)) {
            char* end = std::strpbrk(line, "\r\n");
            if (end) *end = '\0';
            char* value = std::strchr(line, '\t');
            if (!value) continue;
            *value++ = '\0';
            if (std::strcmp(line, "language") == 0) {
                if (std::strcmp(value, "english") == 0 ||
                    std::strcmp(value, "en") == 0) {
                    loaded.language_index = app::kEnglishLanguage;
                } else if (std::strcmp(value, "user") == 0) {
                    loaded.language_index = app::kUserLanguage;
                } else {
                    // Migration from the former ISO-code based setting. Any
                    // non-English selection belongs to the replaceable user
                    // slot, even if that package has since been overwritten.
                    app::LanguageIndex legacy_index{};
                    loaded.language_index =
                        languages_.find(value, legacy_index) &&
                                legacy_index == app::kEnglishLanguage
                            ? app::kEnglishLanguage
                            : app::kUserLanguage;
                    repair = true;
                }
            } else if (std::strcmp(line, "theme") == 0) {
                if (!parseTheme(value, loaded.theme)) {
                    loaded.theme = app::kDefaultTheme;
                    repair = true;
                }
            } else if (std::strcmp(line, "theme_automatic") == 0) {
                loaded.automatic_theme = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "brightness_automatic") == 0) {
                loaded.automatic_brightness = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "namedays_enabled") == 0) {
                namedays_seen = true;
                loaded.namedays_enabled = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "tts_enabled") == 0) {
                clock_tts_seen = true;
                loaded.clock_tts.enabled = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "tts_interval") == 0) {
                loaded.clock_tts.interval_minutes = static_cast<uint16_t>(
                    std::strtoul(value, nullptr, 10));
            } else if (std::strcmp(line, "tts_quiet_enabled") == 0) {
                loaded.clock_tts.quiet_hours_enabled =
                    std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "tts_quiet_from") == 0) {
                loaded.clock_tts.quiet_from_minutes = static_cast<uint16_t>(
                    std::strtoul(value, nullptr, 10));
            } else if (std::strcmp(line, "tts_quiet_to") == 0) {
                loaded.clock_tts.quiet_to_minutes = static_cast<uint16_t>(
                    std::strtoul(value, nullptr, 10));
            } else if (std::strcmp(line, "bt_trim_db") == 0) {
                char* end = nullptr;
                const long db = std::strtol(value, &end, 10);
                if (end != value && !*end && audio::validBtTrim(db)) loaded.bt_trim_db = db;
                else repair = true;
            } else if (std::strcmp(line, "volume") == 0) {
                char* end_value = nullptr;
                const long volume = std::strtol(value, &end_value, 10);
                volume_seen = true;
                if (end_value && *end_value == '\0' && volume >= 0 && volume <= 100) {
                    loaded.volume_percent = static_cast<uint8_t>(volume);
                } else {
                    loaded.volume_percent = app::kDefaultVolumePercent;
                    repair = true;
                }
            } else if (std::strcmp(line, "ntp_server") == 0) {
                if (validNtpServer(value)) {
                    std::snprintf(loaded.ntp_server, sizeof(loaded.ntp_server), "%s", value);
                } else repair = true;
            } else if (std::strcmp(line, "audio_output") == 0) {
                audio_output_seen = true;
                if (!parseAudioOutput(value, loaded.audio_output) ||
                    (!board::kHasBluetooth && loaded.audio_output != app::ui_contract::AudioOutput::DacOnly)) {
                    loaded.audio_output = kDefaultAudioOutput;
                    repair = true;
                }
            } else if (std::strcmp(line, "time_zone") == 0) {
                if (app::findTimeZone(value)) {
                    std::snprintf(loaded.time_zone, sizeof(loaded.time_zone), "%s", value);
                } else repair = true;
            } else if (std::strcmp(line, "clock_format") == 0) {
                if (!parseClockFormat(value, loaded.clock_format)) repair = true;
            } else if (std::strcmp(line, "display_brightness") == 0) {
                const long parsed = std::strtol(value, nullptr, 10);
                if (parsed >= 10 && parsed <= 100) {
                    loaded.display_brightness_percent = static_cast<uint8_t>(parsed);
                } else repair = true;
            } else if (std::strcmp(line, "display_dim_percent") == 0) {
                const long parsed = std::strtol(value, nullptr, 10);
                if (parsed >= 1 && parsed <= 100) {
                    loaded.display_dim_percent = static_cast<uint8_t>(parsed);
                } else repair = true;
            } else if (std::strcmp(line, "display_dim_timeout") == 0) {
                const long parsed = std::strtol(value, nullptr, 10);
                if (parsed == 0 || (parsed >= 10 && parsed <= 3600)) {
                    loaded.display_dim_timeout_seconds = static_cast<uint16_t>(parsed);
                } else repair = true;
            } else if (std::strcmp(line, "screensaver_idle_only") == 0) {
                loaded.screensaver_idle_only = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "screensaver_move") == 0) {
                loaded.screensaver_move = std::strcmp(value, "0") != 0;
            } else if (std::strcmp(line, "screensaver_font") == 0) {
                if (value[0] >= '0' && value[0] <= '2' && !value[1])
                    loaded.screensaver_font = static_cast<uint8_t>(value[0] - '0');
                else repair = true;
            } else if (std::strcmp(line, "screensaver_timeout") == 0) {
                const long parsed = std::strtol(value, nullptr, 10);
                if (parsed == 0 || (parsed >= 10 && parsed <= 7200)) {
                    loaded.screensaver_timeout_seconds = static_cast<uint16_t>(parsed);
                } else repair = true;
            } else if (std::strcmp(line, "display_rotation_180") == 0) {
                loaded.display_rotation_180 = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "display_driver") == 0) {
                display_driver_seen = true;
                display_driver_matches =
                    std::strcmp(value, board::kDisplaySettingsProfile) == 0;
            } else if (std::strcmp(line, "display_inverted") == 0) {
                display_inverted_seen = true;
                loaded.display_inverted = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "power_button_action") == 0) {
                power_button_action_seen = true;
                if (!parsePowerButtonAction(value,
                                            loaded.power_button_action)) {
                    loaded.power_button_action =
                        app::PowerButtonAction::Standby;
                    repair = true;
                }
            } else if (std::strcmp(line, "equalizer_preset") == 0) {
                const long parsed = std::strtol(value, nullptr, 10);
                equalizer_preset_seen = true;
                if (parsed >= 0 &&
                    parsed < static_cast<long>(app::EqualizerPreset::Count)) {
                    loaded.equalizer.preset =
                        static_cast<app::EqualizerPreset>(parsed);
                } else {
                    loaded.equalizer.preset = app::EqualizerPreset::Custom;
                    repair = true;
                }
            } else if (std::strcmp(line, "equalizer_bands") == 0) {
                int bands[app::kEqualizerBandCount]{};
                equalizer_bands_seen = true;
                if (std::sscanf(value, "%d,%d,%d,%d,%d", &bands[0],
                                &bands[1], &bands[2], &bands[3], &bands[4]) ==
                        static_cast<int>(app::kEqualizerBandCount)) {
                    bool valid = true;
                    for (const int gain : bands) {
                        if (gain < -12 || gain > 12) valid = false;
                    }
                    if (valid) {
                        for (size_t band = 0;
                             band < app::kEqualizerBandCount; ++band) {
                            loaded.equalizer.bands_db[band] =
                                static_cast<int8_t>(bands[band]);
                        }
                    } else {
                        loaded.equalizer = {};
                        repair = true;
                    }
                } else {
                    loaded.equalizer = {};
                    repair = true;
                }
            } else if (std::strcmp(line, "equalizer_custom_bands") == 0) {
                int bands[app::kEqualizerBandCount]{};
                equalizer_custom_bands_seen = true;
                if (std::sscanf(value, "%d,%d,%d,%d,%d", &bands[0],
                                &bands[1], &bands[2], &bands[3], &bands[4]) ==
                        static_cast<int>(app::kEqualizerBandCount)) {
                    bool valid = true;
                    for (const int gain : bands) {
                        if (gain < -12 || gain > 12) valid = false;
                    }
                    if (valid) {
                        for (size_t band = 0;
                             band < app::kEqualizerBandCount; ++band) {
                            loaded.equalizer.custom_bands_db[band] =
                                static_cast<int8_t>(bands[band]);
                        }
                    } else {
                        loaded.equalizer = {};
                        repair = true;
                    }
                } else {
                    loaded.equalizer = {};
                    repair = true;
                }
            } else if (std::strcmp(line, "led_enabled") == 0) {
                loaded.led_strip.enabled = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "led_screensaver") == 0) {
                loaded.led_strip.screensaver_enabled = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "led_effect") == 0) {
                const long parsed = std::strtol(value, nullptr, 10);
                if (parsed >= 0 && parsed < static_cast<long>(app::LedStripEffect::Count)) {
                    loaded.led_strip.effect = static_cast<app::LedStripEffect>(parsed);
                } else repair = true;
            } else if (std::strcmp(line, "led_brightness") == 0) {
                const long parsed = std::strtol(value, nullptr, 10);
                if (parsed >= 0 && parsed <= 100) {
                    loaded.led_strip.brightness_percent = static_cast<uint8_t>(parsed);
                } else repair = true;
            } else if (std::strcmp(line, "led_count") == 0) {
                const long parsed = std::strtol(value, nullptr, 10);
#if FUSIONBEAT_HAS_LED_STRIP
                if (parsed >= 1 && parsed <= board::kLedStripMaxCount) {
#else
                if (parsed >= 1 && parsed <= 144) {
#endif
                    loaded.led_strip.led_count = static_cast<uint16_t>(parsed);
                } else repair = true;
            } else if (std::strcmp(line, "weather_configured") == 0) {
                loaded.weather_configured = std::strcmp(value, "1") == 0;
            } else if (std::strcmp(line, "weather_query") == 0) {
                std::snprintf(loaded.weather_query,
                              sizeof(loaded.weather_query), "%s", value);
            } else if (std::strcmp(line, "weather_units") == 0) {
                if (std::strcmp(value, "ru") == 0) loaded.weather_units = app::ui_contract::WeatherUnits::RU;
                else if (std::strcmp(value, "us") == 0) loaded.weather_units = app::ui_contract::WeatherUnits::US;
                else if (std::strcmp(value, "metric") == 0) loaded.weather_units = app::ui_contract::WeatherUnits::Metric;
                else loaded.weather_units = app::ui_contract::WeatherUnits::Automatic;
            } else if (std::strcmp(line, "weather_region") == 0) {
                if (std::strcmp(value, "us") == 0) loaded.weather_region = app::ui_contract::WeatherUnits::US;
                else if (std::strcmp(value, "ru") == 0) loaded.weather_region = app::ui_contract::WeatherUnits::RU;
            } else if (std::strcmp(line, "weather_country") == 0) {
                std::snprintf(loaded.weather_country_code,
                              sizeof(loaded.weather_country_code), "%s", value);
            } else if (std::strcmp(line, "weather_location") == 0) {
                std::snprintf(loaded.weather_location,
                              sizeof(loaded.weather_location), "%s", value);
            } else if (std::strcmp(line, "weather_latitude_e6") == 0) {
                loaded.weather_latitude_e6 = static_cast<int32_t>(
                    std::strtol(value, nullptr, 10));
            } else if (std::strcmp(line, "weather_longitude_e6") == 0) {
                loaded.weather_longitude_e6 = static_cast<int32_t>(
                    std::strtol(value, nullptr, 10));
            } else if (std::strcmp(line, "weather_time_zone") == 0) {
                std::snprintf(loaded.weather_time_zone,
                              sizeof(loaded.weather_time_zone), "%s", value);
            }
        }
        std::fclose(file);
        if (!volume_seen) repair = true;
        if (!audio_output_seen) repair = true;
        if (!equalizer_preset_seen || !equalizer_bands_seen) repair = true;
        if (!equalizer_custom_bands_seen) {
            if (loaded.equalizer.preset == app::EqualizerPreset::Custom) {
                for (size_t band = 0; band < app::kEqualizerBandCount; ++band) {
                    loaded.equalizer.custom_bands_db[band] =
                        loaded.equalizer.bands_db[band];
                }
            }
            repair = true;
        }
        if (!namedays_seen) repair = true;
        if (!clock_tts_seen) repair = true;
        if (!display_inverted_seen) repair = true;
        if (!display_driver_seen) repair = true;
        if (!display_driver_matches) {
            loaded.display_inverted = board::kLcdInvertColors;
            repair = true;
            ESP_LOGI(kTag,
                     "display profile changed to %s; inversion reset to %u",
                     board::kDisplaySettingsProfile,
                     loaded.display_inverted ? 1U : 0U);
        }
        if (!power_button_action_seen) repair = true;
    }
    if (loaded.weather_configured &&
        (!validWeatherQuery(loaded.weather_query) ||
         !app::validWeatherCountryCode(loaded.weather_country_code) ||
         !validWeatherText(loaded.weather_location,
                           sizeof(loaded.weather_location)) ||
         !validWeatherText(loaded.weather_time_zone,
                           sizeof(loaded.weather_time_zone)) ||
         loaded.weather_latitude_e6 < -90000000 ||
         loaded.weather_latitude_e6 > 90000000 ||
         loaded.weather_longitude_e6 < -180000000 ||
         loaded.weather_longitude_e6 > 180000000)) {
        loaded.weather_configured = false;
        loaded.weather_query[0] = '\0';
        loaded.weather_country_code[0] = '\0';
        loaded.weather_location[0] = '\0';
        loaded.weather_time_zone[0] = '\0';
        loaded.automatic_theme = false;
        loaded.automatic_brightness = false;
        repair = true;
    }
    if (loaded.automatic_theme && !loaded.weather_configured) {
        loaded.automatic_theme = false;
        repair = true;
    }
    if (loaded.automatic_brightness && !loaded.weather_configured) {
        loaded.automatic_brightness = false;
        repair = true;
    }
    if (!validDisplaySettings(loaded.display_brightness_percent,
                              loaded.display_dim_percent,
                              loaded.display_dim_timeout_seconds,
                              loaded.screensaver_timeout_seconds)) {
        loaded.display_brightness_percent = 100;
        loaded.display_dim_percent = 20;
        loaded.display_dim_timeout_seconds = 0;
        loaded.screensaver_timeout_seconds = 0;
        repair = true;
    }
    if (!validLedStripSettings(loaded.led_strip)) {
#if FUSIONBEAT_HAS_LED_STRIP
        loaded.led_strip.enabled = board::kLedStripDefaultEnabled;
        loaded.led_strip.brightness_percent = board::kLedStripDefaultBrightness;
        loaded.led_strip.led_count = board::kLedStripDefaultCount;
#else
        loaded.led_strip = {};
#endif
        loaded.led_strip.screensaver_enabled = true;
        loaded.led_strip.effect = app::LedStripEffect::StandardStereo;
        repair = true;
    }
    if (loaded.clock_tts.interval_minutes != 15 &&
        loaded.clock_tts.interval_minutes != 30 &&
        loaded.clock_tts.interval_minutes != 60) {
        const uint16_t old_interval = loaded.clock_tts.interval_minutes;
        loaded.clock_tts.interval_minutes = old_interval < 23 ? 15
            : old_interval < 46 ? 30 : 60;
        repair = true;
    }
    if (!validClockTtsSettings(loaded.clock_tts)) {
        loaded.clock_tts = {};
        repair = true;
    }
    if (!app::validEqualizerSettings(loaded.equalizer)) {
        loaded.equalizer = {};
        repair = true;
    } else if (loaded.equalizer.preset != app::EqualizerPreset::Playlist) {
        // Older settings stored the currently visible slider values beside a
        // fixed preset.  Keep the preset authoritative so the DSP, display
        // and WebUI all report the same curve after a firmware upgrade.
        app::EqualizerSettings normalized = loaded.equalizer;
        app::setEqualizerPresetBands(normalized, normalized.preset);
        for (size_t band = 0; band < app::kEqualizerBandCount; ++band) {
            if (loaded.equalizer.bands_db[band] != normalized.bands_db[band]) {
                loaded.equalizer.bands_db[band] = normalized.bands_db[band];
                repair = true;
            }
        }
    }
    // Older builds stored volume only in the TSV. Keep it as a migration fallback.
    nvs_handle_t handle{};
    esp_err_t status = nvs_flash_init();
    if (status == ESP_OK) status = nvs_open(kVolumeNamespace, NVS_READONLY, &handle);
    if (status == ESP_OK) {
        uint8_t percent = 0;
        status = nvs_get_u8(handle, kVolumeKey, &percent);
        nvs_close(handle);
        if (status == ESP_OK && percent <= 100) loaded.volume_percent = percent;
    }
    if (status != ESP_OK && status != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(kTag, "volume read failed: %s", esp_err_to_name(status));
    }
    publish(loaded);
    if (repair && !persist(loaded)) return ESP_FAIL;
    ESP_LOGI(kTag, "loaded language=%s theme=%s volume=%u output=%s display=%u/%u%% idle=%u/%us ntp=%s zone=%s clock=%s weather=%s",
             languageCode(), themeCode(), static_cast<unsigned>(loaded.volume_percent),
             audioOutputCode(loaded.audio_output),
             static_cast<unsigned>(loaded.display_brightness_percent),
             static_cast<unsigned>(loaded.display_dim_percent),
             static_cast<unsigned>(loaded.display_dim_timeout_seconds),
             static_cast<unsigned>(loaded.screensaver_timeout_seconds),
             loaded.ntp_server,
             loaded.time_zone,
             clockFormatCode(loaded.clock_format),
             loaded.weather_configured ? loaded.weather_location : "not configured");
    return ESP_OK;
}

bool DeviceSettings::setLanguage(app::LanguageIndex language_index) {
    if (!languages_.at(language_index)) return false;
    DeviceSettingsSnapshot next = snapshot();
    if (next.language_index == language_index) return true;
    next.language_index = language_index;
    if (!persist(next)) return false;
    publish(next);
    return true;
}

bool DeviceSettings::setTheme(app::ThemeMode theme) {
    if (theme != app::ThemeMode::Dark && theme != app::ThemeMode::Light) return false;
    DeviceSettingsSnapshot next = snapshot();
    if (next.theme == theme) return true;
    next.theme = theme;
    if (!persist(next)) return false;
    publish(next);
    return true;
}

bool DeviceSettings::setAutomaticTheme(bool enabled) {
    DeviceSettingsSnapshot next = snapshot();
    if (enabled && !next.weather_configured) return false;
    if (next.automatic_theme == enabled) return true;
    next.automatic_theme = enabled;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved automatic day/night theme=%u",
             static_cast<unsigned>(enabled));
    return true;
}

bool DeviceSettings::setAutomaticBrightness(bool enabled) {
    DeviceSettingsSnapshot next = snapshot();
    if (enabled && !next.weather_configured) return false;
    if (next.automatic_brightness == enabled) return true;
    next.automatic_brightness = enabled;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved automatic day/night brightness=%u",
             static_cast<unsigned>(enabled));
    return true;
}

bool DeviceSettings::setNamedaysEnabled(bool enabled) {
    DeviceSettingsSnapshot next = snapshot();
    if (next.namedays_enabled == enabled) return true;
    next.namedays_enabled = enabled;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved name-day display=%u", static_cast<unsigned>(enabled));
    return true;
}

bool DeviceSettings::setClockTtsSettings(
    const app::ClockTtsSettings& clock_tts) {
    if (!validClockTtsSettings(clock_tts)) return false;
    DeviceSettingsSnapshot next = snapshot();
    next.clock_tts = clock_tts;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag,
             "saved clock TTS enabled=%u interval=%u quiet=%u %02u:%02u-%02u:%02u",
             clock_tts.enabled ? 1U : 0U,
             static_cast<unsigned>(clock_tts.interval_minutes),
             clock_tts.quiet_hours_enabled ? 1U : 0U,
             static_cast<unsigned>(clock_tts.quiet_from_minutes / 60),
             static_cast<unsigned>(clock_tts.quiet_from_minutes % 60),
             static_cast<unsigned>(clock_tts.quiet_to_minutes / 60),
             static_cast<unsigned>(clock_tts.quiet_to_minutes % 60));
    return true;
}

bool DeviceSettings::setPowerButtonAction(app::PowerButtonAction action) {
    if (action >= app::PowerButtonAction::Count) return false;
    DeviceSettingsSnapshot next = snapshot();
    if (next.power_button_action == action) return true;
    next.power_button_action = action;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved power button action=%s",
             powerButtonActionCode(action));
    return true;
}

bool DeviceSettings::setBtTrim(int db) {
    if (!audio::validBtTrim(db)) return false;
    DeviceSettingsSnapshot next = snapshot();
    if (next.bt_trim_db == db) return true;
    next.bt_trim_db = db;
    if (!persist(next)) return false;
    publish(next);
    return true;
}

bool DeviceSettings::setVolume(uint8_t volume_percent) {
    if (volume_percent > 100) return false;
    if (volume_percent_.load(std::memory_order_relaxed) == volume_percent) return true;
    // Replacing the complete settings file during playback can stall BT I2S writes.
    const int64_t start = esp_timer_get_time();
    nvs_handle_t handle{};
    esp_err_t status = nvs_open(kVolumeNamespace, NVS_READWRITE, &handle);
    if (status == ESP_OK) {
        status = nvs_set_u8(handle, kVolumeKey, volume_percent);
        if (status == ESP_OK) status = nvs_commit(handle);
        nvs_close(handle);
    }
    if (status != ESP_OK) {
        ESP_LOGE(kTag, "volume save failed: %s", esp_err_to_name(status));
        return false;
    }
    volume_percent_.store(volume_percent, std::memory_order_relaxed);
    ESP_LOGI(kTag, "saved volume=%u nvs_us=%lld", static_cast<unsigned>(volume_percent),
             static_cast<long long>(esp_timer_get_time() - start));
    return true;
}

bool DeviceSettings::setAudioOutput(app::ui_contract::AudioOutput output) {
    if (!board::kHasBluetooth && output != app::ui_contract::AudioOutput::DacOnly) return false;
    if (output != app::ui_contract::AudioOutput::DacAndBluetooth &&
        output != app::ui_contract::AudioOutput::DacOnly &&
        output != app::ui_contract::AudioOutput::BluetoothOnly) return false;
    DeviceSettingsSnapshot next = snapshot();
    if (next.audio_output == output) return true;
    next.audio_output = output;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved audio output=%s", audioOutputCode(output));
    return true;
}

bool DeviceSettings::setClockSettings(const char* ntp_server, const char* time_zone,
                                      app::ui_contract::ClockFormat format) {
    if (!validNtpServer(ntp_server) || !app::findTimeZone(time_zone) ||
        (format != app::ui_contract::ClockFormat::LocaleDefault &&
         format != app::ui_contract::ClockFormat::TwentyFourHour &&
         format != app::ui_contract::ClockFormat::TwelveHour)) return false;
    DeviceSettingsSnapshot next = snapshot();
    std::snprintf(next.ntp_server, sizeof(next.ntp_server), "%s", ntp_server);
    std::snprintf(next.time_zone, sizeof(next.time_zone), "%s", time_zone);
    next.clock_format = format;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved ntp=%s zone=%s clock=%s", next.ntp_server,
             next.time_zone, clockFormatCode(next.clock_format));
    return true;
}

bool DeviceSettings::setDisplaySettings(uint8_t brightness_percent,
                                        uint8_t dim_percent,
                                        uint16_t dim_timeout_seconds,
                                        uint16_t screensaver_timeout_seconds,
                                        bool idle_only, bool move_clock, uint8_t clock_font) {
    if (clock_font > 2) return false;
    if (!validDisplaySettings(brightness_percent, dim_percent,
                              dim_timeout_seconds,
                              screensaver_timeout_seconds)) return false;
    DeviceSettingsSnapshot next = snapshot();
    next.display_brightness_percent = brightness_percent;
    next.display_dim_percent = dim_percent;
    next.display_dim_timeout_seconds = dim_timeout_seconds;
    next.screensaver_timeout_seconds = screensaver_timeout_seconds;
    next.screensaver_idle_only = idle_only;
    next.screensaver_move = move_clock;
    next.screensaver_font = clock_font;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved display=%u/%u%% idle=%u/%us",
             static_cast<unsigned>(brightness_percent),
             static_cast<unsigned>(dim_percent),
             static_cast<unsigned>(dim_timeout_seconds),
             static_cast<unsigned>(screensaver_timeout_seconds));
    return true;
}

bool DeviceSettings::setDisplayRotation180(bool enabled) {
    DeviceSettingsSnapshot next = snapshot();
    if (next.display_rotation_180 == enabled) return true;
    next.display_rotation_180 = enabled;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved display rotation=%u", enabled ? 180U : 0U);
    return true;
}

bool DeviceSettings::setDisplayInverted(bool enabled) {
    DeviceSettingsSnapshot next = snapshot();
    if (next.display_inverted == enabled) return true;
    next.display_inverted = enabled;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved display inversion=%u", enabled ? 1U : 0U);
    return true;
}

bool DeviceSettings::setLedStripSettings(
    const app::LedStripSettings& settings) {
    if (!validLedStripSettings(settings)) return false;
    DeviceSettingsSnapshot next = snapshot();
    next.led_strip = settings;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved LED strip enabled=%u screensaver=%u effect=%u brightness=%u count=%u",
             settings.enabled ? 1U : 0U,
             settings.screensaver_enabled ? 1U : 0U,
             static_cast<unsigned>(settings.effect),
             static_cast<unsigned>(settings.brightness_percent),
             static_cast<unsigned>(settings.led_count));
    return true;
}

bool DeviceSettings::setEqualizerSettings(
    const app::EqualizerSettings& settings) {
    if (!app::validEqualizerSettings(settings)) return false;
    DeviceSettingsSnapshot next = snapshot();
    next.equalizer = settings;
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved equalizer profile=%u bands=%d,%d,%d,%d,%d",
             static_cast<unsigned>(settings.preset), settings.bands_db[0],
             settings.bands_db[1], settings.bands_db[2], settings.bands_db[3],
             settings.bands_db[4]);
    return true;
}

bool DeviceSettings::setWeatherUnits(app::ui_contract::WeatherUnits units) {
    if (units > app::ui_contract::WeatherUnits::RU) return false;
    DeviceSettingsSnapshot next = snapshot();
    if (next.weather_units == units) return true;
    next.weather_units = units;
    if (!persist(next)) return false;
    publish(next);
    return true;
}

bool DeviceSettings::setWeatherLocation(const char* query,
                                        const char* country_code,
                                        const char* location,
                                        int32_t latitude_e6,
                                        int32_t longitude_e6,
                                        const char* time_zone, app::ui_contract::WeatherUnits region) {
    if (!validWeatherQuery(query) ||
        !app::validWeatherCountryCode(country_code) ||
        !validWeatherText(location, 64) ||
        !validWeatherText(time_zone, 40) ||
        latitude_e6 < -90000000 || latitude_e6 > 90000000 ||
        longitude_e6 < -180000000 || longitude_e6 > 180000000) return false;
    DeviceSettingsSnapshot next = snapshot();
    next.weather_configured = true;
    next.weather_region = region;
    next.weather_latitude_e6 = latitude_e6;
    next.weather_longitude_e6 = longitude_e6;
    std::snprintf(next.weather_query, sizeof(next.weather_query), "%s", query);
    std::snprintf(next.weather_country_code,
                  sizeof(next.weather_country_code), "%s",
                  country_code ? country_code : "");
    std::snprintf(next.weather_location, sizeof(next.weather_location), "%s",
                  location);
    std::snprintf(next.weather_time_zone, sizeof(next.weather_time_zone), "%s",
                  time_zone);
    if (!persist(next)) return false;
    publish(next);
    ESP_LOGI(kTag, "saved weather location=%s lat=%ld lon=%ld zone=%s",
             next.weather_location, static_cast<long>(latitude_e6),
             static_cast<long>(longitude_e6), next.weather_time_zone);
    return true;
}

} // namespace net
