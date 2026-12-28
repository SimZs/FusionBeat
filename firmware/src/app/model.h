#pragma once

#include <cstddef>
#include <cstdint>

#include "app/equalizer.h"
#include "app/localization.h"
#include "app/remote_action.h"
#include "app/ui_contract.h"

namespace app {

enum class ThemeMode : uint8_t { Dark = 0, Light };
inline constexpr ThemeMode kDefaultTheme = ThemeMode::Light;
inline constexpr uint8_t kDefaultVolumePercent = 30;

enum class PowerButtonAction : uint8_t {
    Standby = 0,
    Shutdown,
    Count,
};

enum class Playback : uint8_t { Stopped, Playing, Paused };
enum class BluetoothRole : uint8_t { Unknown, Sink, Source };
inline constexpr size_t kAlarmCount = 4;
inline constexpr uint16_t kAlarmCurrentStation = UINT16_MAX;

enum class AlarmMediaMode : uint8_t {
    LastUsed = 0,
    WebStation,
    Count,
};

// Monday is bit 0 and Sunday is bit 6. Keeping the record POD makes it safe
// to pass through the existing FreeRTOS command and UI queues.
struct AlarmConfig {
    bool enabled = false;
    uint8_t hour = 7;
    uint8_t minute = 0;
    uint8_t days_mask = 0x7f;
    AlarmMediaMode media_mode = AlarmMediaMode::LastUsed;
    uint16_t station_index = kAlarmCurrentStation;
    uint8_t volume_percent = 35;
    uint16_t fade_seconds = 60;
    uint8_t snooze_minutes = 10;
    uint16_t duration_minutes = 60;
};

enum class LedStripEffect : uint8_t {
    StandardStereo = 0,
    PulseWave,
    Twinkle,
    Streamline,
    Count,
};

struct LedStripSettings {
    bool enabled = false;
    bool screensaver_enabled = true;
    LedStripEffect effect = LedStripEffect::StandardStereo;
    uint8_t brightness_percent = 60;
    uint16_t led_count = 1;
};

struct ClockTtsSettings {
    bool enabled = false;
    uint16_t interval_minutes = 60;
    bool quiet_hours_enabled = true;
    uint16_t quiet_from_minutes = 23 * 60;
    uint16_t quiet_to_minutes = 7 * 60;
};

enum class CommandKind : uint8_t {
    PowerButtonPressed,
    ToggleStandby,
    ToggleRadio,
    ToggleTone,
    SetVolume,
    AdjustVolume,
    ToggleMute,
    PreviousStation,
    NextStation,
    RadioFailed,
    SdTrackEnded,
    SdPlaybackFailed,
    PlayStation,
    SeekPlayback,
    ToggleShuffle,
    CycleRepeat,
    ToggleFavorite,
    SetArtworkDetail,
    ReloadWebPlaylist,
    ReloadStationLogos,
    StationManagerSession,
    FirmwareUpdateSession,
    LanguageInstallSession,
    WifiReconfigure,
    ScanWifi,
    SetSource,
    SetLanguage,
    SetTheme,
    SetAutomaticTheme,
    SetAutomaticBrightness,
    SetNamedaysEnabled,
    SetClockTtsSettings,
    TestClockTts,
    SetDisplaySettings,
    SetCurrentDisplayBrightness,
    SetDisplayRotation,
    SetDisplayInversion,
    StartTouchCalibration,
    ResetTouchCalibration,
    SetPowerButtonAction,
    SetEqualizer,
    SetLedStripSettings,
    SetScreensaverActive,
    SetAlarm,
    TriggerAlarm,
    RampAlarmVolume,
    SnoozeAlarm,
    DismissAlarm,
    AlarmTimedOut,
    SetClockSettings,
    SetWeatherLocation,
    SetWeatherUnits,
    RefreshWeather,
    SetAudioOutput,
    BluetoothRefreshSettings,
    BluetoothScanDevices,
    BluetoothConnectDevice,
    BluetoothDisconnectDevice,
    BluetoothSetAlias,
    BluetoothSetDiscoverable,
    BluetoothForgetDevice,
    WifiForgetSaved,
    DlnaDiscover,
    DlnaSelectServer,
    DlnaBrowse,
    DlnaPersistCache,
    DlnaBuildQueue,
    DlnaQueueReady,
    DlnaQueueFailed,
    DlnaTrackEnded,
    DlnaPlaybackFailed,
    Restart,
};
struct RadioFailure {
    TextId reason = TextId::RadioConnectFailed;
    uint16_t http_status = 0;
};

struct Command {
    CommandKind kind;
    uint32_t playback_revision = 0; // Nonzero for async producer reports only.
    uint16_t station_index = 0; // Zero-based catalog index for PlayStation.
    uint32_t position_ms = 0; // Absolute local/DLNA seek target.
    uint8_t volume_percent = kDefaultVolumePercent;
    uint8_t display_brightness_percent = 100;
    uint8_t display_dim_percent = 20;
    uint16_t display_dim_timeout_seconds = 0;
    uint16_t screensaver_timeout_seconds = 0;
    bool screensaver_idle_only = false;
    bool screensaver_move = true;
    uint8_t screensaver_font = 0;
    LedStripSettings led_strip{};
    ClockTtsSettings clock_tts{};
    EqualizerSettings equalizer{};
    AlarmConfig alarm{};
    uint8_t alarm_index = 0;
    int8_t volume_delta = 0;
    LanguageIndex language_index = kHungarianLanguage;
    ThemeMode theme = kDefaultTheme;
    PowerButtonAction power_button_action = PowerButtonAction::Standby;
    ui_contract::ClockFormat clock_format = ui_contract::ClockFormat::LocaleDefault;
    ui_contract::MediaSource media_source = ui_contract::MediaSource::Web;
    ui_contract::AudioOutput audio_output =
        ui_contract::AudioOutput::DacAndBluetooth;
    bool enabled = false;
    char ntp_server[64]{};
    char time_zone[32]{};
    ui_contract::WeatherUnits weather_units = ui_contract::WeatherUnits::Automatic;
    char weather_location[64]{};
    char weather_country_code[3]{};
    char bluetooth_alias[48]{};
    char bluetooth_address[13]{};
    char wifi_ssid[33]{};
    uint8_t dlna_server_index = 0;
    uint32_t dlna_starting_index = 0;
    char dlna_object_id[160]{};
    char dlna_selected_object_id[160]{};
    // Human-readable browser context for a DLNA playback queue.  Unlike the
    // UPnP object id this is suitable for the player screen's station/title
    // line (for example "Albums" or "Queen - Live Magic").
    char dlna_context_title[96]{};
    RadioFailure radio_failure{};
};

enum class UiEventKind : uint8_t {
    StandbyChanged,
    PowerNoticeChanged,
    MediaSourceChanged,
    SourceChanged,
    QueueModeChanged,
    FavoritesChanged,
    PlaybackChanged,
    PlaybackProgress,
    StationNameChanged,
    MetadataChanged,
    CoverChanged,
    CoverDetailChanged,
    FavoriteArtworkChanged,
    StatusChanged,
    ToneChanged,
    VolumeChanged,
    AudioFormatChanged,
    AudioLevelChanged,
    TelemetryChanged,
    BluetoothChanged,
    BluetoothSettingsChanged,
    BluetoothPairedDeviceChanged,
    BluetoothScanDeviceChanged,
    AudioOutputChanged,
    LanguageChanged,
    ThemeChanged,
    ThemeAutomationChanged,
    BrightnessAutomationChanged,
    NamedaysChanged,
    ClockTtsSettingsChanged,
    ClockTtsStateChanged,
    DisplaySettingsChanged,
    CurrentDisplayBrightnessChanged,
    DisplayRotationChanged,
    DisplayInversionChanged,
    TouchCalibrationStart,
    TouchCalibrationReset,
    EqualizerChanged,
    LedStripSettingsChanged,
    AlarmConfigChanged,
    AlarmStateChanged,
    ClockChanged,
    WeatherChanged,
    DlnaChanged,
    StationManagerSessionChanged,
    FirmwareUpdateSessionChanged,
    LanguageInstallSessionChanged,
    RemoteAction,
    Count,
};

// POD only: safe to copy through a FreeRTOS queue. No LVGL/Arduino types.
struct UiEvent {
    UiEventKind kind;
    uint32_t generation;
    Playback playback;
    uint16_t station_number;
    uint16_t station_total;
    uint16_t station_index = 0;
    uint32_t position_ms = 0;
    uint32_t duration_ms = 0;
    uint8_t pcm_percent;
    uint8_t audio_level = 0;
    uint8_t audio_left = 0, audio_right = 0;
    uint8_t channels = 0;
    uint8_t bits_per_sample = 0;
    uint32_t sample_rate_hz = 0;
    uint32_t bitrate_bps = 0;
    bool wifi_connected;
    bool bluetooth_available = false;
    bool bluetooth_connected = false;
    bool bluetooth_source_relay_active = false;
    bool bluetooth_settings_ready = false;
    bool bluetooth_settings_busy = false;
    bool bluetooth_settings_last_ok = true;
    bool bluetooth_discoverable = false;
    bool bluetooth_device_connected = false;
    bool bluetooth_role_transitioning = false;
    bool bluetooth_scanning = false;
    bool bluetooth_rssi_available = false;
    bool bluetooth_battery_available = false;
    bool battery_available = false;
    bool battery_charging = false;
    bool battery_vbus_present = false;
    bool station_manager_active = false;
    bool firmware_update_active = false;
    bool language_install_active = false;
    bool automatic_theme = false;
    bool automatic_brightness = false;
    bool namedays_available = false;
    bool namedays_enabled = false;
    BluetoothRole bluetooth_role = BluetoothRole::Unknown;
    bool standby = false;
    uint8_t volume_percent = kDefaultVolumePercent;
    uint8_t display_brightness_percent = 100;
    uint8_t display_dim_percent = 20;
    uint16_t display_dim_timeout_seconds = 0;
    uint16_t screensaver_timeout_seconds = 0;
    bool screensaver_idle_only = false;
    bool screensaver_move = true;
    uint8_t screensaver_font = 0;
    bool display_rotation_180 = false;
    bool display_inverted = false;
    LedStripSettings led_strip{};
    ClockTtsSettings clock_tts{};
    bool clock_tts_active = false;
    EqualizerSettings equalizer{};
    AlarmConfig alarm{};
    uint8_t alarm_index = 0;
    bool alarm_active = false;
    bool alarm_snoozed = false;
    bool muted = false;
    bool metadata_structured = false;
    bool shuffle = false;
    bool favorite = false;
    ui_contract::MediaSource media_source = ui_contract::MediaSource::Web;
    ui_contract::RepeatMode repeat_mode = ui_contract::RepeatMode::Off;
    int16_t wifi_rssi_dbm;
    int16_t bluetooth_rssi_dbm = 0;
    uint8_t bluetooth_battery_percent = 0;
    uint8_t battery_percent = 0;
    uint16_t battery_voltage_mv = 0;
    uint8_t item_index = 0;
    uint8_t item_count = 0;
    uint8_t scan_count = 0;
    TextId text_id = TextId::None;
    LanguageIndex language_index = kHungarianLanguage;
    ThemeMode theme = kDefaultTheme;
    ui_contract::AudioOutput audio_output =
        ui_contract::AudioOutput::DacAndBluetooth;
    RemoteAction remote_action = RemoteAction::Power;
    ui_contract::WeatherState weather{};
    bool remote_repeat = false;
    uintptr_t artwork_handle = 0;
    char text[96];
    char secondary_text[64]{};
    char address[13]{};
};

struct State {
    uint32_t generation = 1;
    ui_contract::MediaSource source = ui_contract::MediaSource::Web;
    Playback playback = Playback::Stopped;
    char title[96] = "No playlist";
    uint16_t station_number = 0;
    uint16_t station_total = 0;
};

} // namespace app

