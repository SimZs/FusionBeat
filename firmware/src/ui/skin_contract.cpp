#include "ui/skin_contract.h"

namespace {

using namespace app::ui_contract;

constexpr const char* kPageNames[] = {
    "player", "playlist", "equalizer", "settings", "weather",
    "alarm", "setting_detail",
};
constexpr const char* kOverlayNames[] = {
    "artwork_detail", "source_picker", "output_picker", "wifi_details", "bluetooth_details",
    "bluetooth_settings", "battery_details", "alarm", "settings_menu",
    "confirmation", "notification",
};
constexpr const char* kControlNames[] = {
    "artwork", "header_wifi", "header_bluetooth", "header_battery", "previous", "play_pause", "next",
    "shuffle", "repeat", "add_favorite", "timeline",
    "volume", "mute", "source_picker", "output_picker", "open_playlist",
    "open_favorites", "open_equalizer", "open_weather", "refresh_weather",
    "open_settings", "back", "home", "equalizer_preset", "equalizer_60_hz",
    "equalizer_250_hz", "equalizer_1k_hz", "equalizer_4k_hz",
    "equalizer_12k_hz",
};
constexpr const char* kValueNames[] = {
    "clock", "wifi_icon", "bluetooth_icon", "battery_icon", "battery_percent", "artwork",
    "artwork_detail", "station_name", "title", "artist", "source_name", "output_name", "playback_state", "buffer_level",
    "audio_info", "playback_activity", "volume_level", "shuffle_state", "repeat_state", "favorite_state",
    "playback_position",
    "weather_status", "weather_location", "weather_current_icon",
    "weather_current_temperature", "weather_current_condition",
    "weather_current_feels_like", "weather_current_humidity",
    "weather_current_wind", "weather_current_pressure",
    "weather_current_date", "weather_forecast_date",
    "weather_forecast_icon", "weather_forecast_temperature",
    "weather_forecast_humidity",
};

static_assert(std::size(kPageNames) == index(PageId::Count));
static_assert(std::size(kOverlayNames) == index(OverlayId::Count));
static_assert(std::size(kControlNames) == index(ControlId::Count));
static_assert(std::size(kValueNames) == index(ValueId::Count));

bool missing(bool condition, ui::skin::BindingKind kind, size_t binding_index,
             const char* name, ui::skin::ValidationIssue* issue) {
    if (!condition) return false;
    if (issue) {
        issue->kind = kind;
        issue->index = static_cast<uint8_t>(binding_index);
        issue->semantic_name = name;
    }
    return true;
}

} // namespace

namespace ui::skin {

const char* pageName(PageId page) {
    const size_t value = app::ui_contract::index(page);
    return value < std::size(kPageNames) ? kPageNames[value] : "invalid_page";
}

const char* overlayName(OverlayId overlay) {
    const size_t value = app::ui_contract::index(overlay);
    return value < std::size(kOverlayNames) ? kOverlayNames[value] : "invalid_overlay";
}

const char* controlName(ControlId control) {
    const size_t value = app::ui_contract::index(control);
    return value < std::size(kControlNames) ? kControlNames[value] : "invalid_control";
}

const char* valueName(ValueId value) {
    const size_t item = app::ui_contract::index(value);
    return item < std::size(kValueNames) ? kValueNames[item] : "invalid_value";
}

bool validate(const Bindings& bindings, const app::ui_contract::Capabilities& capabilities,
              ValidationIssue* issue) {
    for (size_t i = 0; i < bindings.pages.size(); ++i) {
        if (missing(bindings.pages[i] == nullptr, BindingKind::Page, i, kPageNames[i], issue)) {
            return false;
        }
    }

    // Source/output selection and notifications are part of every build.
    constexpr OverlayId required_overlays[] = {
        OverlayId::ArtworkDetail, OverlayId::SourcePicker, OverlayId::OutputPicker,
        OverlayId::WifiDetails, OverlayId::BluetoothDetails,
        OverlayId::BluetoothSettings, OverlayId::BatteryDetails,
        OverlayId::Alarm, OverlayId::SettingsMenu,
        OverlayId::Confirmation, OverlayId::Notification,
    };
    for (OverlayId overlay : required_overlays) {
        const size_t i = app::ui_contract::index(overlay);
        if (missing(bindings.overlays[i] == nullptr, BindingKind::Overlay, i,
                    kOverlayNames[i], issue)) return false;
    }
    for (size_t i = 0; i < bindings.controls.size(); ++i) {
        const auto control = static_cast<ControlId>(i);
        bool required = true;
        if (control == ControlId::Shuffle || control == ControlId::Repeat) required = capabilities.touch;
        if (control == ControlId::OpenWeather) required = capabilities.weather;
        if (required && missing(bindings.controls[i].empty(), BindingKind::Control, i,
                                kControlNames[i], issue)) return false;
    }

    for (size_t i = 0; i < bindings.values.size(); ++i) {
        const auto value = static_cast<ValueId>(i);
        bool required = true;
        if (value == ValueId::ShuffleState || value == ValueId::RepeatState) required = capabilities.touch;
        if (required && missing(bindings.values[i].empty(), BindingKind::Value, i,
                                kValueNames[i], issue)) return false;
    }
    return true;
}

} // namespace ui::skin
