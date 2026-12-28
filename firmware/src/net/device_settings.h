#pragma once

#include <atomic>
#include <cstdint>

#include "app/model.h"
#include "hal/hardware_config.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace net {

inline constexpr auto kDefaultAudioOutput = board::kHasBluetooth
    ? app::ui_contract::AudioOutput::DacAndBluetooth
    : app::ui_contract::AudioOutput::DacOnly;

struct DeviceSettingsSnapshot {
    app::LanguageIndex language_index = app::kHungarianLanguage;
    app::ThemeMode theme = app::kDefaultTheme;
    bool automatic_theme = false;
    bool automatic_brightness = false;
    bool namedays_enabled = false;
    app::ClockTtsSettings clock_tts{};
    int bt_trim_db = 0;
    uint8_t volume_percent = app::kDefaultVolumePercent;
    app::ui_contract::AudioOutput audio_output =
        kDefaultAudioOutput;
    app::ui_contract::ClockFormat clock_format =
        app::ui_contract::ClockFormat::LocaleDefault;
    uint8_t display_brightness_percent = 100;
    uint8_t display_dim_percent = 20;
    uint16_t display_dim_timeout_seconds = 0;
    uint16_t screensaver_timeout_seconds = 0;
    bool screensaver_idle_only = false;
    bool screensaver_move = true;
    uint8_t screensaver_font = 0;
    bool display_rotation_180 = false;
    bool display_inverted = false;
    app::PowerButtonAction power_button_action =
        app::PowerButtonAction::Standby;
    app::LedStripSettings led_strip{};
    app::EqualizerSettings equalizer{};
    char ntp_server[64] = "pool.ntp.org";
    char time_zone[32] = "Europe/Budapest";
    bool weather_configured = false;
    int32_t weather_latitude_e6 = 0;
    int32_t weather_longitude_e6 = 0;
    char weather_query[64]{};
    app::ui_contract::WeatherUnits weather_units = app::ui_contract::WeatherUnits::Automatic;
    app::ui_contract::WeatherUnits weather_region = app::ui_contract::WeatherUnits::Metric;
    char weather_country_code[3]{};
    char weather_location[64]{};
    char weather_time_zone[40]{};
    uint32_t revision = 0;
};

class DeviceSettings final {
public:
    explicit DeviceSettings(const app::LocalizationRegistry& languages)
        : languages_(languages) {}
    ~DeviceSettings();

    esp_err_t begin();
    app::LanguageIndex languageIndex() const {
        return language_index_.load(std::memory_order_acquire);
    }
    app::ThemeMode theme() const {
        return theme_.load(std::memory_order_acquire);
    }
    uint8_t volumePercent() const {
        return volume_percent_.load(std::memory_order_acquire);
    }
    app::ui_contract::AudioOutput audioOutput() const {
        return audio_output_.load(std::memory_order_acquire);
    }
    DeviceSettingsSnapshot snapshot() const;
    const char* languageCode() const;
    const char* themeCode() const;
    bool setLanguage(app::LanguageIndex language_index);
    bool setTheme(app::ThemeMode theme);
    bool setAutomaticTheme(bool enabled);
    bool setAutomaticBrightness(bool enabled);
    bool setNamedaysEnabled(bool enabled);
    bool setClockTtsSettings(const app::ClockTtsSettings& settings);
    bool setBtTrim(int db);
    bool setVolume(uint8_t volume_percent);
    bool setAudioOutput(app::ui_contract::AudioOutput output);
    bool setClockSettings(const char* ntp_server, const char* time_zone,
                          app::ui_contract::ClockFormat format);
    bool setDisplaySettings(uint8_t brightness_percent,
                            uint8_t dim_percent,
                            uint16_t dim_timeout_seconds,
                            uint16_t screensaver_timeout_seconds,
                            bool idle_only, bool move_clock, uint8_t clock_font);
    bool setDisplayRotation180(bool enabled);
    bool setDisplayInverted(bool enabled);
    bool setPowerButtonAction(app::PowerButtonAction action);
    bool setLedStripSettings(const app::LedStripSettings& settings);
    bool setEqualizerSettings(const app::EqualizerSettings& settings);
    bool setWeatherUnits(app::ui_contract::WeatherUnits units);
    bool setWeatherLocation(const char* query, const char* country_code,
                            const char* location,
                            int32_t latitude_e6, int32_t longitude_e6,
                            const char* time_zone, app::ui_contract::WeatherUnits region);

private:
    bool persist(const DeviceSettingsSnapshot& settings) const;
    void publish(const DeviceSettingsSnapshot& settings);

    const app::LocalizationRegistry& languages_;
    std::atomic<app::LanguageIndex> language_index_{app::kHungarianLanguage};
    std::atomic<app::ThemeMode> theme_{app::kDefaultTheme};
    bool automatic_theme_ = false;
    bool automatic_brightness_ = false;
    bool namedays_enabled_ = false;
    app::ClockTtsSettings clock_tts_{};
    int bt_trim_db_ = 0;
    std::atomic<uint8_t> volume_percent_{app::kDefaultVolumePercent};
    std::atomic<app::ui_contract::AudioOutput> audio_output_{
        kDefaultAudioOutput};
    app::ui_contract::ClockFormat clock_format_ =
        app::ui_contract::ClockFormat::LocaleDefault;
    uint8_t display_brightness_percent_ = 100;
    uint8_t display_dim_percent_ = 20;
    uint16_t display_dim_timeout_seconds_ = 0;
    uint16_t screensaver_timeout_seconds_ = 0;
    bool screensaver_idle_only_ = false;
    bool screensaver_move_ = true;
    uint8_t screensaver_font_ = 0;
    bool display_rotation_180_ = false;
    bool display_inverted_ = false;
    app::PowerButtonAction power_button_action_ =
        app::PowerButtonAction::Standby;
    app::LedStripSettings led_strip_{};
    app::EqualizerSettings equalizer_{};
    char ntp_server_[64] = "pool.ntp.org";
    char time_zone_[32] = "Europe/Budapest";
    bool weather_configured_ = false;
    int32_t weather_latitude_e6_ = 0;
    int32_t weather_longitude_e6_ = 0;
    char weather_query_[64]{};
    app::ui_contract::WeatherUnits weather_units_ = app::ui_contract::WeatherUnits::Automatic;
    app::ui_contract::WeatherUnits weather_region_ = app::ui_contract::WeatherUnits::Metric;
    char weather_country_code_[3]{};
    char weather_location_[64]{};
    char weather_time_zone_[40]{};
    mutable SemaphoreHandle_t mutex_ = nullptr;
    std::atomic<uint32_t> revision_{0};
};

const char* clockFormatCode(app::ui_contract::ClockFormat format);
bool parseClockFormat(const char* code, app::ui_contract::ClockFormat& format);
bool validNtpServer(const char* server);
bool validWeatherQuery(const char* query);
bool validDisplaySettings(uint8_t brightness_percent,
                          uint8_t dim_percent,
                          uint16_t dim_timeout_seconds,
                          uint16_t screensaver_timeout_seconds);
bool validLedStripSettings(const app::LedStripSettings& settings);
bool validClockTtsSettings(const app::ClockTtsSettings& settings);
const char* powerButtonActionCode(app::PowerButtonAction action);
bool parsePowerButtonAction(const char* code, app::PowerButtonAction& action);

} // namespace net
