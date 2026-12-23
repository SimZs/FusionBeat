#pragma once

#include <cstddef>
#include <cstdint>

// This file is the editor-independent contract between the application and an
// LVGL skin.  It deliberately contains no LVGL types: playback, WebUI, IR and
// encoder code can use the same actions and state without knowing which skin
// is active.
namespace app::ui_contract {

enum class PageId : uint8_t {
    Player,
    Playlist,
    Equalizer,
    Settings,
    Weather,
    Alarm,
    SettingDetail,
    Count,
};

enum class OverlayId : uint8_t {
    ArtworkDetail,
    SourcePicker,
    OutputPicker,
    WifiDetails,
    BluetoothDetails,
    BluetoothSettings,
    BatteryDetails,
    Alarm,
    SettingsMenu,
    Confirmation,
    Notification,
    Count,
};

enum class ActionId : uint8_t {
    Back,
    OpenPlayer,
    OpenPlaylist,
    OpenFavorites,
    OpenEqualizer,
    OpenSettings,
    OpenWeather,
    OpenSettingDetail,
    OpenArtworkDetail,
    OpenSourcePicker,
    SelectSourceWeb,
    SelectSourceSd,
    SelectSourceDlna,
    SelectSourceBluetooth,
    OpenOutputPicker,
    SelectOutputDacAndBluetooth,
    SelectOutputDacOnly,
    SelectOutputBluetoothOnly,
    OpenWifiDetails,
    OpenBluetoothDetails,
    OpenBatteryDetails,
    CloseOverlay,
    ToggleStandby,
    TogglePlayPause,
    Previous,
    Next,
    ToggleShuffle,
    CycleRepeat,
    ToggleFavorite,
    SeekPlayback,
    SetVolume,
    ToggleMute,
    RefreshWeather,
    Count,
};

// Each generated skin maps these semantic controls to LVGL objects.  A skin
// may place them anywhere and may use any supported LVGL widget type.
enum class ControlId : uint8_t {
    Artwork,
    HeaderWifi,
    HeaderBluetooth,
    HeaderBattery,
    Previous,
    PlayPause,
    Next,
    Shuffle,
    Repeat,
    AddFavorite,
    Timeline,
    Volume,
    Mute,
    SourcePicker,
    OutputPicker,
    OpenPlaylist,
    OpenFavorites,
    OpenEqualizer,
    OpenWeather,
    RefreshWeather,
    OpenSettings,
    Back,
    Home,
    EqualizerPreset,
    Equalizer60Hz,
    Equalizer250Hz,
    Equalizer1kHz,
    Equalizer4kHz,
    Equalizer12kHz,
    Count,
};

enum class ValueId : uint8_t {
    Clock,
    WifiIcon,
    BluetoothIcon,
    BatteryIcon,
    BatteryPercent,
    Artwork,
    ArtworkDetail,
    StationName,
    Title,
    Artist,
    SourceName,
    OutputName,
    PlaybackState,
    BufferLevel,
    AudioInfo,
    PlaybackActivity,
    VolumeLevel,
    ShuffleState,
    RepeatState,
    FavoriteState,
    PlaybackPosition,
    WeatherStatus,
    WeatherLocation,
    WeatherCurrentIcon,
    WeatherCurrentTemperature,
    WeatherCurrentCondition,
    WeatherCurrentFeelsLike,
    WeatherCurrentHumidity,
    WeatherCurrentWind,
    WeatherCurrentPressure,
    WeatherCurrentDate,
    WeatherForecastDate,
    WeatherForecastIcon,
    WeatherForecastTemperature,
    WeatherForecastHumidity,
    Count,
};

enum class MediaSource : uint8_t {
    Web,
    Sd,
    Dlna,
    Bluetooth,
    Count,
};

constexpr bool requiresNetwork(MediaSource source) {
    return source == MediaSource::Web || source == MediaSource::Dlna;
}

enum class AudioOutput : uint8_t {
    DacAndBluetooth,
    DacOnly,
    BluetoothOnly,
    Count,
};

enum class RepeatMode : uint8_t { Off, All, One };
enum class ClockFormat : uint8_t { LocaleDefault, TwentyFourHour, TwelveHour };
enum class WeatherLoadState : uint8_t { Idle, Loading, Ready, Stale, Error };
enum class Availability : uint8_t { Hidden, Disabled, Enabled };
enum class Requirement : uint8_t { Required, CapabilityOptional };

struct Capabilities {
    bool sd = false;
    bool dlna = false;
    bool bluetooth = false;
    bool battery = false;
    bool usb_audio = false;
    bool weather = true;
    bool touch = true;
};

struct ClockState {
    // Longest supported rendering is "11:59 PM" plus the terminator.
    char text[9]{};
    ClockFormat format = ClockFormat::LocaleDefault;
    bool synchronized = false;
};

struct WifiState {
    bool connected = false;
    int16_t rssi_dbm = 0;
    char ssid[33]{};
    char ip_address[16]{};
};

struct BluetoothState {
    bool available = false;
    bool connected = false;
    bool rssi_available = false;
    bool battery_available = false;
    int16_t rssi_dbm = 0;
    uint8_t battery_percent = 0;
    char device_name[64]{};
    char address[13]{};
};

struct BatteryState {
    bool available = false;
    bool charging = false;
    uint8_t percent = 0;
};

struct PlayerState {
    MediaSource source = MediaSource::Web;
    AudioOutput output = AudioOutput::DacAndBluetooth;
    RepeatMode repeat = RepeatMode::Off;
    bool playing = false;
    bool shuffle = false;
    bool favorite = false;
    bool muted = false;
    uint8_t volume_percent = 0;
    uint8_t buffer_percent = 0;
    uint32_t position_ms = 0;
    uint32_t duration_ms = 0;
    char title[96]{};
    char artist[96]{};
};

struct WeatherDayState {
    char date[11]{}; // YYYY-MM-DD
    uint32_t sunrise_epoch = 0;
    uint32_t sunset_epoch = 0;
    int16_t minimum_tenths_c = 0;
    int16_t maximum_tenths_c = 0;
    uint8_t humidity_percent = 0;
    uint16_t condition_code = 0; // Provider-neutral code translated by the service.
};

enum class WeatherUnits : uint8_t { Automatic, Metric, US, RU };
constexpr const char* weatherUnitsCode(WeatherUnits units) {
    return units == WeatherUnits::RU ? "ru" : units == WeatherUnits::US ? "us" :
           units == WeatherUnits::Metric ? "metric" : "auto";
}
constexpr WeatherUnits countryUnits(const char* iso) {
    if (iso && iso[0] == 'U' && iso[1] == 'S') return WeatherUnits::US;
    if (iso && iso[0] == 'R' && iso[1] == 'U') return WeatherUnits::RU;
    return WeatherUnits::Metric;
}
constexpr WeatherUnits effectiveUnits(WeatherUnits choice, WeatherUnits region) {
    return choice == WeatherUnits::Automatic ? region : choice;
}
constexpr double weatherTemperature(int16_t tenths_c, bool us) {
    return us ? tenths_c * 0.18 + 32.0 : tenths_c / 10.0;
}
constexpr double weatherSpeed(uint16_t tenths_kmh, WeatherUnits units) {
    return tenths_kmh / (units == WeatherUnits::US ? 16.09344 :
                         units == WeatherUnits::RU ? 36.0 : 10.0);
}
constexpr double weatherPressureInHg(uint16_t tenths_hpa) {
    return tenths_hpa / 338.63886667;
}

constexpr unsigned weatherPressureMmHg(uint16_t tenths_hpa) {
    return static_cast<unsigned>(tenths_hpa / 1.33322387415 / 10.0 + 0.5);
}

struct WeatherState {
    WeatherUnits units = WeatherUnits::Automatic;
    WeatherUnits region = WeatherUnits::Metric;
    uint16_t surface_tenths_hpa = 0;
    WeatherLoadState load_state = WeatherLoadState::Idle;
    bool configured = false;
    bool settings_busy = false;
    char query[64]{};
    char country_code[3]{};
    char location[64]{};
    char timezone[40]{};
    uint32_t updated_epoch = 0;
    int16_t current_tenths_c = 0;
    int16_t apparent_tenths_c = 0;
    uint8_t current_humidity_percent = 0;
    uint16_t current_condition_code = 0;
    bool current_is_day = true;
    uint16_t wind_tenths_kmh = 0;
    uint16_t pressure_tenths_hpa = 0;
    WeatherDayState days[5]{};
};

// This is controller-owned state, not a FreeRTOS queue payload.  Producers
// publish small typed events; the UI controller folds those events into this
// snapshot before rendering the active skin.
struct Snapshot {
    PageId page = PageId::Player;
    PlayerState player{};
    ClockState clock{};
    WifiState wifi{};
    BluetoothState bluetooth{};
    BatteryState battery{};
    WeatherState weather{};
};

constexpr bool supportsQueueControls(MediaSource source) {
    return source == MediaSource::Sd || source == MediaSource::Dlna;
}

constexpr Availability controlAvailability(ControlId control, MediaSource source,
                                             const Capabilities& capabilities) {
    switch (control) {
    case ControlId::Shuffle:
    case ControlId::Repeat:
        return supportsQueueControls(source) ? Availability::Enabled : Availability::Disabled;
    case ControlId::HeaderBluetooth:
    case ControlId::HeaderBattery:
        // The status controls remain useful on hardware without the optional
        // peripheral: their details sheet explains that no module is present.
        return Availability::Enabled;
    case ControlId::OpenWeather:
        return capabilities.weather ? Availability::Enabled : Availability::Hidden;
    default:
        return Availability::Enabled;
    }
}

constexpr size_t index(PageId value) { return static_cast<size_t>(value); }
constexpr size_t index(OverlayId value) { return static_cast<size_t>(value); }
constexpr size_t index(ControlId value) { return static_cast<size_t>(value); }
constexpr size_t index(ValueId value) { return static_cast<size_t>(value); }

static_assert(supportsQueueControls(MediaSource::Sd));
static_assert(supportsQueueControls(MediaSource::Dlna));
static_assert(!supportsQueueControls(MediaSource::Web));

} // namespace app::ui_contract
