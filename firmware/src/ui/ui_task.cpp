#include "app/clock_regions.h"
#include "ui/screenshot.h"
#include "ui/skin_meter.h"
#include "ui/ui_task.h"
#if __has_include(<skin_export.h>)
#include <skin_export.h>
#endif

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <ctime>

#include "app/event_bus.h"
#include "app/country_codes.h"
#include "app/namedays.h"
#include "app/time_zone.h"
#include "hal/display_profile.h"
#include "hal/image_color_profile.h"
// UI color encoding belongs to the panel, including builds without touch.
#if defined(FUSIONBEAT_HARDWARE_ILI9488_XPT2046) || defined(FUSIONBEAT_DISPLAY_ST7796) || defined(FUSIONBEAT_DISPLAY_ST7789)
#define FUSIONBEAT_INVERTED_UI_COLOR_PROFILE 1
#else
#define FUSIONBEAT_INVERTED_UI_COLOR_PROFILE 0
#endif
#include "hal/hardware_config.h"
#if FUSIONBEAT_HAS_TOUCH
#include "hal/touch_device.h"
#endif
#if FUSIONBEAT_HAS_ENCODER || FUSIONBEAT_HAS_PANEL_BUTTONS
#include "hal/rotary_encoder.h"
#endif
#if FUSIONBEAT_HAS_POWER_BUTTON
#include "hal/power_button.h"
#endif
#include "hal/display_device.h"
#include "media/favorite_index.h"
#include "media/playlist_name_index.h"
#include "media/station_artwork.h"
#include "audio/bluetooth_output_trim.h"
#include "net/device_settings.h"
#include "net/dlna_service.h"
#include "net/saved_wifi.h"
#include "ui/skin_adapter.h"
#include "ui/skin_contract.h"
#include "ui/skin_definition.h"
#include "ui/source_fallbacks.h"
#include "ui/theme.h"
#include "ui/weather_icons.h"
#include "ui/font_clock_96.h"
#include "ui/icon_symbols.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "esp_chip_info.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "driver/temperature_sensor.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nvs.h"
#include "src/core/lv_obj_event_private.h"
#include "src/misc/lv_text_private.h"
#include "misc/cache/instance/lv_image_cache.h"

LV_FONT_DECLARE(fusionbeat_font_latin_12);
LV_FONT_DECLARE(fusionbeat_font_latin_14);
LV_FONT_DECLARE(fusionbeat_font_latin_16);
LV_FONT_DECLARE(fusionbeat_font_latin_24);
LV_FONT_DECLARE(fusionbeat_font_latin_28);

extern const uint8_t boot_logo_rgb565a8_start[]
    asm("_binary_boot_logo_400x250_rgb565a8_start");
extern const uint8_t boot_logo_rgb565a8_end[]
    asm("_binary_boot_logo_400x250_rgb565a8_end");

namespace {
constexpr char kTag[] = "fusionbeat_ui";
constexpr size_t kBluetoothPairedDeviceLimit = 8;
constexpr size_t kBluetoothScanDeviceLimit = 12;
constexpr lv_coord_t kClockTtsFieldHeight = 34;
constexpr uint32_t kMetadataScrollPauseMs = 5000;
constexpr uint16_t kDisplayTimeoutOptions[] = {0, 15, 30, 60, 120, 300, 600};
// The NV3041A panel is 48 px shorter than the original 480x320 target. Keep
// the same semantic UI, fonts and touch targets, but use a genuinely compact
// vertical rhythm instead of letting LVGL squeeze and clip the 320 px tree.
constexpr bool kCompactLandscape =
    board::kWidth == 480 && board::kHeight == 272;
// The 2.8-inch ILI9341 is a distinct responsive class. It retains the same
// controls and data model, but cannot reuse 480-pixel fixed widths.
constexpr bool kSmallLandscape =
    board::kWidth == 320 && board::kHeight == 240;
constexpr lv_coord_t kBluetoothDeviceRowHeight =
    kSmallLandscape ? 34 : 44;
constexpr lv_coord_t kBluetoothDeviceRowGap =
    kSmallLandscape ? 3 : 4;
constexpr int kPageOuterPadding = (kCompactLandscape || kSmallLandscape) ? 2 : 8;
constexpr int kPageHeaderHeight = kSmallLandscape ? 32 :
    (kCompactLandscape ? 34 : 38);
constexpr int kPageGap = (kCompactLandscape || kSmallLandscape) ? 2 : 8;
constexpr int kPageContentY = kPageHeaderHeight + kPageGap;
constexpr int kPageContentHeight =
    board::kHeight - 2 * kPageOuterPadding - kPageContentY;
constexpr int kArtworkDetailVisualSize =
    kSmallLandscape ? 172 : (kCompactLandscape ? board::kHeight : 320);
constexpr int kArtworkDetailVisualY =
    kSmallLandscape ? (board::kHeight - kArtworkDetailVisualSize) / 2 : 0;
constexpr int kArtworkDetailInfoWidth =
    board::kWidth - kArtworkDetailVisualSize;
constexpr int kArtworkDetailInfoPadding = kSmallLandscape ? 6 : 10;
constexpr int kArtworkDetailContentWidth =
    kArtworkDetailInfoWidth - 2 * kArtworkDetailInfoPadding;
constexpr int kMainArtworkSize = kSmallLandscape ? 76 : 136;
constexpr int kMainArtworkScale =
    kMainArtworkSize * LV_SCALE_NONE / 136;
#if FUSIONBEAT_HAS_LED_STRIP
constexpr uint16_t kUiLedMaxCount = board::kLedStripMaxCount;
#else
constexpr uint16_t kUiLedMaxCount = 144;
#endif
// Run the renderer away from Wi-Fi/TLS on the measured SPI panels.
#if defined(FUSIONBEAT_DISPLAY_ST7796) || defined(FUSIONBEAT_DISPLAY_SSD1322) || (defined(FUSIONBEAT_DISPLAY_ILI9488) && defined(FUSIONBEAT_TOUCH_FT6X36))
constexpr int kUiCore = 1;
#else
constexpr int kUiCore = 0;
#endif
constexpr int kUiPriority = 3;
// The measured low-water mark stayed above 9 KiB with the former 16 KiB
// allocation, including construction of every settings page.  Keep a 5 KiB
// safety margin and return 4 KiB of scarce internal RAM to network control
// allocations.
constexpr int kUiStackBytes = 12 * 1024;

enum class ColorRole : uint8_t {
    Background,
    Surface,
    Accent,
    Primary,
    Active,
    Text,
    Muted,
    Positive,
    OnPrimary,
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
    PlayerInfo,
#endif
    Count,
};

#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
constexpr ColorRole kPlayerInfoRole = ColorRole::PlayerInfo;
constexpr ColorRole kTrackTitleRole = ColorRole::PlayerInfo;
#else
constexpr ColorRole kPlayerInfoRole = ColorRole::Muted;
constexpr ColorRole kTrackTitleRole = ColorRole::Text;
#endif

enum class StyleProperty : uint8_t {
    Background,
    Text,
    TextOutline,
    Outline,
    Line,
    Count,
};

enum class SettingsMenuId : uint8_t {
    Language,
    Display,
    Clock,
    Network,
    Bluetooth,
    Equalizer,
    Weather,
    Alarm,
    LedStrip,
    Diagnostics,
    Dlna,
    Future,
};

enum class DisplayIdleStage : uint8_t {
    Active,
    Dimmed,
    Screensaver,
};

hal::DisplayDevice panel;
#if FUSIONBEAT_HAS_TOUCH
hal::TouchDevice touch;
#endif
#if FUSIONBEAT_HAS_ENCODER || FUSIONBEAT_HAS_PANEL_BUTTONS
hal::RotaryEncoder encoder;
#endif
#if FUSIONBEAT_HAS_POWER_BUTTON
hal::PowerButton power_button;
#endif
bool touch_ready = false;
esp_err_t touch_status = ESP_ERR_NOT_SUPPORTED;
#if defined(FUSIONBEAT_TOUCH_XPT2046)
constexpr size_t kTouchCalibrationPointCount = 5;
constexpr size_t kTouchCalibrationMaximumSamples = 21;
lv_obj_t* touch_calibration_overlay = nullptr;
lv_obj_t* touch_calibration_crosshair = nullptr;
lv_obj_t* touch_calibration_message = nullptr;
bool touch_calibration_active = false;
bool touch_calibration_raw_was_pressed = false;
bool touch_calibration_wait_release = false;
uint8_t touch_calibration_index = 0;
size_t touch_calibration_sample_count = 0;
int64_t touch_calibration_hide_at_us = 0;
std::array<uint16_t, kTouchCalibrationMaximumSamples>
    touch_calibration_raw_x_samples{};
std::array<uint16_t, kTouchCalibrationMaximumSamples>
    touch_calibration_raw_y_samples{};
std::array<hal::TouchCalibrationPoint, kTouchCalibrationPointCount>
    touch_calibration_points{};
#endif
lv_obj_t* title_label = nullptr;
lv_obj_t* metadata_label = nullptr;
lv_obj_t* track_title_label = nullptr;
lv_obj_t* station_label = nullptr;
lv_obj_t* state_label = nullptr;
lv_obj_t* buffer_label = nullptr;
lv_obj_t* buffer_bar = nullptr;
lv_obj_t* audio_info_label = nullptr;
lv_obj_t* artwork_image = nullptr;
lv_obj_t* artwork_placeholder = nullptr;
media::ArtworkFrame* shown_artwork_frame = nullptr;
const lv_image_dsc_t* shown_artwork_fallback = nullptr;
app::ui_contract::MediaSource artwork_source =
    app::ui_contract::MediaSource::Web;
lv_image_dsc_t artwork_descriptors[2]{};
uint8_t artwork_descriptor_index = 0;
lv_obj_t* artwork_detail_overlay = nullptr;
lv_obj_t* artwork_detail_image = nullptr;
lv_obj_t* artwork_detail_station = nullptr;
lv_obj_t* artwork_detail_artist = nullptr;
lv_obj_t* artwork_detail_title = nullptr;
lv_obj_t* artwork_detail_audio = nullptr;
lv_obj_t* artwork_detail_play_label = nullptr;
media::ArtworkFrame* shown_artwork_detail_frame = nullptr;
lv_image_dsc_t artwork_detail_descriptors[2]{};
uint8_t artwork_detail_descriptor_index = 0;
lv_obj_t* waveform_line = nullptr;
constexpr size_t kWaveformBarCount = 25;
uint8_t waveform_amplitudes[kWaveformBarCount]{};
uint32_t waveform_random_state = 0x6D2B79F5U;
bool waveform_playback_active = false;
bool waveform_tone_active = false;
bool waveform_signal_visible = false;
uint8_t waveform_silence_ticks = 0;
lv_anim_t metadata_scroll_animation{};
lv_anim_t weather_date_scroll_animation{};
lv_obj_t* telemetry_row = nullptr;
lv_obj_t* progress_row = nullptr;
lv_obj_t* progress_slider = nullptr;
lv_obj_t* progress_label = nullptr;
lv_obj_t* play_label = nullptr;
lv_obj_t* tone_label = nullptr;
lv_obj_t* clock_label = nullptr;
lv_obj_t* screensaver_overlay = nullptr;
lv_obj_t* station_manager_overlay = nullptr;
uint32_t manager_overlay_session = 0;
bool manager_flush_failed = false;
bool manager_frame_submitted = false;
lv_obj_t* firmware_update_overlay = nullptr;
lv_obj_t* language_install_overlay = nullptr;
lv_obj_t* power_notice_overlay = nullptr;
lv_obj_t* power_notice_label = nullptr;
bool power_notice_active = false;
lv_obj_t* screensaver_safe_area = nullptr;
lv_obj_t* screensaver_clock_group = nullptr;
lv_obj_t* screensaver_clock = nullptr;
lv_obj_t* screensaver_period = nullptr;
lv_obj_t* weather_status_label = nullptr;
lv_obj_t* weather_configure_button = nullptr;
lv_obj_t* weather_data_container = nullptr;
lv_obj_t* weather_location_label = nullptr;
lv_obj_t* weather_current_icon_label = nullptr;
lv_obj_t* weather_current_temperature_label = nullptr;
lv_obj_t* weather_current_condition_label = nullptr;
lv_obj_t* weather_current_feels_label = nullptr;
lv_obj_t* weather_current_humidity_label = nullptr;
lv_obj_t* weather_current_wind_label = nullptr;
lv_obj_t* weather_current_pressure_label = nullptr;
lv_obj_t* weather_current_date_label = nullptr;
lv_obj_t* weather_updated_label = nullptr;
lv_obj_t* weather_forecast_date_labels[4]{};
lv_obj_t* weather_forecast_icon_labels[4]{};
lv_obj_t* weather_forecast_temperature_labels[4]{};
lv_obj_t* weather_forecast_humidity_labels[4]{};
lv_obj_t* wifi_signal_icon = nullptr;
lv_obj_t* bluetooth_icon_label = nullptr;
lv_obj_t* battery_source_label = nullptr;
lv_obj_t* battery_icon_label = nullptr;
lv_obj_t* battery_percent_label = nullptr;
lv_obj_t* battery_button = nullptr;
lv_obj_t* battery_details_label = nullptr;
lv_obj_t* wifi_details_label = nullptr;
lv_obj_t* bluetooth_details_label = nullptr;
lv_obj_t* bluetooth_trim_slider = nullptr;
lv_obj_t* bluetooth_trim_value = nullptr;
lv_obj_t* bluetooth_settings_overlay = nullptr;
lv_obj_t* bluetooth_settings_connection = nullptr;
lv_obj_t* bluetooth_settings_status = nullptr;
lv_obj_t* bluetooth_alias_label = nullptr;
lv_obj_t* bluetooth_alias_input = nullptr;
lv_obj_t* bluetooth_discoverable_label = nullptr;
lv_obj_t* bluetooth_discoverable_switch = nullptr;
lv_obj_t* bluetooth_refresh_button = nullptr;
lv_obj_t* bluetooth_scan_button = nullptr;
lv_obj_t* bluetooth_paired_heading = nullptr;
lv_obj_t* bluetooth_paired_list = nullptr;
lv_obj_t* bluetooth_no_paired_label = nullptr;
lv_obj_t* bluetooth_keyboard = nullptr;
lv_obj_t* bluetooth_pair_rows[kBluetoothPairedDeviceLimit]{};
lv_obj_t* bluetooth_pair_labels[kBluetoothPairedDeviceLimit]{};
lv_obj_t* bluetooth_pair_connect_buttons[kBluetoothPairedDeviceLimit]{};
lv_obj_t* bluetooth_pair_connect_labels[kBluetoothPairedDeviceLimit]{};
lv_obj_t* bluetooth_forget_buttons[kBluetoothPairedDeviceLimit]{};
lv_obj_t* bluetooth_scan_rows[kBluetoothScanDeviceLimit]{};
lv_obj_t* bluetooth_scan_labels[kBluetoothScanDeviceLimit]{};
lv_obj_t* bluetooth_scan_connect_buttons[kBluetoothScanDeviceLimit]{};
lv_obj_t* output_option_buttons[static_cast<size_t>(
    app::ui_contract::AudioOutput::Count)]{};
lv_obj_t* volume_slider = nullptr;
lv_obj_t* mute_button = nullptr;
lv_obj_t* mute_label = nullptr;

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
lv_obj_t* g_oled_ch_label = nullptr;
lv_obj_t* g_oled_src_badge_label = nullptr;
lv_obj_t* g_oled_vol_box = nullptr;
lv_obj_t* g_oled_buf_box = nullptr;
lv_obj_t* g_oled_fmt_box = nullptr;
lv_obj_t* g_oled_src_box = nullptr;
lv_obj_t* g_oled_title_box = nullptr;
void oled_update_fft_bars(uint8_t level);
void oled_reset_meters();
uint8_t g_fft_bars[16]{};
uint8_t g_fft_peaks[16]{};
uint8_t g_fft_hold[16]{};
#endif
lv_obj_t* vu_meter_panel = nullptr;
void vu_meter_draw_cb(lv_event_t* event);
uint8_t vu_levels[2]{}, vu_peaks[2]{}, vu_hold[2]{};
#include <meter_state.inc>

void update_stereo_meter(uint8_t left, uint8_t right, bool reset = false) {
    if (!vu_meter_panel) return;
    const uint8_t samples[]{left, right};
    bool changed = false;
    for (unsigned ch = 0; ch < 2; ++ch) {
        const auto level = static_cast<uint8_t>(samples[ch] * 100U / 255);
        const auto old_peak = vu_peaks[ch];
        changed |= level != vu_levels[ch];
        vu_levels[ch] = level;
        if (reset || level >= old_peak) {
            vu_peaks[ch] = level;
            vu_hold[ch] = reset ? 0 : 8;
        } else if (vu_hold[ch]) --vu_hold[ch];
        else vu_peaks[ch] = std::max<int>(level, old_peak - 2);
        changed |= old_peak != vu_peaks[ch];
    }
    if (changed) lv_obj_invalidate(vu_meter_panel);
}

lv_obj_t* shuffle_button = nullptr;
lv_obj_t* repeat_button = nullptr;
lv_obj_t* repeat_label = nullptr;
lv_obj_t* favorite_button = nullptr;
lv_obj_t* favorite_icon_label = nullptr;
lv_obj_t* playlist_status_label = nullptr;
lv_obj_t* playlist_all_tab = nullptr;
lv_obj_t* playlist_favorites_tab = nullptr;
lv_obj_t* playlist_all_tab_label = nullptr;
lv_obj_t* playlist_favorites_tab_label = nullptr;
lv_obj_t* playlist_list = nullptr;
lv_obj_t* playlist_scroll_spacer = nullptr;
lv_obj_t* playlist_favorites_placeholder = nullptr;

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
constexpr int32_t kPlaylistRowHeight = 14;
constexpr int32_t kPlaylistRowPitch = 15;
#else
constexpr int32_t kPlaylistRowHeight = 30;
constexpr int32_t kPlaylistRowPitch = 33;
#endif


constexpr int32_t kPlaylistRowInset = 2;
constexpr size_t kPlaylistNameCapacity = 256;
constexpr size_t kFavoriteGridColumns = kSmallLandscape ? 3 : 4;
constexpr int32_t kFavoriteTileHeight = kSmallLandscape ? 62 :
    (kCompactLandscape ? 72 : 86);
constexpr int32_t kFavoriteGridRowPitch = kSmallLandscape ? 66 :
    (kCompactLandscape ? 76 : 90);
constexpr int32_t kFavoriteLogoDimension = kSmallLandscape ? 54 :
    (kCompactLandscape ? 64 : 80);
constexpr size_t kFavoriteArtworkCacheEntries = 12;
struct FavoriteArtworkCacheEntry {
    bool resolved = false;
    app::ui_contract::MediaSource source =
        app::ui_contract::MediaSource::Web;
    uint16_t source_index = 0;
    media::ArtworkFrame* frame = nullptr;
    lv_image_dsc_t descriptor{};
    uint32_t last_used = 0;
};
std::array<FavoriteArtworkCacheEntry, kFavoriteArtworkCacheEntries>
    favorite_artwork_cache{};
media::StationArtworkService* station_artwork_service = nullptr;
uint32_t favorite_artwork_generation = 1;
uint32_t favorite_logo_map_revision = 0;
uint32_t favorite_artwork_cache_clock = 0;
bool favorite_artwork_request_pending = false;
uint8_t favorite_artwork_pending_item = 0;
uint32_t favorite_artwork_request_started_ms = 0;
lv_obj_t* source_option_buttons[static_cast<size_t>(
    app::ui_contract::MediaSource::Count)]{};
lv_obj_t* language_dropdowns[3]{};
size_t language_dropdown_count = 0;
lv_obj_t* settings_overlay = nullptr;
lv_obj_t* settings_theme_switch = nullptr;
lv_obj_t* settings_display_theme_label = nullptr;
lv_obj_t* settings_automatic_theme_switch = nullptr;
lv_obj_t* settings_display_automatic_theme_label = nullptr;
lv_obj_t* settings_automatic_brightness_switch = nullptr;
lv_obj_t* settings_display_automatic_brightness_label = nullptr;
lv_obj_t* settings_display_brightness_label = nullptr;
lv_obj_t* settings_display_brightness_slider = nullptr;
lv_obj_t* settings_display_brightness_value = nullptr;
lv_obj_t* settings_display_reduced_brightness_label = nullptr;
lv_obj_t* settings_display_reduced_brightness_slider = nullptr;
lv_obj_t* settings_display_reduced_brightness_value = nullptr;
lv_obj_t* settings_display_dim_label = nullptr;
lv_obj_t* settings_display_dim_dropdown = nullptr;
lv_obj_t* settings_display_screensaver_label = nullptr;
lv_obj_t* settings_display_screensaver_dropdown = nullptr;
lv_obj_t* settings_clock_ntp_label = nullptr;
lv_obj_t* settings_clock_ntp_input = nullptr;
lv_obj_t* settings_clock_region_label = nullptr;
lv_obj_t* settings_clock_zone_label = nullptr;
lv_obj_t* settings_clock_region_dropdown = nullptr;
lv_obj_t* settings_clock_zone_dropdown = nullptr;
lv_obj_t* settings_clock_format_label = nullptr;
lv_obj_t* settings_clock_format_dropdown = nullptr;
lv_obj_t* settings_clock_dst_label = nullptr;
lv_obj_t* settings_clock_keyboard = nullptr;
lv_obj_t* settings_led_enabled_label = nullptr;
lv_obj_t* settings_led_enabled_switch = nullptr;
lv_obj_t* settings_led_effect_label = nullptr;
lv_obj_t* settings_led_effect_dropdown = nullptr;
lv_obj_t* settings_led_brightness_label = nullptr;
lv_obj_t* settings_led_brightness_slider = nullptr;
lv_obj_t* settings_led_brightness_value = nullptr;
lv_obj_t* settings_led_count_label = nullptr;
lv_obj_t* settings_led_count_slider = nullptr;
lv_obj_t* settings_led_count_value = nullptr;
lv_obj_t* settings_led_screensaver_label = nullptr;
lv_obj_t* settings_led_screensaver_switch = nullptr;
lv_obj_t* equalizer_preset_dropdown = nullptr;
lv_obj_t* equalizer_sliders[app::kEqualizerBandCount]{};
lv_obj_t* equalizer_value_labels[app::kEqualizerBandCount]{};
app::EqualizerSettings equalizer_settings{};
bool equalizer_controls_updating = false;
std::array<app::AlarmConfig, app::kAlarmCount> alarm_profiles{};
uint8_t selected_alarm_index = 0;
lv_obj_t* alarm_slot_buttons[app::kAlarmCount]{};
lv_obj_t* alarm_slot_labels[app::kAlarmCount]{};
lv_obj_t* alarm_enabled_switch = nullptr;
lv_obj_t* alarm_hour_dropdown = nullptr;
lv_obj_t* alarm_minute_dropdown = nullptr;
lv_obj_t* alarm_day_buttons[7]{};
lv_obj_t* alarm_source_dropdown = nullptr;
lv_obj_t* alarm_volume_slider = nullptr;
lv_obj_t* alarm_volume_value = nullptr;
lv_obj_t* alarm_fade_dropdown = nullptr;
lv_obj_t* alarm_snooze_dropdown = nullptr;
lv_obj_t* alarm_duration_dropdown = nullptr;
lv_obj_t* alarm_save_button = nullptr;
lv_obj_t* alarm_status_label = nullptr;
lv_obj_t* alarm_overlay_root = nullptr;
lv_obj_t* alarm_overlay_title = nullptr;
lv_obj_t* alarm_overlay_time = nullptr;
lv_obj_t* alarm_overlay_source = nullptr;
lv_obj_t* alarm_overlay_snooze = nullptr;
lv_obj_t* alarm_overlay_stop = nullptr;
bool alarm_active = false;
lv_obj_t* settings_pages[2]{};
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
struct SettingsBadge {
    lv_obj_t* object;
    uint32_t color;
};
SettingsBadge settings_badges[static_cast<size_t>(SettingsMenuId::Future) + 1]{};
#endif
lv_obj_t* settings_dots[2]{};
unsigned settings_page = 0;
lv_obj_t* settings_status_label = nullptr;
lv_obj_t* settings_menu_title = nullptr;
lv_obj_t* settings_menu_message = nullptr;
lv_obj_t* settings_menu_close = nullptr;
lv_obj_t* settings_menu_home = nullptr;
lv_obj_t* settings_menu_language_dropdown = nullptr;
lv_obj_t* settings_menu_card = nullptr;
lv_obj_t* settings_namedays_label = nullptr;
lv_obj_t* settings_namedays_switch = nullptr;
lv_obj_t* settings_namedays_status = nullptr;
lv_obj_t* settings_namedays_hint = nullptr;
lv_obj_t* settings_clock_tts_label = nullptr;
lv_obj_t* settings_clock_tts_switch = nullptr;
lv_obj_t* settings_clock_tts_interval_label = nullptr;
lv_obj_t* settings_clock_tts_interval_dropdown = nullptr;
lv_obj_t* settings_clock_tts_quiet_label = nullptr;
lv_obj_t* settings_clock_tts_quiet_switch = nullptr;
lv_obj_t* settings_clock_tts_from_label = nullptr;
lv_obj_t* settings_clock_tts_from_dropdown = nullptr;
lv_obj_t* settings_clock_tts_to_label = nullptr;
lv_obj_t* settings_clock_tts_to_dropdown = nullptr;
lv_obj_t* settings_clock_tts_test = nullptr;
lv_obj_t* settings_clock_tts_test_label = nullptr;
lv_obj_t* settings_diagnostics_about = nullptr;
lv_obj_t* settings_diagnostics_firmware = nullptr;
lv_obj_t* settings_diagnostics_build = nullptr;
lv_obj_t* settings_diagnostics_chip = nullptr;
lv_obj_t* settings_diagnostics_memory = nullptr;
lv_obj_t* settings_diagnostics_temperature = nullptr;
lv_obj_t* settings_restart = nullptr;
temperature_sensor_handle_t diagnostics_temperature_sensor = nullptr;
bool diagnostics_temperature_ready = false;
int64_t diagnostics_next_refresh_us = 0;
lv_obj_t* settings_weather_input = nullptr;
lv_obj_t* settings_weather_units_label = nullptr;
lv_obj_t* settings_weather_units = nullptr;
lv_obj_t* settings_weather_country_label = nullptr;
lv_obj_t* settings_weather_country = nullptr;
lv_obj_t* settings_weather_clear = nullptr;
lv_obj_t* settings_weather_save = nullptr;
lv_obj_t* settings_weather_status = nullptr;
lv_obj_t* settings_weather_provider = nullptr;
lv_obj_t* settings_weather_keyboard = nullptr;
lv_obj_t* settings_network_status = nullptr;
lv_obj_t* settings_network_list = nullptr;
lv_obj_t* settings_network_empty_label = nullptr;
lv_obj_t* settings_network_rows[8]{};
lv_obj_t* settings_network_labels[8]{};
lv_obj_t* settings_network_forget_buttons[8]{};
char settings_network_ssids[8][33]{};
uint32_t settings_network_revision = UINT32_MAX;
lv_obj_t* settings_dlna_status = nullptr;
lv_obj_t* settings_dlna_scan = nullptr;
lv_obj_t* settings_dlna_list = nullptr;
lv_obj_t* settings_dlna_open = nullptr;
lv_obj_t* settings_dlna_hint = nullptr;
lv_obj_t* settings_dlna_rows[net::DlnaService::kMaximumServers]{};
lv_obj_t* settings_dlna_labels[net::DlnaService::kMaximumServers]{};
uint32_t settings_dlna_revision = UINT32_MAX;
net::DlnaService* dlna_service = nullptr;
SettingsMenuId active_settings_menu = SettingsMenuId::Language;
app::ui_contract::WeatherState shown_weather{};
app::TextId shown_weather_status_id = app::TextId::None;
lv_display_t* ui_display = nullptr;
lv_indev_t* encoder_input = nullptr;
bool encoder_navigation_mode = false;
bool player_encoder_navigation = false;
lv_obj_t* settings_button = nullptr;
bool encoder_playlist_list_mode = false;
bool encoder_mode_toggle_pending = false;
bool encoder_select_pending = false;
bool encoder_playlist_pending = false;
int32_t encoder_playlist_delta_pending = 0;
bool standby_active = false;
bool standby_wake_requested = false;
DisplayIdleStage display_idle_stage = DisplayIdleStage::Active;
uint8_t display_brightness_percent = 100;
uint8_t display_dim_percent = 20;
uint16_t display_dim_timeout_seconds = 0;
uint16_t screensaver_timeout_seconds = 0;
bool screensaver_idle_only = false;
bool screensaver_move = true;
uint8_t screensaver_font = 0;

void apply_screensaver_font() {
    if (!screensaver_clock) return;
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    const lv_font_t* choices[] = {&fusionbeat_font_latin_28, &fb_digital_36, &fb_flip_36};
#else
    const lv_font_t* choices[] = {
        kSmallLandscape ? &lv_font_montserrat_48 : &fusionbeat_clock_96,
        kSmallLandscape ? &fb_digital_52 : &fb_digital_88,
        kSmallLandscape ? &fb_flip_52 : &fb_flip_88};
#endif
    lv_obj_set_style_text_font(screensaver_clock,
        choices[screensaver_font < std::size(choices) ? screensaver_font : 0], 0);
}

int64_t last_playback_us = 0;
bool display_rotation_180 = false;
bool display_inverted = board::kLcdInvertColors;

bool effective_display_rotation_180() {
    return display_rotation_180 != board::kNativeDisplayRotation180;
}
app::LedStripSettings led_strip_settings{};
uint8_t current_backlight_percent = 100;
bool backlight_fade_active = false;
uint8_t backlight_fade_from = 100;
uint8_t backlight_fade_to = 100;
int64_t backlight_fade_started_us = 0;
int64_t backlight_fade_duration_us = 0;
int64_t last_display_activity_us = 0;
int64_t remote_wake_guard_until_us = 0;
int64_t screensaver_next_move_us = 0;
uint8_t screensaver_position = 0;
lv_group_t* player_focus_group = nullptr;
lv_group_t* settings_focus_group = nullptr;
std::array<lv_group_t*, app::ui_contract::index(app::ui_contract::PageId::Count)>
    page_focus_groups{};
std::array<lv_group_t*, app::ui_contract::index(app::ui_contract::OverlayId::Count)>
    overlay_focus_groups{};
lv_group_t* wifi_scan_focus_group = nullptr;
lv_group_t* wifi_password_focus_group = nullptr;
ui::skin::Adapter skin_adapter{};
// Transitional alias for the existing render paths.  Imported skins never
// access this table directly; they use Adapter::bind*() through BuildContext.
ui::skin::Bindings& skin_bindings = skin_adapter.bindings();
app::ui_contract::Capabilities ui_capabilities{
    .sd = board::kHasSd,
    .dlna = true,
    .bluetooth = board::kHasBluetooth,
    .battery = board::kHasBattery,
    .touch = board::kHasTouch,
};
app::ui_contract::PageId active_page = app::ui_contract::PageId::Player;
app::ui_contract::OverlayId active_overlay = app::ui_contract::OverlayId::Count;
// The player remains a dedicated full-screen container, but it is no longer
// translated during playlist navigation.  Moving an entire 480x320 surface
// every animation frame is visibly expensive on SPI panels (especially the
// RGB666 ILI9488), so Playlist is shown as an ordinary foreground page.
lv_obj_t* player_sheet = nullptr;
std::array<app::ui_contract::PageId, 8> page_history{};
size_t page_history_depth = 0;
constexpr size_t kColorRoleCount = static_cast<size_t>(ColorRole::Count);
constexpr size_t kStylePropertyCount = static_cast<size_t>(StyleProperty::Count);
std::array<std::array<lv_style_t, kColorRoleCount>, kStylePropertyCount>
    theme_styles{};
bool theme_styles_initialized = false;
size_t theme_binding_count = 0;
const app::LocalizationRegistry* language_registry = nullptr;
const app::NamedayRegistry* nameday_registry = nullptr;
bool namedays_available = false;
bool namedays_enabled = false;
char namedays_name[app::kNamedayNameCapacity]{};
app::ClockTtsSettings clock_tts_settings{};
bool clock_tts_active = false;
bool clock_tts_controls_updating = false;
const media::PlaylistNameIndex* web_playlist_names = nullptr;
const media::PlaylistNameIndex* sd_playlist_names = nullptr;
const media::FavoriteIndex* favorite_index = nullptr;
net::SavedWifi* wifi_manager = nullptr;
lv_obj_t* boot_overlay = nullptr;
lv_obj_t* boot_logo = nullptr;
lv_obj_t* boot_spinner = nullptr;
lv_obj_t* boot_status_label = nullptr;
lv_image_dsc_t boot_logo_descriptor{};
uint8_t* boot_logo_alternate = nullptr;
lv_obj_t* wifi_overlay = nullptr;
lv_obj_t* wifi_password_screen = nullptr;
lv_obj_t* wifi_ap_label = nullptr;
lv_obj_t* wifi_ap_key_label = nullptr;
lv_obj_t* wifi_status_label = nullptr;
lv_obj_t* wifi_password_status_label = nullptr;
lv_obj_t* wifi_list = nullptr;
lv_obj_t* wifi_manual_button = nullptr;
lv_obj_t* wifi_name_input = nullptr;
lv_obj_t* wifi_selected_name_label = nullptr;
lv_obj_t* wifi_password_input = nullptr;
lv_obj_t* wifi_keyboard = nullptr;
// LVGL's stock symbol keyboard omits characters that are valid in Wi-Fi keys,
// including '^'. Keep the map and controls alive for the keyboard's lifetime.
const char* const wifi_special_keys[] = {
    "1", "2", "3", "4", "5", "6", "7", "8", "9", "0", LV_SYMBOL_BACKSPACE, "\n",
    "abc", "!", "\"", "#", "$", "%", "&", "'", "(", ")", "*", "+", ",", "\n",
    "-", ".", "/", ":", ";", "<", "=", ">", "?", "@", "[", "\\", "]", "\n",
    "^", "_", "`", "{", "|", "}", "~", LV_SYMBOL_LEFT, " ", LV_SYMBOL_RIGHT, LV_SYMBOL_OK, ""
};
constexpr lv_buttonmatrix_ctrl_t kWifiKey = static_cast<lv_buttonmatrix_ctrl_t>(1);
constexpr lv_buttonmatrix_ctrl_t kWifiFunctionKey =
    static_cast<lv_buttonmatrix_ctrl_t>(LV_KEYBOARD_CTRL_BUTTON_FLAGS | 2);
constexpr lv_buttonmatrix_ctrl_t kWifiSpaceKey = static_cast<lv_buttonmatrix_ctrl_t>(6);
const lv_buttonmatrix_ctrl_t wifi_special_ctrl[] = {
    kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey,
    kWifiKey, kWifiKey, kWifiFunctionKey,
    kWifiFunctionKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey,
    kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey,
    kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey,
    kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey,
    kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey, kWifiKey,
    kWifiFunctionKey, kWifiSpaceKey, kWifiFunctionKey, kWifiFunctionKey
};
static_assert(std::size(wifi_special_ctrl) == 48);
static_assert(std::size(wifi_special_keys) == std::size(wifi_special_ctrl) + 4);
char wifi_visible_names[12][33]{};
int16_t wifi_visible_rssi[12]{};
bool wifi_visible_secure[12]{};
bool wifi_visible_saved[12]{};
lv_obj_t* wifi_row_buttons[12]{};
lv_obj_t* wifi_row_labels[12]{};
lv_obj_t* wifi_scanning_label = nullptr;
uint32_t wifi_shown_revision = 0;
uint32_t wifi_list_revision = 0;
bool wifi_form_open = false;
bool wifi_setup_active = false;
// Wi-Fi join QR on the provisioning AP screen. The card is a sibling of
// wifi_list (not a child), so it never scrolls and never takes focus.
lv_obj_t* wifi_qr_card = nullptr;
lv_obj_t* wifi_qr_code = nullptr;
char wifi_qr_payload[128]{};
char wifi_selected_ssid[33]{};
app::TextId wifi_password_status_id = app::TextId::PasswordRequirements;
char wifi_password_status_detail[40]{};
app::LanguageIndex configured_language = app::kHungarianLanguage;
app::LanguageIndex current_language = app::kHungarianLanguage;
app::ThemeMode configured_theme = app::kDefaultTheme;
app::ThemeMode current_theme = app::kDefaultTheme;
bool automatic_theme_enabled = false;
bool automatic_brightness_enabled = false;
bool solar_period_valid = false;
bool solar_daytime = true;
int64_t next_day_night_check_us = 0;
char configured_ntp_server[64] = "pool.ntp.org";
char configured_time_zone[32] = "Europe/Budapest";
app::ui_contract::ClockFormat configured_clock_format =
    app::ui_contract::ClockFormat::LocaleDefault;
app::TextId state_text_id = app::TextId::Stopped;
char state_text_detail[96]{};
bool metadata_is_placeholder = true;
bool station_name_forced = false;
uint8_t shown_pcm_percent = 0;
uint8_t shown_volume_percent = app::kDefaultVolumePercent;
bool shown_muted = false;
app::ui_contract::MediaSource shown_media_source = app::ui_contract::MediaSource::Web;
app::ui_contract::AudioOutput shown_audio_output = net::kDefaultAudioOutput;
bool shown_shuffle = false;
app::ui_contract::RepeatMode shown_repeat = app::ui_contract::RepeatMode::Off;
uint16_t shown_station_number = 0;
uint16_t shown_station_total = 0;
net::DlnaSnapshot shown_dlna{};
net::DlnaEntrySummary dlna_entry_scratch{};
struct DlnaHistoryEntry {
    char object_id[net::dlna::kObjectIdCapacity]{};
    char context_title[96]{};
    uint32_t starting_index = 0;
    size_t cursor_index = 0;
};
constexpr size_t kDlnaHistoryCapacity = 12;
DlnaHistoryEntry* dlna_history = nullptr;
size_t dlna_history_depth = 0;
uint8_t dlna_history_server = UINT8_MAX;
char dlna_context_title[96] = "DLNA";
bool dlna_restore_cursor_pending = false;
size_t dlna_restore_cursor = 0;
bool playlist_center_selection_pending = false;
bool playlist_scroll_adjusting = false;
size_t playlist_cursor_index = 0;
bool applying_volume_event = false;
bool applying_progress_event = false;
bool progress_dragging = false;
bool shown_favorite = false;
bool playlist_favorites_selected = false;
// The second Playlist tab is Favorites for Web/SD and Browse for DLNA. DLNA
// playback queues remain a simple one-column virtual list, never a logo grid.
bool dlna_browse_selected = true;
bool touch_playlist_gesture_begin_pending = false;
bool touch_playlist_gesture_finish_pending = false;
bool touch_playlist_gesture_finish_open = false;
bool touch_playlist_gesture_active = false;
uint32_t shown_position_ms = 0;
uint32_t shown_duration_ms = 0;
bool shown_wifi_connected = false;
int16_t shown_wifi_rssi_dbm = 0;
uint8_t shown_wifi_level = 0;
char shown_wifi_ssid[33]{};
char shown_wifi_ip_address[16]{};
bool shown_bluetooth_available = board::kHasBluetooth;
bool shown_bluetooth_connected = false;
bool shown_bluetooth_source_relay_active = false;
app::Playback shown_bluetooth_playback = app::Playback::Stopped;
app::Playback shown_player_playback = app::Playback::Stopped;
uint32_t shown_bluetooth_sample_rate = 0;
uint8_t shown_bluetooth_bits = 0;
char shown_bluetooth_codec[16]{};
char shown_bluetooth_alias[48]{};
char shown_bluetooth_device[64]{};
char shown_bluetooth_address[13]{};
bool shown_bluetooth_rssi_available = false;
bool shown_bluetooth_battery_available = false;
int16_t shown_bluetooth_rssi_dbm = 0;
uint8_t shown_bluetooth_battery_percent = 0;
bool shown_battery_available = false;
uint8_t shown_battery_percent = 0;
uint16_t shown_battery_voltage_mv = 0;
bool shown_battery_charging = false;
bool shown_battery_vbus_present = false;
bool battery_showing_bluetooth = false;
uint32_t battery_next_rotation_ms = 0;
bool shown_bluetooth_settings_ready = false;
bool shown_bluetooth_settings_busy = false;
bool shown_bluetooth_settings_last_ok = true;
bool shown_bluetooth_discoverable = false;
app::BluetoothRole shown_bluetooth_role = app::BluetoothRole::Unknown;
bool shown_bluetooth_role_transitioning = false;
bool applying_bluetooth_switch = false;
bool shown_bluetooth_scanning = false;
uint8_t shown_bluetooth_paired_count = 0;
struct BluetoothPairedView {
    bool connected = false;
    char address[13]{};
    char name[64]{};
};
BluetoothPairedView shown_bluetooth_paired[kBluetoothPairedDeviceLimit]{};
uint8_t shown_bluetooth_scan_count = 0;
struct BluetoothScanView {
    int16_t rssi_dbm = -127;
    char address[13]{};
    char name[64]{};
};
BluetoothScanView shown_bluetooth_scanned[kBluetoothScanDeviceLimit]{};
uint32_t active_generation = 0;
uint32_t flush_count = 0;
uint64_t flush_total_us = 0;
uint64_t flush_total_bytes = 0;
uint32_t flush_max_us = 0;
int64_t flush_started_us = 0;
size_t pending_flush_bytes = 0;
bool panel_flush_pending = false;
uint32_t frame_count = 0;
uint64_t frame_total_us = 0;
uint32_t frame_max_us = 0;
int64_t frame_started_us = 0;
uint32_t render_count = 0;
uint64_t render_total_us = 0;
uint32_t render_max_us = 0;
uint16_t display_draw_lines = 0;
int64_t metrics_window_started_us = 0;

void show_page(app::ui_contract::PageId page, bool remember = true);
void show_overlay(app::ui_contract::OverlayId overlay);
void close_overlays();
void dispatch_action(app::ui_contract::ActionId action);
void dispatch_remote_action(app::RemoteAction action);
void restore_encoder_focus_group();

lv_group_t* active_focus_group();

bool cancel_open_dropdowns() {
    auto* group = active_focus_group();
    if (!group) return false;
    bool cancelled = false;
    uint32_t key = LV_KEY_ESC;
    for (uint32_t i = 0; i < lv_group_get_obj_count(group); ++i) {
        auto* obj = lv_group_get_obj_by_index(group, i);
        if (lv_obj_check_type(obj, &lv_dropdown_class) && lv_dropdown_is_open(obj)) {
            lv_obj_send_event(obj, LV_EVENT_KEY, &key);
            cancelled = true;
        }
    }
    if (cancelled) lv_group_set_editing(group, false);
    return cancelled;
}

lv_group_t* active_focus_group();
void activate_encoder_selection();

lv_obj_t* focused_encoder_editor() {
    lv_group_t* group = active_focus_group();
    lv_obj_t* obj = group ? lv_group_get_focused(group) : nullptr;
    if (!obj || !lv_obj_is_visible(obj)) return nullptr;
    if (lv_obj_check_type(obj, &lv_dropdown_class) && lv_dropdown_is_open(obj)) return obj;
    if (lv_obj_check_type(obj, &lv_keyboard_class) && lv_group_get_editing(group)) return obj;
    return nullptr;
}

void turn_encoder_editor(lv_obj_t* editor, int delta) {
    auto* group = lv_obj_get_group(editor);
    for (int i = 0; i < std::abs(delta); ++i)
        lv_group_send_data(group, delta > 0 ? LV_KEY_RIGHT : LV_KEY_LEFT);
}

void leave_keyboard(lv_obj_t* keyboard) {
    auto* group = lv_obj_get_group(keyboard);
    if (!group || lv_group_get_focused(group) != keyboard) return;
    lv_group_set_editing(group, false);
    auto* field = lv_keyboard_get_textarea(keyboard);
    if (field && lv_obj_is_visible(field) && lv_obj_get_group(field) == group)
        lv_group_focus_obj(field);
}
void wifi_back_cb(lv_event_t* event);
void refresh_playlist_layout(bool center_selection);
void playlist_draw_cb(lv_event_t* event);
void playlist_click_cb(lv_event_t* event);
void schedule_favorite_artwork();
void clear_favorite_artwork_cache();
bool activate_playlist_index(size_t index);
void move_playlist_cursor(int32_t delta);
void set_encoder_playlist_list_mode(bool enabled, bool reset_cursor = false);
void handle_encoder_mode_toggle();
void render_queue_mode();
void render_progress();
void render_favorite();
const char* translated(app::TextId id);
void set_settings_status(app::TextId id);
void set_translated_label(lv_obj_t* label, app::TextId id);
void bluetooth_alias_keyboard_hide();
void bluetooth_alias_save_cb(lv_event_t* event);
void render_waveform(uint8_t level);
void render_header_battery(bool sources_changed = false);
void render_weather();
void render_weather_settings();
void weather_keyboard_hide();
void update_waveform_playback_state();
void waveform_draw_cb(lv_event_t* event);
void select_playlist_tab(bool favorites);
void open_settings_menu(SettingsMenuId menu);
void refresh_alarm_editor();
void refresh_alarm_language();
void render_network_settings(const net::WifiSnapshot& wifi);
void refresh_display_settings_controls();
void refresh_display_dim_dependency();
void apply_theme(app::ThemeMode mode);
void update_day_night_automation(bool force = false);
void refresh_led_strip_settings_controls();
void refresh_equalizer_controls();
void update_equalizer_preset_options();
uint32_t theme_color(ColorRole role);
bool handle_display_activity(int64_t now_us);
void update_display_idle(int64_t now_us);

void ui_build_yield() {
    // Building a complete generated-style skin can take several seconds on an
    // S3.  The UI task has higher priority than IDLE0, so explicitly block for
    // one tick between construction batches and keep the task watchdog honest.
    vTaskDelay(1);
}

void log_ui_memory(const char* stage) {
    lv_mem_monitor_t memory{};
    lv_mem_monitor(&memory);
    ESP_LOGI(kTag,
             "UI memory after %s: external free=%u largest=%u used=%u%% frag=%u%%; "
             "internal free=%u largest=%u",
             stage,
             static_cast<unsigned>(memory.free_size),
             static_cast<unsigned>(memory.free_biggest_size),
             static_cast<unsigned>(memory.used_pct),
             static_cast<unsigned>(memory.frag_pct),
             static_cast<unsigned>(heap_caps_get_free_size(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
}

bool allocate_display_buffers(uint8_t*& first, uint8_t*& second,
                              size_t& bytes_per_buffer, uint16_t& selected_lines) {
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
    constexpr int kMinimumDrawLines = 4;
#else
    constexpr int kMinimumDrawLines = 10;
#endif
    first = nullptr;
    second = nullptr;
    bytes_per_buffer = 0;
    selected_lines = 0;

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    (void)kMinimumDrawLines;
    // Synchronous conversion copies the pixels before returning to LVGL.
    bytes_per_buffer = static_cast<size_t>(board::kWidth) * board::kDrawLines * 2;
    selected_lines = board::kDrawLines;
    first = static_cast<uint8_t*>(heap_caps_malloc(bytes_per_buffer, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    return first != nullptr;
#else
#if defined(FUSIONBEAT_DISPLAY_AXS15231B)
    // queueFlush copies pixels into the rotated framebuffer before returning.
    // Only the two panel transfer stripes need DMA memory. Keep SRAM for TLS.
    constexpr uint32_t draw_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    ESP_LOGI(kTag, "AXS LVGL storage: PSRAM");
#elif defined(FUSIONBEAT_DISPLAY_ILI9488)
    // The SPI driver converts RGB565 into its own internal RGB666 DMA stripe.
    // LVGL only needs CPU-accessible storage for the two source buffers.
    constexpr uint32_t draw_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    ESP_LOGI(kTag, "ILI9488 LVGL storage: PSRAM");
#else
    constexpr uint32_t draw_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA;
#endif
    // Separate allocations avoid requiring one large contiguous block.
    for (int lines = board::kDrawLines;;) {
        const size_t bytes = static_cast<size_t>(board::kWidth) * lines * 2;
        first = static_cast<uint8_t*>(heap_caps_malloc(
            bytes, draw_caps));
        second = first ? static_cast<uint8_t*>(heap_caps_malloc(
            bytes, draw_caps)) : nullptr;
        if (first && second) {
            bytes_per_buffer = bytes;
            selected_lines = static_cast<uint16_t>(lines);
            return true;
        }
        if (first) heap_caps_free(first);
        if (second) heap_caps_free(second);
        first = nullptr;
        second = nullptr;
        if (lines == kMinimumDrawLines) break;
        lines = std::max(kMinimumDrawLines, lines - 2);
    }
    return false;
#endif
}

uint32_t tick_ms() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}

void set_backlight_percent(uint8_t percent) {
    percent = std::min<uint8_t>(percent, 100);
    if (current_backlight_percent == percent) return;
    const esp_err_t result = panel.setBrightness(percent);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "backlight brightness %u%% failed: %s",
                 static_cast<unsigned>(percent), esp_err_to_name(result));
        return;
    }
    current_backlight_percent = percent;
    hal::setCurrentDisplayBrightness(percent);
}

void begin_backlight_fade(uint8_t target, int64_t duration_us, int64_t now_us) {
    target = std::min<uint8_t>(target, 100);
    if (backlight_fade_active && backlight_fade_to == target) return;
    if (current_backlight_percent == target || duration_us <= 0) {
        backlight_fade_active = false;
        set_backlight_percent(target);
        return;
    }
    backlight_fade_from = current_backlight_percent;
    backlight_fade_to = target;
    backlight_fade_started_us = now_us;
    backlight_fade_duration_us = duration_us;
    backlight_fade_active = true;
}

uint8_t active_backlight_target() {
    if (automatic_brightness_enabled && solar_period_valid &&
        !solar_daytime) {
        return display_dim_percent;
    }
    return display_brightness_percent;
}

void update_backlight_fade(int64_t now_us) {
    if (!backlight_fade_active || standby_active) return;
    const int64_t elapsed = now_us - backlight_fade_started_us;
    if (elapsed >= backlight_fade_duration_us) {
        backlight_fade_active = false;
        set_backlight_percent(backlight_fade_to);
        return;
    }
    if (elapsed < 0 || backlight_fade_duration_us <= 0) return;
    const int32_t delta = static_cast<int32_t>(backlight_fade_to) -
                          static_cast<int32_t>(backlight_fade_from);
    const int32_t value = static_cast<int32_t>(backlight_fade_from) +
        static_cast<int32_t>(static_cast<int64_t>(delta) * elapsed /
                             backlight_fade_duration_us);
    set_backlight_percent(static_cast<uint8_t>(
        std::clamp<int32_t>(value, 0, 100)));
}

bool visual_polarity_inverted() {
    // Some panels (the reference ST7796) require the visible palette to be
    // reversed while hardware INVON is active. Other panels (ILI9488) use
    // INVON only as their correct electrical color mode, without reversing
    // the logical light/dark theme or software image colors.
    return display_inverted && board::kThemePolarityInverted;
}

lv_color_t screensaver_background_color() {
    // INVON is required by this ST7796 panel, but it reverses the visible
    // polarity. Theme colors compensate through theme_color(); the
    // theme-independent screen saver needs the same compensation here.
    return visual_polarity_inverted() ? lv_color_white() : lv_color_black();
}

lv_color_t screensaver_foreground_color() {
    return visual_polarity_inverted() ? lv_color_black() : lv_color_white();
}

void enforce_screensaver_palette() {
    // Keep the screen saver independent from every LVGL/theme state.  This is
    // intentionally repeated when it is shown and after a theme change: local
    // style precedence must never turn the low-light screen saver white.
    if (screensaver_overlay) {
        lv_obj_set_style_bg_color(screensaver_overlay,
                                  screensaver_background_color(), 0);
        lv_obj_set_style_bg_opa(screensaver_overlay, LV_OPA_COVER, 0);
        lv_obj_set_style_opa(screensaver_overlay, LV_OPA_COVER, 0);
    }
    if (screensaver_safe_area) {
        // The outer overlay owns the solid black fill.  Keeping the clipping
        // area transparent avoids creating a second RGB layer.
        lv_obj_set_style_bg_opa(screensaver_safe_area, LV_OPA_TRANSP, 0);
        lv_obj_set_style_opa(screensaver_safe_area, LV_OPA_COVER, 0);
    }
    if (screensaver_clock_group) {
        lv_obj_set_style_bg_opa(screensaver_clock_group, LV_OPA_TRANSP, 0);
    }
    if (screensaver_clock) {
        lv_obj_set_style_bg_opa(screensaver_clock, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(screensaver_clock,
                                    screensaver_foreground_color(), 0);
        lv_obj_set_style_text_opa(screensaver_clock, LV_OPA_COVER, 0);
    }
    if (screensaver_period) {
        lv_obj_set_style_bg_opa(screensaver_period, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(screensaver_period,
                                    screensaver_foreground_color(), 0);
        lv_obj_set_style_text_opa(screensaver_period, LV_OPA_COVER, 0);
    }
}

void set_screensaver_clock_text(const char* text) {
    if (!screensaver_clock || !screensaver_period || !text) return;
    const size_t length = std::strlen(text);
    const bool has_period = length >= 3 && text[length - 3] == ' ' &&
        ((text[length - 2] == 'A' || text[length - 2] == 'P') &&
         text[length - 1] == 'M');
    if (!has_period) {
        lv_label_set_text(screensaver_clock, text);
        lv_obj_set_hidden(screensaver_period, true);
        return;
    }

    char time_text[16]{};
    const size_t time_length = std::min(length - 3, sizeof(time_text) - 1);
    std::memcpy(time_text, text, time_length);
    lv_label_set_text(screensaver_clock, time_text);
    lv_label_set_text(screensaver_period, text + length - 2);
    lv_obj_set_hidden(screensaver_period, false);
}

void move_screensaver_clock(int64_t now_us) {
    if (!screensaver_move || !screensaver_clock_group ||
        display_idle_stage != DisplayIdleStage::Screensaver ||
        now_us < screensaver_next_move_us) return;
    // Keep the entire clock group inside the safe area, including on 64px OLED.
    const int travel = std::clamp<int>((lv_obj_get_height(screensaver_safe_area) -
        lv_obj_get_height(screensaver_clock_group)) / 2, 0, 80);
    constexpr int steps[] = {0, -2, -1, 1, 2};
    screensaver_position = static_cast<uint8_t>(
        (screensaver_position + 1) % std::size(steps));
    lv_obj_align(screensaver_clock_group, LV_ALIGN_CENTER, 0,
                 steps[screensaver_position] * travel / 2);
    screensaver_next_move_us = now_us + 15 * 1000000LL;
}

void set_screensaver_visible(bool visible, int64_t now_us) {
    if (!screensaver_overlay) return;
    app::Command command{};
    command.kind = app::CommandKind::SetScreensaverActive;
    command.enabled = visible;
    app::post_command(command);
    if (visible) {
        apply_screensaver_font();
        enforce_screensaver_palette();
        screensaver_position = 0;
        lv_obj_center(screensaver_clock_group);
        lv_obj_set_hidden(screensaver_overlay, false);
        lv_obj_move_foreground(screensaver_overlay);
        screensaver_next_move_us = now_us + 15 * 1000000LL;
    } else {
        lv_obj_set_hidden(screensaver_overlay, true);
    }
}

bool handle_display_activity(int64_t now_us) {
    last_display_activity_us = now_us;
    if (display_idle_stage == DisplayIdleStage::Active) return false;
    const DisplayIdleStage previous = display_idle_stage;
    if (previous == DisplayIdleStage::Screensaver) {
        set_screensaver_visible(false, now_us);
    }
    display_idle_stage = DisplayIdleStage::Active;
    begin_backlight_fade(active_backlight_target(), 350000, now_us);
    ESP_LOGI(kTag, "display wake from %s; first input consumed",
             previous == DisplayIdleStage::Screensaver ? "screensaver" : "dimmed");
    return true;
}

void update_display_idle(int64_t now_us) {
    update_backlight_fade(now_us);
    if (standby_active || !last_display_activity_us) return;
    const int64_t idle_us = now_us - last_display_activity_us;
    const bool playing = shown_player_playback == app::Playback::Playing ||
        (shown_media_source == app::ui_contract::MediaSource::Bluetooth &&
         shown_bluetooth_role == app::BluetoothRole::Sink &&
         shown_bluetooth_playback == app::Playback::Playing);
    if (playing) last_playback_us = now_us;
    if (screensaver_idle_only && playing &&
        display_idle_stage == DisplayIdleStage::Screensaver) {
        handle_display_activity(now_us);
        return;
    }
    // Playback delays only the clock. Backlight dimming keeps its own timer.
    const int64_t saver_idle_us = screensaver_idle_only
        ? now_us - std::max(last_display_activity_us, last_playback_us) : idle_us;
    if (screensaver_timeout_seconds &&
        saver_idle_us >= static_cast<int64_t>(screensaver_timeout_seconds) * 1000000LL) {
        if (display_idle_stage != DisplayIdleStage::Screensaver) {
            display_idle_stage = DisplayIdleStage::Screensaver;
            set_screensaver_visible(true, now_us);
            begin_backlight_fade(display_dim_percent, 600000, now_us);
            ESP_LOGI(kTag, "screensaver ON after %u s",
                     static_cast<unsigned>(screensaver_timeout_seconds));
        }
        move_screensaver_clock(now_us);
        return;
    }
    if (display_dim_timeout_seconds &&
        idle_us >= static_cast<int64_t>(display_dim_timeout_seconds) * 1000000LL &&
        display_idle_stage == DisplayIdleStage::Active) {
        display_idle_stage = DisplayIdleStage::Dimmed;
        begin_backlight_fade(display_dim_percent, 1500000, now_us);
        ESP_LOGI(kTag, "backlight fade to %u%% after %u s",
                 static_cast<unsigned>(display_dim_percent),
                 static_cast<unsigned>(display_dim_timeout_seconds));
    }
}

void refresh_event_cb(lv_event_t* event) {
    if (lv_event_get_code(event) == LV_EVENT_REFR_START) {
        frame_started_us = esp_timer_get_time();
    } else if (lv_event_get_code(event) == LV_EVENT_REFR_READY && frame_started_us != 0) {
        const uint32_t elapsed = static_cast<uint32_t>(esp_timer_get_time() - frame_started_us);
        ++frame_count;
        frame_total_us += elapsed;
        frame_max_us = std::max(frame_max_us, elapsed);
        frame_started_us = 0;
    }
}

void flush_cb(lv_display_t* display, const lv_area_t* area, uint8_t* pixels) {
    if (standby_active) {
        // LVGL keeps its model current in standby, but no SPI traffic is needed
        // while the panel and backlight are physically switched off.
        lv_display_flush_ready(display);
        return;
    }
    const int width = area->x2 - area->x1 + 1;
    const int height = area->y2 - area->y1 + 1;
    if (ui::shot::drawing) ui::shot::copy(area->x1, area->y1, width, height, pixels);
    flush_started_us = esp_timer_get_time();
    // The display renders directly as big-endian RGB565.  LVGL 9.6 supports
    // this format natively, so no full-buffer byte-swap pass is needed here.
    const size_t bytes = static_cast<size_t>(width) * height * 2;
#if defined(FUSIONBEAT_DISPLAY_AXS15231B) || defined(FUSIONBEAT_DISPLAY_SSD1322)
    const esp_err_t err = panel.queueFlush(area->x1, area->y1, area->x2 + 1,
                                           area->y2 + 1, pixels, lv_display_flush_is_last(display));
    constexpr bool bufferCopied = true;
#else
    const esp_err_t err = board::kStrictSharedSpiTransactions
        ? panel.flush(area->x1, area->y1, area->x2 + 1, area->y2 + 1, pixels)
        : panel.queueFlush(area->x1, area->y1,
                           area->x2 + 1, area->y2 + 1, pixels);
    constexpr bool bufferCopied = board::kStrictSharedSpiTransactions;
#endif
    if (err == ESP_OK) {
        if (lv_display_flush_is_last(display)) manager_frame_submitted = true;
        if (bufferCopied) {
            const uint32_t elapsed = static_cast<uint32_t>(
                esp_timer_get_time() - flush_started_us);
            ++flush_count;
            flush_total_us += elapsed;
            flush_total_bytes += bytes;
            flush_max_us = std::max(flush_max_us, elapsed);
            // The DMA completion has already been consumed by panel.flush(),
            // so LVGL can safely reuse the buffer and SDSPI may take the bus.
            lv_display_flush_ready(display);
            return;
        }
        pending_flush_bytes = bytes;
        panel_flush_pending = true;
        return;
    }
    if (ui::shot::drawing) ui::shot::failed = true;
    manager_flush_failed = true;
    ESP_LOGE(kTag, "LCD flush failed: %s", esp_err_to_name(err));
    const uint32_t elapsed = static_cast<uint32_t>(esp_timer_get_time() - flush_started_us);
    ++flush_count;
    flush_total_us += elapsed;
    flush_total_bytes += bytes;
    flush_max_us = std::max(flush_max_us, elapsed);
    // Failed submissions have no completion interrupt. Release this buffer now.
    lv_display_flush_ready(display);
}

void flush_wait_cb(lv_display_t*) {
    // LVGL invokes this on the UI task before reusing the buffer; no LVGL
    // function is called from the SPI ISR. The second buffer can be rendered
    // while the first buffer is transferred by DMA.
    if (!panel_flush_pending) return;
    const esp_err_t err = panel.waitFlush();
    if (err != ESP_OK && ui::shot::drawing) ui::shot::failed = true;
    if (err != ESP_OK) manager_flush_failed = true;
    if (err != ESP_OK) ESP_LOGE(kTag, "LCD DMA wait failed: %s", esp_err_to_name(err));
    const uint32_t elapsed = static_cast<uint32_t>(esp_timer_get_time() - flush_started_us);
    ++flush_count;
    flush_total_us += elapsed;
    flush_total_bytes += pending_flush_bytes;
    flush_max_us = std::max(flush_max_us, elapsed);
    pending_flush_bytes = 0;
    panel_flush_pending = false;
}

#if defined(FUSIONBEAT_TOUCH_XPT2046)
void ensure_touch_calibration_overlay() {
    if (touch_calibration_overlay) return;
    touch_calibration_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(touch_calibration_overlay, board::kWidth, board::kHeight);
    lv_obj_align(touch_calibration_overlay, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_style_bg_color(touch_calibration_overlay,
                              lv_color_hex(0x05080d), 0);
    lv_obj_set_style_bg_opa(touch_calibration_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(touch_calibration_overlay, 0, 0);
    lv_obj_set_style_radius(touch_calibration_overlay, 0, 0);
    lv_obj_set_style_pad_all(touch_calibration_overlay, 0, 0);
    lv_obj_remove_flag(touch_calibration_overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(touch_calibration_overlay, LV_OBJ_FLAG_CLICKABLE);

    touch_calibration_message = lv_label_create(touch_calibration_overlay);
    lv_obj_set_style_text_color(touch_calibration_message,
                                lv_color_hex(0xffffff), 0);
    lv_obj_set_style_text_font(touch_calibration_message,
                               &fusionbeat_font_latin_16, 0);
    lv_obj_align(touch_calibration_message, LV_ALIGN_TOP_MID, 0, 5);

    touch_calibration_crosshair = lv_obj_create(touch_calibration_overlay);
    lv_obj_set_size(touch_calibration_crosshair, 34, 34);
    lv_obj_set_style_bg_opa(touch_calibration_crosshair, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(touch_calibration_crosshair, 0, 0);
    lv_obj_set_style_pad_all(touch_calibration_crosshair, 0, 0);
    lv_obj_remove_flag(touch_calibration_crosshair, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(touch_calibration_crosshair, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t* horizontal = lv_obj_create(touch_calibration_crosshair);
    lv_obj_set_size(horizontal, 34, 3);
    lv_obj_center(horizontal);
    lv_obj_set_style_bg_color(horizontal, lv_color_hex(0x03a9f4), 0);
    lv_obj_set_style_bg_opa(horizontal, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(horizontal, 0, 0);
    lv_obj_set_style_radius(horizontal, 0, 0);
    lv_obj_t* vertical = lv_obj_create(touch_calibration_crosshair);
    lv_obj_set_size(vertical, 3, 34);
    lv_obj_center(vertical);
    lv_obj_set_style_bg_color(vertical, lv_color_hex(0x03a9f4), 0);
    lv_obj_set_style_bg_opa(vertical, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(vertical, 0, 0);
    lv_obj_set_style_radius(vertical, 0, 0);
    lv_obj_add_flag(touch_calibration_overlay, LV_OBJ_FLAG_HIDDEN);
}

void touch_calibration_target(size_t index, int& x, int& y) {
    // Low-cost resistive panels often have a sizeable insensitive strip under
    // the bezel.  Keep the reference points comfortably inside the usable
    // area and let the affine transform extrapolate to the display edges.
    // A target in the physical dead zone cannot provide a meaningful sample.
    constexpr int kHorizontalMargin = 60;
    constexpr int kVerticalMargin = 60;
    constexpr std::array<std::array<uint8_t, 2>,
                         kTouchCalibrationPointCount> positions{{
        {{0, 0}}, {{2, 0}}, {{2, 2}}, {{0, 2}}, {{1, 1}},
    }};
    const int horizontal[3] = {kHorizontalMargin, board::kWidth / 2,
                               board::kWidth - 1 - kHorizontalMargin};
    const int vertical[3] = {kVerticalMargin, board::kHeight / 2,
                             board::kHeight - 1 - kVerticalMargin};
    index = std::min(index, positions.size() - 1);
    x = horizontal[positions[index][0]];
    y = vertical[positions[index][1]];
}

void show_touch_calibration_target() {
    int x = 0;
    int y = 0;
    touch_calibration_target(touch_calibration_index, x, y);
    lv_obj_set_pos(touch_calibration_crosshair, x - 17, y - 17);
    lv_obj_remove_flag(touch_calibration_crosshair, LV_OBJ_FLAG_HIDDEN);
    char message[96]{};
    std::snprintf(message, sizeof(message), "%s  %u / %u",
                  translated(app::TextId::TouchCalibrationPrompt),
                  static_cast<unsigned>(touch_calibration_index + 1),
                  static_cast<unsigned>(kTouchCalibrationPointCount));
    lv_label_set_text(touch_calibration_message, message);
    lv_obj_align(touch_calibration_message, LV_ALIGN_TOP_MID, 0, 5);
    hal::Xpt2046Touch::reportCalibrationProgress(
        hal::TouchCalibrationPhase::Running,
        static_cast<uint8_t>(touch_calibration_index + 1),
        static_cast<uint8_t>(kTouchCalibrationPointCount));
}

void begin_touch_calibration() {
    if (!touch_ready) {
        hal::Xpt2046Touch::reportCalibrationProgress(
            hal::TouchCalibrationPhase::Failed, 0,
            static_cast<uint8_t>(kTouchCalibrationPointCount));
        return;
    }
    ensure_touch_calibration_overlay();
    touch_calibration_active = true;
    touch_calibration_raw_was_pressed = false;
    touch_calibration_wait_release = true;
    touch_calibration_index = 0;
    touch_calibration_sample_count = 0;
    touch_calibration_hide_at_us = 0;
    touch_calibration_points.fill({});
    lv_obj_remove_flag(touch_calibration_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(touch_calibration_overlay);
    show_touch_calibration_target();
    ESP_LOGI(kTag, "five-point XPT2046 calibration started");
}

uint16_t median_touch_sample(
    const std::array<uint16_t, kTouchCalibrationMaximumSamples>& samples,
    size_t count) {
    auto sorted = samples;
    std::sort(sorted.begin(), sorted.begin() + count);
    return sorted[count / 2];
}

void finish_touch_calibration_point() {
    if (touch_calibration_sample_count < 3) return;
    int target_x = 0;
    int target_y = 0;
    touch_calibration_target(touch_calibration_index, target_x, target_y);
    // The stored transform represents the unrotated logical panel. Runtime
    // rotation is applied after it, so calibrating a rotated display remains
    // valid when the user later changes orientation.
    if (effective_display_rotation_180()) {
        target_x = board::kWidth - 1 - target_x;
        target_y = board::kHeight - 1 - target_y;
    }
    hal::TouchCalibrationPoint& point =
        touch_calibration_points[touch_calibration_index];
    point.raw_x = median_touch_sample(touch_calibration_raw_x_samples,
                                      touch_calibration_sample_count);
    point.raw_y = median_touch_sample(touch_calibration_raw_y_samples,
                                      touch_calibration_sample_count);
    point.screen_x = static_cast<int16_t>(target_x);
    point.screen_y = static_cast<int16_t>(target_y);
    ++touch_calibration_index;
    touch_calibration_sample_count = 0;
    if (touch_calibration_index < kTouchCalibrationPointCount) {
        show_touch_calibration_target();
        return;
    }

    uint16_t maximum_error_tenths = 0;
    const esp_err_t result = touch.calibrate(
        touch_calibration_points.data(), touch_calibration_points.size(),
        &maximum_error_tenths);
    touch_calibration_active = false;
    lv_obj_add_flag(touch_calibration_crosshair, LV_OBJ_FLAG_HIDDEN);
    set_translated_label(
        touch_calibration_message,
        result == ESP_OK ? app::TextId::TouchCalibrationSaved
                         : app::TextId::TouchCalibrationFailed);
    lv_obj_align(touch_calibration_message, LV_ALIGN_CENTER, 0, 0);
    touch_calibration_hide_at_us = esp_timer_get_time() + 1800000;
    ESP_LOGI(kTag, "touch calibration finished: %s, max_error=%.1f px",
             esp_err_to_name(result),
             static_cast<double>(maximum_error_tenths) / 10.0);
}

void reset_touch_calibration() {
    touch_calibration_active = false;
    touch_calibration_hide_at_us = 0;
    if (touch_calibration_overlay) {
        lv_obj_add_flag(touch_calibration_overlay, LV_OBJ_FLAG_HIDDEN);
    }
    const esp_err_t result = touch.resetCalibration();
    if (result != ESP_OK) {
        hal::Xpt2046Touch::reportCalibrationProgress(
            hal::TouchCalibrationPhase::Failed, 0,
            static_cast<uint8_t>(kTouchCalibrationPointCount));
        ESP_LOGE(kTag, "touch calibration reset failed: %s",
                 esp_err_to_name(result));
    }
}

void update_touch_calibration(int64_t now_us) {
    if (touch_calibration_hide_at_us && now_us >= touch_calibration_hide_at_us) {
        touch_calibration_hide_at_us = 0;
        if (touch_calibration_overlay) {
            lv_obj_add_flag(touch_calibration_overlay, LV_OBJ_FLAG_HIDDEN);
        }
    }
}
#endif

#if FUSIONBEAT_HAS_TOUCH
void touch_cb(lv_indev_t* input, lv_indev_data_t* data) {
    constexpr int kGestureClaimPixels = 18;
    constexpr int kGestureOpenPixels = 42;
    constexpr int64_t kQuickSwipeUs = 400000;
#if defined(FUSIONBEAT_TOUCH_XPT2046)
    if (touch_calibration_active) {
        const hal::RawTouchPoint raw = touch.pollRaw();
        if (touch_calibration_wait_release) {
            if (!raw.pressed) touch_calibration_wait_release = false;
        } else if (raw.pressed) {
            if (!touch_calibration_raw_was_pressed) {
                touch_calibration_sample_count = 0;
            }
            if (touch_calibration_sample_count <
                kTouchCalibrationMaximumSamples) {
                touch_calibration_raw_x_samples[touch_calibration_sample_count] =
                    raw.x;
                touch_calibration_raw_y_samples[touch_calibration_sample_count] =
                    raw.y;
                ++touch_calibration_sample_count;
            }
        } else if (touch_calibration_raw_was_pressed) {
            finish_touch_calibration_point();
        }
        touch_calibration_raw_was_pressed = raw.pressed;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
#endif
    const hal::TouchPoint point = touch_ready ? touch.poll() : hal::TouchPoint{};
    static bool was_pressed = false;
    static bool suppress_until_release = false;
    static bool playlist_swipe_candidate = false;
    static bool playlist_swipe_claimed = false;
    static int16_t swipe_start_x = 0;
    static int16_t swipe_start_y = 0;
    static int16_t swipe_last_x = 0;
    static int16_t swipe_last_y = 0;
    static int64_t swipe_started_us = 0;
    if (point.pressed && !was_pressed) {
        ESP_LOGI(kTag, "touch down x=%d y=%d", point.x, point.y);
    }
    const bool pressed_edge = point.pressed && !was_pressed;
    const bool released_edge = !point.pressed && was_pressed;
    if (power_notice_active) {
        was_pressed = point.pressed;
        playlist_swipe_candidate = false;
        playlist_swipe_claimed = false;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (pressed_edge) {
        swipe_start_x = swipe_last_x = point.x;
        swipe_start_y = swipe_last_y = point.y;
        swipe_started_us = esp_timer_get_time();
        playlist_swipe_claimed = false;
        playlist_swipe_candidate =
            active_page == app::ui_contract::PageId::Player &&
            active_overlay == app::ui_contract::OverlayId::Count &&
            !wifi_setup_active && !standby_active;
    } else if (point.pressed) {
        swipe_last_x = point.x;
        swipe_last_y = point.y;
        const int delta_x = static_cast<int>(swipe_last_x) - swipe_start_x;
        const int upward = static_cast<int>(swipe_start_y) - swipe_last_y;
        if (playlist_swipe_candidate && !playlist_swipe_claimed) {
            if (upward >= kGestureClaimPixels &&
                upward > std::abs(delta_x) + 6) {
                playlist_swipe_claimed = true;
                touch_playlist_gesture_begin_pending = true;
                // Cancel the original button/slider press without generating
                // a click when the movement becomes a global page gesture.
                lv_indev_reset(input, nullptr);
                ESP_LOGI(kTag, "up swipe claimed: start=(%d,%d)",
                         swipe_start_x, swipe_start_y);
            } else if (upward < -kGestureClaimPixels ||
                       (std::abs(delta_x) >= kGestureClaimPixels &&
                        std::abs(delta_x) > upward)) {
                playlist_swipe_candidate = false;
            }
        }
    }
    if (released_edge && playlist_swipe_claimed) {
        const int upward = std::max<int>(
            0, static_cast<int>(swipe_start_y) - swipe_last_y);
        const int64_t elapsed = esp_timer_get_time() - swipe_started_us;
        touch_playlist_gesture_finish_open =
            upward >= kGestureOpenPixels ||
            (upward >= kGestureClaimPixels + 8 && elapsed <= kQuickSwipeUs);
        touch_playlist_gesture_finish_pending = true;
        ESP_LOGI(kTag, "up swipe release: distance=%d open=%u",
                 upward, touch_playlist_gesture_finish_open ? 1U : 0U);
    }
    if (released_edge) {
        playlist_swipe_candidate = false;
        playlist_swipe_claimed = false;
    }
    was_pressed = point.pressed;
    if (standby_active) {
        if (pressed_edge && !standby_wake_requested) {
            standby_wake_requested =
                app::post_command({app::CommandKind::ToggleStandby});
            suppress_until_release = true;
        }
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (pressed_edge && handle_display_activity(esp_timer_get_time())) {
        suppress_until_release = true;
        playlist_swipe_candidate = false;
        playlist_swipe_claimed = false;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (suppress_until_release) {
        if (!point.pressed) suppress_until_release = false;
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    if (playlist_swipe_claimed) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    data->state = point.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    if (point.pressed) {
        data->point.x = point.x;
        data->point.y = point.y;
    }
}
#endif

#if FUSIONBEAT_HAS_PRIMARY_ENCODER
void encoder_read_cb(lv_indev_t*, lv_indev_data_t* data) {
    constexpr int64_t kDoubleClickUs = 400000;
    const hal::RotaryEncoderSample sample = encoder.poll();
    static bool was_pressed = false;
    static bool suppress_until_release = false;
    static bool long_press_handled = false;
    static bool short_click_pending = false;
    static int64_t press_started_us = 0;
    static int64_t short_click_deadline_us = 0;
    data->continue_reading = sample.more_edges;
    const int64_t now = sample.edge_us ? sample.edge_us : esp_timer_get_time();
    const bool pressed_edge = sample.pressed && !was_pressed;
    const bool released_edge = !sample.pressed && was_pressed;
    was_pressed = sample.pressed;
    data->enc_diff = 0;
    data->state = LV_INDEV_STATE_RELEASED;
    if (power_notice_active) {
        short_click_pending = false;
        return;
    }
    if (standby_active) {
        short_click_pending = false;
        if ((sample.delta != 0 || pressed_edge) && !standby_wake_requested) {
            standby_wake_requested =
                app::post_command({app::CommandKind::ToggleStandby});
            suppress_until_release = pressed_edge;
        }
        return;
    }
    if ((sample.delta != 0 || pressed_edge) && handle_display_activity(now)) {
        short_click_pending = false;
        long_press_handled = false;
        suppress_until_release = pressed_edge;
        return;
    }
    if (suppress_until_release) {
        if (!sample.pressed) suppress_until_release = false;
        return;
    }
    if (lv_obj_t* editor = focused_encoder_editor()) {
        // Turning and clicking are modal here. In particular, two quick key
        // presses must insert two characters rather than toggle navigation.
        short_click_pending = false;
        turn_encoder_editor(editor, sample.delta);
        if (released_edge) activate_encoder_selection();
        return;
    }
    if (pressed_edge) {
        press_started_us = now;
        long_press_handled = false;
    }
    if ((sample.pressed || released_edge) && !long_press_handled &&
        now - press_started_us >= static_cast<int64_t>(board::kEncoderLongPressMs) * 1000) {
        long_press_handled = true;
        short_click_pending = false;
        encoder_playlist_pending = true;
    }
    if (released_edge && !long_press_handled) {
        if (short_click_pending && press_started_us <= short_click_deadline_us) {
            short_click_pending = false;
            encoder_mode_toggle_pending = true;
        } else {
            short_click_pending = true;
            short_click_deadline_us = now + kDoubleClickUs;
        }
    }
    if (short_click_pending && !sample.pressed && now > short_click_deadline_us) {
        short_click_pending = false;
        encoder_select_pending = true;
    }
    if (sample.delta != 0) {
        if (encoder_playlist_list_mode &&
            active_page == app::ui_contract::PageId::Playlist &&
            active_overlay == app::ui_contract::OverlayId::Count &&
            !wifi_setup_active) {
            encoder_playlist_delta_pending = std::clamp<int32_t>(
                encoder_playlist_delta_pending + sample.delta, -1000, 1000);
        } else if (encoder_navigation_mode || wifi_setup_active ||
                   active_page != app::ui_contract::PageId::Player ||
                   active_overlay != app::ui_contract::OverlayId::Count) {
            data->enc_diff = sample.delta;
        } else {
            app::Command command{};
            command.kind = app::CommandKind::AdjustVolume;
            command.volume_delta = static_cast<int8_t>(
                std::clamp<int32_t>(static_cast<int32_t>(sample.delta) * 5, -100, 100));
            app::post_command(command);
        }
    }
}
#endif

void tone_button_cb(lv_event_t*) {
    app::post_command({app::CommandKind::ToggleTone});
}

void volume_slider_cb(lv_event_t* event) {
    if (applying_volume_event || standby_active || !volume_slider) return;
    app::Command command{};
    command.kind = app::CommandKind::SetVolume;
    command.volume_percent = static_cast<uint8_t>(
        std::clamp<int32_t>(lv_slider_get_value(volume_slider), 0, 100));
    app::post_command(command);
}

void progress_slider_cb(lv_event_t* event) {
    if (applying_progress_event || standby_active || !progress_slider ||
        !shown_duration_ms) return;
    const lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        progress_dragging = true;
        return;
    }
    if (code != LV_EVENT_RELEASED) return;
    progress_dragging = false;
    app::Command command{};
    command.kind = app::CommandKind::SeekPlayback;
    command.position_ms = static_cast<uint32_t>(
        static_cast<uint64_t>(std::clamp<int32_t>(
            lv_slider_get_value(progress_slider), 0, 1000)) * shown_duration_ms / 1000);
    app::post_command(command);
}

void format_playback_time(uint32_t milliseconds, char* output, size_t capacity) {
    const uint32_t seconds = milliseconds / 1000;
    std::snprintf(output, capacity, "%lu:%02lu",
                  static_cast<unsigned long>(seconds / 60),
                  static_cast<unsigned long>(seconds % 60));
}

void render_progress() {
    const bool local_timeline =
        shown_media_source == app::ui_contract::MediaSource::Sd ||
        shown_media_source == app::ui_contract::MediaSource::Dlna;
    if (telemetry_row && lv_obj_is_hidden(telemetry_row) != local_timeline) {
        lv_obj_set_hidden(telemetry_row, local_timeline);
    }
    if (progress_row && lv_obj_is_hidden(progress_row) == local_timeline) {
        lv_obj_set_hidden(progress_row, !local_timeline);
    }
    if (!local_timeline || !progress_slider || !progress_label) return;
    if (!progress_dragging) {
        const int32_t value = shown_duration_ms
            ? static_cast<int32_t>(std::min<uint64_t>(
                  static_cast<uint64_t>(shown_position_ms) * 1000 / shown_duration_ms,
                  1000))
            : 0;
        applying_progress_event = true;
        lv_slider_set_value(progress_slider, value, LV_ANIM_OFF);
        applying_progress_event = false;
    }
    char position[12]{};
    char duration[12]{};
    format_playback_time(shown_position_ms, position, sizeof(position));
    format_playback_time(shown_duration_ms, duration, sizeof(duration));
    char text[28]{};
    std::snprintf(text, sizeof(text), "%s / %s", position, duration);
    lv_label_set_text(progress_label, text);
    if (shown_duration_ms) lv_obj_remove_state(progress_slider, LV_STATE_DISABLED);
    else lv_obj_add_state(progress_slider, LV_STATE_DISABLED);
}

void render_volume() {
    if (volume_slider) {
        applying_volume_event = true;
        lv_slider_set_value(volume_slider, shown_volume_percent, LV_ANIM_OFF);
        applying_volume_event = false;
    }
    if (mute_label) {
        const char* symbol = shown_muted || shown_volume_percent == 0
            ? LV_SYMBOL_MUTE
            : shown_volume_percent >= 67 ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_VOLUME_MID;
        lv_label_set_text(mute_label, symbol);
        lv_obj_center(mute_label);
    }
    if (mute_button) {
        if (shown_muted) lv_obj_add_state(mute_button, LV_STATE_CHECKED);
        else lv_obj_remove_state(mute_button, LV_STATE_CHECKED);
    }

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    if (station_label) {
        char vol_txt[16];
        if (shown_muted || shown_volume_percent == 0) std::snprintf(vol_txt, sizeof(vol_txt), "VOL MUTE");
        else std::snprintf(vol_txt, sizeof(vol_txt), "VOL %u%%", static_cast<unsigned>(shown_volume_percent));
        lv_label_set_text(station_label, vol_txt);
    }
#endif

}

void render_favorite() {
    const bool available = shown_media_source !=
        app::ui_contract::MediaSource::Dlna;
    constexpr app::ui_contract::ControlId favorite_controls[] = {
        app::ui_contract::ControlId::AddFavorite,
        app::ui_contract::ControlId::OpenFavorites,
    };
    for (app::ui_contract::ControlId control : favorite_controls) {
        for (lv_obj_t* object :
             skin_bindings.controls[app::ui_contract::index(control)].objects) {
            if (!object) continue;
            // In DLNA mode the ordinary Favorites tab becomes the Browse tab.
            // Keep that one control live while the player-screen favorite
            // shortcut and add/remove button remain unavailable.
            const bool control_available = available ||
                (control == app::ui_contract::ControlId::OpenFavorites &&
                 object == playlist_favorites_tab);
            if (control_available) lv_obj_remove_state(object, LV_STATE_DISABLED);
            else lv_obj_add_state(object, LV_STATE_DISABLED);
            lv_obj_set_style_opa(object,
                                 control_available ? LV_OPA_COVER : LV_OPA_30,
                                 LV_STATE_DISABLED);
        }
    }
    if (favorite_button) {
        if (shown_favorite) lv_obj_add_state(favorite_button, LV_STATE_CHECKED);
        else lv_obj_remove_state(favorite_button, LV_STATE_CHECKED);
    }
    if (favorite_icon_label) {
        lv_label_set_text(favorite_icon_label,
                          shown_favorite ? ui::icon::star_filled : ui::icon::star_outline);
        lv_obj_center(favorite_icon_label);
    }
}

app::ThemeMode rendered_theme(app::ThemeMode requested) {
    if (!visual_polarity_inverted()) return requested;
    return requested == app::ThemeMode::Dark
        ? app::ThemeMode::Light : app::ThemeMode::Dark;
}

uint32_t panel_ui_color(uint32_t color) {
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
    if (visual_polarity_inverted()) {
        uint8_t red = static_cast<uint8_t>(color >> 16);
        uint8_t green = static_cast<uint8_t>(color >> 8);
        uint8_t blue = static_cast<uint8_t>(color);
        hal::image_color_profile::adjustChannels(red, green, blue, 3);
        return (uint32_t(red) << 16) | (uint32_t(green) << 8) | blue;
    }
#endif
    return color;
}

uint32_t theme_color(ColorRole role) {
    // The reference ST7796 needs the opposite light/dark palette because of
    // its controller inversion.  Do not complement the RGB values themselves:
    // doing so turned the intended Home Assistant blue into orange/brown.
    const ui::theme::Palette& colors = ui::theme::palette(
        rendered_theme(current_theme));
    uint32_t color = colors.text;
    switch (role) {
    case ColorRole::Background: color = colors.background; break;
    case ColorRole::Surface: color = colors.surface; break;
    case ColorRole::Accent:
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
        return panel_ui_color(ui::theme::palette(current_theme).accent);
#else
        color = colors.accent;
        break;
#endif
    case ColorRole::Primary: color = colors.primary_button; break;
    case ColorRole::Active: color = colors.active_button; break;
    case ColorRole::Text: color = colors.text; break;
    case ColorRole::Muted: color = colors.text_muted; break;
    case ColorRole::Positive:
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
        // Encode the status green chosen for the visible light or dark background.
        return panel_ui_color(ui::theme::palette(current_theme).positive);
#else
        color = colors.positive;
        break;
#endif
    case ColorRole::OnPrimary: color = colors.on_primary; break;
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
    case ColorRole::PlayerInfo:
        return panel_ui_color(current_theme == app::ThemeMode::Light ? 0x637386 : 0xBDCAD8);
#endif
    case ColorRole::Count: break;
    }
    if (role == ColorRole::Primary || role == ColorRole::Active || role == ColorRole::OnPrimary)
        return panel_ui_color(color);
    return color;
}

lv_style_t& theme_style(StyleProperty property, ColorRole role) {
    return theme_styles[static_cast<size_t>(property)][static_cast<size_t>(role)];
}

void set_theme_style_color(lv_style_t& style, StyleProperty property,
                           ColorRole role) {
    const lv_color_t color = lv_color_hex(theme_color(role));
    if (property == StyleProperty::Background) {
        lv_style_set_bg_color(&style, color);
    } else if (property == StyleProperty::Text) {
        lv_style_set_text_color(&style, color);
    } else if (property == StyleProperty::TextOutline) {
        lv_style_set_text_outline_stroke_color(&style, color);
    } else if (property == StyleProperty::Outline) {
        lv_style_set_outline_color(&style, color);
    } else if (property == StyleProperty::Line) {
        lv_style_set_line_color(&style, color);
    }
}

void initialize_theme_styles() {
    if (theme_styles_initialized) return;
    for (size_t property_index = 0; property_index < kStylePropertyCount;
         ++property_index) {
        for (size_t role_index = 0; role_index < kColorRoleCount; ++role_index) {
            lv_style_t& style = theme_styles[property_index][role_index];
            lv_style_init(&style);
            set_theme_style_color(
                style, static_cast<StyleProperty>(property_index),
                static_cast<ColorRole>(role_index));
        }
    }
    theme_styles_initialized = true;
}

void refresh_theme_style_colors() {
    if (!theme_styles_initialized) {
        initialize_theme_styles();
        return;
    }
    for (size_t property_index = 0; property_index < kStylePropertyCount;
         ++property_index) {
        for (size_t role_index = 0; role_index < kColorRoleCount; ++role_index) {
            set_theme_style_color(
                theme_styles[property_index][role_index],
                static_cast<StyleProperty>(property_index),
                static_cast<ColorRole>(role_index));
        }
    }
}

void add_theme_binding(lv_obj_t* object, StyleProperty property, ColorRole role,
                       lv_style_selector_t selector = 0) {
    if (!object) return;
    initialize_theme_styles();
    lv_obj_add_style(object, &theme_style(property, role), selector);
    ++theme_binding_count;
}

void themed_background(lv_obj_t* object, ColorRole role,
                       lv_style_selector_t selector = 0) {
    add_theme_binding(object, StyleProperty::Background, role, selector);
}

void themed_text(lv_obj_t* object, ColorRole role,
                 lv_style_selector_t selector = 0) {
    add_theme_binding(object, StyleProperty::Text, role, selector);
}

void themed_text_weight(lv_obj_t* object, ColorRole role,
                        int32_t stroke_width = 1,
                        lv_style_selector_t selector = 0) {
    add_theme_binding(object, StyleProperty::TextOutline, role, selector);
    lv_obj_set_style_text_outline_stroke_width(object, stroke_width, selector);
    lv_obj_set_style_text_outline_stroke_opa(object, LV_OPA_COVER, selector);
}

void themed_outline(lv_obj_t* object, ColorRole role,
                    lv_style_selector_t selector = 0) {
    add_theme_binding(object, StyleProperty::Outline, role, selector);
}

void themed_line(lv_obj_t* object, ColorRole role,
                 lv_style_selector_t selector = 0) {
    add_theme_binding(object, StyleProperty::Line, role, selector);
}

void language_dropdown_cb(lv_event_t* event) {
    if (!language_registry) return;
    lv_obj_t* dropdown = lv_event_get_target_obj(event);
    const uint32_t selected = lv_dropdown_get_selected(dropdown);
    // A quick switch back can cancel an AP selection still waiting to be saved.
    if (selected >= language_registry->count()) return;
    app::Command command{};
    command.kind = app::CommandKind::SetLanguage;
    command.language_index = static_cast<app::LanguageIndex>(selected);
    if (!app::post_command(command)) lv_dropdown_set_selected(dropdown, current_language);
}

void theme_switch_cb(lv_event_t* event) {
    if (automatic_theme_enabled) {
        refresh_display_settings_controls();
        return;
    }
    lv_obj_t* toggle = lv_event_get_target_obj(event);
    const app::ThemeMode selected_theme =
        lv_obj_has_state(toggle, LV_STATE_CHECKED)
            ? app::ThemeMode::Dark : app::ThemeMode::Light;
    if (selected_theme == current_theme) return;
    app::Command command{};
    command.kind = app::CommandKind::SetTheme;
    command.theme = selected_theme;
    if (!app::post_command(command)) {
        if (current_theme == app::ThemeMode::Dark) {
            lv_obj_add_state(toggle, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(toggle, LV_STATE_CHECKED);
        }
    }
}

void automatic_theme_switch_cb(lv_event_t* event) {
    lv_obj_t* toggle = lv_event_get_target_obj(event);
    const bool enabled = lv_obj_has_state(toggle, LV_STATE_CHECKED);
    if (enabled == automatic_theme_enabled) return;
    app::Command command{};
    command.kind = app::CommandKind::SetAutomaticTheme;
    command.enabled = enabled;
    if (!app::post_command(command)) {
        if (automatic_theme_enabled) lv_obj_add_state(toggle, LV_STATE_CHECKED);
        else lv_obj_remove_state(toggle, LV_STATE_CHECKED);
    }
}

void automatic_brightness_switch_cb(lv_event_t* event) {
    lv_obj_t* toggle = lv_event_get_target_obj(event);
    const bool enabled = lv_obj_has_state(toggle, LV_STATE_CHECKED);
    refresh_display_dim_dependency();
    if (enabled == automatic_brightness_enabled) return;
    app::Command command{};
    command.kind = app::CommandKind::SetAutomaticBrightness;
    command.enabled = enabled;
    if (!app::post_command(command)) {
        if (automatic_brightness_enabled) {
            lv_obj_add_state(toggle, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(toggle, LV_STATE_CHECKED);
        }
        refresh_display_dim_dependency();
    }
}

void refresh_nameday_controls() {
    const app::NamedayInfo info = nameday_registry
        ? nameday_registry->snapshot() : app::NamedayInfo{};
    namedays_available = info.available;
    std::snprintf(namedays_name, sizeof(namedays_name), "%s", info.name);
    if (settings_namedays_switch) {
        if (namedays_enabled && namedays_available) {
            lv_obj_add_state(settings_namedays_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(settings_namedays_switch, LV_STATE_CHECKED);
        }
        if (namedays_available) {
            lv_obj_remove_state(settings_namedays_switch, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(settings_namedays_switch, LV_STATE_DISABLED);
        }
    }
    if (settings_namedays_status) {
        if (namedays_available) {
            char status[128]{};
            const char* format = language_registry
                ? language_registry->text(current_language,
                    app::TextId::NamedaysCurrentFormat)
                : app::builtinText(app::BuiltinLanguage::Hungarian,
                    app::TextId::NamedaysCurrentFormat);
            std::snprintf(status, sizeof(status),
                          format, namedays_name);
            lv_label_set_text(settings_namedays_status, status);
        } else {
            set_translated_label(settings_namedays_status,
                                 app::TextId::NamedaysMissing);
        }
    }
}

void namedays_switch_cb(lv_event_t* event) {
    lv_obj_t* toggle = lv_event_get_target_obj(event);
    if (!namedays_available) {
        lv_obj_remove_state(toggle, LV_STATE_CHECKED);
        return;
    }
    const bool enabled = lv_obj_has_state(toggle, LV_STATE_CHECKED);
    if (enabled == namedays_enabled) return;
    app::Command command{};
    command.kind = app::CommandKind::SetNamedaysEnabled;
    command.enabled = enabled;
    if (!app::post_command(command)) refresh_nameday_controls();
}

constexpr uint16_t kClockTtsIntervals[] = {
    15, 30, 60,
};

void refresh_clock_tts_controls() {
    clock_tts_controls_updating = true;
    if (settings_clock_tts_switch) {
        if (clock_tts_settings.enabled)
            lv_obj_add_state(settings_clock_tts_switch, LV_STATE_CHECKED);
        else
            lv_obj_remove_state(settings_clock_tts_switch, LV_STATE_CHECKED);
    }
    if (settings_clock_tts_interval_dropdown) {
        size_t best = 0;
        uint16_t difference = UINT16_MAX;
        for (size_t index = 0; index < std::size(kClockTtsIntervals); ++index) {
            const uint16_t current = static_cast<uint16_t>(std::abs(
                static_cast<int>(clock_tts_settings.interval_minutes) -
                static_cast<int>(kClockTtsIntervals[index])));
            if (current < difference) {
                difference = current;
                best = index;
            }
        }
        lv_dropdown_set_selected(settings_clock_tts_interval_dropdown,
                                 static_cast<uint32_t>(best));
    }
    if (settings_clock_tts_quiet_switch) {
        if (clock_tts_settings.quiet_hours_enabled)
            lv_obj_add_state(settings_clock_tts_quiet_switch,
                             LV_STATE_CHECKED);
        else
            lv_obj_remove_state(settings_clock_tts_quiet_switch,
                                LV_STATE_CHECKED);
    }
    if (settings_clock_tts_from_dropdown) {
        lv_dropdown_set_selected(settings_clock_tts_from_dropdown,
            static_cast<uint32_t>((clock_tts_settings.quiet_from_minutes + 15) /
                                  30) % 48);
    }
    if (settings_clock_tts_to_dropdown) {
        lv_dropdown_set_selected(settings_clock_tts_to_dropdown,
            static_cast<uint32_t>((clock_tts_settings.quiet_to_minutes + 15) /
                                  30) % 48);
    }
    lv_obj_t* quiet_controls[] = {
        settings_clock_tts_from_dropdown, settings_clock_tts_to_dropdown,
    };
    for (lv_obj_t* control : quiet_controls) {
        if (!control) continue;
        if (clock_tts_settings.quiet_hours_enabled)
            lv_obj_remove_state(control, LV_STATE_DISABLED);
        else
            lv_obj_add_state(control, LV_STATE_DISABLED);
    }
    if (settings_clock_tts_test) {
        if (clock_tts_active)
            lv_obj_add_state(settings_clock_tts_test, LV_STATE_DISABLED);
        else
            lv_obj_remove_state(settings_clock_tts_test, LV_STATE_DISABLED);
    }
    if (settings_clock_tts_test_label) {
        set_translated_label(settings_clock_tts_test_label,
            clock_tts_active ? app::TextId::ClockTtsSpeaking
                             : app::TextId::ClockTtsTest);
    }
    clock_tts_controls_updating = false;
}

void post_clock_tts_settings(const app::ClockTtsSettings& next) {
    if (clock_tts_controls_updating ||
        !net::validClockTtsSettings(next)) return;
    const app::ClockTtsSettings previous = clock_tts_settings;
    clock_tts_settings = next;
    refresh_clock_tts_controls();
    app::Command command{};
    command.kind = app::CommandKind::SetClockTtsSettings;
    command.clock_tts = next;
    if (!app::post_command(command)) {
        clock_tts_settings = previous;
        refresh_clock_tts_controls();
    }
}

void clock_tts_enabled_cb(lv_event_t* event) {
    if (clock_tts_controls_updating) return;
    app::ClockTtsSettings next = clock_tts_settings;
    next.enabled = lv_obj_has_state(lv_event_get_target_obj(event),
                                    LV_STATE_CHECKED);
    post_clock_tts_settings(next);
}

void clock_tts_interval_cb(lv_event_t*) {
    if (clock_tts_controls_updating ||
        !settings_clock_tts_interval_dropdown) return;
    app::ClockTtsSettings next = clock_tts_settings;
    const size_t selected = std::min<size_t>(
        lv_dropdown_get_selected(settings_clock_tts_interval_dropdown),
        std::size(kClockTtsIntervals) - 1);
    next.interval_minutes = kClockTtsIntervals[selected];
    post_clock_tts_settings(next);
}

void clock_tts_quiet_cb(lv_event_t* event) {
    if (clock_tts_controls_updating) return;
    app::ClockTtsSettings next = clock_tts_settings;
    next.quiet_hours_enabled = lv_obj_has_state(
        lv_event_get_target_obj(event), LV_STATE_CHECKED);
    post_clock_tts_settings(next);
}

void clock_tts_quiet_time_cb(lv_event_t*) {
    if (clock_tts_controls_updating || !settings_clock_tts_from_dropdown ||
        !settings_clock_tts_to_dropdown) return;
    app::ClockTtsSettings next = clock_tts_settings;
    next.quiet_from_minutes = static_cast<uint16_t>(
        lv_dropdown_get_selected(settings_clock_tts_from_dropdown) * 30);
    next.quiet_to_minutes = static_cast<uint16_t>(
        lv_dropdown_get_selected(settings_clock_tts_to_dropdown) * 30);
    post_clock_tts_settings(next);
}

void clock_tts_test_cb(lv_event_t*) {
    if (!clock_tts_active)
        app::post_command({app::CommandKind::TestClockTts});
}

lv_obj_t* make_label(lv_obj_t* parent, const char* text, ColorRole role) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    themed_text(label, role);
    return label;
}

lv_obj_t* make_stable_dropdown(lv_obj_t* parent) {
    lv_obj_t* dropdown = lv_dropdown_create(parent);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_obj_set_style_text_font(dropdown, &fusionbeat_font_latin_12, LV_PART_MAIN);
    lv_obj_set_style_text_font(dropdown, &lv_font_montserrat_14, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(dropdown, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_text_color(dropdown, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_color(dropdown, lv_color_white(), LV_STATE_FOCUS_KEY);
    lv_obj_set_style_text_color(dropdown, lv_color_black(), LV_STATE_FOCUS_KEY);
    lv_obj_set_style_text_color(dropdown, lv_color_black(),
                                static_cast<lv_style_selector_t>(LV_PART_INDICATOR) | LV_STATE_FOCUS_KEY);
    lv_obj_add_event_cb(dropdown, [](lv_event_t* e) {
        lv_obj_t* dd = lv_event_get_target_obj(e);
        lv_obj_t* list = lv_dropdown_get_list(dd);
        if (!list) return;
        lv_obj_set_style_text_font(list, &fusionbeat_font_latin_12, LV_PART_MAIN);
        lv_obj_set_style_text_font(list, &fusionbeat_font_latin_12, LV_PART_SELECTED);
        lv_obj_set_style_text_line_space(list, 1, LV_PART_MAIN);
        lv_obj_set_style_pad_all(list, 1, LV_PART_MAIN);
        lv_obj_set_style_pad_ver(list, 1, LV_PART_SELECTED);
        lv_obj_set_style_bg_color(list, lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_text_color(list, lv_color_white(), LV_PART_MAIN);
        lv_obj_set_style_bg_color(list, lv_color_white(), LV_PART_SELECTED);
        lv_obj_set_style_text_color(list, lv_color_black(), LV_PART_SELECTED);
        lv_obj_set_style_bg_color(list, lv_color_white(),
                                  static_cast<lv_style_selector_t>(LV_PART_SELECTED) | LV_STATE_CHECKED);
        lv_obj_set_style_text_color(list, lv_color_black(),
                                  static_cast<lv_style_selector_t>(LV_PART_SELECTED) | LV_STATE_CHECKED);
        lv_obj_set_style_max_height(list, 46, 0);
        lv_obj_set_width(list, 244);
    }, LV_EVENT_READY, nullptr);
#else
    lv_obj_set_style_text_font(dropdown, &fusionbeat_font_latin_14,
                               LV_PART_MAIN);
    lv_obj_set_style_text_font(dropdown, &lv_font_montserrat_14,
                               LV_PART_INDICATOR);
#endif
    lv_obj_t* list = lv_dropdown_get_list(dropdown);
    if (list) {
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        lv_obj_set_style_text_font(list, &fusionbeat_font_latin_12, LV_PART_MAIN);
        lv_obj_set_style_max_height(list, 46, 0);
#else
        lv_obj_set_style_text_font(list, &fusionbeat_font_latin_14,
                                   LV_PART_MAIN);
        lv_obj_set_style_max_height(list, 190, 0);
#endif
        lv_obj_set_scroll_elastic(list, false);
        lv_obj_set_scroll_momentum(list, false);
        lv_obj_set_scroll_chain_hor(list, false);
        lv_obj_set_scroll_chain_ver(list, false);
        lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_ACTIVE);
    }
    return dropdown;
}
const char* translated(app::TextId id) {
    return lv_tr(app::textTag(id));
}

app::TextId display_timeout_text(size_t index) {
    constexpr app::TextId labels[] = {
        app::TextId::DisplayOffOption,
        app::TextId::Display15SecondsOption,
        app::TextId::Display30SecondsOption,
        app::TextId::Display1MinuteOption,
        app::TextId::Display2MinutesOption,
        app::TextId::Display5MinutesOption,
        app::TextId::Display10MinutesOption,
    };
    return index < std::size(labels) ? labels[index]
                                     : app::TextId::DisplayOffOption;
}

uint32_t display_timeout_index(uint16_t seconds) {
    for (size_t index = 0; index < std::size(kDisplayTimeoutOptions); ++index) {
        if (kDisplayTimeoutOptions[index] == seconds) {
            return static_cast<uint32_t>(index);
        }
    }
    return 0;
}

constexpr size_t kTimeoutCount = std::size(kDisplayTimeoutOptions);
constexpr size_t kSaverCount = 2 * kTimeoutCount - 1; // Off occurs only once.

void refresh_display_timeout_dropdown(lv_obj_t* dropdown, uint16_t selected) {
    if (!dropdown) return;
    const bool saver = dropdown == settings_display_screensaver_dropdown;
    std::string options;
    options.reserve(saver ? 384 : 128);
    for (size_t i = 0; i < (saver ? kSaverCount : kTimeoutCount); ++i) {
        if (i) options += '\n';
        const bool idle_only = i >= kTimeoutCount;
        options += translated(display_timeout_text(idle_only ? i - kTimeoutCount + 1 : i));
        if (idle_only) {
            options += " (";
            options += translated(app::TextId::ScreensaverIdleSuffix);
            options += ')';
        }
    }
    lv_dropdown_set_options(dropdown, options.c_str());
    uint32_t index = display_timeout_index(selected);
    if (saver && screensaver_idle_only && index) index += kTimeoutCount - 1;
    lv_dropdown_set_selected(dropdown, index);
}

void refresh_display_brightness_value() {
    if (!settings_display_brightness_slider ||
        !settings_display_brightness_value ||
        !settings_display_reduced_brightness_slider ||
        !settings_display_reduced_brightness_value) return;
    char value[8];
    std::snprintf(value, sizeof(value), "%ld%%",
                  static_cast<long>(lv_slider_get_value(
                      settings_display_brightness_slider)));
    lv_label_set_text(settings_display_brightness_value, value);
    std::snprintf(value, sizeof(value), "%ld%%",
                  static_cast<long>(lv_slider_get_value(
                      settings_display_reduced_brightness_slider)));
    lv_label_set_text(settings_display_reduced_brightness_value, value);
}

void refresh_display_dim_dependency() {
    if (!settings_display_dim_dropdown) return;
    const bool dimming_enabled =
        lv_dropdown_get_selected(settings_display_dim_dropdown) != 0;
    const bool automatic_enabled = settings_automatic_brightness_switch &&
        lv_obj_has_state(settings_automatic_brightness_switch,
                         LV_STATE_CHECKED);
    const bool reduced_brightness_needed = dimming_enabled || automatic_enabled;
    lv_obj_t* objects[] = {
        settings_display_reduced_brightness_label,
        settings_display_reduced_brightness_slider,
        settings_display_reduced_brightness_value,
    };
    for (lv_obj_t* object : objects) {
        if (!object) continue;
        if (reduced_brightness_needed) {
            lv_obj_remove_state(object, LV_STATE_DISABLED);
        }
        else lv_obj_add_state(object, LV_STATE_DISABLED);
    }
}

void refresh_display_settings_controls() {
    if (settings_theme_switch) {
        if (current_theme == app::ThemeMode::Dark) {
            lv_obj_add_state(settings_theme_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(settings_theme_switch, LV_STATE_CHECKED);
        }
        if (automatic_theme_enabled) {
            lv_obj_add_state(settings_theme_switch, LV_STATE_DISABLED);
            if (settings_display_theme_label) {
                lv_obj_add_state(settings_display_theme_label,
                                 LV_STATE_DISABLED);
            }
        } else {
            lv_obj_remove_state(settings_theme_switch, LV_STATE_DISABLED);
            if (settings_display_theme_label) {
                lv_obj_remove_state(settings_display_theme_label,
                                    LV_STATE_DISABLED);
            }
        }
    }
    if (settings_automatic_theme_switch) {
        if (automatic_theme_enabled) {
            lv_obj_add_state(settings_automatic_theme_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(settings_automatic_theme_switch, LV_STATE_CHECKED);
        }
        if (shown_weather.configured) {
            lv_obj_remove_state(settings_automatic_theme_switch,
                                LV_STATE_DISABLED);
            if (settings_display_automatic_theme_label) {
                lv_obj_remove_state(settings_display_automatic_theme_label,
                                    LV_STATE_DISABLED);
            }
        } else {
            lv_obj_add_state(settings_automatic_theme_switch,
                             LV_STATE_DISABLED);
            if (settings_display_automatic_theme_label) {
                lv_obj_add_state(settings_display_automatic_theme_label,
                                 LV_STATE_DISABLED);
            }
        }
    }
    if (settings_automatic_brightness_switch) {
        if (automatic_brightness_enabled) {
            lv_obj_add_state(settings_automatic_brightness_switch,
                             LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(settings_automatic_brightness_switch,
                                LV_STATE_CHECKED);
        }
        if (shown_weather.configured) {
            lv_obj_remove_state(settings_automatic_brightness_switch,
                                LV_STATE_DISABLED);
            if (settings_display_automatic_brightness_label) {
                lv_obj_remove_state(settings_display_automatic_brightness_label,
                                    LV_STATE_DISABLED);
            }
        } else {
            lv_obj_add_state(settings_automatic_brightness_switch,
                             LV_STATE_DISABLED);
            if (settings_display_automatic_brightness_label) {
                lv_obj_add_state(settings_display_automatic_brightness_label,
                                 LV_STATE_DISABLED);
            }
        }
    }
    if (settings_display_brightness_slider) {
        lv_slider_set_range(settings_display_brightness_slider, 10, 100);
        lv_slider_set_value(settings_display_brightness_slider,
                            display_brightness_percent, LV_ANIM_OFF);
    }
    if (settings_display_reduced_brightness_slider) {
        lv_slider_set_range(settings_display_reduced_brightness_slider, 1,
                            display_brightness_percent);
        lv_slider_set_value(settings_display_reduced_brightness_slider,
                            display_dim_percent, LV_ANIM_OFF);
    }
    refresh_display_brightness_value();
    refresh_display_timeout_dropdown(settings_display_dim_dropdown,
                                     display_dim_timeout_seconds);
    refresh_display_timeout_dropdown(settings_display_screensaver_dropdown,
                                     screensaver_timeout_seconds);
    refresh_display_dim_dependency();
}

void display_brightness_changed_cb(lv_event_t*) {
    if (settings_display_brightness_slider &&
        settings_display_reduced_brightness_slider) {
        const int32_t maximum = lv_slider_get_value(
            settings_display_brightness_slider);
        lv_slider_set_range(settings_display_reduced_brightness_slider, 1,
                            maximum);
        if (lv_slider_get_value(settings_display_reduced_brightness_slider) >
            maximum) {
            lv_slider_set_value(settings_display_reduced_brightness_slider,
                                maximum, LV_ANIM_OFF);
        }
    }
    refresh_display_brightness_value();
}

void display_reduced_brightness_changed_cb(lv_event_t*) {
    refresh_display_brightness_value();
}

void display_dim_changed_cb(lv_event_t*) {
    refresh_display_dim_dependency();
}

void display_settings_save_cb(lv_event_t*) {
    if (!settings_display_brightness_slider ||
        !settings_display_reduced_brightness_slider ||
        !settings_display_dim_dropdown ||
        !settings_display_screensaver_dropdown) return;
    const uint32_t dim_index = lv_dropdown_get_selected(
        settings_display_dim_dropdown);
    const uint32_t screensaver_index = lv_dropdown_get_selected(
        settings_display_screensaver_dropdown);
    if (dim_index >= std::size(kDisplayTimeoutOptions) ||
        screensaver_index >= kSaverCount) return;
    app::Command command{};
    command.kind = app::CommandKind::SetDisplaySettings;
    command.display_brightness_percent = static_cast<uint8_t>(
        lv_slider_get_value(settings_display_brightness_slider));
    command.display_dim_percent = static_cast<uint8_t>(
        lv_slider_get_value(settings_display_reduced_brightness_slider));
    command.display_dim_timeout_seconds = kDisplayTimeoutOptions[dim_index];
    command.screensaver_idle_only = screensaver_index >= kTimeoutCount ||
        (screensaver_index == 0 && screensaver_idle_only);
    command.screensaver_move = screensaver_move;
    command.screensaver_font = screensaver_font;
    command.screensaver_timeout_seconds = kDisplayTimeoutOptions[
        screensaver_index >= kTimeoutCount ? screensaver_index - kTimeoutCount + 1 : screensaver_index];
    if (!app::post_command(command)) {
        set_translated_label(settings_menu_message,
                             app::TextId::SettingsSaveFailed);
    }
}

uint32_t configured_time_zone_index() {
    for (size_t index = 0; index < app::timeZoneCount(); ++index) {
        if (std::strcmp(configured_time_zone, app::kTimeZones[index].id) == 0) {
            return static_cast<uint32_t>(index);
        }
    }
    return 0;
}

void refresh_clock_cities() {
    const auto region = lv_dropdown_get_selected(settings_clock_region_dropdown);
    const auto saved = configured_time_zone_index();
    const auto now = time(nullptr);
    tm utc{};
    gmtime_r(&now, &utc);
    constexpr size_t capacity = 2048;
    auto* options = static_cast<char*>(heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    lv_dropdown_clear_options(settings_clock_zone_dropdown);
    if (!options) return;
    size_t used = 0;
    uint32_t selected = 0, count = 0;
    for (size_t i = 0; i < app::timeZoneCount(); ++i) {
        const auto& zone = app::kTimeZones[i];
        if (zone.region != region) continue;
        char label[48];
        app::zoneLabel(label, zone, utc);
        const int n = std::snprintf(options + used, capacity - used, "%s%s", used ? "\n" : "", label);
        if (n <= 0 || static_cast<size_t>(n) >= capacity - used) break;
        used += n;
        if (i == saved) selected = count;
        ++count;
    }
    if (used) {
        lv_dropdown_set_options(settings_clock_zone_dropdown, options);
        lv_dropdown_set_selected(settings_clock_zone_dropdown, selected);
    }
    heap_caps_free(options);
}

void refresh_clock_settings_controls() {
    if (settings_clock_ntp_input) {
        lv_textarea_set_text(settings_clock_ntp_input, configured_ntp_server);
    }
    if (settings_clock_zone_dropdown && settings_clock_region_dropdown) {
        lv_dropdown_clear_options(settings_clock_region_dropdown);
        for (auto id : app::kClockRegions)
            lv_dropdown_add_option(settings_clock_region_dropdown, translated(id), LV_DROPDOWN_POS_LAST);
        lv_dropdown_add_option(settings_clock_region_dropdown, "UTC", LV_DROPDOWN_POS_LAST);
        lv_dropdown_set_selected(settings_clock_region_dropdown,
                                 app::kTimeZones[configured_time_zone_index()].region);
        refresh_clock_cities();
    }
    if (settings_clock_format_dropdown) {
        char options[128]{};
        std::snprintf(options, sizeof(options), "%s\n%s\n%s",
                      translated(app::TextId::ClockFormatLocale),
                      translated(app::TextId::ClockFormat24Hour),
                      translated(app::TextId::ClockFormat12Hour));
        lv_dropdown_set_options(settings_clock_format_dropdown, options);
        lv_dropdown_set_selected(
            settings_clock_format_dropdown,
            static_cast<uint32_t>(configured_clock_format));
    }
}

void clock_keyboard_hide() {
    if (!settings_clock_keyboard) return;
    leave_keyboard(settings_clock_keyboard);
    lv_keyboard_set_textarea(settings_clock_keyboard, nullptr);
    lv_obj_set_hidden(settings_clock_keyboard, true);
}

void clock_ntp_focus_cb(lv_event_t*) {
    if (!settings_clock_keyboard || !settings_clock_ntp_input) return;
    lv_keyboard_set_textarea(settings_clock_keyboard, settings_clock_ntp_input);
    lv_obj_set_hidden(settings_clock_keyboard, false);
    lv_obj_move_foreground(settings_clock_keyboard);
}

void clock_keyboard_ready_cb(lv_event_t*) {
    clock_keyboard_hide();
}

void clock_keyboard_cancel_cb(lv_event_t*) {
    if (settings_clock_ntp_input) {
        lv_textarea_set_text(settings_clock_ntp_input, configured_ntp_server);
    }
    clock_keyboard_hide();
}

void clock_settings_save() {
    if (!settings_clock_ntp_input || !settings_clock_zone_dropdown ||
        !settings_clock_format_dropdown) return;
    if (!settings_clock_region_dropdown || !lv_dropdown_get_option_count(settings_clock_zone_dropdown)) return;
    const auto region = lv_dropdown_get_selected(settings_clock_region_dropdown);
    const auto city = lv_dropdown_get_selected(settings_clock_zone_dropdown);
    size_t zone_index = 0, local = 0;
    for (; zone_index < app::timeZoneCount(); ++zone_index) {
        if (app::kTimeZones[zone_index].region == region && local++ == city) break;
    }
    const uint32_t format_index = lv_dropdown_get_selected(
        settings_clock_format_dropdown);
    if (zone_index >= app::timeZoneCount() ||
        format_index > static_cast<uint32_t>(
            app::ui_contract::ClockFormat::TwelveHour)) return;

    const char* server = lv_textarea_get_text(settings_clock_ntp_input);
    if (!server || !server[0]) server = app::kDefaultNtpServer;
    app::Command command{};
    command.kind = app::CommandKind::SetClockSettings;
    std::snprintf(command.ntp_server, sizeof(command.ntp_server), "%s", server);
    std::snprintf(command.time_zone, sizeof(command.time_zone), "%s",
                  app::kTimeZones[zone_index].id);
    command.clock_format = static_cast<app::ui_contract::ClockFormat>(
        format_index);
    if (app::post_command(command)) {
        std::snprintf(configured_ntp_server, sizeof(configured_ntp_server),
                      "%s", command.ntp_server);
        std::snprintf(configured_time_zone, sizeof(configured_time_zone),
                      "%s", command.time_zone);
        configured_clock_format = command.clock_format;
    }
}

void initialize_diagnostics_temperature() {
    if (diagnostics_temperature_sensor || diagnostics_temperature_ready) return;
    temperature_sensor_config_t config =
        TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&config,
                                   &diagnostics_temperature_sensor) == ESP_OK &&
        temperature_sensor_enable(diagnostics_temperature_sensor) == ESP_OK) {
        diagnostics_temperature_ready = true;
        return;
    }
    if (diagnostics_temperature_sensor) {
        temperature_sensor_uninstall(diagnostics_temperature_sensor);
        diagnostics_temperature_sensor = nullptr;
    }
}

void refresh_diagnostics(bool force = false) {
    if (!settings_diagnostics_firmware ||
        active_settings_menu != SettingsMenuId::Diagnostics ||
        active_overlay != app::ui_contract::OverlayId::SettingsMenu) return;
    const int64_t now = esp_timer_get_time();
    if (!force && now < diagnostics_next_refresh_us) return;
    diagnostics_next_refresh_us = now + 1000000;

    const esp_app_desc_t* description = esp_app_get_description();
    char text[192]{};
    std::snprintf(text, sizeof(text),
                  translated(app::TextId::AboutFirmwareFormat),
                  description->project_name, description->version);
    lv_label_set_text(settings_diagnostics_firmware, text);
    std::snprintf(text, sizeof(text),
                  translated(app::TextId::AboutBuildFormat),
                  description->date, description->time, description->idf_ver);
    lv_label_set_text(settings_diagnostics_build, text);

    esp_chip_info_t chip{};
    esp_chip_info(&chip);
    std::snprintf(text, sizeof(text),
                  translated(app::TextId::AboutChipFormat),
                  static_cast<unsigned>(chip.revision),
                  static_cast<unsigned>(chip.cores),
                  static_cast<unsigned>(CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ));
    lv_label_set_text(settings_diagnostics_chip, text);

    const uint32_t internal_kib = static_cast<uint32_t>(
        heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024);
    const uint32_t psram_kib = static_cast<uint32_t>(
        heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
    std::snprintf(text, sizeof(text),
                  translated(app::TextId::AboutMemoryFormat),
                  static_cast<unsigned>(internal_kib),
                  static_cast<unsigned>(psram_kib));
    lv_label_set_text(settings_diagnostics_memory, text);

    initialize_diagnostics_temperature();
    float celsius = 0.0f;
    if (diagnostics_temperature_ready &&
        temperature_sensor_get_celsius(diagnostics_temperature_sensor,
                                       &celsius) == ESP_OK) {
        std::snprintf(text, sizeof(text),
                      translated(app::TextId::AboutTemperatureFormat),
                      static_cast<double>(celsius));
        lv_label_set_text(settings_diagnostics_temperature, text);
    } else {
        set_translated_label(settings_diagnostics_temperature,
                             app::TextId::AboutTemperatureUnavailable);
    }
}

void refresh_led_strip_value_labels() {
    char value[12]{};
    if (settings_led_brightness_slider && settings_led_brightness_value) {
        std::snprintf(value, sizeof(value), "%ld%%",
                      static_cast<long>(lv_slider_get_value(
                          settings_led_brightness_slider)));
        lv_label_set_text(settings_led_brightness_value, value);
    }
    if (settings_led_count_slider && settings_led_count_value) {
        std::snprintf(value, sizeof(value), "%ld",
                      static_cast<long>(lv_slider_get_value(
                          settings_led_count_slider)));
        lv_label_set_text(settings_led_count_value, value);
    }
}

void refresh_led_strip_settings_controls() {
    if (settings_led_enabled_switch) {
        if (led_strip_settings.enabled)
            lv_obj_add_state(settings_led_enabled_switch, LV_STATE_CHECKED);
        else lv_obj_remove_state(settings_led_enabled_switch, LV_STATE_CHECKED);
    }
    if (settings_led_screensaver_switch) {
        if (led_strip_settings.screensaver_enabled)
            lv_obj_add_state(settings_led_screensaver_switch, LV_STATE_CHECKED);
        else lv_obj_remove_state(settings_led_screensaver_switch, LV_STATE_CHECKED);
    }
    if (settings_led_effect_dropdown) {
        char options[160]{};
        std::snprintf(options, sizeof(options), "%s\n%s\n%s\n%s",
                      translated(app::TextId::LedEffectStandardStereo),
                      translated(app::TextId::LedEffectPulseWave),
                      translated(app::TextId::LedEffectTwinkle),
                      translated(app::TextId::LedEffectStreamline));
        lv_dropdown_set_options(settings_led_effect_dropdown, options);
        lv_dropdown_set_selected(settings_led_effect_dropdown,
                                 static_cast<uint32_t>(led_strip_settings.effect));
    }
    if (settings_led_brightness_slider) {
        lv_slider_set_value(settings_led_brightness_slider,
                            led_strip_settings.brightness_percent, LV_ANIM_OFF);
    }
    if (settings_led_count_slider) {
        lv_slider_set_value(settings_led_count_slider,
                            led_strip_settings.led_count, LV_ANIM_OFF);
    }
    refresh_led_strip_value_labels();
}

void led_strip_value_changed_cb(lv_event_t*) {
    refresh_led_strip_value_labels();
}

void led_strip_settings_save_cb(lv_event_t*) {
    if (!settings_led_enabled_switch || !settings_led_screensaver_switch ||
        !settings_led_effect_dropdown || !settings_led_brightness_slider ||
        !settings_led_count_slider) return;
    app::Command command{};
    command.kind = app::CommandKind::SetLedStripSettings;
    command.led_strip.enabled = lv_obj_has_state(
        settings_led_enabled_switch, LV_STATE_CHECKED);
    command.led_strip.screensaver_enabled = lv_obj_has_state(
        settings_led_screensaver_switch, LV_STATE_CHECKED);
    command.led_strip.effect = static_cast<app::LedStripEffect>(
        std::min<uint32_t>(lv_dropdown_get_selected(settings_led_effect_dropdown),
                           static_cast<uint32_t>(app::LedStripEffect::Count) - 1U));
    command.led_strip.brightness_percent = static_cast<uint8_t>(
        lv_slider_get_value(settings_led_brightness_slider));
    command.led_strip.led_count = static_cast<uint16_t>(
        lv_slider_get_value(settings_led_count_slider));
    if (!app::post_command(command)) {
        set_translated_label(settings_menu_message,
                             app::TextId::SettingsSaveFailed);
    }
}

void save_active_settings_menu() {
    switch (active_settings_menu) {
    case SettingsMenuId::Display:
        display_settings_save_cb(nullptr);
        break;
    case SettingsMenuId::Clock:
        clock_settings_save();
        break;
    case SettingsMenuId::LedStrip:
        if (board::kHasLedStrip) led_strip_settings_save_cb(nullptr);
        break;
    default:
        break;
    }
}

void update_equalizer_preset_options() {
    if (!equalizer_preset_dropdown) return;
    char options[224]{};
    std::snprintf(options, sizeof(options),
                  "%s\nPop\nBlues\nRock\nMetal\nJazz\nCountry\nReggae\nSwing\n%s\n%s\nSoul\nDrum & Bass\nTechno\nDisco",
                  translated(app::TextId::EqualizerCustomProfile),
                  translated(app::TextId::EqualizerVoiceProfile),
                  translated(app::TextId::EqualizerPlaylistProfile));
    lv_dropdown_set_options(equalizer_preset_dropdown, options);
}

void refresh_equalizer_controls() {
    equalizer_controls_updating = true;
    if (equalizer_preset_dropdown) {
        lv_dropdown_set_selected(equalizer_preset_dropdown,
            static_cast<uint32_t>(equalizer_settings.preset));
    }
    for (size_t band = 0; band < app::kEqualizerBandCount; ++band) {
        if (equalizer_sliders[band]) {
            lv_slider_set_value(equalizer_sliders[band],
                                equalizer_settings.bands_db[band], LV_ANIM_OFF);
            if (equalizer_settings.preset == app::EqualizerPreset::Playlist)
                lv_obj_add_state(equalizer_sliders[band], LV_STATE_DISABLED);
            else
                lv_obj_remove_state(equalizer_sliders[band], LV_STATE_DISABLED);
        }
        if (equalizer_value_labels[band]) {
            char value[12]{};
            std::snprintf(value, sizeof(value), "%+d dB",
                          equalizer_settings.bands_db[band]);
            lv_label_set_text(equalizer_value_labels[band], value);
        }
    }
    equalizer_controls_updating = false;
}

void post_equalizer_settings() {
    app::Command command{};
    command.kind = app::CommandKind::SetEqualizer;
    command.equalizer = equalizer_settings;
    if (!app::post_command(command)) {
        set_settings_status(app::TextId::SettingsSaveFailed);
    }
}

void equalizer_preset_changed_cb(lv_event_t*) {
    if (equalizer_controls_updating || !equalizer_preset_dropdown) return;
    const auto preset = static_cast<app::EqualizerPreset>(
        std::min<uint32_t>(lv_dropdown_get_selected(equalizer_preset_dropdown),
            static_cast<uint32_t>(app::EqualizerPreset::Count) - 1U));
    equalizer_settings.preset = preset;
    if (preset != app::EqualizerPreset::Playlist)
        app::setEqualizerPresetBands(equalizer_settings, preset);
    refresh_equalizer_controls();
    post_equalizer_settings();
}

void equalizer_band_changed_cb(lv_event_t* event) {
    if (equalizer_controls_updating) return;
    const size_t band = reinterpret_cast<uintptr_t>(
        lv_event_get_user_data(event));
    if (band >= app::kEqualizerBandCount || !equalizer_sliders[band]) return;
    equalizer_settings.bands_db[band] = static_cast<int8_t>(
        lv_slider_get_value(equalizer_sliders[band]));
    equalizer_settings.custom_bands_db[band] = equalizer_settings.bands_db[band];
    equalizer_settings.preset = app::EqualizerPreset::Custom;
    // Do not rewrite every slider while one of them is being dragged.  LVGL
    // would otherwise briefly release/reacquire the knob and make touch and
    // encoder adjustment feel notchy.
    equalizer_controls_updating = true;
    if (equalizer_preset_dropdown) {
        lv_dropdown_set_selected(equalizer_preset_dropdown,
                                 static_cast<uint32_t>(app::EqualizerPreset::Custom));
    }
    if (equalizer_value_labels[band]) {
        char value[12]{};
        std::snprintf(value, sizeof(value), "%+d dB",
                      equalizer_settings.bands_db[band]);
        lv_label_set_text(equalizer_value_labels[band], value);
    }
    equalizer_controls_updating = false;
    post_equalizer_settings();
}

app::TextId source_text(app::ui_contract::MediaSource source) {
    using app::ui_contract::MediaSource;
    switch (source) {
    case MediaSource::Web: return app::TextId::InternetRadioLabel;
    case MediaSource::Sd: return app::TextId::SdCardLabel;
    case MediaSource::Dlna: return app::TextId::DlnaLabel;
    case MediaSource::Bluetooth: return app::TextId::BluetoothSourceLabel;
    case MediaSource::Count: break;
    }
    return app::TextId::InternetRadioLabel;
}

app::TextId output_text(app::ui_contract::AudioOutput output) {
    using app::ui_contract::AudioOutput;
    switch (output) {
    case AudioOutput::DacAndBluetooth:
        return app::TextId::OutputDacAndBluetooth;
    case AudioOutput::DacOnly: return app::TextId::OutputDacOnly;
    case AudioOutput::BluetoothOnly: return app::TextId::OutputBluetoothOnly;
    case AudioOutput::Count: break;
    }
    return app::TextId::OutputDacAndBluetooth;
}

void render_audio_output() {
    for (lv_obj_t* object :
         skin_bindings.values[app::ui_contract::index(
             app::ui_contract::ValueId::OutputName)].objects) {
        set_translated_label(object, output_text(shown_audio_output));
    }
    for (size_t index = 0;
         index < static_cast<size_t>(app::ui_contract::AudioOutput::Count);
         ++index) {
        if (!output_option_buttons[index]) continue;
        if (index == static_cast<size_t>(shown_audio_output)) {
            lv_obj_add_state(output_option_buttons[index], LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(output_option_buttons[index], LV_STATE_CHECKED);
        }
    }
}

lv_obj_t* make_translated_label(lv_obj_t* parent, app::TextId id, ColorRole role) {
    lv_obj_t* label = make_label(parent, translated(id), role);
    lv_label_set_translation_tag(label, app::textTag(id));
    return label;
}

void set_translated_label(lv_obj_t* label, app::TextId id) {
    if (label) lv_label_set_translation_tag(label, app::textTag(id));
}

void set_formatted_label(lv_obj_t* label, app::TextId id, const char* detail) {
    if (!label) return;
    if (!detail || !detail[0]) {
        set_translated_label(label, id);
        return;
    }
    char text[128];
    std::snprintf(text, sizeof(text), translated(id), detail);
    lv_label_set_text(label, text);
}

void set_state_text(app::TextId id, const char* detail = nullptr) {
    state_text_id = id;
    std::snprintf(state_text_detail, sizeof(state_text_detail), "%s", detail ? detail : "");
    set_formatted_label(state_label, state_text_id, state_text_detail);
}

void set_wifi_password_status(app::TextId id, const char* detail = nullptr) {
    wifi_password_status_id = id;
    std::snprintf(wifi_password_status_detail, sizeof(wifi_password_status_detail), "%s",
                  detail ? detail : "");
    set_formatted_label(wifi_password_status_label, wifi_password_status_id,
                        wifi_password_status_detail);
}

app::TextId weather_condition_text(uint16_t code) {
    if (code == 0) return app::TextId::WeatherConditionClear;
    if (code == 1) return app::TextId::WeatherConditionMostlyClear;
    if (code == 2) return app::TextId::WeatherConditionPartlyCloudy;
    if (code == 3) return app::TextId::WeatherConditionOvercast;
    if (code == 45 || code == 48) return app::TextId::WeatherConditionFog;
    if (code >= 51 && code <= 57) return app::TextId::WeatherConditionDrizzle;
    if ((code >= 61 && code <= 67)) return app::TextId::WeatherConditionRain;
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) {
        return app::TextId::WeatherConditionSnow;
    }
    if (code >= 80 && code <= 82) return app::TextId::WeatherConditionShowers;
    if (code == 95 || code == 96 || code == 99) {
        return app::TextId::WeatherConditionThunderstorm;
    }
    return app::TextId::WeatherConditionUnknown;
}

void weather_units_changed_cb(lv_event_t*) {
    app::Command command{};
    command.kind = app::CommandKind::SetWeatherUnits;
    command.weather_units = static_cast<app::ui_contract::WeatherUnits>(
        lv_dropdown_get_selected(settings_weather_units));
    if (!app::post_command(command)) {
        lv_dropdown_set_selected(settings_weather_units, static_cast<uint16_t>(shown_weather.units));
        set_translated_label(settings_weather_status, app::TextId::SettingsSaveFailed);
    }
}

void render_weather_settings() {
    if (!settings_weather_status) return;
    if (settings_weather_units && !lv_dropdown_is_open(settings_weather_units)) {
        lv_dropdown_set_selected(settings_weather_units, static_cast<uint16_t>(shown_weather.units));
    }
    if (shown_weather.settings_busy) {
        set_translated_label(settings_weather_status,
                             app::TextId::WeatherLocationSearching);
    } else if (shown_weather_status_id == app::TextId::WeatherLocationSaved &&
               shown_weather.location[0]) {
        char saved_status[128]{};
        std::snprintf(saved_status, sizeof(saved_status), "%s\n%s",
                      translated(app::TextId::WeatherLocationSaved),
                      shown_weather.location);
        lv_label_set_text(settings_weather_status, saved_status);
    } else if (shown_weather_status_id == app::TextId::WeatherLocationNotFound ||
               shown_weather_status_id == app::TextId::SettingsSaveFailed) {
        set_translated_label(settings_weather_status, shown_weather_status_id);
    } else if (shown_weather.configured && shown_weather.location[0]) {
        lv_label_set_text(settings_weather_status, shown_weather.location);
    } else {
        set_translated_label(settings_weather_status,
                             app::TextId::WeatherConfigure);
    }
    if (settings_weather_input && shown_weather.query[0] &&
        !lv_obj_has_state(settings_weather_input, LV_STATE_FOCUSED)) {
        lv_textarea_set_text(settings_weather_input, shown_weather.query);
    }
    if (settings_weather_country) {
        lv_dropdown_set_selected(settings_weather_country,
            static_cast<uint32_t>(app::weatherCountrySelection(
                shown_weather.country_code)));
        lv_obj_set_style_text_color(
            settings_weather_country,
            lv_color_hex(theme_color(
                lv_dropdown_get_selected(settings_weather_country) == 0
                    ? ColorRole::Muted : ColorRole::OnPrimary)),
            LV_PART_MAIN);
    }
}

void weather_country_changed_cb(lv_event_t*) {
    if (!settings_weather_country) return;
    lv_obj_set_style_text_color(
        settings_weather_country,
        lv_color_hex(theme_color(
            lv_dropdown_get_selected(settings_weather_country) == 0
                ? ColorRole::Muted : ColorRole::OnPrimary)),
        LV_PART_MAIN);
}

void update_weather_country_options() {
    if (settings_weather_units) {
        char choices[160]{};
        std::snprintf(choices, sizeof(choices), "%s\n%s\nUS\nRU",
                      translated(app::TextId::WeatherCountryAutomatic),
                      translated(app::TextId::WeatherMetric));
        lv_dropdown_set_options(settings_weather_units, choices);
        lv_dropdown_set_selected(settings_weather_units, static_cast<uint16_t>(shown_weather.units));
    }
    if (!settings_weather_country) return;
    char options[1024]{};
    size_t used = static_cast<size_t>(std::snprintf(
        options, sizeof(options), "%s",
        translated(app::TextId::WeatherCountryLabel)));
    for (size_t index = 0;
         index < app::kWeatherCountryCodeCount && used < sizeof(options);
         ++index) {
        const int written = std::snprintf(
            options + used, sizeof(options) - used, "\n%s",
            app::kWeatherCountryCodes[index]);
        if (written <= 0 || static_cast<size_t>(written) >= sizeof(options) - used) {
            break;
        }
        used += static_cast<size_t>(written);
    }
    lv_dropdown_set_options(settings_weather_country, options);
    lv_dropdown_set_selected(settings_weather_country,
        static_cast<uint32_t>(app::weatherCountrySelection(
            shown_weather.country_code)));
    weather_country_changed_cb(nullptr);
}

app::TextId weather_weekday_text(uint8_t weekday) {
    constexpr app::TextId kWeekdays[] = {
        app::TextId::WeekdaySunday, app::TextId::WeekdayMonday,
        app::TextId::WeekdayTuesday, app::TextId::WeekdayWednesday,
        app::TextId::WeekdayThursday, app::TextId::WeekdayFriday,
        app::TextId::WeekdaySaturday,
    };
    return weekday < std::size(kWeekdays) ? kWeekdays[weekday]
                                          : app::TextId::WeekdaySunday;
}

app::TextId weather_month_text(uint8_t month) {
    constexpr app::TextId kMonths[] = {
        app::TextId::MonthJanuary, app::TextId::MonthFebruary,
        app::TextId::MonthMarch, app::TextId::MonthApril,
        app::TextId::MonthMay, app::TextId::MonthJune,
        app::TextId::MonthJuly, app::TextId::MonthAugust,
        app::TextId::MonthSeptember, app::TextId::MonthOctober,
        app::TextId::MonthNovember, app::TextId::MonthDecember,
    };
    return month >= 1 && month <= std::size(kMonths)
        ? kMonths[month - 1] : app::TextId::MonthJanuary;
}

bool parse_weather_date(const char* date, int& year, uint8_t& month,
                        uint8_t& day, uint8_t& weekday) {
    int parsed_month = 0;
    int parsed_day = 0;
    char trailing = '\0';
    if (!date || std::sscanf(date, "%d-%d-%d%c", &year, &parsed_month,
                             &parsed_day, &trailing) != 3 ||
        year < 1970 || year > 9999 || parsed_month < 1 || parsed_month > 12) {
        return false;
    }
    constexpr uint8_t kMonthDays[] = {31, 28, 31, 30, 31, 30,
                                      31, 31, 30, 31, 30, 31};
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    const int maximum_day = kMonthDays[parsed_month - 1] +
        (parsed_month == 2 && leap ? 1 : 0);
    if (parsed_day < 1 || parsed_day > maximum_day) return false;

    // Gregorian weekday calculation: 0=Sunday ... 6=Saturday.
    constexpr uint8_t kMonthOffsets[] = {0, 3, 2, 5, 0, 3,
                                         5, 1, 4, 6, 2, 4};
    int weekday_year = year;
    if (parsed_month < 3) --weekday_year;
    weekday = static_cast<uint8_t>((weekday_year + weekday_year / 4 -
        weekday_year / 100 + weekday_year / 400 +
        kMonthOffsets[parsed_month - 1] + parsed_day) % 7);
    month = static_cast<uint8_t>(parsed_month);
    day = static_cast<uint8_t>(parsed_day);
    return true;
}

void format_weather_date(char* output, size_t output_size, const char* date) {
    if (!output || !output_size) return;
    output[0] = '\0';
    int year = 0;
    uint8_t month = 0;
    uint8_t day = 0;
    uint8_t weekday = 0;
    if (!parse_weather_date(date, year, month, day, weekday)) {
        std::snprintf(output, output_size, "--");
        return;
    }
    const app::LanguageInfo* language = language_registry
        ? language_registry->at(current_language) : nullptr;
    const char* language_code = language ? language->code : "hu";
    const bool hungarian = language_code[0] == 'h' && language_code[1] == 'u' &&
        (language_code[2] == '\0' || language_code[2] == '-');
    char long_date[128]{};
    if (hungarian) {
        std::snprintf(long_date, sizeof(long_date), "%04d. %s %u., %s", year,
                      translated(weather_month_text(month)),
                      static_cast<unsigned>(day),
                      translated(weather_weekday_text(weekday)));
    } else {
        std::snprintf(long_date, sizeof(long_date), "%s, %s %u, %04d",
                      translated(weather_weekday_text(weekday)),
                      translated(weather_month_text(month)),
                      static_cast<unsigned>(day), year);
    }

    char names[192]{};
    if (namedays_enabled && nameday_registry &&
        nameday_registry->forDate(month, day, names, sizeof(names))) {
        char nameday[224]{};
        std::snprintf(nameday, sizeof(nameday),
                      translated(app::TextId::WeatherNamedayFormat), names);
        std::snprintf(output, output_size, "%s · %s", long_date, nameday);
    } else {
        std::snprintf(output, output_size, "%s", long_date);
    }
}

void request_weather_refresh(bool force) {
    app::Command command{};
    command.kind = app::CommandKind::RefreshWeather;
    command.enabled = force;
    if (!app::post_command(command) && shown_weather.configured) {
        shown_weather.load_state = shown_weather.updated_epoch
            ? app::ui_contract::WeatherLoadState::Stale
            : app::ui_contract::WeatherLoadState::Error;
        render_weather();
    }
}

void render_weather() {
    using app::ui_contract::WeatherLoadState;
    if (!weather_status_label || !weather_data_container) {
        render_weather_settings();
        return;
    }

    const bool has_data = shown_weather.updated_epoch != 0;
    const app::TextId status =
        !shown_weather.configured ? app::TextId::WeatherConfigure
        : !has_data && (shown_weather.load_state == WeatherLoadState::Idle ||
                        shown_weather.load_state == WeatherLoadState::Loading)
            ? app::TextId::WeatherLoading
        : shown_weather.load_state == WeatherLoadState::Error
            ? app::TextId::WeatherError
        : shown_weather.load_state == WeatherLoadState::Stale
            ? app::TextId::WeatherStale
        : app::TextId::None;
    lv_obj_set_hidden(weather_data_container, !has_data);
    lv_obj_set_hidden(weather_status_label, status == app::TextId::None);
    if (weather_configure_button) {
        lv_obj_set_hidden(weather_configure_button, shown_weather.configured);
    }
    if (status != app::TextId::None) set_translated_label(weather_status_label, status);

    if (has_data) {
        lv_label_set_text(weather_location_label, shown_weather.location);
        lv_image_set_src(weather_current_icon_label,
                         ui::weatherIconForCode(
                             shown_weather.current_condition_code,
                             shown_weather.current_is_day));
        char text[128]{};
        using namespace app::ui_contract;
        const auto units = effectiveUnits(shown_weather.units, shown_weather.region);
        const bool us = units == WeatherUnits::US;
        const bool ru = units == WeatherUnits::RU;
        std::snprintf(text, sizeof(text), us ? "%.1f °F" : "%.1f °C",
                      weatherTemperature(shown_weather.current_tenths_c, us));
        lv_label_set_text(weather_current_temperature_label, text);
        set_translated_label(weather_current_condition_label,
                             weather_condition_text(shown_weather.current_condition_code));
        char feels[48]{};
        char humidity[48]{};
        char wind[48]{};
        char pressure[48]{};
        std::snprintf(feels, sizeof(feels), translated(us ? app::TextId::WeatherFeelsLikeUS : app::TextId::WeatherFeelsLikeFormat),
                      weatherTemperature(shown_weather.apparent_tenths_c, us));
        std::snprintf(humidity, sizeof(humidity),
                      translated(app::TextId::WeatherHumidityFormat),
                      static_cast<unsigned>(shown_weather.current_humidity_percent));
        std::snprintf(wind, sizeof(wind), translated(us ? app::TextId::WeatherWindUS :
                      ru ? app::TextId::WeatherWindRU : app::TextId::WeatherWindFormat),
                      weatherSpeed(shown_weather.wind_tenths_kmh, units));
        if (us) {
            std::snprintf(pressure, sizeof(pressure), translated(app::TextId::WeatherPressureUS),
                          weatherPressureInHg(shown_weather.pressure_tenths_hpa));
        } else if (ru) {
            std::snprintf(pressure, sizeof(pressure), translated(app::TextId::WeatherPressureRU),
                          weatherPressureMmHg(shown_weather.surface_tenths_hpa));
        } else {
            std::snprintf(pressure, sizeof(pressure), translated(app::TextId::WeatherPressureFormat),
                          static_cast<unsigned>((shown_weather.pressure_tenths_hpa + 5) / 10));
        }
        lv_label_set_text(weather_current_feels_label, feels);
        lv_label_set_text(weather_current_humidity_label, humidity);
        lv_label_set_text(weather_current_wind_label, wind);
        lv_label_set_text(weather_current_pressure_label, pressure);
        char date_text[384]{};
        format_weather_date(date_text, sizeof(date_text), shown_weather.days[0].date);
        lv_label_set_text(weather_current_date_label, date_text);

        std::time_t updated = static_cast<std::time_t>(shown_weather.updated_epoch);
        std::tm local{};
        localtime_r(&updated, &local);
        char time_text[16]{};
        std::strftime(time_text, sizeof(time_text), "%H:%M", &local);
        std::snprintf(text, sizeof(text), translated(app::TextId::WeatherUpdatedFormat),
                      time_text);
        lv_label_set_text(weather_updated_label, text);

        for (size_t index = 0; index < 4; ++index) {
            const auto& day = shown_weather.days[index + 1];
            const char* date = day.date[0] && std::strlen(day.date) == 10
                ? day.date + 5 : "--";
            lv_label_set_text(weather_forecast_date_labels[index], date);
            lv_image_set_src(weather_forecast_icon_labels[index],
                             ui::weatherIconForCode(day.condition_code, true));
            std::snprintf(text, sizeof(text),
                          translated(us ? app::TextId::WeatherRangeUS : app::TextId::WeatherRangeFormat),
                          weatherTemperature(day.minimum_tenths_c, us),
                          weatherTemperature(day.maximum_tenths_c, us));
            lv_label_set_text(weather_forecast_temperature_labels[index], text);
            std::snprintf(text, sizeof(text), "%u%%",
                          static_cast<unsigned>(day.humidity_percent));
            lv_label_set_text(weather_forecast_humidity_labels[index], text);
        }
    }
    render_weather_settings();
}

void weather_configure_cb(lv_event_t*) {
    open_settings_menu(SettingsMenuId::Weather);
}

void show_metadata_placeholder() {
    metadata_is_placeholder = true;
    set_translated_label(metadata_label, app::TextId::NoTrackInfo);
    if (track_title_label) lv_label_set_text(track_title_label, "");
}

void copy_trimmed_metadata(char* destination, size_t capacity,
                           const char* begin, const char* end) {
    if (!destination || !capacity) return;
    destination[0] = '\0';
    if (!begin) return;
    if (!end) end = begin + std::strlen(begin);
    while (begin < end && (*begin == ' ' || *begin == '\t')) ++begin;
    while (end > begin && (end[-1] == ' ' || end[-1] == '\t')) --end;
    const size_t length = std::min<size_t>(static_cast<size_t>(end - begin), capacity - 1);
    std::memcpy(destination, begin, length);
    destination[length] = '\0';
}

// Filter only the display copy. Artwork lookup and the WebUI use the original metadata.
void set_metadata_label(lv_obj_t* label, char* text) {
    const lv_font_t* font = lv_obj_get_style_text_font(label, LV_PART_MAIN);
    char* out = text;
    uint32_t cursor = 0;
    while (text[cursor]) {
        const uint32_t start = cursor;
        const uint32_t cp = lv_text_encoded_next(text, &cursor);
        if (cp >= 32 && cp < 127) {
            *out++ = static_cast<char>(cp);
            continue;
        }
        if (cp < 160 || cp == 0xfffd) continue;
        lv_font_glyph_dsc_t glyph{};
        if (lv_font_get_glyph_dsc(font, &glyph, cp, 0) && !glyph.is_placeholder) {
            const size_t bytes = cursor - start;
            std::memmove(out, text + start, bytes);
            out += bytes;
        } else if (cp == 0x02bb || cp == 0x02bc || cp == 0x2018 || cp == 0x2019) {
            *out++ = '\'';
        } else if (cp == 0x2013 || cp == 0x2014) {
            *out++ = '-';
        }
    }
    *out = 0;
    lv_label_set_text(label, text);
}

void show_track_metadata(const app::UiEvent& event) {
    char artist[sizeof(event.text)]{};
    char title[sizeof(event.text)]{};
    if (event.metadata_structured) {
        copy_trimmed_metadata(artist, sizeof(artist), event.text, nullptr);
        copy_trimmed_metadata(title, sizeof(title), event.secondary_text, nullptr);
    } else {
        const char* separator = std::strstr(event.text, " - ");
        if (separator) {
            copy_trimmed_metadata(artist, sizeof(artist), event.text, separator);
            copy_trimmed_metadata(title, sizeof(title), separator + 3, nullptr);
        } else {
            copy_trimmed_metadata(title, sizeof(title), event.text, nullptr);
        }
    }
    metadata_is_placeholder = false;
    set_metadata_label(metadata_label, artist);
    set_metadata_label(track_title_label, title);
}

void update_language_dropdowns() {
    for (size_t i = 0; i < language_dropdown_count; ++i) {
        lv_dropdown_set_selected(language_dropdowns[i], current_language);
    }
}

void encoder_focus_visual_cb(lv_event_t* event) {
    if (lv_event_get_code(event) != LV_EVENT_STATE_CHANGED) return;
    lv_obj_t* object = lv_event_get_target_obj(event);
    const bool focused = lv_obj_has_state(object, LV_STATE_FOCUS_KEY);
    const uint32_t child_count = lv_obj_get_child_count(object);
    for (uint32_t index = 0; index < child_count; ++index) {
        lv_obj_t* child = lv_obj_get_child(object,
                                           static_cast<int32_t>(index));
        if (focused) lv_obj_add_state(child, LV_STATE_USER_1);
        else lv_obj_remove_state(child, LV_STATE_USER_1);
    }
}

void add_focus(lv_group_t* group, lv_obj_t* object) {
    if (!group || !object) return;
    lv_group_add_obj(group, object);
    lv_obj_set_scroll_on_focus(object, true);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    // BT and DLNA rebuild their focus groups as devices come and go.
    // Reuse the handler already installed on each persistent row.
    for (uint32_t i = 0; i < lv_obj_get_event_count(object); ++i) {
        if (lv_event_dsc_get_cb(lv_obj_get_event_dsc(object, i)) == encoder_focus_visual_cb)
            return;
    }
    lv_obj_set_style_bg_color(object, lv_color_white(), LV_STATE_FOCUS_KEY);
    lv_obj_set_style_text_color(object, lv_color_black(), LV_STATE_FOCUS_KEY);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(object, 0, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_opa(object, LV_OPA_TRANSP, LV_STATE_FOCUS_KEY);
    const uint32_t child_count = lv_obj_get_child_count(object);
    for (uint32_t index = 0; index < child_count; ++index) {
        lv_obj_set_style_text_color(
            lv_obj_get_child(object, static_cast<int32_t>(index)),
            lv_color_black(), LV_STATE_USER_1);
    }
#else
    themed_background(object, ColorRole::Active, LV_STATE_FOCUS_KEY);
    themed_text(object, ColorRole::OnPrimary, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(object, 0, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_opa(object, LV_OPA_TRANSP, LV_STATE_FOCUS_KEY);
    const uint32_t child_count = lv_obj_get_child_count(object);
    for (uint32_t index = 0; index < child_count; ++index) {
        themed_text(lv_obj_get_child(object, static_cast<int32_t>(index)),
                    ColorRole::OnPrimary, LV_STATE_USER_1);
    }
#endif
    lv_obj_add_event_cb(object, encoder_focus_visual_cb,
                        LV_EVENT_STATE_CHANGED, nullptr);
}
void activate_encoder_group(lv_group_t* group) {
    if (!encoder_input || !group) return;
    lv_group_t* previous = lv_indev_get_group(encoder_input);
    if (previous && previous != group) {
        lv_group_set_editing(previous, false);
        if (lv_obj_t* focused = lv_group_get_focused(previous)) {
            lv_obj_remove_state(focused, LV_STATE_FOCUS_KEY);
        }
    }
    lv_indev_set_group(encoder_input, group);
    lv_group_set_editing(group, false);
    if (!lv_group_get_focused(group)) lv_group_focus_next(group);
    if (lv_obj_t* focused = lv_group_get_focused(group)) {
        if (encoder_playlist_list_mode &&
            active_page == app::ui_contract::PageId::Playlist) {
            // The custom-drawn list paints its own row cursor.  Suppress the
            // generic LVGL focus outline while browsing rows.
            lv_obj_remove_state(focused, LV_STATE_FOCUS_KEY);
        } else if (encoder_navigation_mode) {
            // The group can retain focus while hidden. Reassert keyboard focus
            // so the restored page immediately has a visible encoder cursor.
            lv_obj_add_state(focused, LV_STATE_FOCUS_KEY);
            lv_obj_scroll_to_view_recursive(focused, LV_ANIM_OFF);
        } else {
            lv_obj_remove_state(focused, LV_STATE_FOCUS_KEY);
        }
    }
}

void restore_encoder_focus_group() {
    if (wifi_setup_active) {
        activate_encoder_group(wifi_form_open
            ? wifi_password_focus_group : wifi_scan_focus_group);
        return;
    }
    if (active_overlay != app::ui_contract::OverlayId::Count) {
        activate_encoder_group(
            overlay_focus_groups[app::ui_contract::index(active_overlay)]);
        return;
    }
    activate_encoder_group(page_focus_groups[app::ui_contract::index(active_page)]);
}

lv_group_t* active_focus_group() {
    if (wifi_setup_active) {
        return wifi_form_open ? wifi_password_focus_group : wifi_scan_focus_group;
    }
    if (active_overlay != app::ui_contract::OverlayId::Count) {
        return overlay_focus_groups[app::ui_contract::index(active_overlay)];
    }
    return page_focus_groups[app::ui_contract::index(active_page)];
}

void set_encoder_navigation_mode(bool enabled) {
    encoder_navigation_mode = enabled;
    if (!enabled) {
        player_encoder_navigation = false;
        encoder_playlist_list_mode = false;
        encoder_playlist_delta_pending = 0;
    }
    if (lv_group_t* group = active_focus_group()) lv_group_set_editing(group, false);
    restore_encoder_focus_group();
    ESP_LOGI(kTag, "encoder mode: %s", enabled ? "MENU" : "VOLUME");
}

void activate_encoder_selection() {
    if (encoder_playlist_list_mode &&
        active_page == app::ui_contract::PageId::Playlist &&
        active_overlay == app::ui_contract::OverlayId::Count) {
        activate_playlist_index(playlist_cursor_index);
        return;
    }
    lv_group_t* group = active_focus_group();
    lv_obj_t* focused = group ? lv_group_get_focused(group) : nullptr;
    if (!focused || lv_obj_has_state(focused, LV_STATE_DISABLED)) return;
    if (lv_obj_check_type(focused, &lv_slider_class)) {
        lv_group_set_editing(group, !lv_group_get_editing(group));
        return;
    }
    if (lv_obj_check_type(focused, &lv_dropdown_class)) {
        // LVGL commits its provisional selection and emits VALUE_CHANGED
        // with the selected index on RELEASED.
        if (lv_dropdown_is_open(focused)) lv_obj_send_event(focused, LV_EVENT_RELEASED, encoder_input);
        else lv_dropdown_open(focused);
        return;
    }
    lv_obj_t* keyboard = nullptr;
    if (lv_obj_check_type(focused, &lv_keyboard_class)) {
        keyboard = focused;
        if (lv_group_get_editing(group)) {
            uint32_t key = lv_keyboard_get_selected_button(keyboard);
            if (key != LV_BUTTONMATRIX_BUTTON_NONE)
                lv_obj_send_event(keyboard, LV_EVENT_VALUE_CHANGED, &key);
            return;
        }
    } else if (lv_obj_check_type(focused, &lv_textarea_class)) {
        if (focused == settings_clock_ntp_input) keyboard = settings_clock_keyboard;
        else if (focused == settings_weather_input) keyboard = settings_weather_keyboard;
        else if (focused == bluetooth_alias_input) keyboard = bluetooth_keyboard;
        else if (focused == wifi_name_input || focused == wifi_password_input) keyboard = wifi_keyboard;
        if (keyboard) lv_obj_send_event(focused, LV_EVENT_CLICKED, encoder_input);
    }
    if (keyboard && lv_keyboard_get_textarea(keyboard) && lv_obj_is_visible(keyboard)) {
        lv_group_focus_obj(keyboard);
        lv_group_set_editing(group, true);
        lv_obj_add_state(keyboard, LV_STATE_FOCUS_KEY);
        if (lv_keyboard_get_selected_button(keyboard) == LV_BUTTONMATRIX_BUTTON_NONE)
            lv_group_send_data(group, LV_KEY_RIGHT);
        return;
    }
    lv_obj_send_event(focused, LV_EVENT_PRESSED, encoder_input);
    if (!lv_obj_is_valid(focused)) return;
    lv_obj_send_event(focused, LV_EVENT_RELEASED, encoder_input);
    if (!lv_obj_is_valid(focused)) return;
    lv_obj_send_event(focused, LV_EVENT_CLICKED, encoder_input);
    ESP_LOGI(kTag, "encoder short click: activate focused control");
}

void bind_page(app::ui_contract::PageId page, lv_obj_t* object) {
    if (!skin_adapter.bindPage(page, object)) {
        ESP_LOGE(kTag, "could not bind skin page=%s", ui::skin::pageName(page));
    }
}

void bind_overlay(app::ui_contract::OverlayId overlay, lv_obj_t* object) {
    if (!skin_adapter.bindOverlay(overlay, object)) {
        ESP_LOGE(kTag, "could not bind skin overlay=%s",
                 ui::skin::overlayName(overlay));
    }
}

void bind_control(app::ui_contract::ControlId control, lv_obj_t* object) {
    if (!skin_adapter.bindControl(control, object)) {
        ESP_LOGW(kTag, "too many skin objects for control=%s",
                 ui::skin::controlName(control));
    }
}

void bind_value(app::ui_contract::ValueId value, lv_obj_t* object) {
    if (!skin_adapter.bindValue(value, object)) {
        ESP_LOGW(kTag, "too many skin objects for value=%s", ui::skin::valueName(value));
    }
}

void skin_action_handler(app::ui_contract::ActionId action, lv_obj_t*,
                         lv_event_code_t, void*) {
    dispatch_action(action);
}

lv_obj_t* make_icon_button(lv_obj_t* parent, const char* symbol, int width, int height,
                           app::ui_contract::ControlId control,
                           app::ui_contract::ActionId action, lv_group_t* focus_group,
                           bool enabled = true) {
    lv_obj_t* button = lv_button_create(parent);
    lv_obj_set_size(button, width, height);
    themed_background(button, ColorRole::Primary);
    lv_obj_set_style_radius(button, 7, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    if (!skin_adapter.bindAction(button, action)) {
        ESP_LOGE(kTag, "could not bind action=%u",
                 static_cast<unsigned>(action));
    }
    lv_obj_t* label = make_label(button, symbol, ColorRole::OnPrimary);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_center(label);
    if (!enabled) lv_obj_add_state(button, LV_STATE_DISABLED);
    bind_control(control, button);
    add_focus(focus_group, button);
    return button;
}

void style_header_button(lv_obj_t* button) {
    if (!button) return;
    // Header controls float directly on the single page background. Encoder
    // focus temporarily paints the common filled focus state behind them.
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    const uint32_t child_count = lv_obj_get_child_count(button);
    for (uint32_t index = 0; index < child_count; ++index) {
        lv_obj_t* child = lv_obj_get_child(button, static_cast<int32_t>(index));
        themed_text(child, ColorRole::Accent);
    }
}

constexpr uint8_t wifi_signal_level(bool connected, int16_t rssi, uint8_t previous) {
    if (!connected) return 0;
    if (rssi >= 0) return 1;
    // The dot means connected. Each additional arc needs a stronger signal.
    // Keep a lit arc for another 2 dB to avoid flicker near a threshold.
    constexpr int thresholds[] = {-75, -67, -55};
    uint8_t level = 1;
    for (int threshold : thresholds) {
        const int minimum = threshold - (previous > level ? 2 : 0);
        if (rssi < minimum) break;
        ++level;
    }
    return level;
}

void draw_wifi_signal(lv_event_t* event) {
    lv_obj_t* icon = lv_event_get_target_obj(event);
    lv_layer_t* layer = lv_event_get_layer(event);
    lv_area_t area{};
    lv_obj_get_coords(icon, &area);
    const lv_point_t center{(area.x1 + area.x2) / 2, area.y2 - 2};
    const lv_color_t lit = lv_obj_get_style_text_color(icon, LV_PART_MAIN);
    const lv_color_t grey = lv_color_hex(theme_color(ColorRole::Muted));

    lv_draw_rect_dsc_t dot;
    lv_draw_rect_dsc_init(&dot);
    dot.radius = LV_RADIUS_CIRCLE;
    dot.bg_color = shown_wifi_level ? lit : grey;
    dot.bg_opa = shown_wifi_level ? LV_OPA_COVER : LV_OPA_60;
    const lv_area_t dot_area{center.x - 1, center.y - 1, center.x + 1, center.y + 1};
    lv_draw_rect(layer, &dot, &dot_area);

    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.center = center;
    arc.start_angle = 220;
    arc.end_angle = 320;

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    arc.width = 1;
    arc.rounded = false;
    for (int ring = 1; ring <= 3; ++ring) {
        const bool active = shown_wifi_level > ring;
        arc.radius = 1 + 3 * ring;
        arc.color = active ? lit : grey;
        arc.opa = active ? LV_OPA_COVER : LV_OPA_40;
        lv_draw_arc(layer, &arc);
    }
#else
    arc.width = 2;
    arc.rounded = true;
    for (int ring = 1; ring <= 3; ++ring) {
        const bool active = shown_wifi_level > ring;
        arc.radius = 2 + 4 * ring;
        arc.color = active ? lit : grey;
        arc.opa = active ? LV_OPA_COVER : LV_OPA_60;
        lv_draw_arc(layer, &arc);
    }
#endif
}

void style_modal_card(lv_obj_t* card) {
    if (!card) return;
    // Modal cards deliberately share the page fill, but retain a clear frame
    // so they cannot visually disappear into the new single-canvas layout.
    themed_outline(card, ColorRole::Accent);
    lv_obj_set_style_outline_width(card, 2, 0);
    lv_obj_set_style_outline_pad(card, 0, 0);
    lv_obj_set_style_outline_opa(card, LV_OPA_COVER, 0);
}

void format_artwork_detail_audio(const char* source, char* destination,
                                 size_t capacity) {
    if (!destination || !capacity) return;
    destination[0] = '\0';
    if (!source) return;
    size_t used = 0;
    unsigned separator = 0;
    for (const char* cursor = source; *cursor && used + 1 < capacity;) {
        if (cursor[0] == ' ' && cursor[1] == '|' && cursor[2] == ' ') {
            ++separator;
            // The detail view has a deliberately compact two-line telemetry
            // area. Codec, rate, bit depth and channel count are useful here;
            // bitrate is already available on the main player and would take
            // space away from the transport controls.
            if (separator > 3) break;
            const char* replacement = separator % 2 == 0 ? "\n" : " | ";
            for (const char* character = replacement;
                 *character && used + 1 < capacity; ++character)
                destination[used++] = *character;
            cursor += 3;
            continue;
        }
        destination[used++] = *cursor++;
    }
    destination[used] = '\0';
}

void refresh_artwork_detail_text() {
    if (artwork_detail_station)
        lv_label_set_text(artwork_detail_station, title_label
            ? lv_label_get_text(title_label) : "");
    if (artwork_detail_artist)
        lv_label_set_text(artwork_detail_artist, metadata_label
            ? lv_label_get_text(metadata_label) : "");
    if (artwork_detail_title)
        lv_label_set_text(artwork_detail_title, track_title_label
            ? lv_label_get_text(track_title_label) : "");
    if (artwork_detail_audio) {
        char detail[96]{};
        format_artwork_detail_audio(
            audio_info_label ? lv_label_get_text(audio_info_label) : "--",
            detail, sizeof(detail));
        lv_label_set_text(artwork_detail_audio, detail);
    }
    if (artwork_detail_play_label) {
        lv_label_set_text(artwork_detail_play_label,
                          waveform_playback_active ? LV_SYMBOL_PAUSE
                                                   : LV_SYMBOL_PLAY);
        lv_obj_center(artwork_detail_play_label);
    }
}

void show_source_fallback(app::ui_contract::MediaSource source) {
    artwork_source = source;
    shown_artwork_fallback = ui::sourceFallbackFor(source);
    if (!artwork_image) return;
    lv_image_set_src(artwork_image, shown_artwork_fallback);
    lv_image_set_pivot(artwork_image, 0, 0);
    lv_image_set_scale(artwork_image, kMainArtworkScale);
    lv_obj_center(artwork_image);
    lv_obj_set_hidden(artwork_image, false);
    if (artwork_placeholder) lv_obj_set_hidden(artwork_placeholder, true);
}

void show_artwork_detail_preview() {
    if (!artwork_detail_image) return;
    if (shown_artwork_detail_frame) {
        lv_image_set_src(
            artwork_detail_image,
            &artwork_detail_descriptors[artwork_detail_descriptor_index]);
        lv_image_set_pivot(artwork_detail_image, 0, 0);
        const uint16_t scale = shown_artwork_detail_frame->width
            ? static_cast<uint16_t>(kArtworkDetailVisualSize * LV_SCALE_NONE /
                                    shown_artwork_detail_frame->width)
            : LV_SCALE_NONE;
        lv_image_set_scale(artwork_detail_image, scale);
        lv_obj_align(artwork_detail_image, LV_ALIGN_TOP_LEFT, 0,
                     kArtworkDetailVisualY);
        lv_obj_set_hidden(artwork_detail_image, false);
        return;
    }
    if (!shown_artwork_frame) {
        if (!shown_artwork_fallback) return;
        lv_image_set_src(artwork_detail_image, shown_artwork_fallback);
        lv_image_set_pivot(artwork_detail_image, 0, 0);
        lv_image_set_scale(artwork_detail_image, LV_SCALE_NONE);
        lv_obj_align(artwork_detail_image, LV_ALIGN_TOP_LEFT,
                     (kArtworkDetailVisualSize - 136) / 2,
                     kArtworkDetailVisualY +
                         (kArtworkDetailVisualSize - 136) / 2);
        lv_obj_set_hidden(artwork_detail_image, false);
        return;
    }
    lv_image_set_src(artwork_detail_image,
                     &artwork_descriptors[artwork_descriptor_index]);
    // Keep station logos and the thumbnail at their native 136 px size.  The
    // 320 px detail cover replaces this centred preview when it arrives;
    // avoiding a temporary transform also avoids every pivot/offset artefact.
    lv_image_set_pivot(artwork_detail_image, 0, 0);
    lv_image_set_scale(artwork_detail_image, LV_SCALE_NONE);
    // lv_obj_align() also replaces the persistent alignment anchor.  Using
    // set_pos() here would retain LEFT_MID from construction and interpret
    // the Y offset relative to the vertical centre, pushing the preview down.
    lv_obj_align(
        artwork_detail_image, LV_ALIGN_TOP_LEFT,
        (kArtworkDetailVisualSize -
         static_cast<int32_t>(shown_artwork_frame->width)) / 2,
        kArtworkDetailVisualY +
            (kArtworkDetailVisualSize -
             static_cast<int32_t>(shown_artwork_frame->height)) / 2);
    lv_obj_set_hidden(artwork_detail_image, false);
}

void hide_artwork_detail() {
    if (artwork_detail_image) {
        lv_image_set_src(artwork_detail_image, nullptr);
        lv_obj_set_hidden(artwork_detail_image, true);
    }
}

void clear_artwork_detail() {
    hide_artwork_detail();
    media::releaseArtworkFrame(shown_artwork_detail_frame);
    shown_artwork_detail_frame = nullptr;
}

void close_overlays() {
   cancel_open_dropdowns();
  if (active_overlay == app::ui_contract::OverlayId::SettingsMenu) {
        save_active_settings_menu();
        clock_keyboard_hide();
    }
    if (active_overlay == app::ui_contract::OverlayId::ArtworkDetail) {
        app::Command command{};
        command.kind = app::CommandKind::SetArtworkDetail;
        command.enabled = false;
        app::post_command(command);
        hide_artwork_detail();
    }
    if (active_overlay == app::ui_contract::OverlayId::BluetoothSettings &&
        shown_bluetooth_role == app::BluetoothRole::Sink &&
        bluetooth_alias_input) {
        const char* alias = lv_textarea_get_text(bluetooth_alias_input);
        if (alias && std::strcmp(alias, shown_bluetooth_alias) != 0) {
            bluetooth_alias_save_cb(nullptr);
        }
    }
    if (bluetooth_keyboard) {
        lv_obj_set_hidden(bluetooth_keyboard, true);
        lv_keyboard_set_textarea(bluetooth_keyboard, nullptr);
    }
    weather_keyboard_hide();
    for (lv_obj_t* overlay : skin_bindings.overlays) {
        if (overlay) lv_obj_set_hidden(overlay, true);
    }
    active_overlay = app::ui_contract::OverlayId::Count;
    restore_encoder_focus_group();
}

void show_overlay(app::ui_contract::OverlayId overlay) {
    close_overlays();
    lv_obj_t* object = skin_bindings.overlays[app::ui_contract::index(overlay)];
    if (!object) return;
    lv_obj_set_hidden(object, false);
    lv_obj_move_foreground(object);
    active_overlay = overlay;
    restore_encoder_focus_group();
}

void show_page(app::ui_contract::PageId page, bool remember) {
    if (page == app::ui_contract::PageId::Count || page == active_page) return;
    lv_obj_t* target = skin_bindings.pages[app::ui_contract::index(page)];
    if (!target) return;
    close_overlays();
  cancel_open_dropdowns();
  if (remember) {
        if (page_history_depth == page_history.size()) {
            for (size_t i = 1; i < page_history.size(); ++i) {
                page_history[i - 1] = page_history[i];
            }
            --page_history_depth;
        }
        page_history[page_history_depth++] = active_page;
    }
    for (size_t i = 1; i < skin_bindings.pages.size(); ++i) {
        if (skin_bindings.pages[i]) lv_obj_set_hidden(skin_bindings.pages[i], true);
    }
    if (page == app::ui_contract::PageId::Player) {
        if (player_sheet) lv_obj_set_y(player_sheet, 0);
    } else if (page == app::ui_contract::PageId::Playlist) {
        // Playlist is already laid out and retained between visits.  Showing
        // it in one foreground operation avoids a bandwidth-heavy full-screen
        // slide while preserving instant touch/encoder/IR navigation.
        lv_obj_set_hidden(target, false);
        lv_obj_move_foreground(target);
    } else {
        lv_obj_set_hidden(target, false);
        lv_obj_move_foreground(target);
    }
    active_page = page;
    if (page == app::ui_contract::PageId::Player) set_encoder_navigation_mode(false);
    else restore_encoder_focus_group();
}

const media::PlaylistNameIndex* active_playlist_names() {
    switch (shown_media_source) {
    case app::ui_contract::MediaSource::Web:
        return web_playlist_names;
    case app::ui_contract::MediaSource::Sd:
        return sd_playlist_names;
    case app::ui_contract::MediaSource::Dlna:
    case app::ui_contract::MediaSource::Bluetooth:
    case app::ui_contract::MediaSource::Count:
        return nullptr;
    }
    return nullptr;
}

enum class DlnaBrowserRowKind : uint8_t {
    Invalid = 0,
    BackOrUp,
    RootCategories,
    PreviousPage,
    Entry,
    NextPage,
};

bool dlna_browser_ready() {
    return shown_media_source == app::ui_contract::MediaSource::Dlna &&
        shown_dlna.state == net::DlnaState::Ready &&
        shown_dlna.selected_server < shown_dlna.server_count;
}

bool dlna_has_previous_page() {
    return dlna_browser_ready() && shown_dlna.starting_index != 0;
}

bool dlna_has_next_page() {
    if (!dlna_browser_ready()) return false;
    const uint32_t end = shown_dlna.starting_index + net::DlnaService::kPageSize;
    return shown_dlna.total_matches != 0
        ? end < shown_dlna.total_matches
        : shown_dlna.entry_count == net::DlnaService::kPageSize;
}

size_t dlna_browser_count() {
    if (!dlna_browser_ready()) return 0;
    // The first row always provides an encoder-safe way out. Inside a
    // container the second row jumps directly to the server's root categories.
    const size_t navigation_rows = dlna_history_depth ? 2u : 1u;
    return navigation_rows + shown_dlna.entry_count +
        (dlna_has_previous_page() ? 1u : 0u) +
        (dlna_has_next_page() ? 1u : 0u);
}

DlnaBrowserRowKind dlna_browser_row(size_t display_index,
                                    size_t& entry_index) {
    entry_index = 0;
    size_t offset = 0;
    if (display_index == offset++) return DlnaBrowserRowKind::BackOrUp;
    if (dlna_history_depth) {
        if (display_index == offset) return DlnaBrowserRowKind::RootCategories;
        ++offset;
    }
    const bool previous = dlna_has_previous_page();
    if (previous && display_index == offset) {
        return DlnaBrowserRowKind::PreviousPage;
    }
    if (previous) ++offset;
    if (display_index < offset) return DlnaBrowserRowKind::Invalid;
    const size_t adjusted = display_index - offset;
    if (adjusted < shown_dlna.entry_count) {
        entry_index = adjusted;
        return DlnaBrowserRowKind::Entry;
    }
    if (adjusted == shown_dlna.entry_count && dlna_has_next_page()) {
        return DlnaBrowserRowKind::NextPage;
    }
    return DlnaBrowserRowKind::Invalid;
}

bool request_dlna_browse(const char* object_id, uint32_t starting_index) {
    if (!object_id || !object_id[0]) return false;
    app::Command command{};
    command.kind = app::CommandKind::DlnaBrowse;
    command.dlna_starting_index = starting_index;
    std::snprintf(command.dlna_object_id, sizeof(command.dlna_object_id),
                  "%s", object_id);
    return app::post_command(command);
}

void reset_dlna_context_title() {
    const char* title = "DLNA";
    if (shown_dlna.selected_server < shown_dlna.server_count &&
        shown_dlna.servers[shown_dlna.selected_server].name[0]) {
        title = shown_dlna.servers[shown_dlna.selected_server].name;
    }
    std::snprintf(dlna_context_title, sizeof(dlna_context_title), "%s", title);
}

bool navigate_dlna_back() {
    if (shown_media_source != app::ui_contract::MediaSource::Dlna ||
        active_page != app::ui_contract::PageId::Playlist ||
        !dlna_browse_selected ||
        dlna_history_depth == 0) return false;
    const DlnaHistoryEntry previous = dlna_history[--dlna_history_depth];
    if (!request_dlna_browse(previous.object_id, previous.starting_index)) {
        ++dlna_history_depth;
        return false;
    }
    std::snprintf(dlna_context_title, sizeof(dlna_context_title), "%s",
                  previous.context_title[0] ? previous.context_title : "DLNA");
    dlna_restore_cursor = previous.cursor_index;
    dlna_restore_cursor_pending = true;
    encoder_playlist_delta_pending = 0;
    shown_dlna.state = net::DlnaState::Browsing;
    refresh_playlist_layout(false);
    return true;
}

bool navigate_dlna_root() {
    if (shown_media_source != app::ui_contract::MediaSource::Dlna ||
        active_page != app::ui_contract::PageId::Playlist ||
        dlna_history_depth == 0 || !request_dlna_browse("0", 0)) return false;
    dlna_history_depth = 0;
    reset_dlna_context_title();
    dlna_restore_cursor_pending = false;
    encoder_playlist_delta_pending = 0;
    shown_dlna.state = net::DlnaState::Browsing;
    playlist_cursor_index = 0;
    refresh_playlist_layout(false);
    ESP_LOGI(kTag, "DLNA browser returned to root categories");
    return true;
}

size_t dlna_playback_queue_count() {
    if (shown_media_source != app::ui_contract::MediaSource::Dlna ||
        !dlna_service || !shown_station_number || !shown_station_total) {
        return 0;
    }
    return std::min<size_t>(shown_station_total, dlna_service->queueCount());
}

size_t active_playlist_count() {
    if (shown_media_source == app::ui_contract::MediaSource::Dlna) {
        if (dlna_browse_selected) return dlna_browser_count();
        return dlna_playback_queue_count();
    }
    if (playlist_favorites_selected) {
        return favorite_index ? favorite_index->count(shown_media_source) : 0;
    }
    const media::PlaylistNameIndex* names = active_playlist_names();
    return names ? std::min<size_t>(shown_station_total, names->count()) : 0;
}

bool playlist_source_index(size_t display_index, uint16_t& source_index) {
    if (!playlist_favorites_selected) {
        if (display_index >= active_playlist_count() || display_index > UINT16_MAX) {
            return false;
        }
        source_index = static_cast<uint16_t>(display_index);
        return true;
    }
    media::FavoriteReference reference{};
    if (!favorite_index ||
        !favorite_index->reference(shown_media_source, display_index, reference)) {
        return false;
    }
    source_index = reference.playlist_index;
    return true;
}

size_t selected_playlist_display_index(size_t total) {
    if (shown_media_source == app::ui_contract::MediaSource::Dlna) {
        if (dlna_browse_selected || !total || !shown_station_number) return 0;
        return std::min<size_t>(shown_station_number - 1, total - 1);
    }
    if (!total || !shown_station_number) return 0;
    const uint16_t source_index = shown_station_number - 1;
    if (!playlist_favorites_selected) {
        return std::min<size_t>(source_index, total - 1);
    }
    size_t ordinal = 0;
    return favorite_index &&
           favorite_index->ordinal(shown_media_source, source_index, ordinal)
        ? std::min(ordinal, total - 1) : 0;
}

bool current_item_is_favorite() {
    if (shown_media_source == app::ui_contract::MediaSource::Dlna) return false;
    return favorite_index && shown_station_number &&
           favorite_index->contains(shown_media_source,
                                    static_cast<uint16_t>(shown_station_number - 1));
}

bool favorite_item_name(size_t ordinal, char* output, size_t capacity,
                        uint16_t* source_index_output = nullptr) {
    if (!output || capacity == 0) return false;
    output[0] = '\0';
    const media::PlaylistNameIndex* names = active_playlist_names();
    media::FavoriteReference reference{};
    if (!names || !favorite_index ||
        !favorite_index->reference(shown_media_source, ordinal, reference) ||
        !names->copyName(reference.playlist_index, output, capacity)) return false;
    if (output[0] == '.') std::memmove(output, output + 1, std::strlen(output));
    if (source_index_output) *source_index_output = reference.playlist_index;
    return output[0] != '\0';
}

FavoriteArtworkCacheEntry* favorite_artwork_entry(uint16_t source_index,
                                                   bool touch_lru = true) {
    for (auto& entry : favorite_artwork_cache) {
        if (entry.resolved && entry.source == shown_media_source &&
            entry.source_index == source_index) {
            if (touch_lru) entry.last_used = ++favorite_artwork_cache_clock;
            return &entry;
        }
    }
    return nullptr;
}

void clear_favorite_artwork_cache() {
    ++favorite_artwork_generation;
    if (favorite_artwork_generation == 0) ++favorite_artwork_generation;
    favorite_artwork_request_pending = false;
    favorite_artwork_request_started_ms = 0;
    for (auto& entry : favorite_artwork_cache) {
        // LVGL keys variable images by the address of lv_image_dsc_t.  The
        // favorite grid deliberately reuses these fixed cache slots, so its
        // decoder cache must be dropped before the backing PSRAM frame is
        // released.  Otherwise a later draw can resolve the same descriptor
        // address to the already freed pixels and intermittently render an
        // entirely empty grid after source/favorite changes.
        if (entry.resolved) lv_image_cache_drop(&entry.descriptor);
        media::releaseArtworkFrame(entry.frame);
        entry = {};
    }
    favorite_artwork_cache_clock = 0;
}

void update_favorite_focus_label() {
    if (!playlist_status_label) return;
    const size_t total = active_playlist_count();
    if (!playlist_favorites_selected || total == 0) return;
    char name[kPlaylistNameCapacity]{};
    if (favorite_item_name(std::min(playlist_cursor_index, total - 1),
                           name, sizeof(name))) {
        lv_label_set_text(playlist_status_label, name);
    }
}

void store_favorite_artwork(uint16_t source_index,
                            media::ArtworkFrame* frame) {
    FavoriteArtworkCacheEntry* target = favorite_artwork_entry(source_index, false);
    if (!target) {
        target = &favorite_artwork_cache[0];
        for (auto& entry : favorite_artwork_cache) {
            if (!entry.resolved) {
                target = &entry;
                break;
            }
            if (entry.last_used < target->last_used) target = &entry;
        }
    }
    if (target->resolved) lv_image_cache_drop(&target->descriptor);
    media::releaseArtworkFrame(target->frame);
    *target = {};
    target->resolved = true;
    target->source = shown_media_source;
    target->source_index = source_index;
    target->frame = frame;
    target->last_used = ++favorite_artwork_cache_clock;
    if (frame) {
        target->descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        target->descriptor.header.cf = LV_COLOR_FORMAT_ARGB8888;
        target->descriptor.header.flags = 0;
        target->descriptor.header.w = frame->width;
        target->descriptor.header.h = frame->height;
        target->descriptor.header.stride = frame->stride;
        target->descriptor.data_size = frame->data_size;
        target->descriptor.data = frame->pixels;
    }
}

void schedule_favorite_artwork() {
    if (app::station_manager_session()) return;
    if (!station_artwork_service || !favorite_index) return;
    const uint32_t revision = station_artwork_service->mapRevision();
    if (favorite_logo_map_revision != revision) {
        favorite_logo_map_revision = revision;
        clear_favorite_artwork_cache();
        if (playlist_favorites_selected && playlist_list) lv_obj_invalidate(playlist_list);
    }
    const size_t total = favorite_index->count(shown_media_source);
    if (!total) return;
    const uint32_t now = tick_ms();
    if (favorite_artwork_request_pending &&
        now - favorite_artwork_request_started_ms < 2000) return;
    favorite_artwork_request_pending = false;

    // Prewarm the first cache window while the player screen is visible. By
    // the time the user opens Favorites the first grid normally has no
    // placeholders to replace one by one. When the grid is open, switch to
    // its actual viewport so later rows remain demand-loaded and bounded.
    const bool grid_visible = playlist_favorites_selected &&
        active_page == app::ui_contract::PageId::Playlist && playlist_list &&
        !lv_obj_is_hidden(playlist_list);
    size_t first = 0;
    if (grid_visible) {
        const int32_t scroll_y = std::max<int32_t>(
            0, lv_obj_get_scroll_y(playlist_list));
        const size_t first_row = static_cast<size_t>(
            scroll_y / kFavoriteGridRowPitch);
        first = first_row * kFavoriteGridColumns;
    }
    const size_t end = std::min(total,
        first + kFavoriteArtworkCacheEntries);

    size_t candidate = end;
    if (grid_visible && playlist_cursor_index >= first &&
        playlist_cursor_index < end) {
        uint16_t source_index = 0;
        if (playlist_source_index(playlist_cursor_index, source_index) &&
            !favorite_artwork_entry(source_index, false)) {
            candidate = playlist_cursor_index;
        }
    }
    if (candidate == end) {
        for (size_t index = first; index < end; ++index) {
            media::FavoriteReference reference{};
            if (favorite_index->reference(shown_media_source, index, reference) &&
                !favorite_artwork_entry(reference.playlist_index, false)) {
                candidate = index;
                break;
            }
        }
    }
    if (candidate == end || candidate > UINT8_MAX) return;

    char name[kPlaylistNameCapacity]{};
    uint16_t source_index = 0;
    if (!favorite_item_name(candidate, name, sizeof(name), &source_index)) return;
    if (station_artwork_service->requestThumbnail(
            name, favorite_artwork_generation,
            static_cast<uint8_t>(candidate), source_index, kFavoriteLogoDimension)) {
        favorite_artwork_request_pending = true;
        favorite_artwork_pending_item = static_cast<uint8_t>(candidate);
        favorite_artwork_request_started_ms = now;
    }
}

void select_playlist_tab(bool favorites) {
    const bool dlna_browser = shown_media_source ==
        app::ui_contract::MediaSource::Dlna;
    if (dlna_browser) {
        const bool queue_available = dlna_playback_queue_count() != 0;
        dlna_browse_selected = favorites || !queue_available;
        playlist_favorites_selected = false;
        if (playlist_all_tab_label) {
            set_translated_label(playlist_all_tab_label,
                                 app::TextId::DlnaQueueTab);
        }
        if (playlist_favorites_tab_label) {
            set_translated_label(playlist_favorites_tab_label,
                                 app::TextId::DlnaBrowseTab);
        }
    } else {
        dlna_browse_selected = true;
        playlist_favorites_selected = favorites;
        if (playlist_all_tab_label) {
            set_translated_label(playlist_all_tab_label,
                                 app::TextId::PlaylistTab);
        }
        if (playlist_favorites_tab_label) {
            set_translated_label(playlist_favorites_tab_label,
                                 app::TextId::FavoritesTab);
        }
    }
    const bool second_tab_selected = dlna_browser
        ? dlna_browse_selected : playlist_favorites_selected;
    encoder_playlist_list_mode = dlna_browser &&
        active_page == app::ui_contract::PageId::Playlist;
    if (encoder_playlist_list_mode) encoder_navigation_mode = true;
    encoder_playlist_delta_pending = 0;
  if (playlist_all_tab) {
        if (second_tab_selected)
            lv_obj_remove_state(playlist_all_tab, LV_STATE_CHECKED);
        else lv_obj_add_state(playlist_all_tab, LV_STATE_CHECKED);
    }
    if (playlist_favorites_tab) {
        lv_obj_set_hidden(playlist_favorites_tab, false);
        if (second_tab_selected)
            lv_obj_add_state(playlist_favorites_tab, LV_STATE_CHECKED);
        else lv_obj_remove_state(playlist_favorites_tab, LV_STATE_CHECKED);
    }
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    if (playlist_all_tab_label) {
        lv_obj_set_style_text_color(playlist_all_tab_label,
            second_tab_selected ? lv_color_white() : lv_color_black(), 0);
    }
    if (playlist_favorites_tab_label) {
        lv_obj_set_style_text_color(playlist_favorites_tab_label,
            second_tab_selected ? lv_color_black() : lv_color_white(), 0);
    }
#endif




 const size_t count = active_playlist_count();
    if (playlist_status_label)
        lv_obj_set_hidden(playlist_status_label, count != 0);
    const bool empty_favorites = !dlna_browser &&
        playlist_favorites_selected && count == 0;
    if (playlist_list) lv_obj_set_hidden(playlist_list, empty_favorites);
    if (playlist_favorites_placeholder) {
        lv_obj_set_hidden(playlist_favorites_placeholder,
                          !empty_favorites);
    }
    // A restored playback queue does not need to fetch a directory page at
    // boot.  Start the display's own browser lazily when its Browse tab is
    // actually opened.  The WebUI owns a separate browser snapshot, so this
    // request cannot be consumed or overwritten by phone/desktop browsing.
    if (dlna_browser && dlna_browse_selected &&
        active_page == app::ui_contract::PageId::Playlist &&
        shown_dlna.state != net::DlnaState::Browsing &&
        shown_dlna.entry_count == 0 && shown_dlna.object_id[0] == '\0' &&
        request_dlna_browse("0", 0)) {
        shown_dlna.state = net::DlnaState::Browsing;
    }
    refresh_playlist_layout(true);
    update_favorite_focus_label();
    schedule_favorite_artwork();
}

void open_playlist_page(bool favorites) {
    const bool opening = active_page != app::ui_contract::PageId::Playlist;
    show_page(app::ui_contract::PageId::Playlist);
    select_playlist_tab(favorites);
    if (shown_media_source == app::ui_contract::MediaSource::Dlna) {
        set_encoder_playlist_list_mode(true, opening);
    }
    if (!favorites) {
        refresh_playlist_layout(true);
    }
}

void begin_touch_playlist_gesture() {
    if (active_page != app::ui_contract::PageId::Player ||
        active_overlay != app::ui_contract::OverlayId::Count ||
        wifi_setup_active) return;
    touch_playlist_gesture_active = true;
}

void finish_touch_playlist_gesture(bool open) {
    if (!touch_playlist_gesture_active) return;
    touch_playlist_gesture_active = false;
    if (open) open_playlist_page(false);
}

void playlist_scroll_cb(lv_event_t*) {
    if (!playlist_scroll_adjusting) playlist_center_selection_pending = false;
    if (playlist_list) lv_obj_invalidate(playlist_list);
    schedule_favorite_artwork();
}

void playlist_click_cb(lv_event_t* event) {
    if (active_playlist_count() == 0) return;
    lv_indev_t* input = lv_event_get_indev(event);
    if (!input) return;
    lv_point_t point{};
    lv_indev_get_point(input, &point);
    lv_area_t area{};
    lv_obj_get_coords(playlist_list, &area);
    const int32_t logical_y = point.y - area.y1 +
        std::max<int32_t>(0, lv_obj_get_scroll_y(playlist_list));
    if (logical_y < 0) return;
    size_t index = 0;
    if (playlist_favorites_selected) {
        if (logical_y % kFavoriteGridRowPitch >= kFavoriteTileHeight) return;
        const int32_t width = std::max<int32_t>(1, lv_area_get_width(&area));
        const int32_t logical_x = std::clamp<int32_t>(
            point.x - area.x1, 0, width - 1);
        const size_t column = std::min<size_t>(
            kFavoriteGridColumns - 1,
            static_cast<size_t>(logical_x) * kFavoriteGridColumns /
                static_cast<size_t>(width));
        index = static_cast<size_t>(logical_y / kFavoriteGridRowPitch) *
            kFavoriteGridColumns + column;
    } else {
        if (logical_y % kPlaylistRowPitch >= kPlaylistRowHeight) return;
        index = static_cast<size_t>(logical_y / kPlaylistRowPitch);
    }
    if (index >= active_playlist_count()) return;

    // A media folder has two touch targets: its row keeps ordinary folder
    // navigation, while the play glyph at the right builds and starts a queue
    // from the complete subtree. The server's top-level category folders are
    // intentionally navigation-only.
    if (shown_media_source == app::ui_contract::MediaSource::Dlna &&
        dlna_browse_selected && dlna_history_depth >= 2 &&
        point.x >= area.x2 - 52) {
        size_t entry_index = 0;
        if (dlna_browser_row(index, entry_index) ==
                DlnaBrowserRowKind::Entry &&
            dlna_service &&
            dlna_service->copyEntry(entry_index, dlna_entry_scratch) &&
            dlna_entry_scratch.kind == net::dlna::EntryKind::Container &&
            dlna_entry_scratch.can_play) {
            const net::DlnaEntrySummary entry = dlna_entry_scratch;
            app::Command command{};
            command.kind = app::CommandKind::DlnaBuildQueue;
            std::snprintf(command.dlna_object_id,
                          sizeof(command.dlna_object_id), "%s",
                          entry.object_id);
            // An empty selected id means: recursively collect the folder and
            // begin with its first playable item.
            command.dlna_selected_object_id[0] = '\0';
            std::snprintf(command.dlna_context_title,
                          sizeof(command.dlna_context_title), "%s",
                          entry.title[0] ? entry.title : "DLNA");
            if (app::post_command(command)) {
                encoder_playlist_list_mode = false;
                encoder_playlist_delta_pending = 0;
                page_history_depth = 0;
                show_page(app::ui_contract::PageId::Player, false);
                set_encoder_navigation_mode(false);
                ESP_LOGI(kTag, "DLNA folder play: %s (%s)", entry.title,
                         entry.object_id);
            }
            return;
        }
    }
    activate_playlist_index(index);
}

bool activate_playlist_index(size_t index) {
    if (index >= active_playlist_count()) return false;
    if (shown_media_source == app::ui_contract::MediaSource::Dlna) {
        if (!dlna_browse_selected) {
            app::Command command{};
            command.kind = app::CommandKind::PlayStation;
            command.media_source = app::ui_contract::MediaSource::Dlna;
            command.station_index = static_cast<uint16_t>(index);
            if (!app::post_command(command)) return false;
            encoder_playlist_list_mode = false;
            encoder_playlist_delta_pending = 0;
            page_history_depth = 0;
            show_page(app::ui_contract::PageId::Player, false);
            set_encoder_navigation_mode(false);
            ESP_LOGI(kTag, "DLNA queue selection: %u",
                     static_cast<unsigned>(index));
            return true;
        }
        size_t entry_index = 0;
        const DlnaBrowserRowKind row = dlna_browser_row(index, entry_index);
        if (row == DlnaBrowserRowKind::BackOrUp) {
            if (dlna_history_depth) return navigate_dlna_back();
            encoder_playlist_list_mode = false;
            encoder_playlist_delta_pending = 0;
            page_history_depth = 0;
            show_page(app::ui_contract::PageId::Player, false);
            set_encoder_navigation_mode(false);
            ESP_LOGI(kTag, "DLNA browser returned to player");
            return true;
        }
        if (row == DlnaBrowserRowKind::RootCategories) {
            return navigate_dlna_root();
        }
        if (row == DlnaBrowserRowKind::PreviousPage ||
            row == DlnaBrowserRowKind::NextPage) {
            uint32_t starting_index = 0;
            if (row == DlnaBrowserRowKind::PreviousPage) {
                starting_index = shown_dlna.starting_index >
                                         net::DlnaService::kPageSize
                    ? shown_dlna.starting_index - net::DlnaService::kPageSize
                    : 0;
            } else {
                starting_index = shown_dlna.starting_index +
                    net::DlnaService::kPageSize;
            }
            if (!request_dlna_browse(shown_dlna.object_id, starting_index)) {
                return false;
            }
            shown_dlna.state = net::DlnaState::Browsing;
            playlist_cursor_index = 0;
            refresh_playlist_layout(false);
            return true;
        }
        if (row != DlnaBrowserRowKind::Entry || !dlna_service) return false;
        if (!dlna_service->copyEntry(entry_index, dlna_entry_scratch)) {
            return false;
        }
        const net::DlnaEntrySummary& entry = dlna_entry_scratch;
        if (entry.kind == net::dlna::EntryKind::Container) {
            if (dlna_history_depth >= kDlnaHistoryCapacity) {
                set_translated_label(playlist_status_label,
                                     app::TextId::DlnaDepthLimit);
                lv_obj_set_hidden(playlist_status_label, false);
                return false;
            }
            DlnaHistoryEntry& history = dlna_history[dlna_history_depth];
            std::snprintf(history.object_id, sizeof(history.object_id), "%s",
                          shown_dlna.object_id);
            std::snprintf(history.context_title, sizeof(history.context_title),
                          "%s", dlna_context_title);
            history.starting_index = shown_dlna.starting_index;
            history.cursor_index = index;
            if (!request_dlna_browse(entry.object_id, 0)) return false;
            std::snprintf(dlna_context_title, sizeof(dlna_context_title), "%s",
                          entry.title[0] ? entry.title : "DLNA");
            ++dlna_history_depth;
            shown_dlna.state = net::DlnaState::Browsing;
            playlist_cursor_index = 0;
            refresh_playlist_layout(false);
            ESP_LOGI(kTag, "DLNA folder open: %s (%s)", entry.title,
                     entry.object_id);
            return true;
        }
        ESP_LOGI(kTag, "DLNA audio selected: %s (%s)", entry.title,
                 entry.object_id);
        app::Command command{};
        command.kind = app::CommandKind::DlnaBuildQueue;
        std::snprintf(command.dlna_object_id,
                      sizeof(command.dlna_object_id), "%s",
                      shown_dlna.object_id);
        std::snprintf(command.dlna_selected_object_id,
                      sizeof(command.dlna_selected_object_id), "%s",
                      entry.object_id);
        std::snprintf(command.dlna_context_title,
                      sizeof(command.dlna_context_title), "%s",
                      dlna_context_title);
        if (!app::post_command(command)) {
            set_translated_label(playlist_status_label,
                                 app::TextId::DlnaError);
            lv_obj_set_hidden(playlist_status_label, false);
            return false;
        }
        encoder_playlist_list_mode = false;
        encoder_playlist_delta_pending = 0;
        page_history_depth = 0;
        show_page(app::ui_contract::PageId::Player, false);
        set_encoder_navigation_mode(false);
        return true;
    }
    uint16_t source_index = 0;
    if (!playlist_source_index(index, source_index)) return false;
    app::Command command{};
    command.kind = app::CommandKind::PlayStation;
    command.media_source = shown_media_source;
    command.station_index = source_index;
    if (!app::post_command(command)) return false;

    // A playlist choice is a completed navigation action.  Return directly
    // to the player instead of leaving a stale Player entry in page history.
    encoder_playlist_list_mode = false;
    encoder_playlist_delta_pending = 0;
    page_history_depth = 0;
    show_page(app::ui_contract::PageId::Player, false);
    set_encoder_navigation_mode(false);
    ESP_LOGI(kTag, "playlist selection: display=%u source=%u, return to Player",
             static_cast<unsigned>(index), static_cast<unsigned>(source_index));
    return true;
}

void draw_dlna_queue(lv_layer_t* layer, size_t total) {
    if (!layer || !playlist_list || total == 0 || !dlna_service) return;
    lv_area_t area{};
    lv_obj_get_coords(playlist_list, &area);
    const int32_t scroll_y = std::max<int32_t>(
        0, lv_obj_get_scroll_y(playlist_list));
    const size_t first = static_cast<size_t>(scroll_y / kPlaylistRowPitch);
    const size_t visible = static_cast<size_t>(std::max<int32_t>(
        1, lv_area_get_height(&area) / kPlaylistRowPitch + 2));
    const size_t end = std::min(total, first + visible);

    lv_draw_rect_dsc_t highlight{};
    lv_draw_rect_dsc_init(&highlight);
    highlight.bg_opa = LV_OPA_COVER;
    highlight.radius = 3;

    lv_draw_line_dsc_t divider{};
    lv_draw_line_dsc_init(&divider);
    divider.color = lv_color_hex(theme_color(ColorRole::Muted));
    divider.opa = LV_OPA_30;
    divider.width = 1;

    lv_draw_label_dsc_t symbol{};
    lv_draw_label_dsc_init(&symbol);
    symbol.font = &lv_font_montserrat_14;
    symbol.text = LV_SYMBOL_AUDIO;
    symbol.text_local = true;

    lv_draw_label_dsc_t label{};
    lv_draw_label_dsc_init(&label);

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    label.font = &fusionbeat_font_latin_12;
#else
    label.font = &fusionbeat_font_latin_14;
#endif


    label.text_local = true;
    const int32_t line_height = lv_font_get_line_height(label.font);

    char row_text[net::dlna::kTitleCapacity +
                  net::dlna::kMetadataCapacity + 24]{};
    char duration[16]{};
    // PlaybackTrack contains a long resource URL. Keep this draw-only scratch
    // on the UI task stack instead of permanently consuming scarce internal
    // DRAM; the UI task has ample measured stack headroom.
    net::dlna::PlaybackTrack track{};
    for (size_t index = first; index < end; ++index) {
        if (!dlna_service->copyQueueTrack(index, track)) {
            continue;
        }
        if (track.artist[0]) {
            std::snprintf(row_text, sizeof(row_text), "%u.  %s - %s",
                          static_cast<unsigned>(index + 1),
                          track.title[0] ? track.title : "-", track.artist);
        } else {
            std::snprintf(row_text, sizeof(row_text), "%u.  %s",
                          static_cast<unsigned>(index + 1),
                          track.title[0] ? track.title : "-");
        }
        duration[0] = '\0';
        if (track.duration_ms) {
            const uint32_t seconds = track.duration_ms / 1000;
            std::snprintf(duration, sizeof(duration), "%u:%02u",
                          static_cast<unsigned>(seconds / 60),
                          static_cast<unsigned>(seconds % 60));
        }

        const int32_t y = area.y1 + static_cast<int32_t>(index) *
            kPlaylistRowPitch - scroll_y;
        lv_area_t row_area{
            area.x1 + kPlaylistRowInset,
            y,
            area.x2 - kPlaylistRowInset - 4,
            y + kPlaylistRowHeight - 1,
        };
        const bool cursor = encoder_playlist_list_mode &&
            index == playlist_cursor_index;
        const bool playing = index + 1 == shown_station_number;

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (cursor || playing) {
            highlight.bg_color = lv_color_white();
            highlight.border_width = 0;
            lv_draw_rect(layer, &highlight, &row_area);
            label.color = lv_color_black();
        } else {
            label.color = lv_color_white();
        }
#else
        if (cursor || playing) {
            highlight.bg_color = lv_color_hex(theme_color(
                cursor ? ColorRole::Accent : ColorRole::Active));
            highlight.border_width = cursor ? 1 : 0;
            highlight.border_color = lv_color_hex(theme_color(ColorRole::Text));
            lv_draw_rect(layer, &highlight, &row_area);
            symbol.color = lv_color_hex(theme_color(ColorRole::OnPrimary));
            label.color = symbol.color;
        } else {
            symbol.color = lv_color_hex(theme_color(ColorRole::Accent));
            label.color = lv_color_hex(theme_color(ColorRole::Text));
            const int32_t divider_y = y + kPlaylistRowHeight +
                (kPlaylistRowPitch - kPlaylistRowHeight) / 2;
            divider.p1 = {row_area.x1 + 8, divider_y};
            divider.p2 = {row_area.x2 - 8, divider_y};
            lv_draw_line(layer, &divider);
        }
#endif

        const lv_area_t symbol_area{
            row_area.x1 + 9,
            row_area.y1 + (kPlaylistRowHeight - 16) / 2,
            row_area.x1 + 27,
            row_area.y1 + (kPlaylistRowHeight - 16) / 2 + 16,
        };
        lv_draw_label(layer, &symbol, &symbol_area);

        lv_point_t duration_size{};
        if (duration[0]) {
            lv_text_get_size(&duration_size, duration, label.font, 0, 0,
                             LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        }
        const int32_t duration_width = duration[0]
            ? duration_size.x + 10 : 0;
        label.text = row_text;
        const lv_area_t text_area{
            row_area.x1 + 36,
            row_area.y1 + (kPlaylistRowHeight - line_height) / 2,
            row_area.x2 - 8 - duration_width,
            row_area.y1 + (kPlaylistRowHeight - line_height) / 2 +
                line_height - 1,
        };
        lv_draw_label(layer, &label, &text_area);
        if (duration[0]) {
            label.text = duration;
            const lv_area_t duration_area{
                row_area.x2 - 8 - duration_size.x + 1,
                text_area.y1,
                row_area.x2 - 8,
                text_area.y2,
            };
            lv_draw_label(layer, &label, &duration_area);
        }
    }
}

void draw_dlna_browser(lv_layer_t* layer, size_t total) {
    if (!layer || !playlist_list || total == 0 || !dlna_service) return;
    lv_area_t area{};
    lv_obj_get_coords(playlist_list, &area);
    const int32_t scroll_y = std::max<int32_t>(
        0, lv_obj_get_scroll_y(playlist_list));
    const size_t first = static_cast<size_t>(scroll_y / kPlaylistRowPitch);
    const size_t visible = static_cast<size_t>(std::max<int32_t>(
        1, lv_area_get_height(&area) / kPlaylistRowPitch + 2));
    const size_t end = std::min(total, first + visible);

    lv_draw_rect_dsc_t highlight{};
    lv_draw_rect_dsc_init(&highlight);
    highlight.bg_opa = LV_OPA_COVER;
    highlight.radius = 3;
    highlight.border_width = 1;

    lv_draw_line_dsc_t divider{};
    lv_draw_line_dsc_init(&divider);
    divider.color = lv_color_hex(theme_color(ColorRole::Muted));
    divider.opa = LV_OPA_30;
    divider.width = 1;

    lv_draw_label_dsc_t symbol{};
    lv_draw_label_dsc_init(&symbol);
    symbol.font = &lv_font_montserrat_14;
    symbol.text_local = true;

     lv_draw_label_dsc_t label{};
    lv_draw_label_dsc_init(&label);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    label.font = &fusionbeat_font_latin_12;
#else
    label.font = &fusionbeat_font_latin_14;
#endif
    label.text_local = true;
    const int32_t line_height = lv_font_get_line_height(label.font);

    char title[net::dlna::kTitleCapacity]{};
    for (size_t index = first; index < end; ++index) {
        size_t entry_index = 0;
        const DlnaBrowserRowKind row = dlna_browser_row(index, entry_index);
        const char* row_symbol = nullptr;
        const char* action_symbol = nullptr;
        if (row == DlnaBrowserRowKind::BackOrUp) {
            row_symbol = LV_SYMBOL_LEFT;
            std::snprintf(title, sizeof(title), "%s", translated(
                dlna_history_depth ? app::TextId::DlnaUpOneLevel
                                   : app::TextId::DlnaBackToPlayer));
        } else if (row == DlnaBrowserRowKind::RootCategories) {
            row_symbol = LV_SYMBOL_HOME;
            std::snprintf(title, sizeof(title), "%s",
                          translated(app::TextId::DlnaBackToCategories));
        } else if (row == DlnaBrowserRowKind::PreviousPage) {
            row_symbol = LV_SYMBOL_UP;
            std::snprintf(title, sizeof(title), "%s",
                          translated(app::TextId::DlnaPreviousPage));
        } else if (row == DlnaBrowserRowKind::NextPage) {
            row_symbol = LV_SYMBOL_DOWN;
            std::snprintf(title, sizeof(title), "%s",
                          translated(app::TextId::DlnaNextPage));
        } else if (row == DlnaBrowserRowKind::Entry) {
            if (!dlna_service->copyEntry(entry_index, dlna_entry_scratch)) {
                continue;
            }
            const net::DlnaEntrySummary& entry = dlna_entry_scratch;
            row_symbol = entry.kind == net::dlna::EntryKind::Container
                ? LV_SYMBOL_DIRECTORY : LV_SYMBOL_AUDIO;
            // Root children are category selectors. Once inside a category,
            // folder rows gain a separate play action while tapping the name
            // continues to open the folder.
            action_symbol = entry.kind == net::dlna::EntryKind::Container &&
                    (dlna_history_depth < 2 || !entry.can_play)
                ? LV_SYMBOL_RIGHT : LV_SYMBOL_PLAY;
            std::snprintf(title, sizeof(title), "%s",
                          entry.title[0] ? entry.title : "-");
        } else {
            continue;
        }

        const int32_t y = area.y1 + static_cast<int32_t>(index) *
            kPlaylistRowPitch - scroll_y;
        lv_area_t row_area{
            area.x1 + kPlaylistRowInset,
            y,
            area.x2 - kPlaylistRowInset - 4,
            y + kPlaylistRowHeight - 1,
        };
        const bool cursor = encoder_playlist_list_mode &&
            index == playlist_cursor_index;
        if (cursor) {
            highlight.bg_color = lv_color_hex(theme_color(ColorRole::Accent));
            highlight.border_color = lv_color_hex(theme_color(ColorRole::Text));
            lv_draw_rect(layer, &highlight, &row_area);
            symbol.color = lv_color_hex(theme_color(ColorRole::OnPrimary));
            label.color = symbol.color;
        } else {
            symbol.color = lv_color_hex(theme_color(
                row == DlnaBrowserRowKind::Entry
                    ? ColorRole::Accent : ColorRole::Positive));
            label.color = lv_color_hex(theme_color(ColorRole::Text));
            const int32_t divider_y = y + kPlaylistRowHeight +
                (kPlaylistRowPitch - kPlaylistRowHeight) / 2;
            divider.p1 = {row_area.x1 + 8, divider_y};
            divider.p2 = {row_area.x2 - 8, divider_y};
            lv_draw_line(layer, &divider);
        }
        symbol.text = row_symbol;
        const lv_area_t symbol_area{
            row_area.x1 + 9,
            row_area.y1 + (kPlaylistRowHeight - 16) / 2,
            row_area.x1 + 27,
            row_area.y1 + (kPlaylistRowHeight - 16) / 2 + 16,
        };
        lv_draw_label(layer, &symbol, &symbol_area);

        label.text = title;
        const lv_area_t text_area{
            row_area.x1 + 36,
            row_area.y1 + (kPlaylistRowHeight - line_height) / 2,
            row_area.x2 - (action_symbol ? 36 : 8),
            row_area.y1 + (kPlaylistRowHeight - line_height) / 2 +
                line_height - 1,
        };
        lv_draw_label(layer, &label, &text_area);
        if (action_symbol) {
            symbol.text = action_symbol;
            const lv_area_t action_area{
                row_area.x2 - 26,
                row_area.y1 + (kPlaylistRowHeight - 16) / 2,
                row_area.x2 - 8,
                row_area.y1 + (kPlaylistRowHeight - 16) / 2 + 16,
            };
            lv_draw_label(layer, &symbol, &action_area);
        }
    }
}

void draw_favorite_grid(lv_layer_t* layer,
                        const media::PlaylistNameIndex* names,
                        size_t total) {
    if (!layer || !names || !playlist_list || total == 0) return;
    lv_area_t area{};
    lv_obj_get_coords(playlist_list, &area);
    const int32_t scroll_y = std::max<int32_t>(
        0, lv_obj_get_scroll_y(playlist_list));
    const size_t first_row = static_cast<size_t>(
        scroll_y / kFavoriteGridRowPitch);
    const size_t visible_rows = static_cast<size_t>(std::max<int32_t>(
        1, lv_area_get_height(&area) / kFavoriteGridRowPitch + 2));
    const size_t first = first_row * kFavoriteGridColumns;
    const size_t end = std::min(total,
        (first_row + visible_rows) * kFavoriteGridColumns);
    const int32_t cell_width = std::max<int32_t>(
        1, lv_area_get_width(&area) / static_cast<int32_t>(kFavoriteGridColumns));

    lv_draw_rect_dsc_t tile{};
    lv_draw_rect_dsc_init(&tile);
    tile.bg_color = lv_color_hex(theme_color(ColorRole::Background));
    tile.bg_opa = LV_OPA_COVER;
    tile.radius = 8;
    tile.border_color = lv_color_hex(theme_color(ColorRole::Muted));
    tile.border_opa = LV_OPA_40;
    tile.border_width = 1;

    lv_draw_label_dsc_t fallback{};
    lv_draw_label_dsc_init(&fallback);
    fallback.font = &lv_font_montserrat_14;
    fallback.color = lv_color_hex(theme_color(ColorRole::Accent));
    fallback.text = LV_SYMBOL_AUDIO;
    fallback.text_local = true;
    lv_point_t symbol_size{};
    lv_text_get_size(&symbol_size, fallback.text, fallback.font, 0, 0,
                     LV_COORD_MAX, LV_TEXT_FLAG_NONE);

    char name[kPlaylistNameCapacity]{};
    for (size_t index = first; index < end; ++index) {
        uint16_t source_index = 0;
        if (!playlist_source_index(index, source_index) ||
            !names->copyName(source_index, name, sizeof(name))) continue;
        const size_t row = index / kFavoriteGridColumns;
        const size_t column = index % kFavoriteGridColumns;
        const int32_t y = area.y1 + static_cast<int32_t>(row) *
            kFavoriteGridRowPitch - scroll_y;
        lv_area_t tile_area{
            area.x1 + static_cast<int32_t>(column) * cell_width + 3,
            y,
            area.x1 + static_cast<int32_t>(column + 1) * cell_width - 4,
            y + kFavoriteTileHeight - 1,
        };
        const bool cursor = encoder_playlist_list_mode &&
            index == playlist_cursor_index;
        const bool playing = source_index + 1 == shown_station_number;
        tile.border_width = cursor ? 3 : playing ? 2 : 1;
        tile.border_opa = cursor || playing ? LV_OPA_COVER : LV_OPA_40;
        tile.border_color = lv_color_hex(theme_color(
            cursor ? ColorRole::Accent
                   : playing ? ColorRole::Positive : ColorRole::Muted));
        lv_draw_rect(layer, &tile, &tile_area);

        FavoriteArtworkCacheEntry* cached = favorite_artwork_entry(source_index);
        if (cached && cached->frame &&
            cached->frame->width <= kFavoriteLogoDimension &&
            cached->frame->height <= kFavoriteLogoDimension) {
            lv_draw_image_dsc_t image{};
            lv_draw_image_dsc_init(&image);
            image.src = &cached->descriptor;
            const int32_t image_x = tile_area.x1 +
                (lv_area_get_width(&tile_area) - cached->frame->width) / 2;
            const int32_t image_y = tile_area.y1 +
                (lv_area_get_height(&tile_area) - cached->frame->height) / 2;
            const lv_area_t image_area{
                image_x,
                image_y,
                image_x + cached->frame->width - 1,
                image_y + cached->frame->height - 1,
            };
            lv_draw_image(layer, &image, &image_area);
        } else {
            const int32_t symbol_x = tile_area.x1 +
                (lv_area_get_width(&tile_area) - symbol_size.x) / 2;
            const int32_t symbol_y = tile_area.y1 +
                (lv_area_get_height(&tile_area) - symbol_size.y) / 2;
            const lv_area_t fallback_area{
                symbol_x,
                symbol_y,
                symbol_x + symbol_size.x - 1,
                symbol_y + symbol_size.y - 1,
            };
            lv_draw_label(layer, &fallback, &fallback_area);
        }
    }
}

void playlist_draw_cb(lv_event_t* event) {
    lv_layer_t* layer = lv_event_get_layer(event);
    const size_t total = active_playlist_count();
    if (!layer || total == 0) return;
    if (shown_media_source == app::ui_contract::MediaSource::Dlna) {
        if (dlna_browse_selected) draw_dlna_browser(layer, total);
        else draw_dlna_queue(layer, total);
        return;
    }
    const media::PlaylistNameIndex* names = active_playlist_names();
    if (!names) return;
    if (playlist_favorites_selected) {
        draw_favorite_grid(layer, names, total);
        return;
    }

    lv_area_t area{};
    lv_obj_get_coords(playlist_list, &area);
    const int32_t scroll_y = std::max<int32_t>(
        0, lv_obj_get_scroll_y(playlist_list));
    const size_t first = static_cast<size_t>(scroll_y / kPlaylistRowPitch);
    const size_t visible = static_cast<size_t>(
        std::max<int32_t>(1, lv_area_get_height(&area) / kPlaylistRowPitch + 2));
    const size_t end = std::min(total, first + visible);

    // Keep ordinary entries deliberately flat, like the EDGE playlist. The
    // former rounded card behind every visible row required a complex filled
    // shape plus antialiasing for each animation frame. Only the selected or
    // playing entry needs a filled highlight; the remaining rows are text and
    // one cheap divider line.
    lv_draw_rect_dsc_t highlight{};
    lv_draw_rect_dsc_init(&highlight);
    highlight.bg_opa = LV_OPA_COVER;
    highlight.radius = 3;
    highlight.border_width = 0;

    lv_draw_line_dsc_t divider{};
    lv_draw_line_dsc_init(&divider);
    divider.color = lv_color_hex(theme_color(ColorRole::Muted));
    divider.opa = LV_OPA_30;
    divider.width = 1;

       lv_draw_label_dsc_t label{};
    lv_draw_label_dsc_init(&label);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    label.font = &fusionbeat_font_latin_12;
#else
    label.font = &fusionbeat_font_latin_14;
#endif
    label.text_local = true;

    char name[kPlaylistNameCapacity]{};
    char title[kPlaylistNameCapacity + 16]{};
    const int32_t line_height = lv_font_get_line_height(label.font);
    for (size_t index = first; index < end; ++index) {
        uint16_t source_index = 0;
        if (!playlist_source_index(index, source_index) ||
            !names->copyName(source_index, name, sizeof(name))) continue;
        const int32_t y = area.y1 + static_cast<int32_t>(index) *
            kPlaylistRowPitch - scroll_y;
        lv_area_t row_area{
            area.x1 + kPlaylistRowInset,
            y,
            area.x2 - kPlaylistRowInset - 4,
            y + kPlaylistRowHeight - 1,
        };
    const bool cursor = encoder_playlist_list_mode &&
            index == playlist_cursor_index;
        const bool playing = source_index + 1 == shown_station_number;

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (cursor) {
            highlight.bg_color = lv_color_white();
            highlight.border_width = 0;
            lv_draw_rect(layer, &highlight, &row_area);
            label.color = lv_color_black();
        } else if (playing) {
            highlight.bg_color = lv_color_black();
            highlight.border_width = 1;
            highlight.border_color = lv_color_white();
            lv_draw_rect(layer, &highlight, &row_area);
            label.color = lv_color_white();
        } else {
            label.color = lv_color_white();
        }
#else
        if (cursor || playing) {
            highlight.bg_color = lv_color_hex(theme_color(
                cursor ? ColorRole::Accent : ColorRole::Active));
            highlight.border_width = cursor ? 1 : 0;
            highlight.border_color = lv_color_hex(theme_color(ColorRole::Text));
            lv_draw_rect(layer, &highlight, &row_area);
            label.color = lv_color_hex(theme_color(ColorRole::OnPrimary));
        } else {
            label.color = lv_color_hex(theme_color(ColorRole::Text));
            const int32_t divider_y = y + kPlaylistRowHeight +
                (kPlaylistRowPitch - kPlaylistRowHeight) / 2;
            divider.p1 = {row_area.x1 + 8, divider_y};
            divider.p2 = {row_area.x2 - 8, divider_y};
            lv_draw_line(layer, &divider);
        }
#endif

    std::snprintf(title, sizeof(title), "%u.  %s",
                      static_cast<unsigned>(source_index + 1), name);
        label.text = title;
        lv_area_t text_area{
            row_area.x1 + 10,
            row_area.y1 + (kPlaylistRowHeight - line_height) / 2,
            row_area.x2 - 8,
            row_area.y1 + (kPlaylistRowHeight - line_height) / 2 +
                line_height - 1,
        };
        lv_draw_label(layer, &label, &text_area);
    }
}

void refresh_playlist_layout(bool center_selection) {
    if (!playlist_list || !playlist_scroll_spacer) return;
    lv_obj_update_layout(playlist_list);
    const int32_t viewport_height = std::max<int32_t>(
        1, lv_obj_get_height(playlist_list));
    const size_t total = active_playlist_count();
    if (center_selection) {
        playlist_cursor_index = selected_playlist_display_index(total);
    } else if (total && playlist_cursor_index >= total) {
        playlist_cursor_index = total - 1;
    }
    const int32_t item_height = playlist_favorites_selected
        ? kFavoriteTileHeight : kPlaylistRowHeight;
    const int32_t item_pitch = playlist_favorites_selected
        ? kFavoriteGridRowPitch : kPlaylistRowPitch;
    const size_t item_row = playlist_favorites_selected
        ? playlist_cursor_index / kFavoriteGridColumns
        : playlist_cursor_index;
    const size_t content_rows = playlist_favorites_selected
        ? (total + kFavoriteGridColumns - 1) / kFavoriteGridColumns
        : total;
    const int32_t content_height = std::max<int32_t>(
        viewport_height, static_cast<int32_t>(content_rows) * item_pitch);
    playlist_scroll_adjusting = true;
    lv_obj_set_height(playlist_scroll_spacer, content_height);
    lv_obj_update_layout(playlist_list);
    if (center_selection && total) {
        const int32_t selected_y = static_cast<int32_t>(item_row) * item_pitch;
        const int32_t maximum_scroll = std::max<int32_t>(
            0, content_height - viewport_height);
        const int32_t target = std::clamp<int32_t>(
            selected_y - (viewport_height - item_height) / 2,
            0, maximum_scroll);
        lv_obj_scroll_to_y(playlist_list, target, LV_ANIM_OFF);
    } else if (total == 0) {
        lv_obj_scroll_to_y(playlist_list, 0, LV_ANIM_OFF);
    }
    playlist_scroll_adjusting = false;
    playlist_center_selection_pending = false;
    if (total == 0) {
        if (shown_media_source == app::ui_contract::MediaSource::Dlna) {
            const app::TextId status =
                !dlna_browse_selected
                    ? app::TextId::DlnaQueueEmpty
                : shown_dlna.state == net::DlnaState::Browsing
                    ? app::TextId::DlnaBrowsing
                : shown_dlna.state == net::DlnaState::Error
                    ? app::TextId::DlnaError
                : shown_dlna.selected_server >= shown_dlna.server_count
                    ? app::TextId::DlnaSelectServer
                    : app::TextId::DlnaEmptyFolder;
            set_translated_label(playlist_status_label, status);
        } else {
            set_translated_label(playlist_status_label,
                                 app::TextId::PlaylistEmpty);
        }
    }
    lv_obj_set_hidden(playlist_status_label,
                      playlist_favorites_selected ? total == 0 : total != 0);
    if (playlist_list) {
        lv_obj_set_hidden(playlist_list,
                          playlist_favorites_selected && total == 0);
    }
    if (playlist_favorites_placeholder) {
        lv_obj_set_hidden(playlist_favorites_placeholder,
                          !playlist_favorites_selected || total != 0);
    }
    update_favorite_focus_label();
    lv_obj_invalidate(playlist_list);
    schedule_favorite_artwork();
}

void invalidate_playlist_row(size_t index) {
    if (!playlist_list) return;
    lv_area_t list_area{};
    lv_obj_get_coords(playlist_list, &list_area);
    const int32_t scroll_y = std::max<int32_t>(
        0, lv_obj_get_scroll_y(playlist_list));
    const int32_t row_y = list_area.y1 +
        static_cast<int32_t>(index) * kPlaylistRowPitch - scroll_y;
    // Include the small divider gap as well as the highlighted row. LVGL
    // clips this absolute area to the visible part of the list.
    const lv_area_t row_area{
        list_area.x1,
        row_y - 1,
        list_area.x2,
        row_y + kPlaylistRowPitch,
    };
    lv_obj_invalidate_area(playlist_list, &row_area);
}

void invalidate_favorite_tile(size_t index) {
    if (!playlist_list) return;
    lv_area_t list_area{};
    lv_obj_get_coords(playlist_list, &list_area);
    const int32_t scroll_y = std::max<int32_t>(
        0, lv_obj_get_scroll_y(playlist_list));
    const int32_t cell_width = std::max<int32_t>(
        1, lv_area_get_width(&list_area) /
            static_cast<int32_t>(kFavoriteGridColumns));
    const size_t row = index / kFavoriteGridColumns;
    const size_t column = index % kFavoriteGridColumns;
    const int32_t y = list_area.y1 + static_cast<int32_t>(row) *
        kFavoriteGridRowPitch - scroll_y;
    const lv_area_t tile_area{
        list_area.x1 + static_cast<int32_t>(column) * cell_width,
        y - 1,
        list_area.x1 + static_cast<int32_t>(column + 1) * cell_width - 1,
        y + kFavoriteGridRowPitch,
    };
    lv_obj_invalidate_area(playlist_list, &tile_area);
}

void invalidate_playlist_item(size_t index) {
    if (playlist_favorites_selected) invalidate_favorite_tile(index);
    else invalidate_playlist_row(index);
}

void move_playlist_cursor(int32_t delta) {
    const size_t total = active_playlist_count();
    if (!playlist_list || total == 0) return;

    const size_t previous_index = playlist_cursor_index;
    const int64_t next = std::clamp<int64_t>(
        static_cast<int64_t>(playlist_cursor_index) + delta,
        0, static_cast<int64_t>(total - 1));
    playlist_cursor_index = static_cast<size_t>(next);

    const int32_t viewport_height = std::max<int32_t>(
        1, lv_obj_get_height(playlist_list));
    const int32_t current_scroll = std::max<int32_t>(
        0, lv_obj_get_scroll_y(playlist_list));
    const int32_t item_height = playlist_favorites_selected
        ? kFavoriteTileHeight : kPlaylistRowHeight;
    const int32_t item_pitch = playlist_favorites_selected
        ? kFavoriteGridRowPitch : kPlaylistRowPitch;
    const size_t item_row = playlist_favorites_selected
        ? playlist_cursor_index / kFavoriteGridColumns
        : playlist_cursor_index;
    const size_t content_rows = playlist_favorites_selected
        ? (total + kFavoriteGridColumns - 1) / kFavoriteGridColumns
        : total;
    const int32_t row_top = static_cast<int32_t>(item_row) * item_pitch;
    const int32_t row_bottom = row_top + item_height;
    int32_t target = current_scroll;
    if (row_top < current_scroll ||
        row_bottom > current_scroll + viewport_height) {
        // Once the cursor reaches an edge, center it. Fast encoder rotation
        // can then traverse several more rows using two tiny row redraws
        // instead of scrolling and repainting the whole viewport each step.
        const int32_t content_height = std::max<int32_t>(
            viewport_height, static_cast<int32_t>(content_rows) * item_pitch);
        const int32_t maximum_scroll = std::max<int32_t>(
            0, content_height - viewport_height);
        target = std::clamp<int32_t>(
            row_top - (viewport_height - item_height) / 2,
            0, maximum_scroll);
    }
    bool viewport_scrolled = false;
    if (target != current_scroll) {
        playlist_scroll_adjusting = true;
        lv_obj_scroll_to_y(playlist_list, target, LV_ANIM_OFF);
        playlist_scroll_adjusting = false;
        viewport_scrolled = true;
    }
    if (!viewport_scrolled) {
        invalidate_playlist_item(previous_index);
        if (playlist_cursor_index != previous_index) {
            invalidate_playlist_item(playlist_cursor_index);
        }
    }
    update_favorite_focus_label();
    schedule_favorite_artwork();
}

void set_encoder_playlist_list_mode(bool enabled, bool reset_cursor) {
    const bool available = active_page == app::ui_contract::PageId::Playlist &&
        active_overlay == app::ui_contract::OverlayId::Count &&
        !wifi_setup_active &&
        active_playlist_count() != 0;
    encoder_playlist_list_mode = enabled && available;
    encoder_playlist_delta_pending = 0;
    encoder_navigation_mode = true;

    if (encoder_playlist_list_mode && reset_cursor) {
        const size_t total = active_playlist_count();
        playlist_cursor_index = selected_playlist_display_index(total);
    }

    if (lv_group_t* group = active_focus_group()) {
        lv_group_set_editing(group, false);
        // The custom list deliberately is not an LVGL group member: focusing
        // it after the bottom-sheet animation starts invokes SCROLL_ON_FOCUS
        // and can move the top-layer ancestor.  Only controls need group focus.
        if (!encoder_playlist_list_mode && playlist_all_tab) {
            lv_group_focus_obj(playlist_all_tab);
        }
    }
    restore_encoder_focus_group();
    if (encoder_playlist_list_mode) move_playlist_cursor(0);
    if (playlist_list) lv_obj_invalidate(playlist_list);
    ESP_LOGI(kTag, "encoder playlist mode: %s",
             encoder_playlist_list_mode ? "LIST" : "CONTROLS");
}

void handle_encoder_mode_toggle() {
    if (active_page == app::ui_contract::PageId::Player &&
        active_overlay == app::ui_contract::OverlayId::Count && !wifi_setup_active) {
        const bool entering = !encoder_navigation_mode;
        if (entering && settings_button) lv_group_focus_obj(settings_button);
        player_encoder_navigation = entering;
        set_encoder_navigation_mode(entering);
        return;
    }
    if (active_page == app::ui_contract::PageId::Playlist &&
        active_overlay == app::ui_contract::OverlayId::Count &&
        !wifi_setup_active) {
        set_encoder_playlist_list_mode(!encoder_playlist_list_mode, false);
        return;
    }
    set_encoder_navigation_mode(!encoder_navigation_mode);
}

void render_queue_mode() {
    const bool available = app::ui_contract::supportsQueueControls(shown_media_source);
    constexpr app::ui_contract::ControlId controls[] = {
        app::ui_contract::ControlId::Shuffle,
        app::ui_contract::ControlId::Repeat,
    };
    for (app::ui_contract::ControlId control : controls) {
        for (lv_obj_t* object :
             skin_bindings.controls[app::ui_contract::index(control)].objects) {
            if (!object) continue;
            if (available) {
                lv_obj_remove_state(object, LV_STATE_DISABLED);
                lv_obj_set_style_opa(object, LV_OPA_COVER, LV_STATE_DISABLED);
            } else {
                lv_obj_add_state(object, LV_STATE_DISABLED);
                lv_obj_set_style_opa(object, LV_OPA_40, LV_STATE_DISABLED);
            }
        }
    }
    if (shuffle_button) {
        if (available && shown_shuffle) lv_obj_add_state(shuffle_button, LV_STATE_CHECKED);
        else lv_obj_remove_state(shuffle_button, LV_STATE_CHECKED);
    }
    if (repeat_button) {
        if (available && shown_repeat != app::ui_contract::RepeatMode::Off) {
            lv_obj_add_state(repeat_button, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(repeat_button, LV_STATE_CHECKED);
        }
    }
    if (repeat_label) {
        lv_label_set_text(repeat_label,
            available && shown_repeat == app::ui_contract::RepeatMode::One
                ? LV_SYMBOL_LOOP "1" : LV_SYMBOL_LOOP);
        lv_obj_center(repeat_label);
    }
}

void dispatch_action(app::ui_contract::ActionId action) {
    using app::ui_contract::ActionId;
    using app::ui_contract::OverlayId;
    using app::ui_contract::PageId;
    switch (action) {
    case ActionId::ToggleStandby:
        app::post_command({app::CommandKind::PowerButtonPressed});
        break;
    case ActionId::Back:
        if (wifi_setup_active) {
            if (wifi_form_open) wifi_back_cb(nullptr);
            break;
        }
        if (active_overlay != OverlayId::Count) {
            if (active_overlay == OverlayId::SettingsMenu &&
                settings_clock_keyboard &&
                !lv_obj_is_hidden(settings_clock_keyboard)) {
                clock_keyboard_hide();
                break;
            }
            if (active_overlay == OverlayId::SettingsMenu &&
                settings_weather_keyboard &&
                !lv_obj_is_hidden(settings_weather_keyboard)) {
                weather_keyboard_hide();
                break;
            }
            const bool returning_to_weather = active_page == PageId::Weather &&
                active_overlay == OverlayId::SettingsMenu &&
                active_settings_menu == SettingsMenuId::Weather;
            close_overlays();
            // The page stays mounted underneath settings. Queue the same
            // cache-aware request even if the location lookup is still busy.
            if (returning_to_weather) request_weather_refresh(false);
            break;
        }
        if (navigate_dlna_back()) break;
        if (page_history_depth) {
            show_page(page_history[--page_history_depth], false);
        } else {
            show_page(PageId::Player, false);
        }
        break;
    case ActionId::OpenPlayer:
        // Home is an absolute navigation action: dismiss any full-screen
        // settings overlay and discard stale page history before returning.
        close_overlays();
        page_history_depth = 0;
        show_page(PageId::Player, false);
        break;
    case ActionId::OpenPlaylist: open_playlist_page(false); break;
    case ActionId::OpenFavorites: open_playlist_page(true); break;
    case ActionId::OpenEqualizer: show_page(PageId::Equalizer); break;
    case ActionId::OpenSettings: show_page(PageId::Settings); break;
    case ActionId::OpenWeather: {
        show_page(PageId::Weather);
        request_weather_refresh(false);
        break;
    }
    case ActionId::OpenSettingDetail: show_page(PageId::SettingDetail); break;
    case ActionId::OpenArtworkDetail: {
        show_overlay(OverlayId::ArtworkDetail);
        refresh_artwork_detail_text();
        show_artwork_detail_preview();
        app::Command command{};
        command.kind = app::CommandKind::SetArtworkDetail;
        command.enabled = true;
        app::post_command(command);
        break;
    }
    case ActionId::OpenSourcePicker: show_overlay(OverlayId::SourcePicker); break;
    case ActionId::SelectSourceWeb:
    case ActionId::SelectSourceSd:
    case ActionId::SelectSourceDlna:
    case ActionId::SelectSourceBluetooth: {
        if (wifi_manager && wifi_manager->reducedMode() &&
            (action == ActionId::SelectSourceWeb || action == ActionId::SelectSourceDlna)) break;
        if (action == ActionId::SelectSourceDlna) {
            if (shown_media_source ==
                    app::ui_contract::MediaSource::Dlna) {
                close_overlays();
                // Selecting the already-active source is not a hidden browser
                // shortcut.  A saved queue belongs on the normal Player page;
                // Playlist remains explicitly reachable by swipe/encoder.
                if (!dlna_service || dlna_service->queueCount() == 0) {
                    open_playlist_page(true);
                }
                break;
            }
            const bool selected = dlna_service &&
                dlna_service->copySnapshot(shown_dlna) &&
                shown_dlna.selected_server < shown_dlna.server_count;
            if (!selected) {
                close_overlays();
                open_settings_menu(SettingsMenuId::Dlna);
                break;
            }
        }
        app::Command command{};
        command.kind = app::CommandKind::SetSource;
        command.media_source = action == ActionId::SelectSourceWeb
            ? app::ui_contract::MediaSource::Web
            : action == ActionId::SelectSourceSd
                ? app::ui_contract::MediaSource::Sd
                : action == ActionId::SelectSourceDlna
                    ? app::ui_contract::MediaSource::Dlna
                    : app::ui_contract::MediaSource::Bluetooth;
        if (app::post_command(command)) close_overlays();
        break;
    }
    case ActionId::OpenOutputPicker: show_overlay(OverlayId::OutputPicker); break;
    case ActionId::SelectOutputDacAndBluetooth:
    case ActionId::SelectOutputDacOnly:
    case ActionId::SelectOutputBluetoothOnly: {
        app::Command command{};
        command.kind = app::CommandKind::SetAudioOutput;
        command.audio_output =
            action == ActionId::SelectOutputDacOnly
                ? app::ui_contract::AudioOutput::DacOnly
                : action == ActionId::SelectOutputBluetoothOnly
                    ? app::ui_contract::AudioOutput::BluetoothOnly
                    : app::ui_contract::AudioOutput::DacAndBluetooth;
        if (app::post_command(command)) close_overlays();
        break;
    }
    case ActionId::OpenWifiDetails: show_overlay(OverlayId::WifiDetails); break;
    case ActionId::OpenBluetoothDetails:
        app::post_command({app::CommandKind::BluetoothRefreshSettings});
        show_overlay(OverlayId::BluetoothDetails);
        break;
    case ActionId::OpenBatteryDetails: show_overlay(OverlayId::BatteryDetails); break;
    case ActionId::CloseOverlay: close_overlays(); break;
    case ActionId::TogglePlayPause:
        app::post_command({app::CommandKind::ToggleRadio});
        break;
    case ActionId::Previous:
        app::post_command({app::CommandKind::PreviousStation});
        break;
    case ActionId::Next:
        app::post_command({app::CommandKind::NextStation});
        break;
    case ActionId::ToggleShuffle:
        app::post_command({app::CommandKind::ToggleShuffle});
        break;
    case ActionId::CycleRepeat:
        app::post_command({app::CommandKind::CycleRepeat});
        break;
    case ActionId::ToggleFavorite:
        app::post_command({app::CommandKind::ToggleFavorite});
        break;
    case ActionId::SeekPlayback:
    case ActionId::SetVolume:
        break;
    case ActionId::ToggleMute:
        app::post_command({app::CommandKind::ToggleMute});
        break;
    case ActionId::RefreshWeather: {
        request_weather_refresh(true);
        break;
    }
    case ActionId::Count:
        break;
    }
}

#if FUSIONBEAT_HAS_EXTRA_CONTROLS
bool panel_player_page() {
    using namespace app::ui_contract;
    return !wifi_setup_active && !alarm_active && active_page == PageId::Player &&
           (active_overlay == OverlayId::Count || active_overlay == OverlayId::ArtworkDetail);
}

void panel_move(int delta) {
    if (auto* editor = focused_encoder_editor()) {
        turn_encoder_editor(editor, delta);
        return;
    }
    using namespace app::ui_contract;
    if (encoder_playlist_list_mode && active_page == PageId::Playlist &&
        active_overlay == OverlayId::Count && !wifi_setup_active) {
        move_playlist_cursor(delta);
        return;
    }
    auto* group = active_focus_group();
    for (int i = 0; i < std::abs(delta); ++i) {
        if (panel_player_page()) dispatch_action(delta > 0 ? ActionId::Next : ActionId::Previous);
        else if (group) {
            if (auto* old = lv_group_get_focused(group)) lv_obj_remove_state(old, LV_STATE_FOCUS_KEY);
            if (delta > 0) lv_group_focus_next(group);
            else lv_group_focus_prev(group);
            if (auto* focus = lv_group_get_focused(group)) {
                lv_obj_add_state(focus, LV_STATE_FOCUS_KEY);
                lv_obj_scroll_to_view_recursive(focus, LV_ANIM_OFF);
            }
        }
    }
}

void panel_play_ok() {
    if (panel_player_page()) dispatch_action(app::ui_contract::ActionId::TogglePlayPause);
    else activate_encoder_selection();
}

#if defined(FUSIONBEAT_ENCODER2_EC11) || defined(FUSIONBEAT_ENCODER2_MCP23017)
void browse_with_second_encoder(int delta, bool click) {
    if (player_encoder_navigation) return;
    using namespace app::ui_contract;
    const bool opening = panel_player_page();
    if (opening) {
        if (shown_media_source == MediaSource::Bluetooth) return;
        open_playlist_page(false);
    }
    if (!wifi_setup_active && !alarm_active && active_overlay == OverlayId::Count &&
        active_page == PageId::Playlist) {
        if (!active_playlist_count()) return;
        if (!encoder_playlist_list_mode) set_encoder_playlist_list_mode(true, true);
        if (delta) move_playlist_cursor(delta);
        if (click && !opening) activate_playlist_index(playlist_cursor_index);
        return;
    }
    // Menus and modal dialogs keep their own focus group.
    if (delta) panel_move(delta);
    if (click) panel_play_ok();
}
#endif

#if FUSIONBEAT_HAS_PANEL_BUTTONS
void panel_cycle_source() {
    using namespace app::ui_contract;
    constexpr MediaSource order[] = {MediaSource::Web, MediaSource::Dlna, MediaSource::Sd, MediaSource::Bluetooth};
    // A selected input may reject the request (e.g. the SD slot is empty).
    // The next press must still be able to reach the remaining inputs.
    static MediaSource observed = shown_media_source;
    static MediaSource cursor = shown_media_source;
    if (observed != shown_media_source) cursor = observed = shown_media_source;
    const size_t current = std::find(std::begin(order), std::end(order), cursor) - std::begin(order);
    for (size_t step = 1; step <= std::size(order); ++step) {
        const auto next = order[(current + step) % std::size(order)];
        if ((requiresNetwork(next) && wifi_manager && wifi_manager->reducedMode()) ||
            (next == MediaSource::Dlna && (!ui_capabilities.dlna || !dlna_service ||
                !dlna_service->copySnapshot(shown_dlna) || shown_dlna.selected_server >= shown_dlna.server_count)) ||
            (next == MediaSource::Sd && !ui_capabilities.sd) ||
            (next == MediaSource::Bluetooth && (!ui_capabilities.bluetooth || !shown_bluetooth_available))) continue;
        app::Command command{};
        command.kind = app::CommandKind::SetSource;
        command.media_source = next;
        if (app::post_command(command)) cursor = next;
        break;
    }
}

void panel_led_action(bool next_effect) {
    if (!board::kHasLedStrip) return;
    app::Command command{};
    command.kind = app::CommandKind::SetLedStripSettings;
    command.led_strip = led_strip_settings;
    if (next_effect) {
        const unsigned next = (unsigned(command.led_strip.effect) + 1) % unsigned(app::LedStripEffect::Count);
        command.led_strip.effect = static_cast<app::LedStripEffect>(next);
    } else {
        command.led_strip.enabled = !command.led_strip.enabled;
    }
    app::post_command(command);
}
#endif

void poll_panel_controls() {
    using namespace app::ui_contract;
    using hal::PanelButton;
    const int64_t now = esp_timer_get_time();
    auto consume_wake = [&]() {
        if (power_notice_active) return true;
        if (standby_active) {
            if (!standby_wake_requested)
                standby_wake_requested = app::post_command({app::CommandKind::ToggleStandby});
            return true;
        }
        return handle_display_activity(now);
    };
#if defined(FUSIONBEAT_ENCODER2_EC11) || defined(FUSIONBEAT_ENCODER2_MCP23017)
    const auto secondary = encoder.poll(1);
    if (secondary.delta && !consume_wake())
        browse_with_second_encoder(secondary.delta, false);
#endif
#if FUSIONBEAT_HAS_PANEL_BUTTONS
    static int64_t rgb_deadline = 0;
    auto finish_single_rgb = [&](int64_t time) {
        if (rgb_deadline && time > rgb_deadline) {
            rgb_deadline = 0;
            if (!standby_active && !power_notice_active) panel_led_action(false);
        }
    };
#endif
    hal::RotaryEncoder::Click event{};
    while (encoder.nextClick(event)) {
#if FUSIONBEAT_HAS_PANEL_BUTTONS
        finish_single_rgb(event.time_us);
#endif
        if (consume_wake()) continue;
        const PanelButton button = event.button;
#if defined(FUSIONBEAT_ENCODER2_EC11) || defined(FUSIONBEAT_ENCODER2_MCP23017)
        if (button == PanelButton::SecondEncoder) {
            browse_with_second_encoder(0, true);
            continue;
        }
#endif
#if FUSIONBEAT_HAS_PANEL_BUTTONS
        if (wifi_setup_active || alarm_active) {
            if (button == PanelButton::Play) panel_play_ok();
            if (button == PanelButton::Previous) panel_move(-1);
            if (button == PanelButton::Next) panel_move(1);
            continue;
        }
        switch (button) {
        case PanelButton::Play: panel_play_ok(); break;
        case PanelButton::Previous: panel_move(-1); break;
        case PanelButton::Next: panel_move(1); break;
        case PanelButton::Mode: panel_cycle_source(); break;
        case PanelButton::Rgb:
            if (rgb_deadline) {
                rgb_deadline = 0;
                panel_led_action(true);
            } else rgb_deadline = event.time_us + 400000;
            break;
        case PanelButton::Settings: dispatch_action(ActionId::OpenSettings); break;
        case PanelButton::Weather: dispatch_action(ActionId::OpenWeather); break;
        case PanelButton::Playlist: dispatch_action(ActionId::OpenPlaylist); break;
        case PanelButton::Count:
        case PanelButton::SecondEncoder: break;
        }
#endif
    }
#if FUSIONBEAT_HAS_PANEL_BUTTONS
    finish_single_rgb(now);
#endif
}
#endif

uint16_t remote_number = 0;
int64_t remote_number_deadline = 0;
app::ui_contract::MediaSource remote_number_source{};

void finish_remote_number(int64_t now) {
    if (!remote_number_deadline || now < remote_number_deadline) return;
    remote_number_deadline = 0;
    if (standby_active || alarm_active || wifi_setup_active || power_notice_active ||
        shown_media_source != remote_number_source || remote_number > shown_station_total ||
        active_overlay != app::ui_contract::OverlayId::Count || !remote_number) return;
    app::Command command{};
    command.kind = app::CommandKind::PlayStation;
    command.media_source = shown_media_source;
    command.station_index = remote_number - 1;
    app::post_command(command);
}

void dispatch_remote_action(app::RemoteAction action) {
    using app::RemoteAction;
    using app::ui_contract::ActionId;
    if (action < RemoteAction::Digit1 || action > RemoteAction::Digit0) remote_number_deadline = 0;
    if (alarm_active) {
        switch (action) {
        case RemoteAction::Power:
        case RemoteAction::PlayPause:
        case RemoteAction::Back:
        case RemoteAction::Mute:
            app::post_command({app::CommandKind::DismissAlarm});
            break;
        case RemoteAction::Up:
        case RemoteAction::Left:
            if (lv_group_t* group = active_focus_group()) lv_group_focus_prev(group);
            break;
        case RemoteAction::Down:
        case RemoteAction::Right:
            if (lv_group_t* group = active_focus_group()) lv_group_focus_next(group);
            break;
        case RemoteAction::Ok:
            activate_encoder_selection();
            break;
        default:
            break;
        }
        return;
    }
    if (power_notice_active) return;
    if (standby_active && action != RemoteAction::Power) return;
    const int64_t now_us = esp_timer_get_time();
    if (!standby_active) {
        if (now_us < remote_wake_guard_until_us) return;
        if (handle_display_activity(now_us)) {
            // A held IR key emits repeats. Keep them from executing the
            // original command immediately after the first wake packet.
            remote_wake_guard_until_us = now_us + 400000;
            return;
        }
    }
    const bool player_home = active_page == app::ui_contract::PageId::Player &&
        active_overlay == app::ui_contract::OverlayId::Count && !wifi_setup_active;
    switch (action) {
    case RemoteAction::Power: dispatch_action(ActionId::ToggleStandby); break;
    case RemoteAction::PlayPause: dispatch_action(ActionId::TogglePlayPause); break;
    case RemoteAction::Back:
       if (cancel_open_dropdowns()) break;


   if (player_home && encoder_navigation_mode) set_encoder_navigation_mode(false);
        else dispatch_action(ActionId::Back);
        break;
    case RemoteAction::Previous: dispatch_action(ActionId::Previous); break;
    case RemoteAction::Playlist: dispatch_action(ActionId::OpenPlaylist); break;
    case RemoteAction::Next: dispatch_action(ActionId::Next); break;
    case RemoteAction::Source: dispatch_action(ActionId::OpenSourcePicker); break;
    case RemoteAction::Settings: dispatch_action(ActionId::OpenSettings); break;
    case RemoteAction::Mute: dispatch_action(ActionId::ToggleMute); break;
    case RemoteAction::Favorites: dispatch_action(ActionId::OpenFavorites); break;
    case RemoteAction::FavoriteToggle: dispatch_action(ActionId::ToggleFavorite); break;
    case RemoteAction::Equalizer: dispatch_action(ActionId::OpenEqualizer); break;
    case RemoteAction::Output: dispatch_action(ActionId::OpenOutputPicker); break;
    case RemoteAction::Shuffle: dispatch_action(ActionId::ToggleShuffle); break;
    case RemoteAction::Repeat: dispatch_action(ActionId::CycleRepeat); break;
    case RemoteAction::Weather: dispatch_action(ActionId::OpenWeather); break;
    case RemoteAction::Home: dispatch_action(ActionId::OpenPlayer); break;
    


   case RemoteAction::Up:
    case RemoteAction::Left:
    case RemoteAction::Down:
    case RemoteAction::Right: {
        static int64_t last_nav_us = 0;
        static RemoteAction last_nav_action = RemoteAction::Count;
        if (action == last_nav_action && (now_us - last_nav_us) < 220000) break;
        last_nav_action = action;
        last_nav_us = now_us;

        const bool forward = action == RemoteAction::Down || action == RemoteAction::Right;
        if (player_home && !encoder_navigation_mode) {
            handle_encoder_mode_toggle();
            break;
        }
        if (encoder_playlist_list_mode && active_page == app::ui_contract::PageId::Playlist &&
            active_overlay == app::ui_contract::OverlayId::Count) {
            move_playlist_cursor(forward ? 1 : -1);
        } else if (lv_group_t* group = active_focus_group()) {
            auto* focused = lv_group_get_focused(group);
            if (focused && lv_obj_check_type(focused, &lv_dropdown_class) && lv_dropdown_is_open(focused)) {
                lv_group_send_data(group, forward ? LV_KEY_DOWN : LV_KEY_UP);
            } else if (focused && lv_group_get_editing(group)) {
                const bool increase = action == RemoteAction::Up || action == RemoteAction::Right;
                bool handled_eq = false;
                for (size_t b = 0; b < app::kEqualizerBandCount; ++b) {
                    if (focused == equalizer_sliders[b]) {
                        const int32_t val = std::clamp<int32_t>(
                            lv_slider_get_value(focused) + (increase ? 1 : -1), -12, 12);
                        lv_slider_set_value(focused, val, LV_ANIM_OFF);
                        lv_obj_send_event(focused, LV_EVENT_VALUE_CHANGED, nullptr);
                        handled_eq = true;
                        break;
                    }
                }
                if (!handled_eq) {
                    lv_group_send_data(group, increase ? LV_KEY_RIGHT : LV_KEY_LEFT);
                }
            } else if (forward) lv_group_focus_next(group);
            else lv_group_focus_prev(group);
        }
        break;
    }    
case RemoteAction::Ok:
        if (player_home && !encoder_navigation_mode) {
            dispatch_action(ActionId::OpenPlaylist);
            set_encoder_playlist_list_mode(true, true);
        } else activate_encoder_selection();
        break;
    case RemoteAction::VolumeDown: {
        app::Command command{};
        command.kind = app::CommandKind::AdjustVolume;
        command.volume_delta = -5;
        app::post_command(command);
        break;
    }
    case RemoteAction::VolumeUp: {
        app::Command command{};
        command.kind = app::CommandKind::AdjustVolume;
        command.volume_delta = 5;
        app::post_command(command);
        break;
    }
    case RemoteAction::Digit0:
    case RemoteAction::Digit1:
    case RemoteAction::Digit2:
    case RemoteAction::Digit3:
    case RemoteAction::Digit4:
    case RemoteAction::Digit5:
    case RemoteAction::Digit6:
    case RemoteAction::Digit7:
    case RemoteAction::Digit8:
    case RemoteAction::Digit9: {
        using app::ui_contract::MediaSource;
        if ((shown_media_source != MediaSource::Web && shown_media_source != MediaSource::Sd) ||
            wifi_setup_active || active_overlay != app::ui_contract::OverlayId::Count) break;
        const int64_t now = esp_timer_get_time();
        const int digit = action == RemoteAction::Digit0 ? 0 :
            static_cast<int>(action) - static_cast<int>(RemoteAction::Digit1) + 1;
        if (now >= remote_number_deadline || shown_media_source != remote_number_source)
            remote_number = 0;
        const unsigned next = remote_number * 10U + digit;
        remote_number = next <= UINT16_MAX ? next : digit;
        remote_number_source = shown_media_source;
        remote_number_deadline = now + 1200000;
        break;
    }
    case RemoteAction::Count:
        // The semantic mapping remains stable while these backend models are
        // added.  Learned keys do not need to be taught again later.
        break;
    }
}

lv_obj_t* make_language_dropdown(lv_obj_t* parent, lv_group_t* focus_group = nullptr) {
    lv_obj_t* dropdown = make_stable_dropdown(parent);
    lv_obj_set_size(dropdown, 126, 28);
    lv_obj_set_style_text_font(dropdown, &fusionbeat_font_latin_14, LV_PART_MAIN);
    // Captions need the extended Latin font, while the arrow is an
    // LVGL/FontAwesome symbol from Montserrat.
    lv_obj_set_style_text_font(dropdown, &lv_font_montserrat_14, LV_PART_INDICATOR);
    themed_background(dropdown, ColorRole::Primary);
    themed_text(dropdown, ColorRole::OnPrimary);
    lv_obj_set_style_radius(dropdown, 5, 0);
    char options[app::kMaximumLanguages * app::kLanguageNameCapacity]{};
    size_t used = 0;
    if (language_registry) {
        for (size_t i = 0; i < language_registry->count(); ++i) {
            const app::LanguageInfo* language =
                language_registry->at(static_cast<app::LanguageIndex>(i));
            if (!language) continue;
            const int written = std::snprintf(options + used, sizeof(options) - used,
                                              "%s%s", used ? "\n" : "", language->name);
            if (written < 0 || static_cast<size_t>(written) >= sizeof(options) - used) break;
            used += static_cast<size_t>(written);
        }
    }
    lv_dropdown_set_options(dropdown, options);
    lv_dropdown_set_selected(dropdown, current_language);
    lv_obj_add_event_cb(dropdown, language_dropdown_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(focus_group, dropdown);
    if (language_dropdown_count < std::size(language_dropdowns)) {
        language_dropdowns[language_dropdown_count++] = dropdown;
    }
    return dropdown;
}

// Header children cannot receive touches below their parent. Cover the strip
// under Back separately, keeping the Home column available on child pages.
void extend_small_back_target(lv_obj_t* content, lv_obj_t* back, bool has_home) {
    if constexpr (!kSmallLandscape) return;
    constexpr int reach = 24;
    lv_obj_set_ext_click_area(back, reach);
    lv_obj_t* extension = lv_obj_create(lv_obj_get_parent(content));
    lv_obj_remove_style_all(extension);
    lv_obj_set_floating(extension, true);
    lv_obj_set_scrollable(extension, false);
    lv_obj_set_size(extension, lv_obj_get_style_width(back, LV_PART_MAIN) +
                    (has_home ? 0 : reach), reach);
    lv_obj_set_pos(extension, 0, kPageHeaderHeight);
    lv_obj_set_adv_hittest(extension, true);
    lv_obj_add_event_cb(extension, [](lv_event_t* event) {
        auto* hit = lv_event_get_hit_test_info(event);
        auto* content = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
        lv_point_t point = *hit->point;
        // An actual control (e.g. the first playlist tab) wins over the
        // extra area. Plain layout containers leave the area available.
        lv_obj_t* target = lv_indev_search_obj(content, &point);
        if (target && (lv_obj_get_group(target) || !lv_obj_check_type(target, &lv_obj_class))) {
            hit->res = false;
        }
    }, LV_EVENT_HIT_TEST, content);
    lv_obj_add_event_cb(extension, [](lv_event_t* event) {
        lv_obj_send_event(static_cast<lv_obj_t*>(lv_event_get_user_data(event)),
                          LV_EVENT_CLICKED, nullptr);
    }, LV_EVENT_CLICKED, back);
}

lv_obj_t* create_page_shell(app::ui_contract::PageId page, app::TextId title,
                            lv_obj_t*& root, lv_obj_t* parent = nullptr,
                            bool settings_child = false) {
    root = lv_obj_create(parent ? parent : lv_layer_top());
    lv_obj_set_size(root, board::kWidth, board::kHeight);
    lv_obj_set_pos(root, 0, 0);
    themed_background(root, ColorRole::Background);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    if constexpr (kCompactLandscape || kSmallLandscape)
        lv_obj_set_style_pad_all(root, kPageOuterPadding, 0);
    else
        lv_obj_set_style_pad_all(root, 8, 0);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_hidden(root, true);
    bind_page(page, root);

    lv_group_t* group = page_focus_groups[app::ui_contract::index(page)];
    lv_obj_t* header = lv_obj_create(root);
    lv_obj_set_size(header, lv_pct(100), kPageHeaderHeight);
    lv_obj_set_pos(header, 0, 0);
    themed_background(header, ColorRole::Surface);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_radius(header, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(header,
                             (kCompactLandscape || kSmallLandscape) ? 0 : 2, 0);
    lv_obj_set_scrollable(header, false);

    lv_obj_t* back_button = make_icon_button(
        header, LV_SYMBOL_LEFT, kSmallLandscape ? 38 : 58,
        kSmallLandscape ? 28 : 34, app::ui_contract::ControlId::Back,
        app::ui_contract::ActionId::Back, group);
    lv_obj_align(back_button, LV_ALIGN_LEFT_MID, 0, 0);
    // Resistive panels lose a few calibrated pixels near the top/left bezel.
    // Keep the visual size unchanged, but make the corner navigation target
    // forgiving enough to be hit at the visible icon position.
    lv_obj_set_ext_click_area(back_button, 12);
    style_header_button(back_button);
    if (settings_child) {
        lv_obj_t* home_button = make_icon_button(
            header, LV_SYMBOL_HOME, kSmallLandscape ? 32 : 42,
            kSmallLandscape ? 28 : 34, app::ui_contract::ControlId::Home,
            app::ui_contract::ActionId::OpenPlayer, group);
        lv_obj_align(home_button, LV_ALIGN_LEFT_MID,
                     kSmallLandscape ? 39 : 60, 0);
        lv_obj_set_ext_click_area(home_button, 3);
        style_header_button(home_button);
    }
    lv_obj_t* heading = make_translated_label(header, title, ColorRole::Accent);
    lv_obj_set_size(heading,
                    kSmallLandscape ? (settings_child ? 128 : 160)
                                    : (settings_child ? 236 : 318),
                    22);
    lv_obj_align(heading, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, 0);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
    }
    lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);
    lv_obj_t* page_clock = make_label(header, "--:--", ColorRole::Text);
    lv_obj_set_size(page_clock, kSmallLandscape ? 58 : 76, 22);
    lv_obj_align(page_clock, LV_ALIGN_RIGHT_MID,
                 kSmallLandscape ? -1 : -4, 0);
    lv_obj_set_style_text_align(page_clock, LV_TEXT_ALIGN_RIGHT, 0);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(page_clock, &fusionbeat_font_latin_12, 0);
    }
    bind_value(app::ui_contract::ValueId::Clock, page_clock);

    lv_obj_t* content = lv_obj_create(root);
    lv_obj_set_size(content, lv_pct(100), kPageContentHeight);
    lv_obj_set_pos(content, 0, kPageContentY);
    themed_background(content, ColorRole::Surface);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_radius(content, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(content,
                             (kCompactLandscape || kSmallLandscape) ? 4 : 12, 0);
    extend_small_back_target(content, back_button, settings_child);
    return content;
}

app::TextId settings_menu_text(SettingsMenuId menu) {
    switch (menu) {
    case SettingsMenuId::Language: return app::TextId::LanguageLabel;
    case SettingsMenuId::Display: return app::TextId::DisplaySettingsLabel;
    case SettingsMenuId::Clock: return app::TextId::ClockSettingsLabel;
    case SettingsMenuId::Network: return app::TextId::NetworkSettingsLabel;
    case SettingsMenuId::Bluetooth: return app::TextId::BluetoothSettingsLabel;
    case SettingsMenuId::Equalizer: return app::TextId::EqualizerSettingsLabel;
    case SettingsMenuId::Weather: return app::TextId::WeatherSettingsLabel;
    case SettingsMenuId::Alarm: return app::TextId::AlarmSettingsLabel;
    case SettingsMenuId::LedStrip: return app::TextId::LedStripSettingsLabel;
    case SettingsMenuId::Diagnostics: return app::TextId::AboutTitle;
    case SettingsMenuId::Dlna: return app::TextId::DlnaSettingsLabel;
    case SettingsMenuId::Future: return app::TextId::FutureSettingsLabel;
    }
    return app::TextId::SettingsHeader;
}

void settings_network_forget_cb(lv_event_t* event) {
    const size_t index = reinterpret_cast<uintptr_t>(
        lv_event_get_user_data(event));
    if (index >= std::size(settings_network_ssids) ||
        !settings_network_ssids[index][0]) return;

    app::Command command{};
    command.kind = app::CommandKind::WifiForgetSaved;
    std::snprintf(command.wifi_ssid, sizeof(command.wifi_ssid), "%s",
                  settings_network_ssids[index]);
    if (app::post_command(command)) {
        set_translated_label(settings_network_status,
                             app::TextId::WifiForgetting);
    } else {
        set_translated_label(settings_network_status,
                             app::TextId::WifiForgetFailed);
    }
}

void render_network_settings(const net::WifiSnapshot& wifi) {
    if (!settings_network_list ||
        settings_network_revision == wifi.revision) return;
    settings_network_revision = wifi.revision;
    const int32_t scroll_y = lv_obj_get_scroll_y(settings_network_list);
    const size_t count = std::min<size_t>(
        wifi.saved_count, std::size(settings_network_rows));
    for (size_t index = 0; index < std::size(settings_network_rows); ++index) {
        const bool visible = index < count && wifi.saved[index].ssid[0];
        lv_obj_set_hidden(settings_network_rows[index], !visible);
        settings_network_ssids[index][0] = '\0';
        if (!visible) continue;
        std::snprintf(settings_network_ssids[index],
                      sizeof(settings_network_ssids[index]), "%s",
                      wifi.saved[index].ssid);
        lv_label_set_text(settings_network_labels[index],
                          settings_network_ssids[index]);
    }
    lv_obj_set_hidden(settings_network_empty_label, count != 0);
    lv_obj_scroll_to_y(settings_network_list, scroll_y, LV_ANIM_OFF);
}

void settings_dlna_scan_cb(lv_event_t*) {
    app::Command command{};
    command.kind = app::CommandKind::DlnaDiscover;
    if (!app::post_command(command)) {
        set_translated_label(settings_dlna_status, app::TextId::DlnaError);
    }
}

void settings_dlna_server_cb(lv_event_t* event) {
    const size_t index = reinterpret_cast<uintptr_t>(
        lv_event_get_user_data(event));
    if (index >= net::DlnaService::kMaximumServers) return;
    app::Command command{};
    command.kind = app::CommandKind::DlnaSelectServer;
    command.dlna_server_index = static_cast<uint8_t>(index);
    if (!app::post_command(command)) {
        set_translated_label(settings_dlna_status, app::TextId::DlnaError);
    } else {
        dlna_history_depth = 0;
        dlna_history_server = static_cast<uint8_t>(index);
        std::snprintf(dlna_context_title, sizeof(dlna_context_title), "%s",
                      "DLNA");
        dlna_restore_cursor_pending = false;
    }
}

void settings_dlna_open_cb(lv_event_t*) {
    // Reuse the normal source-selection path. It closes Settings, switches to
    // DLNA when needed and opens the Playlist sheet after the source-change
    // event; when DLNA is already active it opens the sheet immediately.
    dispatch_action(app::ui_contract::ActionId::SelectSourceDlna);
}

void render_dlna_settings(bool force = false) {
    if (!dlna_service || !settings_dlna_status || !settings_dlna_list) return;
    if (!dlna_service->copySnapshot(shown_dlna) ||
        (!force && settings_dlna_revision == shown_dlna.revision)) return;
    settings_dlna_revision = shown_dlna.revision;

    app::TextId status = app::TextId::DlnaNotScanned;
    switch (shown_dlna.state) {
    case net::DlnaState::Idle:
        status = app::TextId::DlnaNotScanned;
        break;
    case net::DlnaState::Discovering:
        status = app::TextId::DlnaSearching;
        break;
    case net::DlnaState::Browsing:
        status = app::TextId::DlnaBrowsing;
        break;
    case net::DlnaState::Ready:
        status = shown_dlna.selected_server < shown_dlna.server_count
            ? app::TextId::DlnaReady : app::TextId::DlnaSelectServer;
        break;
    case net::DlnaState::Error:
        status = shown_dlna.server_count ? app::TextId::DlnaError
                                         : app::TextId::DlnaNoServers;
        break;
    }
    set_translated_label(settings_dlna_status, status);
    const bool busy = shown_dlna.state == net::DlnaState::Discovering ||
        shown_dlna.state == net::DlnaState::Browsing;
    const bool library_ready = shown_dlna.state == net::DlnaState::Ready &&
        shown_dlna.selected_server < shown_dlna.server_count &&
        shown_dlna.object_id[0] != '\0';
    if (busy) lv_obj_add_state(settings_dlna_scan, LV_STATE_DISABLED);
    else lv_obj_remove_state(settings_dlna_scan, LV_STATE_DISABLED);
    if (settings_dlna_open)
        lv_obj_set_hidden(settings_dlna_open, !library_ready);

    for (size_t index = 0; index < net::DlnaService::kMaximumServers; ++index) {
        const bool visible = index < shown_dlna.server_count;
        lv_obj_set_hidden(settings_dlna_rows[index], !visible);
        if (!visible) continue;
        char caption[152]{};
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        std::snprintf(caption, sizeof(caption), "%s",
                      shown_dlna.servers[index].name);
#else
        std::snprintf(caption, sizeof(caption), "%s\n%s",
                      shown_dlna.servers[index].name,
                      shown_dlna.servers[index].address);
#endif
        lv_label_set_text(settings_dlna_labels[index], caption);
        if (shown_dlna.selected_server == index)
            lv_obj_add_state(settings_dlna_rows[index], LV_STATE_CHECKED);
        else
            lv_obj_remove_state(settings_dlna_rows[index], LV_STATE_CHECKED);
    }
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_obj_set_height(settings_dlna_list,
                      std::max<int32_t>(15, static_cast<int32_t>(shown_dlna.server_count) * 15));
    lv_obj_set_scrollable(settings_dlna_list, false);
#endif

   if (active_settings_menu == SettingsMenuId::Dlna &&
        active_overlay == app::ui_contract::OverlayId::SettingsMenu) {
        lv_group_t* group = overlay_focus_groups[app::ui_contract::index(
            app::ui_contract::OverlayId::SettingsMenu)];
        lv_group_remove_all_objs(group);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        add_focus(group, settings_menu_close);
        add_focus(group, settings_menu_home);
        add_focus(group, settings_dlna_scan);
        for (size_t index = 0; index < shown_dlna.server_count; ++index)
            add_focus(group, settings_dlna_rows[index]);
        if (library_ready) add_focus(group, settings_dlna_open);
#else
        lv_group_add_obj(group, settings_menu_close);
        lv_group_add_obj(group, settings_menu_home);
        lv_group_add_obj(group, settings_dlna_scan);
        for (size_t index = 0; index < shown_dlna.server_count; ++index)
            lv_group_add_obj(group, settings_dlna_rows[index]);
        if (library_ready) lv_group_add_obj(group, settings_dlna_open);
#endif
    }
}

void open_settings_menu(SettingsMenuId menu) {
    if (menu == SettingsMenuId::Equalizer) {
        show_page(app::ui_contract::PageId::Equalizer);
        refresh_equalizer_controls();
        return;
    }
    if (menu == SettingsMenuId::Alarm) {
        show_page(app::ui_contract::PageId::Alarm);
        refresh_alarm_editor();
        return;
    }
    if (menu == SettingsMenuId::Bluetooth) {
        app::post_command({app::CommandKind::BluetoothRefreshSettings});
        show_overlay(app::ui_contract::OverlayId::BluetoothSettings);
        return;
    }
    if (!settings_menu_title || !settings_menu_message || !settings_menu_close) return;
    active_settings_menu = menu;
    set_translated_label(settings_menu_title, settings_menu_text(menu));

    app::TextId message = app::TextId::SettingDetailSkeleton;
    if (menu == SettingsMenuId::Language) {
        message = app::TextId::SettingsChooseLanguage;
    } else if (menu == SettingsMenuId::Future) {
        message = app::TextId::FutureSettingsMessage;
    }
    set_translated_label(settings_menu_message, message);

    lv_obj_set_hidden(settings_menu_language_dropdown, true);
    lv_obj_set_hidden(settings_theme_switch, true);
    lv_obj_set_hidden(settings_display_theme_label, true);
    lv_obj_set_hidden(settings_automatic_theme_switch, true);
    lv_obj_set_hidden(settings_display_automatic_theme_label, true);
    lv_obj_set_hidden(settings_automatic_brightness_switch, true);
    lv_obj_set_hidden(settings_display_automatic_brightness_label, true);
    lv_obj_set_hidden(settings_display_brightness_label, true);
    lv_obj_set_hidden(settings_display_brightness_slider, true);
    lv_obj_set_hidden(settings_display_brightness_value, true);
    lv_obj_set_hidden(settings_display_reduced_brightness_label, true);
    lv_obj_set_hidden(settings_display_reduced_brightness_slider, true);
    lv_obj_set_hidden(settings_display_reduced_brightness_value, true);
    lv_obj_set_hidden(settings_display_dim_label, true);
    lv_obj_set_hidden(settings_display_dim_dropdown, true);
    lv_obj_set_hidden(settings_display_screensaver_label, true);
    lv_obj_set_hidden(settings_display_screensaver_dropdown, true);
    lv_obj_set_hidden(settings_clock_ntp_label, true);
    lv_obj_set_hidden(settings_clock_ntp_input, true);
    lv_obj_set_hidden(settings_clock_region_label, true);
    lv_obj_set_hidden(settings_clock_zone_label, true);
    lv_obj_set_hidden(settings_clock_region_dropdown, true);
    lv_obj_set_hidden(settings_clock_zone_dropdown, true);
    lv_obj_set_hidden(settings_clock_format_label, true);
    lv_obj_set_hidden(settings_clock_format_dropdown, true);
    lv_obj_set_hidden(settings_clock_dst_label, true);
    lv_obj_set_hidden(settings_led_enabled_label, true);
    lv_obj_set_hidden(settings_led_enabled_switch, true);
    lv_obj_set_hidden(settings_led_effect_label, true);
    lv_obj_set_hidden(settings_led_effect_dropdown, true);
    lv_obj_set_hidden(settings_led_brightness_label, true);
    lv_obj_set_hidden(settings_led_brightness_slider, true);
    lv_obj_set_hidden(settings_led_brightness_value, true);
    lv_obj_set_hidden(settings_led_count_label, true);
    lv_obj_set_hidden(settings_led_count_slider, true);
    lv_obj_set_hidden(settings_led_count_value, true);
    lv_obj_set_hidden(settings_led_screensaver_label, true);
    lv_obj_set_hidden(settings_led_screensaver_switch, true);
    lv_obj_set_hidden(settings_diagnostics_about, true);
    lv_obj_set_hidden(settings_diagnostics_firmware, true);
    lv_obj_set_hidden(settings_diagnostics_build, true);
    lv_obj_set_hidden(settings_diagnostics_chip, true);
    lv_obj_set_hidden(settings_diagnostics_memory, true);
    lv_obj_set_hidden(settings_diagnostics_temperature, true);
    lv_obj_set_hidden(settings_restart, true);
    lv_obj_set_hidden(settings_namedays_label, true);
    lv_obj_set_hidden(settings_namedays_switch, true);
    lv_obj_set_hidden(settings_namedays_status, true);
    lv_obj_set_hidden(settings_namedays_hint, true);
    lv_obj_set_hidden(settings_clock_tts_label, true);
    lv_obj_set_hidden(settings_clock_tts_switch, true);
    lv_obj_set_hidden(settings_clock_tts_interval_label, true);
    lv_obj_set_hidden(settings_clock_tts_interval_dropdown, true);
    lv_obj_set_hidden(settings_clock_tts_quiet_label, true);
    lv_obj_set_hidden(settings_clock_tts_quiet_switch, true);
    lv_obj_set_hidden(settings_clock_tts_from_label, true);
    lv_obj_set_hidden(settings_clock_tts_from_dropdown, true);
    lv_obj_set_hidden(settings_clock_tts_to_label, true);
    lv_obj_set_hidden(settings_clock_tts_to_dropdown, true);
    lv_obj_set_hidden(settings_clock_tts_test, true);
    lv_obj_set_hidden(settings_menu_message, false);
    lv_obj_set_hidden(settings_network_status, true);
    lv_obj_set_hidden(settings_network_list, true);
    lv_obj_set_hidden(settings_dlna_status, true);
    lv_obj_set_hidden(settings_dlna_scan, true);
    lv_obj_set_hidden(settings_dlna_list, true);
    lv_obj_set_hidden(settings_dlna_open, true);
    lv_obj_set_hidden(settings_dlna_hint, true);
    lv_obj_set_hidden(settings_weather_country_label, true);
    lv_obj_set_hidden(settings_weather_units_label, true);
    lv_obj_set_hidden(settings_weather_units, true);
    lv_obj_set_hidden(settings_weather_country, true);
    lv_obj_set_hidden(settings_weather_input, true);
    lv_obj_set_hidden(settings_weather_clear, true);
    lv_obj_set_hidden(settings_weather_save, true);
    lv_obj_set_hidden(settings_weather_status, true);
    lv_obj_set_hidden(settings_weather_provider, true);
    weather_keyboard_hide();
    clock_keyboard_hide();

    lv_group_t* group = overlay_focus_groups[app::ui_contract::index(
        app::ui_contract::OverlayId::SettingsMenu)];
    lv_group_remove_all_objs(group);
    lv_group_add_obj(group, settings_menu_close);
    lv_group_add_obj(group, settings_menu_home);
    if (menu == SettingsMenuId::Language) {
        lv_obj_set_hidden(settings_menu_language_dropdown, false);
        lv_group_add_obj(group, settings_menu_language_dropdown);
    } else if (menu == SettingsMenuId::Display) {
        lv_obj_set_hidden(settings_menu_message, true);
        lv_obj_set_hidden(settings_display_theme_label, false);
        lv_obj_set_hidden(settings_theme_switch, false);
        lv_obj_set_hidden(settings_display_automatic_theme_label, false);
        lv_obj_set_hidden(settings_automatic_theme_switch, false);
        lv_obj_set_hidden(settings_display_automatic_brightness_label, false);
        lv_obj_set_hidden(settings_automatic_brightness_switch, false);
        lv_obj_set_hidden(settings_display_brightness_label, false);
        lv_obj_set_hidden(settings_display_brightness_slider, false);
        lv_obj_set_hidden(settings_display_brightness_value, false);
        lv_obj_set_hidden(settings_display_reduced_brightness_label, false);
        lv_obj_set_hidden(settings_display_reduced_brightness_slider, false);
        lv_obj_set_hidden(settings_display_reduced_brightness_value, false);
        lv_obj_set_hidden(settings_display_dim_label, false);
        lv_obj_set_hidden(settings_display_dim_dropdown, false);
        lv_obj_set_hidden(settings_display_screensaver_label, false);
        lv_obj_set_hidden(settings_display_screensaver_dropdown, false);
        refresh_display_settings_controls();
        lv_group_add_obj(group, settings_theme_switch);
        lv_group_add_obj(group, settings_automatic_theme_switch);
        lv_group_add_obj(group, settings_display_dim_dropdown);
        lv_group_add_obj(group, settings_display_brightness_slider);
        lv_group_add_obj(group, settings_display_reduced_brightness_slider);
        lv_group_add_obj(group, settings_automatic_brightness_switch);
        lv_group_add_obj(group, settings_display_screensaver_dropdown);
    } else if (menu == SettingsMenuId::Clock) {
        lv_obj_set_hidden(settings_menu_message, true);
        lv_obj_set_hidden(settings_clock_ntp_label, false);
        lv_obj_set_hidden(settings_clock_ntp_input, false);
        lv_obj_set_hidden(settings_clock_region_label, false);
        lv_obj_set_hidden(settings_clock_zone_label, false);
        lv_obj_set_hidden(settings_clock_region_dropdown, false);
        lv_obj_set_hidden(settings_clock_zone_dropdown, false);
        lv_obj_set_hidden(settings_clock_format_label, false);
        lv_obj_set_hidden(settings_clock_format_dropdown, false);
        lv_obj_set_hidden(settings_clock_dst_label, false);
        refresh_clock_settings_controls();
        lv_group_add_obj(group, settings_clock_ntp_input);
        lv_group_add_obj(group, settings_clock_keyboard);
        lv_group_add_obj(group, settings_clock_region_dropdown);
        lv_group_add_obj(group, settings_clock_zone_dropdown);
        lv_group_add_obj(group, settings_clock_format_dropdown);
    } else if (menu == SettingsMenuId::Network) {
        lv_obj_set_hidden(settings_menu_message, true);
        lv_obj_set_hidden(settings_network_status, false);
        lv_obj_set_hidden(settings_network_list, false);
        set_translated_label(settings_network_status,
                             app::TextId::WifiSavedNetworks);
        settings_network_revision = UINT32_MAX;
        if (wifi_manager) render_network_settings(wifi_manager->snapshot());
        for (size_t index = 0; index < std::size(settings_network_rows);
             ++index) {
            if (settings_network_rows[index] &&
                !lv_obj_is_hidden(settings_network_rows[index])) {
                lv_group_add_obj(group,
                                 settings_network_forget_buttons[index]);
            }
        }
    } else if (menu == SettingsMenuId::LedStrip && !board::kHasLedStrip) {
        set_translated_label(settings_menu_message, app::TextId::WebLedUnavailable);
    } else if (menu == SettingsMenuId::LedStrip) {
        lv_obj_set_hidden(settings_menu_message, true);
        lv_obj_set_hidden(settings_led_enabled_label, false);
        lv_obj_set_hidden(settings_led_enabled_switch, false);
        lv_obj_set_hidden(settings_led_effect_label, false);
        lv_obj_set_hidden(settings_led_effect_dropdown, false);
        lv_obj_set_hidden(settings_led_brightness_label, false);
        lv_obj_set_hidden(settings_led_brightness_slider, false);
        lv_obj_set_hidden(settings_led_brightness_value, false);
        lv_obj_set_hidden(settings_led_count_label, false);
        lv_obj_set_hidden(settings_led_count_slider, false);
        lv_obj_set_hidden(settings_led_count_value, false);
        lv_obj_set_hidden(settings_led_screensaver_label, false);
        lv_obj_set_hidden(settings_led_screensaver_switch, false);
        refresh_led_strip_settings_controls();
        lv_group_add_obj(group, settings_led_enabled_switch);
        lv_group_add_obj(group, settings_led_effect_dropdown);
        lv_group_add_obj(group, settings_led_brightness_slider);
        lv_group_add_obj(group, settings_led_count_slider);
        lv_group_add_obj(group, settings_led_screensaver_switch);
    } else if (menu == SettingsMenuId::Weather) {
        lv_obj_set_hidden(settings_menu_message, true);
        lv_obj_set_hidden(settings_weather_country_label, false);
        lv_obj_set_hidden(settings_weather_units_label, false);
        lv_obj_set_hidden(settings_weather_units, false);
        lv_obj_set_hidden(settings_weather_country, false);
        lv_obj_set_hidden(settings_weather_input, false);
        lv_obj_set_hidden(settings_weather_clear, false);
        lv_obj_set_hidden(settings_weather_save, false);
        lv_obj_set_hidden(settings_weather_status, false);
        lv_textarea_set_text(settings_weather_input, shown_weather.query);
        update_weather_country_options();
        render_weather_settings();
        lv_group_add_obj(group, settings_weather_country);
        lv_group_add_obj(group, settings_weather_input);
        lv_group_add_obj(group, settings_weather_clear);
        lv_group_add_obj(group, settings_weather_save);
        lv_group_add_obj(group, settings_weather_units);
        lv_group_add_obj(group, settings_weather_keyboard);
    } else if (menu == SettingsMenuId::Diagnostics) {
        lv_obj_set_hidden(settings_menu_message, true);
        lv_obj_set_hidden(settings_diagnostics_about, false);
        lv_obj_set_hidden(settings_diagnostics_firmware, false);
        lv_obj_set_hidden(settings_diagnostics_build, false);
        lv_obj_set_hidden(settings_diagnostics_chip, false);
        lv_obj_set_hidden(settings_diagnostics_memory, false);
        lv_obj_set_hidden(settings_diagnostics_temperature, false);
        lv_obj_set_hidden(settings_restart, false);
        lv_group_add_obj(group, settings_restart);
        diagnostics_next_refresh_us = 0;
    } else
if (menu == SettingsMenuId::Dlna) {
        lv_obj_set_hidden(settings_menu_message, true);
        lv_obj_set_hidden(settings_dlna_status, false);
        lv_obj_set_hidden(settings_dlna_scan, false);
        lv_obj_set_hidden(settings_dlna_list, false);
        lv_obj_set_hidden(settings_dlna_hint, false);
        settings_dlna_revision = UINT32_MAX;
        render_dlna_settings(true);
        lv_group_add_obj(group, settings_dlna_scan);
        if (dlna_service && dlna_service->copySnapshot(shown_dlna)) {
            for (size_t index = 0; index < shown_dlna.server_count; ++index)
                lv_group_add_obj(group, settings_dlna_rows[index]);
            if (settings_dlna_open &&
                !lv_obj_is_hidden(settings_dlna_open))
                lv_group_add_obj(group, settings_dlna_open);
            if (shown_dlna.state == net::DlnaState::Idle) {
                app::post_command({app::CommandKind::DlnaDiscover});
            } else if (shown_dlna.selected_server < shown_dlna.server_count) {
                dlna_service->requestRestore();
            }
        }
    } else if (menu == SettingsMenuId::Future) {
        lv_obj_set_hidden(settings_menu_message, true);
        lv_obj_set_hidden(settings_namedays_label, false);
        lv_obj_set_hidden(settings_namedays_switch, false);
        lv_obj_set_hidden(settings_namedays_status, false);
        lv_obj_set_hidden(settings_clock_tts_label, false);
        lv_obj_set_hidden(settings_clock_tts_switch, false);
        lv_obj_set_hidden(settings_clock_tts_interval_label, false);
        lv_obj_set_hidden(settings_clock_tts_interval_dropdown, false);
        lv_obj_set_hidden(settings_clock_tts_quiet_label, false);
        lv_obj_set_hidden(settings_clock_tts_quiet_switch, false);
        lv_obj_set_hidden(settings_clock_tts_from_label, false);
        lv_obj_set_hidden(settings_clock_tts_from_dropdown, false);
        lv_obj_set_hidden(settings_clock_tts_to_label, false);
        lv_obj_set_hidden(settings_clock_tts_to_dropdown, false);
        lv_obj_set_hidden(settings_clock_tts_test, false);
        refresh_nameday_controls();
        refresh_clock_tts_controls();
        lv_group_add_obj(group, settings_namedays_switch);
        lv_group_add_obj(group, settings_clock_tts_switch);
        lv_group_add_obj(group, settings_clock_tts_interval_dropdown);
        lv_group_add_obj(group, settings_clock_tts_quiet_switch);
        lv_group_add_obj(group, settings_clock_tts_from_dropdown);
        lv_group_add_obj(group, settings_clock_tts_to_dropdown);
        lv_group_add_obj(group, settings_clock_tts_test);
    }

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    if (settings_menu_card) {
        lv_obj_t* root = lv_obj_get_parent(settings_menu_card);
        if (root) {
            lv_obj_set_size(root, 256, 64);
            lv_obj_set_style_pad_all(root, 1, 0);
            lv_obj_t* header = lv_obj_get_child(root, 0);
            if (header) lv_obj_set_size(header, 254, 15);
        }
        if (settings_menu_close) lv_obj_set_size(settings_menu_close, 22, 15);
        if (settings_menu_home) {
            lv_obj_set_size(settings_menu_home, 22, 15);
            lv_obj_align(settings_menu_home, LV_ALIGN_LEFT_MID, 24, 0);
        }
        if (settings_menu_title) {
            lv_obj_set_size(settings_menu_title, 150, 15);
            lv_obj_set_style_text_font(settings_menu_title, &fusionbeat_font_latin_12, 0);
        }
   lv_obj_set_size(settings_menu_card, 254, 46);
        lv_obj_set_pos(settings_menu_card, 0, 16);
        lv_obj_set_style_bg_color(settings_menu_card, lv_color_black(), 0);
        lv_obj_set_style_pad_all(settings_menu_card, 1, 0);
        lv_obj_set_style_pad_row(settings_menu_card, 1, 0);
        lv_obj_set_flex_flow(settings_menu_card, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_scrollable(settings_menu_card, true);
        lv_obj_set_scroll_dir(settings_menu_card, LV_DIR_VER);

        const uint32_t cnt = lv_obj_get_child_count(settings_menu_card);
        for (uint32_t i = 0; i < cnt; ++i) {
            lv_obj_t* child = lv_obj_get_child(settings_menu_card, static_cast<int32_t>(i));
            if (!child || lv_obj_is_hidden(child)) continue;
            lv_obj_set_width(child, 242);
            lv_obj_set_style_text_font(child, &fusionbeat_font_latin_12, 0);
            lv_obj_set_scroll_on_focus(child, true);
            if (lv_obj_check_type(child, &lv_label_class)) {
                lv_obj_set_height(child, LV_SIZE_CONTENT);
                lv_obj_set_style_text_color(child, lv_color_white(), 0);
            } else if (lv_obj_check_type(child, &lv_switch_class)) {
                lv_obj_set_size(child, 30, 14);
            } else if (lv_obj_check_type(child, &lv_slider_class)) {
                lv_obj_set_size(child, 236, 8);
            } else if (child == settings_network_list || child == settings_dlna_list) {
                lv_obj_set_size(child, 242, 44);
                lv_obj_set_style_bg_color(child, lv_color_black(), 0);
                lv_obj_set_style_pad_all(child, 0, 0);
            } else {
                lv_obj_set_height(child, 14);
            }
        }
 if (menu == SettingsMenuId::Dlna) {
            if (settings_dlna_status) lv_obj_set_hidden(settings_dlna_status, true);
            if (settings_dlna_hint) lv_obj_set_hidden(settings_dlna_hint, true);
            if (settings_dlna_list) {
                lv_obj_set_size(settings_dlna_list, 244, 30);
                lv_obj_set_layout(settings_dlna_list, LV_LAYOUT_NONE);
                lv_obj_set_scrollable(settings_dlna_list, true);
                lv_obj_set_scroll_dir(settings_dlna_list, LV_DIR_VER);
            }
        }
        for (size_t idx = 0; idx < net::DlnaService::kMaximumServers; ++idx) {
            if (!settings_dlna_rows[idx]) continue;
            lv_obj_set_size(settings_dlna_rows[idx], 238, 14);
            lv_obj_set_pos(settings_dlna_rows[idx], 0, static_cast<int32_t>(idx * 15));
            lv_obj_set_style_bg_color(settings_dlna_rows[idx], lv_color_black(), 0);
            lv_obj_set_style_bg_color(settings_dlna_rows[idx], lv_color_white(), LV_STATE_FOCUS_KEY);
            if (settings_dlna_labels[idx]) {
                lv_obj_set_size(settings_dlna_labels[idx], 230, 13);
                lv_obj_set_style_text_font(settings_dlna_labels[idx], &fusionbeat_font_latin_12, 0);
                lv_obj_set_style_text_color(settings_dlna_labels[idx], lv_color_white(), 0);
                lv_obj_set_style_text_color(settings_dlna_labels[idx], lv_color_black(), LV_STATE_USER_1);
            }
        }
        for (size_t idx = 0; idx < std::size(settings_network_rows); ++idx) {
            if (!settings_network_rows[idx]) continue;
            lv_obj_set_size(settings_network_rows[idx], 238, 14);
            lv_obj_set_pos(settings_network_rows[idx], 0, static_cast<int32_t>(idx * 15));
            lv_obj_set_style_bg_color(settings_network_rows[idx], lv_color_black(), 0);
            if (settings_network_labels[idx]) {
                lv_obj_set_size(settings_network_labels[idx], 204, 13);
                lv_obj_set_style_text_font(settings_network_labels[idx], &fusionbeat_font_latin_12, 0);
                lv_obj_set_style_text_color(settings_network_labels[idx], lv_color_white(), 0);
            }
            if (settings_network_forget_buttons[idx]) {
                lv_obj_set_size(settings_network_forget_buttons[idx], 24, 13);
            }
        }

 if (settings_weather_keyboard) {
            lv_obj_set_size(settings_weather_keyboard, 256, 46);
            lv_obj_align(settings_weather_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
        }
        if (settings_clock_keyboard) {
            lv_obj_set_size(settings_clock_keyboard, 256, 46);
            lv_obj_align(settings_clock_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
        }
        lv_obj_scroll_to_y(settings_menu_card, 0, LV_ANIM_OFF);
    }
#endif
 show_overlay(app::ui_contract::OverlayId::SettingsMenu);
    if (menu == SettingsMenuId::Diagnostics) refresh_diagnostics(true);
}

void settings_tile_cb(lv_event_t* event) {
    const auto menu = static_cast<SettingsMenuId>(
        reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)));
    open_settings_menu(menu);
}

void set_settings_status(app::TextId id) {
    if (!settings_status_label) return;
    set_translated_label(settings_status_label, id);
    lv_obj_set_hidden(settings_status_label, id == app::TextId::SettingsInstant);
}

void select_settings_page(unsigned page) {
    settings_page = page;
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_set_hidden(settings_pages[i], i != page);
        lv_obj_set_style_bg_opa(settings_dots[i], i == page ? LV_OPA_COVER : LV_OPA_40, 0);
    }
}

void settings_dot_cb(lv_event_t* event) {
    select_settings_page(static_cast<unsigned>(
        reinterpret_cast<uintptr_t>(lv_event_get_user_data(event))));
}

void settings_swipe_cb(lv_event_t*) {
    lv_indev_t* indev = lv_indev_active();
    if (!indev) return;
    const lv_dir_t dir = lv_indev_get_gesture_dir(indev);
    if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) return;
    lv_indev_wait_release(indev);
    const unsigned page = dir == LV_DIR_LEFT ? 1 : 0;
    if (page != settings_page) {
        select_settings_page(page);
        lv_obj_t* first_cell = lv_obj_get_child(settings_pages[page], 0);
        lv_group_focus_obj(lv_obj_get_child(first_cell, 0));
    }
}

void make_settings_tile(lv_obj_t* grid, const char* symbol, app::TextId title,
                        SettingsMenuId menu, uint32_t color) {
    constexpr int height = kSmallLandscape ? 48 : (kCompactLandscape ? 58 : 68);
    constexpr int width = height + (kSmallLandscape ? 12 : 16);
    // Keep three equally spaced columns, with separate icon and caption hit targets.
    lv_obj_t* cell = lv_obj_create(grid);
    lv_obj_remove_style_all(cell);
    lv_obj_set_size(cell, lv_pct(32), LV_SIZE_CONTENT);
    lv_obj_set_style_pad_row(cell, 2, 0);
    lv_obj_set_flex_flow(cell, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(cell, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_clickable(cell, false);
    lv_obj_set_scrollable(cell, false);

    constexpr int focus_margin = 2;
    lv_obj_t* button = lv_button_create(cell);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, width + 2 * focus_margin, height + 2 * focus_margin);
    lv_obj_set_style_radius(button, height / 4 + focus_margin, 0);
    lv_obj_set_scrollable(button, false);

    lv_obj_t* badge = lv_obj_create(button);
    lv_obj_remove_style_all(badge);
    lv_obj_set_size(badge, width, height);
    lv_obj_center(badge);
    lv_obj_set_style_radius(badge, height / 4, 0);
    lv_obj_set_style_bg_color(badge, lv_color_hex(panel_ui_color(color)), 0);
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
    settings_badges[static_cast<size_t>(menu)] = {badge, color};
#endif
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(badge, false);
    lv_obj_set_clickable(badge, false);
    lv_obj_t* icon = lv_label_create(badge);
    lv_label_set_text_static(icon, symbol);
    lv_obj_set_style_text_font(icon, &fusionbeat_settings_32, 0);
    themed_text(icon, ColorRole::OnPrimary);
    lv_obj_center(icon);

    lv_obj_t* caption = make_translated_label(cell, title, ColorRole::Text);
    lv_obj_set_clickable(caption, true);
    if constexpr (kSmallLandscape)
        lv_obj_set_style_text_font(caption, &fusionbeat_font_latin_12, 0);
    void* menu_id = reinterpret_cast<void*>(static_cast<uintptr_t>(menu));
    lv_obj_add_event_cb(caption, settings_tile_cb, LV_EVENT_CLICKED, menu_id);
    lv_obj_add_event_cb(button, settings_tile_cb, LV_EVENT_CLICKED, menu_id);
    if (menu == SettingsMenuId::Equalizer)
        bind_control(app::ui_contract::ControlId::OpenEqualizer, button);
    add_focus(settings_focus_group, button);
}

void build_settings_screen() {
    lv_obj_t* card = create_page_shell(app::ui_contract::PageId::Settings,
                                       app::TextId::SettingsHeader, settings_overlay);
    lv_obj_set_style_pad_all(card, 4, 0);
    lv_obj_set_style_pad_row(card, 0, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(card, false);
    lv_obj_set_gesture_bubble(card, false);
    lv_obj_add_event_cb(card, settings_swipe_cb, LV_EVENT_GESTURE, nullptr);

    for (auto& grid : settings_pages) {
        grid = lv_obj_create(card);
        lv_obj_remove_style_all(grid);
        lv_obj_set_width(grid, lv_pct(100));
        lv_obj_set_flex_grow(grid, 1);
        lv_obj_set_style_pad_row(grid, kSmallLandscape ? 4 : 8, 0);
        lv_obj_set_flex_flow(grid, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_flex_align(grid, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(grid, false);
    }
    using app::TextId;
    make_settings_tile(settings_pages[0], ui::icon::desktop_windows, TextId::TileDisplay,
                       SettingsMenuId::Display, 0x2373C8);
    make_settings_tile(settings_pages[0], ui::icon::alarm, TextId::AlarmSettingsLabel,
                       SettingsMenuId::Alarm, 0xD54256);
    make_settings_tile(settings_pages[0], ui::icon::tune, TextId::TileEqualizer,
                       SettingsMenuId::Equalizer, 0x7547CA);
    make_settings_tile(settings_pages[0], ui::icon::settings_bluetooth, TextId::BluetoothSourceLabel,
                       SettingsMenuId::Bluetooth, 0x176ABA);
    make_settings_tile(settings_pages[0], ui::icon::library_music, TextId::DlnaSettingsLabel,
                       SettingsMenuId::Dlna, 0x128378);
    make_settings_tile(settings_pages[0], ui::icon::lightstrip, TextId::TileLedStrip,
                       SettingsMenuId::LedStrip, 0xBE6220);
    make_settings_tile(settings_pages[1], ui::icon::language, TextId::LanguageLabel,
                       SettingsMenuId::Language, 0x7652AF);
    make_settings_tile(settings_pages[1], ui::icon::network_manage, TextId::NetworkSettingsLabel,
                       SettingsMenuId::Network, 0x167D99);
    make_settings_tile(settings_pages[1], ui::icon::globe_location_pin, TextId::ClockTimeZoneLabel,
                       SettingsMenuId::Clock, 0x346BA8);
    make_settings_tile(settings_pages[1], ui::icon::partly_cloudy_day, TextId::WeatherSettingsLabel,
                       SettingsMenuId::Weather, 0xA46C15);
    make_settings_tile(settings_pages[1], ui::icon::dashboard_customize, TextId::TileOther,
                       SettingsMenuId::Future, 0x287E65);
    make_settings_tile(settings_pages[1], ui::icon::info, TextId::DiagnosticsLabel,
                       SettingsMenuId::Diagnostics, 0x536B8C);

    settings_status_label = make_translated_label(card, TextId::SettingsSaveFailed, ColorRole::Text);
    lv_obj_set_align(settings_status_label, LV_ALIGN_CENTER);
    lv_obj_set_hidden(settings_status_label, true);

    lv_obj_t* footer = lv_obj_create(card);
    lv_obj_remove_style_all(footer);
    lv_obj_set_size(footer, lv_pct(100), 24);
    lv_obj_set_scrollable(footer, false);
    for (unsigned i = 0; i < 2; ++i) {
        lv_obj_t* target = lv_button_create(footer);
        lv_obj_remove_style_all(target);
        lv_obj_set_size(target, 32, 24);
        lv_obj_set_style_radius(target, 8, 0);
        lv_obj_align(target, LV_ALIGN_CENTER, i == 0 ? -16 : 16, 0);
        lv_obj_add_event_cb(target, settings_dot_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(i)));
        lv_obj_t* dot = lv_obj_create(target);
        lv_obj_remove_style_all(dot);
        lv_obj_set_size(dot, 9, 9);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        themed_background(dot, ColorRole::Text);
        lv_obj_set_clickable(dot, false);
        lv_obj_set_scrollable(dot, false);
        lv_obj_center(dot);
        settings_dots[i] = dot;
        add_focus(settings_focus_group, target);
    }
    select_settings_page(0);
}

void add_skeleton_message(lv_obj_t* content, app::TextId message) {
    lv_obj_t* label = make_translated_label(content, message, ColorRole::Muted);
    lv_obj_set_width(label, lv_pct(90));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 14);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
}

void build_playlist_screen() {
    using app::ui_contract::PageId;
    lv_obj_t* root = nullptr;
    lv_obj_t* content = create_page_shell(
        PageId::Playlist, app::TextId::PlaylistHeader, root, lv_screen_active());
    // Keep the retained page behind Player until navigation brings it to the
    // foreground in one operation. Its list model survives every page switch.
    lv_obj_move_to_index(root, 0);
    lv_obj_set_style_pad_all(content, 8, 0);
    lv_obj_set_style_pad_row(content, 3, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(content, false);

    lv_obj_t* tabs = lv_obj_create(content);
    lv_obj_set_size(tabs, lv_pct(100), 30);
    lv_obj_set_style_bg_opa(tabs, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tabs, 0, 0);
    lv_obj_set_style_pad_all(tabs, 0, 0);
    lv_obj_set_style_pad_column(tabs, 6, 0);
    lv_obj_set_flex_flow(tabs, LV_FLEX_FLOW_ROW);
    lv_obj_set_scrollable(tabs, false);
    lv_group_t* group = page_focus_groups[app::ui_contract::index(PageId::Playlist)];
    playlist_all_tab = lv_button_create(tabs);
    lv_obj_set_height(playlist_all_tab, 30);
    lv_obj_set_flex_grow(playlist_all_tab, 1);
    themed_background(playlist_all_tab, ColorRole::Primary);
    themed_background(playlist_all_tab, ColorRole::Active, LV_STATE_CHECKED);
    lv_obj_set_style_radius(playlist_all_tab, 6, 0);
    skin_adapter.bindAction(playlist_all_tab,
                            app::ui_contract::ActionId::OpenPlaylist);
    playlist_all_tab_label = make_translated_label(
        playlist_all_tab, app::TextId::PlaylistTab, ColorRole::OnPrimary);
    lv_obj_center(playlist_all_tab_label);
    bind_control(app::ui_contract::ControlId::OpenPlaylist, playlist_all_tab);
    add_focus(group, playlist_all_tab);

    playlist_favorites_tab = lv_button_create(tabs);
    lv_obj_set_height(playlist_favorites_tab, 30);
    lv_obj_set_flex_grow(playlist_favorites_tab, 1);
    themed_background(playlist_favorites_tab, ColorRole::Primary);
    themed_background(playlist_favorites_tab, ColorRole::Active, LV_STATE_CHECKED);
    lv_obj_set_style_radius(playlist_favorites_tab, 6, 0);
    skin_adapter.bindAction(playlist_favorites_tab,
                            app::ui_contract::ActionId::OpenFavorites);
    playlist_favorites_tab_label = make_translated_label(
        playlist_favorites_tab, app::TextId::FavoritesTab,
        ColorRole::OnPrimary);
    lv_obj_center(playlist_favorites_tab_label);
    bind_control(app::ui_contract::ControlId::OpenFavorites, playlist_favorites_tab);
    add_focus(group, playlist_favorites_tab);

    playlist_status_label = make_translated_label(
        content, app::TextId::PlaylistLoading, ColorRole::Muted);
    lv_obj_set_size(playlist_status_label, lv_pct(100), 16);
    lv_label_set_long_mode(playlist_status_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(playlist_status_label,
                               &fusionbeat_font_latin_12, 0);
    lv_obj_set_style_text_align(playlist_status_label, LV_TEXT_ALIGN_CENTER, 0);

    playlist_list = lv_obj_create(content);
    lv_obj_set_width(playlist_list, lv_pct(100));
    lv_obj_set_flex_grow(playlist_list, 1);
    lv_obj_set_style_bg_opa(playlist_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(playlist_list, 0, 0);
    lv_obj_set_style_pad_all(playlist_list, 0, 0);
    lv_obj_set_scroll_dir(playlist_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(playlist_list, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_add_event_cb(playlist_list, playlist_scroll_cb, LV_EVENT_SCROLL,
                        nullptr);
    lv_obj_add_event_cb(playlist_list, playlist_draw_cb, LV_EVENT_DRAW_MAIN,
                        nullptr);
    lv_obj_add_event_cb(playlist_list, playlist_click_cb, LV_EVENT_CLICKED,
                        nullptr);
    lv_obj_set_clickable(playlist_list, true);
    lv_obj_set_scroll_on_focus(playlist_list, false);

    // This one invisible child supplies only the scroll range.  Rows are drawn
    // directly by playlist_draw_cb from the immutable PSRAM name snapshot, so
    // the LVGL object count and draw cost stay constant for any playlist size.
    playlist_scroll_spacer = lv_obj_create(playlist_list);
    lv_obj_remove_style_all(playlist_scroll_spacer);
    lv_obj_set_size(playlist_scroll_spacer, lv_pct(100), 1);
    lv_obj_set_clickable(playlist_scroll_spacer, false);

    playlist_favorites_placeholder = make_translated_label(
        content, app::TextId::FavoritesSkeleton, ColorRole::Muted);
    lv_obj_set_width(playlist_favorites_placeholder, lv_pct(90));
    lv_label_set_long_mode(playlist_favorites_placeholder, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(playlist_favorites_placeholder,
                                LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_hidden(playlist_favorites_placeholder, true);
    select_playlist_tab(false);
}

void build_weather_screen() {
    using app::ui_contract::PageId;
    lv_obj_t* root = nullptr;
    lv_obj_t* content = create_page_shell(
        PageId::Weather, app::TextId::WeatherHeader, root);
    lv_obj_set_style_pad_all(content, kSmallLandscape ? 2 : 7, 0);
    lv_obj_set_scrollable(content, false);
    lv_group_t* group = page_focus_groups[app::ui_contract::index(PageId::Weather)];

    if constexpr (kSmallLandscape) {
        weather_status_label = make_translated_label(
            content, app::TextId::WeatherConfigure, ColorRole::Muted);
        lv_obj_set_size(weather_status_label, 286, 64);
        lv_obj_align(weather_status_label, LV_ALIGN_CENTER, 0, -24);
        lv_label_set_long_mode(weather_status_label, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(weather_status_label,
                                    LV_TEXT_ALIGN_CENTER, 0);
        bind_value(app::ui_contract::ValueId::WeatherStatus,
                   weather_status_label);

        weather_configure_button = lv_button_create(content);
        lv_obj_set_size(weather_configure_button, 108, 32);
        lv_obj_align(weather_configure_button, LV_ALIGN_CENTER, 0, 34);
        themed_background(weather_configure_button, ColorRole::Primary);
        lv_obj_set_style_border_width(weather_configure_button, 0, 0);
        lv_obj_set_style_radius(weather_configure_button, 7, 0);
        lv_obj_add_event_cb(weather_configure_button, weather_configure_cb,
                            LV_EVENT_CLICKED, nullptr);
        add_focus(group, weather_configure_button);
        lv_obj_t* configure_label = make_translated_label(
            weather_configure_button, app::TextId::SettingsButton,
            ColorRole::OnPrimary);
        lv_obj_set_width(configure_label, 96);
        lv_obj_set_style_text_font(configure_label,
                                   &fusionbeat_font_latin_12, 0);
        lv_label_set_long_mode(configure_label, LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(configure_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(configure_label);

        weather_data_container = lv_obj_create(content);
        lv_obj_set_size(weather_data_container, lv_pct(100), lv_pct(100));
        lv_obj_set_pos(weather_data_container, 0, 0);
        lv_obj_set_style_bg_opa(weather_data_container, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(weather_data_container, 0, 0);
        lv_obj_set_style_pad_all(weather_data_container, 0, 0);
        lv_obj_set_scrollable(weather_data_container, false);

        lv_obj_t* current = lv_obj_create(weather_data_container);
        lv_obj_set_size(current, 308, 92);
        lv_obj_set_pos(current, 0, 0);
        themed_background(current, ColorRole::Background);
        lv_obj_set_style_border_width(current, 0, 0);
        lv_obj_set_style_radius(current, 6, 0);
        lv_obj_set_style_pad_all(current, 4, 0);
        lv_obj_set_scrollable(current, false);

        weather_location_label = make_label(current, "--", ColorRole::Accent);
        lv_obj_set_size(weather_location_label, 164, 18);
        lv_obj_set_style_text_font(weather_location_label,
                                   &fusionbeat_font_latin_12, 0);
        lv_label_set_long_mode(weather_location_label, LV_LABEL_LONG_DOT);
        bind_value(app::ui_contract::ValueId::WeatherLocation,
                   weather_location_label);

        lv_obj_t* refresh = make_icon_button(
            current, LV_SYMBOL_REFRESH, 30, 26,
            app::ui_contract::ControlId::RefreshWeather,
            app::ui_contract::ActionId::RefreshWeather, group);
        lv_obj_align(refresh, LV_ALIGN_TOP_RIGHT, 0, -2);

        weather_updated_label = make_label(current, "--", ColorRole::Muted);
        lv_obj_set_size(weather_updated_label, 90, 18);
        lv_obj_set_pos(weather_updated_label, 171, 0);
        lv_obj_set_style_text_font(weather_updated_label,
                                   &fusionbeat_font_latin_12, 0);
        lv_obj_set_style_text_align(weather_updated_label,
                                    LV_TEXT_ALIGN_RIGHT, 0);

        weather_current_icon_label = lv_image_create(current);
        lv_image_set_src(weather_current_icon_label, ui::weatherIconForCode(0));
        lv_image_set_scale(weather_current_icon_label, 184);
        lv_obj_set_size(weather_current_icon_label, 46, 58);
        lv_obj_set_pos(weather_current_icon_label, 0, 23);
        lv_image_set_inner_align(weather_current_icon_label,
                                 LV_IMAGE_ALIGN_CENTER);
        bind_value(app::ui_contract::ValueId::WeatherCurrentIcon,
                   weather_current_icon_label);

        weather_current_temperature_label = make_label(
            current, "--.-", ColorRole::Text);
        lv_obj_set_style_text_font(weather_current_temperature_label,
                                   &fusionbeat_font_latin_14, 0);
        lv_obj_set_size(weather_current_temperature_label, 67, 20);
        lv_obj_set_pos(weather_current_temperature_label, 50, 20);
        bind_value(app::ui_contract::ValueId::WeatherCurrentTemperature,
                   weather_current_temperature_label);

        weather_current_condition_label = make_translated_label(
            current, app::TextId::WeatherConditionUnknown, ColorRole::Text);
        lv_obj_set_style_text_font(weather_current_condition_label,
                                   &fusionbeat_font_latin_12, 0);
        lv_obj_set_size(weather_current_condition_label, 176, 18);
        lv_obj_set_pos(weather_current_condition_label, 119, 21);
        lv_label_set_long_mode(weather_current_condition_label,
                               LV_LABEL_LONG_DOT);
        bind_value(app::ui_contract::ValueId::WeatherCurrentCondition,
                   weather_current_condition_label);

        weather_current_feels_label = make_label(current, "--", ColorRole::Muted);
        weather_current_humidity_label = make_label(current, "--", ColorRole::Muted);
        weather_current_wind_label = make_label(current, "--", ColorRole::Muted);
        weather_current_pressure_label = make_label(current, "--", ColorRole::Muted);
        const struct {
            lv_obj_t* object;
            int x;
            int y;
            int width;
            app::ui_contract::ValueId value;
        } details[] = {
            {weather_current_feels_label, 50, 39, 122,
             app::ui_contract::ValueId::WeatherCurrentFeelsLike},
            {weather_current_humidity_label, 174, 39, 122,
             app::ui_contract::ValueId::WeatherCurrentHumidity},
            {weather_current_wind_label, 50, 56, 122,
             app::ui_contract::ValueId::WeatherCurrentWind},
            {weather_current_pressure_label, 174, 56, 122,
             app::ui_contract::ValueId::WeatherCurrentPressure},
        };
        for (const auto& detail : details) {
            lv_obj_set_style_text_font(detail.object,
                                       &fusionbeat_font_latin_12, 0);
            lv_obj_set_size(detail.object, detail.width, 17);
            lv_obj_set_pos(detail.object, detail.x, detail.y);
            lv_label_set_long_mode(detail.object, LV_LABEL_LONG_SCROLL_CIRCULAR);
            bind_value(detail.value, detail.object);
        }

        weather_current_date_label = make_label(current, "--", ColorRole::Accent);
        lv_obj_set_style_text_font(weather_current_date_label,
                                   &fusionbeat_font_latin_12, 0);
        lv_obj_set_size(weather_current_date_label, 246, 17);
        lv_obj_set_pos(weather_current_date_label, 50, 73);
        lv_anim_init(&weather_date_scroll_animation);
        lv_anim_set_delay(&weather_date_scroll_animation,
                          kMetadataScrollPauseMs);
        lv_anim_set_repeat_count(&weather_date_scroll_animation,
                                 LV_ANIM_REPEAT_INFINITE);
        lv_anim_set_repeat_delay(&weather_date_scroll_animation,
                                 kMetadataScrollPauseMs);
        lv_obj_set_style_anim(weather_current_date_label,
                              &weather_date_scroll_animation, 0);
        lv_label_set_long_mode(weather_current_date_label,
                               LV_LABEL_LONG_SCROLL_CIRCULAR);
        bind_value(app::ui_contract::ValueId::WeatherCurrentDate,
                   weather_current_date_label);

        lv_obj_t* current_separator = lv_obj_create(weather_data_container);
        lv_obj_remove_style_all(current_separator);
        lv_obj_set_size(current_separator, 308, 1);
        lv_obj_set_pos(current_separator, 0, 94);
        themed_background(current_separator, ColorRole::Muted);
        lv_obj_set_style_bg_opa(current_separator, LV_OPA_40, 0);

        constexpr int kForecastPitch = 77;
        for (size_t index = 1; index < 4; ++index) {
            lv_obj_t* separator = lv_obj_create(weather_data_container);
            lv_obj_remove_style_all(separator);
            lv_obj_set_size(separator, 1, 99);
            lv_obj_set_pos(separator,
                           static_cast<int32_t>(index * kForecastPitch - 2),
                           98);
            themed_background(separator, ColorRole::Muted);
            lv_obj_set_style_bg_opa(separator, LV_OPA_40, 0);
        }

        for (size_t index = 0; index < 4; ++index) {
            lv_obj_t* day = lv_obj_create(weather_data_container);
            lv_obj_set_size(day, 73, 101);
            lv_obj_set_pos(day,
                           static_cast<int32_t>(index * kForecastPitch), 97);
            themed_background(day, ColorRole::Background);
            lv_obj_set_style_border_width(day, 0, 0);
            lv_obj_set_style_radius(day, 5, 0);
            lv_obj_set_style_pad_all(day, 2, 0);
            lv_obj_set_scrollable(day, false);

            weather_forecast_date_labels[index] = make_label(
                day, "--", ColorRole::Accent);
            lv_obj_set_style_text_font(weather_forecast_date_labels[index],
                                       &fusionbeat_font_latin_12, 0);
            lv_obj_set_size(weather_forecast_date_labels[index], 68, 17);
            lv_obj_set_style_text_align(weather_forecast_date_labels[index],
                                        LV_TEXT_ALIGN_CENTER, 0);
            bind_value(app::ui_contract::ValueId::WeatherForecastDate,
                       weather_forecast_date_labels[index]);

            weather_forecast_icon_labels[index] = lv_image_create(day);
            lv_image_set_src(weather_forecast_icon_labels[index],
                             ui::weatherIconForCode(0));
            lv_image_set_scale(weather_forecast_icon_labels[index], 128);
            lv_obj_set_size(weather_forecast_icon_labels[index], 68, 34);
            lv_obj_set_pos(weather_forecast_icon_labels[index], 0, 17);
            lv_image_set_inner_align(weather_forecast_icon_labels[index],
                                     LV_IMAGE_ALIGN_CENTER);
            bind_value(app::ui_contract::ValueId::WeatherForecastIcon,
                       weather_forecast_icon_labels[index]);

            weather_forecast_temperature_labels[index] = make_label(
                day, "-- / --", ColorRole::Text);
            lv_obj_set_style_text_font(
                weather_forecast_temperature_labels[index],
                &fusionbeat_font_latin_12, 0);
            lv_obj_set_size(weather_forecast_temperature_labels[index], 68, 31);
            lv_obj_set_pos(weather_forecast_temperature_labels[index], 0, 52);
            lv_obj_set_style_text_align(
                weather_forecast_temperature_labels[index],
                LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(weather_forecast_temperature_labels[index],
                                   LV_LABEL_LONG_WRAP);
            bind_value(app::ui_contract::ValueId::WeatherForecastTemperature,
                       weather_forecast_temperature_labels[index]);

            weather_forecast_humidity_labels[index] = make_label(
                day, "--%", ColorRole::Muted);
            lv_obj_set_style_text_font(weather_forecast_humidity_labels[index],
                                       &fusionbeat_font_latin_12, 0);
            lv_obj_set_size(weather_forecast_humidity_labels[index], 68, 17);
            lv_obj_set_pos(weather_forecast_humidity_labels[index], 0, 82);
            lv_obj_set_style_text_align(weather_forecast_humidity_labels[index],
                                        LV_TEXT_ALIGN_CENTER, 0);
            bind_value(app::ui_contract::ValueId::WeatherForecastHumidity,
                       weather_forecast_humidity_labels[index]);
        }
        lv_obj_set_hidden(weather_data_container, true);
        render_weather();
        return;
    }

    weather_status_label = make_translated_label(
        content, app::TextId::WeatherConfigure, ColorRole::Muted);
    lv_obj_set_size(weather_status_label, 400, 70);
    lv_obj_align(weather_status_label, LV_ALIGN_CENTER, 0, -28);
    lv_label_set_long_mode(weather_status_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(weather_status_label, LV_TEXT_ALIGN_CENTER, 0);
    bind_value(app::ui_contract::ValueId::WeatherStatus, weather_status_label);

    weather_configure_button = lv_button_create(content);
    lv_obj_set_size(weather_configure_button, 140, 38);
    lv_obj_align(weather_configure_button, LV_ALIGN_CENTER, 0, 38);
    themed_background(weather_configure_button, ColorRole::Primary);
    lv_obj_set_style_border_width(weather_configure_button, 0, 0);
    lv_obj_set_style_radius(weather_configure_button, 8, 0);
    lv_obj_add_event_cb(weather_configure_button, weather_configure_cb,
                        LV_EVENT_CLICKED, nullptr);
    add_focus(group, weather_configure_button);
    lv_obj_t* configure_label = make_translated_label(
        weather_configure_button, app::TextId::SettingsButton,
        ColorRole::OnPrimary);
    lv_obj_set_width(configure_label, 124);
    lv_label_set_long_mode(configure_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(configure_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(configure_label);

    weather_data_container = lv_obj_create(content);
    lv_obj_set_size(weather_data_container, lv_pct(100), lv_pct(100));
    lv_obj_set_pos(weather_data_container, 0, 0);
    lv_obj_set_style_bg_opa(weather_data_container, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(weather_data_container, 0, 0);
    lv_obj_set_style_pad_all(weather_data_container, 0, 0);
    lv_obj_set_scrollable(weather_data_container, false);

    lv_obj_t* current = lv_obj_create(weather_data_container);
    lv_obj_set_size(current, 440, kCompactLandscape ? 108 : 121);
    lv_obj_set_pos(current, 0, 0);
    themed_background(current, ColorRole::Background);
    lv_obj_set_style_border_width(current, 0, 0);
    lv_obj_set_style_radius(current, 8, 0);
    lv_obj_set_style_pad_all(current, 7, 0);
    lv_obj_set_scrollable(current, false);

    weather_location_label = make_label(current, "--", ColorRole::Accent);
    lv_obj_set_size(weather_location_label, 232, 21);
    lv_label_set_long_mode(weather_location_label, LV_LABEL_LONG_DOT);
    bind_value(app::ui_contract::ValueId::WeatherLocation,
               weather_location_label);

    lv_obj_t* refresh = make_icon_button(
        current, LV_SYMBOL_REFRESH, 38, 30,
        app::ui_contract::ControlId::RefreshWeather,
        app::ui_contract::ActionId::RefreshWeather, group);
    lv_obj_align(refresh, LV_ALIGN_TOP_RIGHT, 0, -3);

    weather_current_icon_label = lv_image_create(current);
    lv_image_set_src(weather_current_icon_label, ui::weatherIconForCode(0));
    lv_image_set_scale(weather_current_icon_label,
                       kCompactLandscape ? 232 : LV_SCALE_NONE);
    lv_obj_set_size(weather_current_icon_label,
                    kCompactLandscape ? 58 : 64,
                    kCompactLandscape ? 58 : 64);
    lv_obj_set_pos(weather_current_icon_label, 4,
                   kCompactLandscape ? 27 : 34);
    lv_image_set_inner_align(weather_current_icon_label, LV_IMAGE_ALIGN_CENTER);
    bind_value(app::ui_contract::ValueId::WeatherCurrentIcon,
               weather_current_icon_label);

    weather_current_temperature_label = make_label(
        current, "--.-", ColorRole::Text);
    lv_obj_set_style_text_font(weather_current_temperature_label,
                               &fusionbeat_font_latin_14, 0);
    lv_obj_set_size(weather_current_temperature_label, 78, 23);
    lv_obj_set_pos(weather_current_temperature_label, 76,
                   kCompactLandscape ? 24 : 29);
    bind_value(app::ui_contract::ValueId::WeatherCurrentTemperature,
               weather_current_temperature_label);

    weather_current_condition_label = make_translated_label(
        current, app::TextId::WeatherConditionUnknown, ColorRole::Text);
    lv_obj_set_size(weather_current_condition_label, 185, 22);
    lv_obj_set_pos(weather_current_condition_label, 151,
                   kCompactLandscape ? 24 : 29);
    lv_label_set_long_mode(weather_current_condition_label, LV_LABEL_LONG_DOT);
    bind_value(app::ui_contract::ValueId::WeatherCurrentCondition,
               weather_current_condition_label);

    weather_current_feels_label = make_label(current, "--", ColorRole::Muted);
    lv_obj_set_style_text_font(weather_current_feels_label,
                               &fusionbeat_font_latin_12, 0);
    lv_obj_set_size(weather_current_feels_label, 148, 18);
    lv_obj_set_pos(weather_current_feels_label, 76,
                   kCompactLandscape ? 44 : 52);
    bind_value(app::ui_contract::ValueId::WeatherCurrentFeelsLike,
               weather_current_feels_label);

    weather_current_humidity_label = make_label(current, "--", ColorRole::Muted);
    lv_obj_set_style_text_font(weather_current_humidity_label,
                               &fusionbeat_font_latin_12, 0);
    lv_obj_set_size(weather_current_humidity_label, 154, 18);
    lv_obj_set_pos(weather_current_humidity_label, 226,
                   kCompactLandscape ? 44 : 52);
    bind_value(app::ui_contract::ValueId::WeatherCurrentHumidity,
               weather_current_humidity_label);

    weather_current_wind_label = make_label(current, "--", ColorRole::Muted);
    lv_obj_set_style_text_font(weather_current_wind_label,
                               &fusionbeat_font_latin_12, 0);
    lv_obj_set_size(weather_current_wind_label, 148, 18);
    lv_obj_set_pos(weather_current_wind_label, 76,
                   kCompactLandscape ? 62 : 73);
    bind_value(app::ui_contract::ValueId::WeatherCurrentWind,
               weather_current_wind_label);

    weather_current_pressure_label = make_label(current, "--", ColorRole::Muted);
    lv_obj_set_style_text_font(weather_current_pressure_label,
                               &fusionbeat_font_latin_12, 0);
    lv_obj_set_size(weather_current_pressure_label, 154, 18);
    lv_label_set_long_mode(weather_current_pressure_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    lv_obj_set_pos(weather_current_pressure_label, 226,
                   kCompactLandscape ? 62 : 73);
    bind_value(app::ui_contract::ValueId::WeatherCurrentPressure,
               weather_current_pressure_label);

    weather_current_date_label = make_label(current, "--", ColorRole::Accent);
    lv_obj_set_style_text_font(weather_current_date_label,
                               &fusionbeat_font_latin_12, 0);
    // Keep the date aligned with the detail rows, but let it use all remaining
    // space through the right edge of the refresh control.
    lv_obj_set_size(weather_current_date_label, 350, 18);
    lv_obj_set_pos(weather_current_date_label, 76,
                   kCompactLandscape ? 81 : 94);
    lv_obj_set_style_text_align(weather_current_date_label,
                                LV_TEXT_ALIGN_LEFT, 0);
    lv_anim_init(&weather_date_scroll_animation);
    lv_anim_set_delay(&weather_date_scroll_animation, kMetadataScrollPauseMs);
    lv_anim_set_repeat_count(&weather_date_scroll_animation,
                             LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_repeat_delay(&weather_date_scroll_animation,
                             kMetadataScrollPauseMs);
    lv_obj_set_style_anim(weather_current_date_label,
                          &weather_date_scroll_animation, 0);
    lv_label_set_long_mode(weather_current_date_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    bind_value(app::ui_contract::ValueId::WeatherCurrentDate,
               weather_current_date_label);

    weather_updated_label = make_label(current, "--", ColorRole::Muted);
    lv_obj_set_size(weather_updated_label, 144, 20);
    lv_obj_set_pos(weather_updated_label, 238, 2);
    lv_obj_set_style_text_align(weather_updated_label, LV_TEXT_ALIGN_RIGHT, 0);

    // Subtle guides restore structure without bringing back card backgrounds.
    lv_obj_t* current_separator = lv_obj_create(weather_data_container);
    lv_obj_remove_style_all(current_separator);
    lv_obj_set_size(current_separator, 440, 1);
    lv_obj_set_pos(current_separator, 0,
                   kCompactLandscape ? 111 : 124);
    themed_background(current_separator, ColorRole::Muted);
    lv_obj_set_style_bg_opa(current_separator, LV_OPA_40, 0);
    lv_obj_set_clickable(current_separator, false);

    for (size_t index = 1; index < 4; ++index) {
        lv_obj_t* separator = lv_obj_create(weather_data_container);
        lv_obj_remove_style_all(separator);
        lv_obj_set_size(separator, 1, kCompactLandscape ? 88 : 98);
        lv_obj_set_pos(separator,
                       static_cast<int32_t>(index * 112 - 4),
                       kCompactLandscape ? 116 : 132);
        themed_background(separator, ColorRole::Muted);
        lv_obj_set_style_bg_opa(separator, LV_OPA_40, 0);
        lv_obj_set_clickable(separator, false);
    }

    for (size_t index = 0; index < 4; ++index) {
        lv_obj_t* day = lv_obj_create(weather_data_container);
        lv_obj_set_size(day, 104, kCompactLandscape ? 92 : 106);
        lv_obj_set_pos(day, static_cast<int32_t>(index * 112),
                       kCompactLandscape ? 114 : 128);
        themed_background(day, ColorRole::Background);
        lv_obj_set_style_border_width(day, 0, 0);
        lv_obj_set_style_radius(day, 8, 0);
        lv_obj_set_style_pad_all(day, 4, 0);
        lv_obj_set_scrollable(day, false);

        weather_forecast_date_labels[index] = make_label(day, "--", ColorRole::Accent);
        lv_obj_set_size(weather_forecast_date_labels[index], 94, 18);
        lv_obj_set_style_text_align(weather_forecast_date_labels[index],
                                    LV_TEXT_ALIGN_CENTER, 0);
        bind_value(app::ui_contract::ValueId::WeatherForecastDate,
                   weather_forecast_date_labels[index]);
        weather_forecast_icon_labels[index] = lv_image_create(day);
        lv_image_set_src(weather_forecast_icon_labels[index],
                         ui::weatherIconForCode(0));
        lv_image_set_scale(weather_forecast_icon_labels[index],
                           kCompactLandscape ? 144 : 160);
        lv_obj_set_size(weather_forecast_icon_labels[index], 94,
                        kCompactLandscape ? 34 : 40);
        lv_obj_set_pos(weather_forecast_icon_labels[index], 0,
                       kCompactLandscape ? 17 : 20);
        lv_image_set_inner_align(weather_forecast_icon_labels[index],
                                 LV_IMAGE_ALIGN_CENTER);
        bind_value(app::ui_contract::ValueId::WeatherForecastIcon,
                   weather_forecast_icon_labels[index]);
        weather_forecast_temperature_labels[index] = make_label(
            day, "-- / --", ColorRole::Text);
        lv_obj_set_size(weather_forecast_temperature_labels[index], 94, 20);
        lv_obj_set_pos(weather_forecast_temperature_labels[index], 0,
                       kCompactLandscape ? 53 : 62);
        lv_obj_set_style_text_align(weather_forecast_temperature_labels[index],
                                    LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(weather_forecast_temperature_labels[index],
                               LV_LABEL_LONG_DOT);
        bind_value(app::ui_contract::ValueId::WeatherForecastTemperature,
                   weather_forecast_temperature_labels[index]);
        weather_forecast_humidity_labels[index] = make_label(
            day, "--%", ColorRole::Muted);
        lv_obj_set_size(weather_forecast_humidity_labels[index], 94, 18);
        lv_obj_set_pos(weather_forecast_humidity_labels[index], 0,
                       kCompactLandscape ? 72 : 84);
        lv_obj_set_style_text_align(weather_forecast_humidity_labels[index],
                                    LV_TEXT_ALIGN_CENTER, 0);
        bind_value(app::ui_contract::ValueId::WeatherForecastHumidity,
                   weather_forecast_humidity_labels[index]);
    }
    lv_obj_set_hidden(weather_data_container, true);
    render_weather();
}

constexpr uint16_t kAlarmFadeOptions[] = {0, 30, 60, 120, 300};
constexpr uint8_t kAlarmSnoozeOptions[] = {5, 10, 15, 30};
constexpr uint16_t kAlarmDurationOptions[] = {15, 30, 60, 90, 120};

template <typename T, size_t N>
uint32_t alarm_option_index(const T (&values)[N], T value) {
    for (size_t index = 0; index < N; ++index) {
        if (values[index] == value) return static_cast<uint32_t>(index);
    }
    return 0;
}

void refresh_alarm_source_options() {
    if (!alarm_source_dropdown) return;
    constexpr size_t kOptionsBytes = 24 * 1024;
    char* options = static_cast<char*>(heap_caps_malloc(
        kOptionsBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!options) return;
    size_t used = static_cast<size_t>(std::snprintf(
        options, kOptionsBytes, "%s", translated(app::TextId::AlarmLastUsedSource)));
    char name[96]{};
    const size_t count = web_playlist_names
        ? std::min<size_t>(web_playlist_names->count(), 255) : 0;
    for (size_t index = 0; index < count && used + 4 < kOptionsBytes; ++index) {
        if (!web_playlist_names->copyName(index, name, sizeof(name))) continue;
        const int written = std::snprintf(options + used, kOptionsBytes - used,
                                          "\n%u. %s",
                                          static_cast<unsigned>(index + 1), name);
        if (written < 0 || static_cast<size_t>(written) >= kOptionsBytes - used) break;
        used += static_cast<size_t>(written);
    }
    lv_dropdown_set_options(alarm_source_dropdown, options);
    heap_caps_free(options);
}

void refresh_alarm_editor() {
    if (!alarm_enabled_switch || selected_alarm_index >= app::kAlarmCount) return;
    const app::AlarmConfig& alarm = alarm_profiles[selected_alarm_index];
    for (size_t index = 0; index < app::kAlarmCount; ++index) {
        if (alarm_slot_buttons[index]) {
            if (index == selected_alarm_index)
                lv_obj_add_state(alarm_slot_buttons[index], LV_STATE_CHECKED);
            else
                lv_obj_remove_state(alarm_slot_buttons[index], LV_STATE_CHECKED);
        }
        if (alarm_slot_labels[index]) {
            char text[20];
            std::snprintf(text, sizeof(text), "%s%u  %02u:%02u",
                          alarm_profiles[index].enabled ? LV_SYMBOL_BELL " " : "",
                          static_cast<unsigned>(index + 1),
                          alarm_profiles[index].hour, alarm_profiles[index].minute);
            lv_label_set_text(alarm_slot_labels[index], text);
        }
    }
    if (alarm.enabled) lv_obj_add_state(alarm_enabled_switch, LV_STATE_CHECKED);
    else lv_obj_remove_state(alarm_enabled_switch, LV_STATE_CHECKED);
    lv_dropdown_set_selected(alarm_hour_dropdown, alarm.hour);
    lv_dropdown_set_selected(alarm_minute_dropdown, alarm.minute);
    for (size_t day = 0; day < 7; ++day) {
        if (alarm.days_mask & (1U << day))
            lv_obj_add_state(alarm_day_buttons[day], LV_STATE_CHECKED);
        else
            lv_obj_remove_state(alarm_day_buttons[day], LV_STATE_CHECKED);
    }
    refresh_alarm_source_options();
    uint32_t source = 0;
    if (alarm.media_mode == app::AlarmMediaMode::WebStation &&
        alarm.station_index != app::kAlarmCurrentStation &&
        web_playlist_names && alarm.station_index < web_playlist_names->count()) {
        source = static_cast<uint32_t>(alarm.station_index) + 1;
    }
    lv_dropdown_set_selected(alarm_source_dropdown, source);
    lv_slider_set_value(alarm_volume_slider, alarm.volume_percent, LV_ANIM_OFF);
    char value[12];
    std::snprintf(value, sizeof(value), "%u%%", alarm.volume_percent);
    lv_label_set_text(alarm_volume_value, value);
    lv_dropdown_set_selected(alarm_fade_dropdown,
        alarm_option_index(kAlarmFadeOptions, alarm.fade_seconds));
    lv_dropdown_set_selected(alarm_snooze_dropdown,
        alarm_option_index(kAlarmSnoozeOptions, alarm.snooze_minutes));
    lv_dropdown_set_selected(alarm_duration_dropdown,
        alarm_option_index(kAlarmDurationOptions, alarm.duration_minutes));
}

void refresh_alarm_language() {
    refresh_alarm_editor();
}

void alarm_slot_cb(lv_event_t* event) {
    const size_t index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event));
    if (index >= app::kAlarmCount) return;
    selected_alarm_index = static_cast<uint8_t>(index);
    refresh_alarm_editor();
}

void alarm_day_cb(lv_event_t* event) {
    // At least one weekday is required. If the user clears the last selected
    // day, immediately restore that button instead of saving an inert profile.
    bool any = false;
    for (lv_obj_t* button : alarm_day_buttons) {
        any = any || lv_obj_has_state(button, LV_STATE_CHECKED);
    }
    if (!any) lv_obj_add_state(lv_event_get_target_obj(event), LV_STATE_CHECKED);
}

void alarm_volume_cb(lv_event_t*) {
    if (!alarm_volume_slider || !alarm_volume_value) return;
    char value[12];
    std::snprintf(value, sizeof(value), "%ld%%",
                  static_cast<long>(lv_slider_get_value(alarm_volume_slider)));
    lv_label_set_text(alarm_volume_value, value);
}

void alarm_save_cb(lv_event_t*) {
    app::AlarmConfig alarm{};
    alarm.enabled = lv_obj_has_state(alarm_enabled_switch, LV_STATE_CHECKED);
    alarm.hour = static_cast<uint8_t>(lv_dropdown_get_selected(alarm_hour_dropdown));
    alarm.minute = static_cast<uint8_t>(lv_dropdown_get_selected(alarm_minute_dropdown));
    alarm.days_mask = 0;
    for (size_t day = 0; day < 7; ++day) {
        if (lv_obj_has_state(alarm_day_buttons[day], LV_STATE_CHECKED))
            alarm.days_mask |= static_cast<uint8_t>(1U << day);
    }
    const uint32_t source = lv_dropdown_get_selected(alarm_source_dropdown);
    alarm.media_mode = source == 0 ? app::AlarmMediaMode::LastUsed
                                   : app::AlarmMediaMode::WebStation;
    alarm.station_index = source == 0 ? app::kAlarmCurrentStation
                                      : static_cast<uint16_t>(source - 1);
    alarm.volume_percent = static_cast<uint8_t>(
        lv_slider_get_value(alarm_volume_slider));
    alarm.fade_seconds = kAlarmFadeOptions[std::min<size_t>(
        lv_dropdown_get_selected(alarm_fade_dropdown),
        std::size(kAlarmFadeOptions) - 1)];
    alarm.snooze_minutes = kAlarmSnoozeOptions[std::min<size_t>(
        lv_dropdown_get_selected(alarm_snooze_dropdown),
        std::size(kAlarmSnoozeOptions) - 1)];
    alarm.duration_minutes = kAlarmDurationOptions[std::min<size_t>(
        lv_dropdown_get_selected(alarm_duration_dropdown),
        std::size(kAlarmDurationOptions) - 1)];
    app::Command command{};
    command.kind = app::CommandKind::SetAlarm;
    command.alarm_index = selected_alarm_index;
    command.alarm = alarm;
    if (!app::post_command(command)) {
        set_translated_label(alarm_status_label, app::TextId::AlarmSaveFailed);
    }
}

lv_obj_t* make_alarm_field_label(lv_obj_t* parent, app::TextId text,
                                 int32_t x, int32_t y, int32_t width) {
    lv_obj_t* label = make_translated_label(parent, text, ColorRole::Muted);
    lv_obj_set_style_text_font(label, &fusionbeat_font_latin_12, 0);
    lv_obj_set_size(label, width, 20);
    lv_obj_set_pos(label, x, y);
    return label;
}

void build_alarm_screen() {
    using app::ui_contract::PageId;

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_obj_t* root = lv_obj_create(lv_layer_top());
    lv_obj_set_size(root, 256, 64);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_color(root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, 1, 0);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_hidden(root, true);
    bind_page(PageId::Alarm, root);
    lv_group_t* group = page_focus_groups[app::ui_contract::index(PageId::Alarm)];

    lv_obj_t* header = lv_obj_create(root);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, 254, 15);
    lv_obj_set_pos(header, 0, 0);
    lv_obj_t* back_btn = make_icon_button(header, LV_SYMBOL_LEFT, 22, 15,
        app::ui_contract::ControlId::Back, app::ui_contract::ActionId::Back, group);
    lv_obj_set_pos(back_btn, 0, 0);
    style_header_button(back_btn);
    lv_obj_t* heading = make_translated_label(header, app::TextId::AlarmHeader, ColorRole::Accent);
    lv_obj_set_size(heading, 180, 15);
    lv_obj_set_pos(heading, 24, 0);
    lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
    lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t* content = lv_obj_create(root);
    lv_obj_set_size(content, 254, 46);
    lv_obj_set_pos(content, 0, 16);
    lv_obj_set_style_bg_color(content, lv_color_black(), 0);
    lv_obj_set_style_border_width(content, 0, 0);
    lv_obj_set_style_pad_all(content, 1, 0);
    lv_obj_set_style_pad_row(content, 2, 0);
    lv_obj_set_flex_flow(content, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(content, LV_DIR_VER);

    for (size_t index = 0; index < app::kAlarmCount; ++index) {
        lv_obj_t* button = lv_button_create(content);
        lv_obj_set_size(button, 242, 14);
        lv_obj_set_style_bg_color(button, lv_color_black(), 0);
        lv_obj_set_style_bg_color(button, lv_color_white(), LV_STATE_CHECKED);
        lv_obj_set_style_border_color(button, lv_color_make(80, 80, 80), 0);
        lv_obj_set_style_border_width(button, 1, 0);
        lv_obj_add_event_cb(button, alarm_slot_cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(index));
        alarm_slot_buttons[index] = button;
        alarm_slot_labels[index] = make_label(button, "--:--", ColorRole::Text);
        lv_obj_set_style_text_color(alarm_slot_labels[index], lv_color_white(), 0);
        lv_obj_set_style_text_color(alarm_slot_labels[index], lv_color_black(), LV_STATE_CHECKED);
        lv_obj_set_style_text_font(alarm_slot_labels[index], &fusionbeat_font_latin_12, 0);
        lv_obj_center(alarm_slot_labels[index]);
        add_focus(group, button);
    }

    lv_obj_t* en_lbl = make_translated_label(content, app::TextId::AlarmEnabledLabel, ColorRole::Text);
    lv_obj_set_style_text_font(en_lbl, &fusionbeat_font_latin_12, 0);
    alarm_enabled_switch = lv_switch_create(content);
    lv_obj_set_size(alarm_enabled_switch, 30, 14);
    add_focus(group, alarm_enabled_switch);

    char hours[72]{};
    char minutes[180]{};
    size_t hu = 0, mu = 0;
    for (unsigned v = 0; v < 24; ++v) hu += static_cast<size_t>(std::snprintf(hours + hu, sizeof(hours) - hu, "%s%02u", v ? "\n" : "", v));
    for (unsigned v = 0; v < 60; ++v) mu += static_cast<size_t>(std::snprintf(minutes + mu, sizeof(minutes) - mu, "%s%02u", v ? "\n" : "", v));

    alarm_hour_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_hour_dropdown, 242, 16);
    lv_obj_set_style_pad_all(alarm_hour_dropdown, 1, 0);
    lv_obj_set_style_text_font(alarm_hour_dropdown, &fusionbeat_font_latin_12, LV_PART_MAIN);
    lv_dropdown_set_options(alarm_hour_dropdown, hours);
    add_focus(group, alarm_hour_dropdown);

    alarm_minute_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_minute_dropdown, 242, 16);
    lv_obj_set_style_pad_all(alarm_minute_dropdown, 1, 0);
    lv_obj_set_style_text_font(alarm_minute_dropdown, &fusionbeat_font_latin_12, LV_PART_MAIN);
    lv_dropdown_set_options(alarm_minute_dropdown, minutes);
    add_focus(group, alarm_minute_dropdown);

    constexpr app::TextId day_texts[7] = {
        app::TextId::AlarmWeekdayMonday, app::TextId::AlarmWeekdayTuesday,
        app::TextId::AlarmWeekdayWednesday, app::TextId::AlarmWeekdayThursday,
        app::TextId::AlarmWeekdayFriday, app::TextId::AlarmWeekdaySaturday,
        app::TextId::AlarmWeekdaySunday};
    for (size_t day = 0; day < 7; ++day) {
        lv_obj_t* button = lv_button_create(content);
        lv_obj_set_size(button, 242, 14);
        lv_obj_set_style_bg_color(button, lv_color_black(), 0);
        lv_obj_set_style_bg_color(button, lv_color_white(), LV_STATE_CHECKED);
        lv_obj_set_style_border_color(button, lv_color_make(80, 80, 80), 0);
        lv_obj_set_style_border_width(button, 1, 0);
        lv_obj_set_checkable(button, true);
        lv_obj_add_event_cb(button, alarm_day_cb, LV_EVENT_CLICKED, nullptr);
        lv_obj_t* dl = make_translated_label(button, day_texts[day], ColorRole::Text);
        lv_obj_set_style_text_font(dl, &fusionbeat_font_latin_12, 0);
        lv_obj_center(dl);
        alarm_day_buttons[day] = button;
        add_focus(group, button);
    }

    alarm_source_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_source_dropdown, 242, 16);
    lv_obj_set_style_pad_all(alarm_source_dropdown, 1, 0);
    lv_obj_set_style_text_font(alarm_source_dropdown, &fusionbeat_font_latin_12, LV_PART_MAIN);
    add_focus(group, alarm_source_dropdown);

    alarm_volume_value = make_label(content, "35%", ColorRole::Text);
    lv_obj_set_style_text_font(alarm_volume_value, &fusionbeat_font_latin_12, 0);
    alarm_volume_slider = lv_slider_create(content);
    lv_obj_set_size(alarm_volume_slider, 236, 8);
    lv_slider_set_range(alarm_volume_slider, 0, 100);
    lv_obj_add_event_cb(alarm_volume_slider, alarm_volume_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(group, alarm_volume_slider);

    alarm_fade_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_fade_dropdown, 242, 16);
    lv_obj_set_style_pad_all(alarm_fade_dropdown, 1, 0);
    lv_obj_set_style_text_font(alarm_fade_dropdown, &fusionbeat_font_latin_12, LV_PART_MAIN);
    lv_dropdown_set_options(alarm_fade_dropdown, "0 s\n30 s\n60 s\n120 s\n300 s");
    add_focus(group, alarm_fade_dropdown);

    alarm_snooze_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_snooze_dropdown, 242, 16);
    lv_obj_set_style_pad_all(alarm_snooze_dropdown, 1, 0);
    lv_obj_set_style_text_font(alarm_snooze_dropdown, &fusionbeat_font_latin_12, LV_PART_MAIN);
    lv_dropdown_set_options(alarm_snooze_dropdown, "5 min\n10 min\n15 min\n30 min");
    add_focus(group, alarm_snooze_dropdown);

    alarm_duration_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_duration_dropdown, 242, 16);
    lv_obj_set_style_pad_all(alarm_duration_dropdown, 1, 0);
    lv_obj_set_style_text_font(alarm_duration_dropdown, &fusionbeat_font_latin_12, LV_PART_MAIN);
    lv_dropdown_set_options(alarm_duration_dropdown, "15 min\n30 min\n60 min\n90 min\n120 min");
    add_focus(group, alarm_duration_dropdown);

    alarm_save_button = lv_button_create(content);
    lv_obj_set_size(alarm_save_button, 242, 16);
    themed_background(alarm_save_button, ColorRole::Primary);
    lv_obj_add_event_cb(alarm_save_button, alarm_save_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* save_lbl = make_translated_label(alarm_save_button, app::TextId::BluetoothAliasSave, ColorRole::OnPrimary);
    lv_obj_set_style_text_font(save_lbl, &fusionbeat_font_latin_12, 0);
    lv_obj_center(save_lbl);
    add_focus(group, alarm_save_button);

    alarm_status_label = make_label(content, "", ColorRole::Muted);
    lv_obj_set_style_text_font(alarm_status_label, &fusionbeat_font_latin_12, 0);
    refresh_alarm_editor();
    return;
#else
    lv_obj_t* root = nullptr;
    lv_obj_t* content = create_page_shell(PageId::Alarm, app::TextId::AlarmHeader,
                                          root, nullptr, true);


 lv_obj_set_style_pad_all(content, kSmallLandscape ? 2 :
                             (kCompactLandscape ? 4 : 6), 0);
    lv_obj_set_scrollable(content, false);
    lv_group_t* group = page_focus_groups[app::ui_contract::index(PageId::Alarm)];

    for (size_t index = 0; index < app::kAlarmCount; ++index) {
        lv_obj_t* button = lv_button_create(content);
        lv_obj_set_size(button, kSmallLandscape ? 72 : 104,
                        kSmallLandscape ? 24 :
                        (kCompactLandscape ? 26 : 32));
        lv_obj_set_pos(button, static_cast<int32_t>(index *
                       (kSmallLandscape ? 75 : 110)), 0);
        themed_background(button, ColorRole::Primary);
        themed_background(button, ColorRole::Active, LV_STATE_CHECKED);
        lv_obj_set_style_border_width(button, 0, 0);
        lv_obj_set_style_radius(button, 6, 0);
        lv_obj_add_event_cb(button, alarm_slot_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(index));
        alarm_slot_buttons[index] = button;
        alarm_slot_labels[index] = make_label(button, "--:--", ColorRole::OnPrimary);
        lv_obj_set_style_text_font(alarm_slot_labels[index], &fusionbeat_font_latin_12, 0);
        lv_obj_center(alarm_slot_labels[index]);
        add_focus(group, button);
    }

    make_alarm_field_label(content, app::TextId::AlarmEnabledLabel, 2,
                           kSmallLandscape ? 30 :
                           (kCompactLandscape ? 31 : 39),
                           kSmallLandscape ? 54 : 88);
    alarm_enabled_switch = lv_switch_create(content);
    lv_obj_set_size(alarm_enabled_switch,
                    kSmallLandscape ? 40 :
                    (kCompactLandscape ? 44 : 48),
                    kSmallLandscape ? 20 :
                    (kCompactLandscape ? 22 : 24));
    lv_obj_set_pos(alarm_enabled_switch, kSmallLandscape ? 58 : 92,
                   kSmallLandscape ? 27 :
                   (kCompactLandscape ? 27 : 36));
    themed_background(alarm_enabled_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));
    add_focus(group, alarm_enabled_switch);
    make_alarm_field_label(content, app::TextId::AlarmTimeLabel,
                           kSmallLandscape ? 106 : 158,
                           kSmallLandscape ? 30 :
                           (kCompactLandscape ? 31 : 39), 52);

    char hours[72]{};
    char minutes[180]{};
    size_t hour_used = 0, minute_used = 0;
    for (unsigned value = 0; value < 24; ++value) {
        hour_used += static_cast<size_t>(std::snprintf(
            hours + hour_used, sizeof(hours) - hour_used, "%s%02u",
            value ? "\n" : "", value));
    }
    for (unsigned value = 0; value < 60; ++value) {
        minute_used += static_cast<size_t>(std::snprintf(
            minutes + minute_used, sizeof(minutes) - minute_used, "%s%02u",
            value ? "\n" : "", value));
    }
    alarm_hour_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_hour_dropdown, kSmallLandscape ? 50 : 68,
                    kSmallLandscape ? 24 :
                    (kCompactLandscape ? 26 : 30));
    lv_obj_set_pos(alarm_hour_dropdown, kSmallLandscape ? 160 : 218,
                   kSmallLandscape ? 26 :
                   (kCompactLandscape ? 26 : 34));
    lv_dropdown_set_options(alarm_hour_dropdown, hours);
    add_focus(group, alarm_hour_dropdown);
    alarm_minute_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_minute_dropdown, kSmallLandscape ? 50 : 68,
                    kSmallLandscape ? 24 :
                    (kCompactLandscape ? 26 : 30));
    lv_obj_set_pos(alarm_minute_dropdown, kSmallLandscape ? 214 : 292,
                   kSmallLandscape ? 26 :
                   (kCompactLandscape ? 26 : 34));
    lv_dropdown_set_options(alarm_minute_dropdown, minutes);
    add_focus(group, alarm_minute_dropdown);

    make_alarm_field_label(content, app::TextId::AlarmDaysLabel, 2,
                           kSmallLandscape ? 58 :
                           (kCompactLandscape ? 58 : 72),
                           kSmallLandscape ? 38 : 58);
    constexpr app::TextId day_texts[] = {
        app::TextId::AlarmWeekdayMonday, app::TextId::AlarmWeekdayTuesday,
        app::TextId::AlarmWeekdayWednesday, app::TextId::AlarmWeekdayThursday,
        app::TextId::AlarmWeekdayFriday, app::TextId::AlarmWeekdaySaturday,
        app::TextId::AlarmWeekdaySunday};
    for (size_t day = 0; day < 7; ++day) {
        lv_obj_t* button = lv_button_create(content);
        lv_obj_set_size(button, kSmallLandscape ? 31 : 43,
                        kSmallLandscape ? 22 :
                        (kCompactLandscape ? 23 : 27));
        lv_obj_set_pos(button,
                       (kSmallLandscape ? 43 : 64) +
                           static_cast<int32_t>(day *
                           (kSmallLandscape ? 37 : 53)),
                       kSmallLandscape ? 54 :
                       (kCompactLandscape ? 54 : 67));
        themed_background(button, ColorRole::Primary);
        themed_background(button, ColorRole::Active, LV_STATE_CHECKED);
        lv_obj_set_style_border_width(button, 0, 0);
        lv_obj_set_style_radius(button, 5, 0);
        lv_obj_set_checkable(button, true);
        lv_obj_add_event_cb(button, alarm_day_cb, LV_EVENT_CLICKED, nullptr);
        lv_obj_t* day_label = make_translated_label(
            button, day_texts[day], ColorRole::OnPrimary);
        if constexpr (kSmallLandscape) {
            lv_obj_set_style_text_font(day_label, &fusionbeat_font_latin_12, 0);
        }
        lv_obj_center(day_label);
        alarm_day_buttons[day] = button;
        add_focus(group, button);
    }

    make_alarm_field_label(content, app::TextId::AlarmSourceLabel, 2,
                           kSmallLandscape ? 84 :
                           (kCompactLandscape ? 86 : 105),
                           kSmallLandscape ? 68 : 115);
    alarm_source_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_source_dropdown, kSmallLandscape ? 226 : 315,
                    kSmallLandscape ? 25 :
                    (kCompactLandscape ? 26 : 30));
    lv_obj_set_pos(alarm_source_dropdown, kSmallLandscape ? 72 : 124,
                   kSmallLandscape ? 79 :
                   (kCompactLandscape ? 80 : 99));
    add_focus(group, alarm_source_dropdown);

    make_alarm_field_label(content, app::TextId::AlarmVolumeLabel, 2,
                           kSmallLandscape ? 113 :
                           (kCompactLandscape ? 113 : 139),
                           kSmallLandscape ? 54 : 95);
    alarm_volume_slider = lv_slider_create(content);
    lv_obj_set_size(alarm_volume_slider, kSmallLandscape ? 190 : 250,
                    kSmallLandscape ? 8 :
                    (kCompactLandscape ? 10 : 16));
    lv_obj_set_pos(alarm_volume_slider, kSmallLandscape ? 58 : 104,
                   kSmallLandscape ? 119 :
                   (kCompactLandscape ? 118 : 139));
    lv_slider_set_range(alarm_volume_slider, 0, 100);
    lv_obj_set_ext_click_area(alarm_volume_slider, 6);
    lv_obj_add_event_cb(alarm_volume_slider, alarm_volume_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(group, alarm_volume_slider);
    alarm_volume_value = make_label(content, "35%", ColorRole::Text);
    lv_obj_set_size(alarm_volume_value, kSmallLandscape ? 42 : 64, 20);
    lv_obj_set_pos(alarm_volume_value, kSmallLandscape ? 255 : 365,
                   kSmallLandscape ? 111 :
                   (kCompactLandscape ? 109 : 134));
    lv_obj_set_style_text_align(alarm_volume_value, LV_TEXT_ALIGN_RIGHT, 0);

    make_alarm_field_label(content, app::TextId::AlarmFadeLabel, 2,
                           kSmallLandscape ? 139 :
                           (kCompactLandscape ? 142 : 169),
                           kSmallLandscape ? 52 : 102);
    alarm_fade_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_fade_dropdown, kSmallLandscape ? 62 : 82,
                    kSmallLandscape ? 24 :
                    (kCompactLandscape ? 26 : 29));
    lv_obj_set_pos(alarm_fade_dropdown, kSmallLandscape ? 56 : 108,
                   kSmallLandscape ? 135 :
                   (kCompactLandscape ? 136 : 163));
    lv_dropdown_set_options(alarm_fade_dropdown, "0 s\n30 s\n60 s\n120 s\n300 s");
    add_focus(group, alarm_fade_dropdown);
    make_alarm_field_label(content, app::TextId::AlarmSnoozeLabel,
                           kSmallLandscape ? 124 : 199,
                           kSmallLandscape ? 139 :
                           (kCompactLandscape ? 142 : 169),
                           kSmallLandscape ? 62 : 92);
    alarm_snooze_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_snooze_dropdown, kSmallLandscape ? 92 : 112,
                    kSmallLandscape ? 24 :
                    (kCompactLandscape ? 26 : 29));
    lv_obj_set_pos(alarm_snooze_dropdown, kSmallLandscape ? 188 : 298,
                   kSmallLandscape ? 135 :
                   (kCompactLandscape ? 136 : 163));
    lv_dropdown_set_options(alarm_snooze_dropdown, "5 min\n10 min\n15 min\n30 min");
    add_focus(group, alarm_snooze_dropdown);

    make_alarm_field_label(content, app::TextId::AlarmDurationLabel, 2,
                           kSmallLandscape ? 168 :
                           (kCompactLandscape ? 174 : 203),
                           kSmallLandscape ? 88 : 140);
    alarm_duration_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(alarm_duration_dropdown, kSmallLandscape ? 86 : 104,
                    kSmallLandscape ? 24 :
                    (kCompactLandscape ? 26 : 29));
    lv_obj_set_pos(alarm_duration_dropdown, kSmallLandscape ? 91 : 147,
                   kSmallLandscape ? 165 :
                   (kCompactLandscape ? 168 : 197));
    lv_dropdown_set_options(alarm_duration_dropdown,
                            "15 min\n30 min\n60 min\n90 min\n120 min");
    add_focus(group, alarm_duration_dropdown);
    alarm_save_button = lv_button_create(content);
    lv_obj_set_size(alarm_save_button, kSmallLandscape ? 90 : 104,
                    kSmallLandscape ? 25 :
                    (kCompactLandscape ? 28 : 31));
    lv_obj_set_pos(alarm_save_button, kSmallLandscape ? 208 : 335,
                   kSmallLandscape ? 164 :
                   (kCompactLandscape ? 167 : 196));
    themed_background(alarm_save_button, ColorRole::Primary);
    lv_obj_set_style_border_width(alarm_save_button, 0, 0);
    lv_obj_add_event_cb(alarm_save_button, alarm_save_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_center(make_translated_label(alarm_save_button,
                                        app::TextId::BluetoothAliasSave,
                                        ColorRole::OnPrimary));
    add_focus(group, alarm_save_button);

    alarm_status_label = make_label(content, "", ColorRole::Muted);
    lv_obj_set_style_text_font(alarm_status_label, &fusionbeat_font_latin_12, 0);
    lv_obj_set_size(alarm_status_label, kSmallLandscape ? 196 : 318,
                    kSmallLandscape ? 12 : 20);
    lv_obj_set_pos(alarm_status_label, 6,
                   kSmallLandscape ? 190 :
                   (kCompactLandscape ? 200 : 229));
    lv_label_set_long_mode(alarm_status_label, LV_LABEL_LONG_DOT);
    refresh_alarm_editor();
#endif
}

void build_skeleton_pages() {
    using app::ui_contract::PageId;
    lv_obj_t* root = nullptr;

#if !defined(FUSIONBEAT_DISPLAY_SSD1322)
    build_playlist_screen();
#endif

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    root = lv_obj_create(lv_layer_top());
    lv_obj_set_size(root, 256, 64);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_style_bg_color(root, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, 1, 0);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_hidden(root, true);
    bind_page(PageId::Equalizer, root);
    lv_group_t* eq_grp = page_focus_groups[app::ui_contract::index(PageId::Equalizer)];

    lv_obj_t* eq_hdr = lv_obj_create(root);
    lv_obj_remove_style_all(eq_hdr);
    lv_obj_set_size(eq_hdr, 254, 15);
    lv_obj_set_pos(eq_hdr, 0, 0);
    lv_obj_t* eq_back = make_icon_button(eq_hdr, LV_SYMBOL_LEFT, 22, 15,
        app::ui_contract::ControlId::Back, app::ui_contract::ActionId::Back, eq_grp);
    lv_obj_set_pos(eq_back, 0, 0);
    style_header_button(eq_back);
    lv_obj_t* eq_title = make_translated_label(eq_hdr, app::TextId::EqualizerHeader, ColorRole::Accent);
    lv_obj_set_size(eq_title, 200, 15);
    lv_obj_set_pos(eq_title, 26, 0);
    lv_obj_set_style_text_font(eq_title, &fusionbeat_font_latin_12, 0);
    lv_obj_set_style_text_align(eq_title, LV_TEXT_ALIGN_CENTER, 0);

  lv_obj_t* eq_list = lv_obj_create(root);
    lv_obj_set_size(eq_list, 254, 46);
    lv_obj_set_pos(eq_list, 0, 16);
    lv_obj_set_style_bg_color(eq_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(eq_list, 0, 0);
    lv_obj_set_style_pad_all(eq_list, 1, 0);
    lv_obj_set_style_pad_row(eq_list, 1, 0);
    lv_obj_set_flex_flow(eq_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(eq_list, LV_DIR_VER);

    equalizer_preset_dropdown = make_stable_dropdown(eq_list);
    lv_obj_set_size(equalizer_preset_dropdown, 244, 15);
    lv_obj_set_style_text_font(equalizer_preset_dropdown, &fusionbeat_font_latin_12, LV_PART_MAIN);
    lv_obj_set_style_pad_all(equalizer_preset_dropdown, 1, 0);
    lv_obj_add_event_cb(equalizer_preset_dropdown, equalizer_preset_changed_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    bind_control(app::ui_contract::ControlId::EqualizerPreset, equalizer_preset_dropdown);
    add_focus(eq_grp, equalizer_preset_dropdown);
    update_equalizer_preset_options();

    constexpr const char* kEqNames[5] = {"60Hz", "250Hz", "1kHz", "4kHz", "12kHz"};
    constexpr app::ui_contract::ControlId kEqCtrls[5] = {
        app::ui_contract::ControlId::Equalizer60Hz,
        app::ui_contract::ControlId::Equalizer250Hz,
        app::ui_contract::ControlId::Equalizer1kHz,
        app::ui_contract::ControlId::Equalizer4kHz,
        app::ui_contract::ControlId::Equalizer12kHz,
    };
    for (size_t b = 0; b < app::kEqualizerBandCount; ++b) {
        lv_obj_t* row = lv_obj_create(eq_list);
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, 244, 14);
        lv_obj_set_scrollable(row, false);

        lv_obj_t* nm = make_label(row, kEqNames[b], ColorRole::Text);
        lv_obj_set_size(nm, 44, 13);
        lv_obj_set_pos(nm, 0, 1);
        lv_obj_set_style_text_color(nm, lv_color_white(), 0);
        lv_obj_set_style_text_font(nm, &fusionbeat_font_latin_12, 0);

        equalizer_sliders[b] = lv_slider_create(row);
        lv_obj_set_size(equalizer_sliders[b], 136, 7);
        lv_obj_set_pos(equalizer_sliders[b], 46, 4);
        lv_slider_set_range(equalizer_sliders[b], -12, 12);
        lv_obj_add_event_cb(equalizer_sliders[b], equalizer_band_changed_cb, LV_EVENT_VALUE_CHANGED, reinterpret_cast<void*>(b));
        bind_control(kEqCtrls[b], equalizer_sliders[b]);
        add_focus(eq_grp, equalizer_sliders[b]);

        equalizer_value_labels[b] = make_label(row, "0 dB", ColorRole::Text);
        lv_obj_set_size(equalizer_value_labels[b], 54, 13);
        lv_obj_set_pos(equalizer_value_labels[b], 188, 1);
        lv_obj_set_style_text_color(equalizer_value_labels[b], lv_color_white(), 0);
        lv_obj_set_style_text_font(equalizer_value_labels[b], &fusionbeat_font_latin_12, 0);
        lv_obj_set_style_text_align(equalizer_value_labels[b], LV_TEXT_ALIGN_RIGHT, 0);
    }




  refresh_equalizer_controls();

#else
    lv_obj_t* content = create_page_shell(PageId::Equalizer,
                                          app::TextId::EqualizerHeader, root,
                                          nullptr, true);

    lv_obj_set_scrollable(content, false);
    lv_group_t* equalizer_group = page_focus_groups[
        app::ui_contract::index(PageId::Equalizer)];
    lv_obj_t* profile_label = make_translated_label(
        content, app::TextId::EqualizerProfileLabel, ColorRole::Muted);
    lv_obj_set_size(profile_label, kSmallLandscape ? 44 : 74,
                    kSmallLandscape ? 24 :
                    (kCompactLandscape ? 26 : 30));
    lv_obj_set_pos(profile_label, kSmallLandscape ? 0 : 10,
                   kSmallLandscape ? 3 :
                   (kCompactLandscape ? 4 : 7));
    lv_obj_set_style_text_font(profile_label,
                               kSmallLandscape ? &fusionbeat_font_latin_12
                                               : &fusionbeat_font_latin_14, 0);
    lv_obj_set_style_text_align(profile_label, LV_TEXT_ALIGN_RIGHT, 0);

    equalizer_preset_dropdown = make_stable_dropdown(content);
    lv_obj_set_size(equalizer_preset_dropdown,
                    kSmallLandscape ? 250 : 230,
                    kSmallLandscape ? 28 :
                    (kCompactLandscape ? 32 : 38));
    lv_obj_set_pos(equalizer_preset_dropdown,
                   kSmallLandscape ? 48 : 96,
                   kSmallLandscape ? 0 :
                   (kCompactLandscape ? 0 : 2));
    lv_obj_set_style_text_font(equalizer_preset_dropdown,
                               kSmallLandscape ? &fusionbeat_font_latin_12
                                               : &fusionbeat_font_latin_14, 0);
    lv_obj_set_style_text_font(equalizer_preset_dropdown,
                               &lv_font_montserrat_14, LV_PART_INDICATOR);
    themed_background(equalizer_preset_dropdown, ColorRole::Primary);
    themed_text(equalizer_preset_dropdown, ColorRole::OnPrimary);
    lv_obj_set_style_radius(equalizer_preset_dropdown, 6, 0);
    lv_dropdown_set_dir(equalizer_preset_dropdown, LV_DIR_BOTTOM);
    lv_obj_add_event_cb(equalizer_preset_dropdown,
                        equalizer_preset_changed_cb, LV_EVENT_VALUE_CHANGED,
                        nullptr);
    bind_control(app::ui_contract::ControlId::EqualizerPreset,
                 equalizer_preset_dropdown);
    add_focus(equalizer_group, equalizer_preset_dropdown);
    update_equalizer_preset_options();

    lv_obj_t* bands = lv_obj_create(content);
    lv_obj_set_size(bands, kSmallLandscape ? 300 : lv_pct(96),
                    kSmallLandscape ? 166 :
                    (kCompactLandscape ? 178 : 202));
    // Keep a clear visual gap below the preset selector.  The content card has
    // enough lower padding for the complete slider row at this offset.
    lv_obj_align(bands, LV_ALIGN_BOTTOM_MID, 0,
                 kSmallLandscape ? 0 : (kCompactLandscape ? 0 : 5));
    lv_obj_set_style_bg_opa(bands, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bands, 0, 0);
    lv_obj_set_style_pad_all(bands, 0, 0);
    lv_obj_set_style_pad_column(bands, kSmallLandscape ? 2 : 7, 0);
    lv_obj_set_flex_flow(bands, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bands, LV_FLEX_ALIGN_SPACE_EVENLY,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    constexpr const char* kBandNames[] = {"60", "250", "1k", "4k", "12k"};
    constexpr app::ui_contract::ControlId kBandControls[] = {
        app::ui_contract::ControlId::Equalizer60Hz,
        app::ui_contract::ControlId::Equalizer250Hz,
        app::ui_contract::ControlId::Equalizer1kHz,
        app::ui_contract::ControlId::Equalizer4kHz,
        app::ui_contract::ControlId::Equalizer12kHz,
    };
    for (size_t band = 0; band < app::kEqualizerBandCount; ++band) {
        lv_obj_t* column = lv_obj_create(bands);
        lv_obj_set_size(column, kSmallLandscape ? 54 : 66,
                        kSmallLandscape ? 160 :
                        (kCompactLandscape ? 172 : 194));
        lv_obj_set_style_bg_opa(column, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(column, 0, 0);
        lv_obj_set_style_pad_all(column, 0, 0);
        equalizer_value_labels[band] = make_label(column, "0 dB",
                                                   ColorRole::Text);
        lv_obj_set_size(equalizer_value_labels[band],
                        kSmallLandscape ? 54 : 66, 18);
        lv_obj_align(equalizer_value_labels[band], LV_ALIGN_TOP_MID, 0, 0);
        lv_obj_set_style_text_align(equalizer_value_labels[band],
                                    LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(equalizer_value_labels[band],
                                   &fusionbeat_font_latin_12, 0);
        equalizer_sliders[band] = lv_slider_create(column);
        lv_obj_set_size(equalizer_sliders[band],
                        kSmallLandscape ? 8 :
                        (kCompactLandscape ? 10 : 12),
                        kSmallLandscape ? 112 :
                        (kCompactLandscape ? 112 : 137));
        lv_obj_align(equalizer_sliders[band], LV_ALIGN_TOP_MID, 0,
                     kSmallLandscape ? 22 :
                     (kCompactLandscape ? 22 : 23));
        lv_slider_set_range(equalizer_sliders[band], -12, 12);
        lv_obj_add_event_cb(equalizer_sliders[band],
                            equalizer_band_changed_cb, LV_EVENT_VALUE_CHANGED,
                            reinterpret_cast<void*>(band));
        bind_control(kBandControls[band], equalizer_sliders[band]);
        add_focus(equalizer_group, equalizer_sliders[band]);
        lv_obj_t* name = make_label(column, kBandNames[band], ColorRole::Muted);
        if constexpr (kSmallLandscape) {
            lv_obj_set_style_text_font(name, &fusionbeat_font_latin_12, 0);
        }
        lv_obj_align(name, LV_ALIGN_BOTTOM_MID, 0, 0);
        ui_build_yield();
    }
  refresh_equalizer_controls();
#endif

#if !defined(FUSIONBEAT_DISPLAY_SSD1322)
    build_weather_screen();
#endif

    build_alarm_screen();

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_obj_t* content = nullptr;
#endif
    content = create_page_shell(PageId::SettingDetail,
                                app::TextId::SettingDetailHeader, root,
                                nullptr, true);
    add_skeleton_message(content, app::TextId::SettingDetailSkeleton);
}

lv_obj_t* create_modal(app::ui_contract::OverlayId overlay, app::TextId title,
                       app::TextId message) {
    lv_obj_t* root = lv_obj_create(lv_layer_top());
    lv_obj_set_size(root, board::kWidth, board::kHeight);
    lv_obj_set_pos(root, 0, 0);
    themed_background(root, ColorRole::Background);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, kSmallLandscape ? 3 : 8, 0);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_hidden(root, true);
    bind_overlay(overlay, root);

    lv_obj_t* card = lv_obj_create(root);

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_obj_set_size(card, 254, 62);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_black(), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_white(), 0);
    lv_obj_set_style_radius(card, 4, 0);
    lv_obj_set_style_pad_all(card, 2, 0);
    lv_obj_set_scroll_dir(card, LV_DIR_VER);
    lv_obj_t* heading = make_translated_label(card, title, ColorRole::Accent);
    lv_obj_set_size(heading, 210, 14);
    lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
    lv_obj_t* close = lv_button_create(card);
    lv_obj_set_size(close, 24, 16);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, 0);
    themed_background(close, ColorRole::Primary);
    skin_adapter.bindAction(close, app::ui_contract::ActionId::CloseOverlay);
    add_focus(overlay_focus_groups[app::ui_contract::index(overlay)], close);
    lv_obj_t* close_icon = make_label(close, LV_SYMBOL_CLOSE, ColorRole::OnPrimary);
    lv_obj_set_style_text_font(close_icon, &lv_font_montserrat_14, 0);
    lv_obj_center(close_icon);
    lv_obj_t* body = make_translated_label(card, message, ColorRole::Text);
    lv_obj_set_width(body, 244);
    lv_obj_set_height(body, LV_SIZE_CONTENT);
    lv_obj_set_pos(body, 0, 16);
    lv_obj_set_style_text_color(body, lv_color_white(), 0);
    lv_obj_set_style_text_font(body, &fusionbeat_font_latin_12, 0);
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    ui_build_yield();
    return body;
#else
    lv_obj_set_size(card, kSmallLandscape ? 270 : 390,
                    kSmallLandscape ? 156 : 190);

 lv_obj_center(card);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    style_modal_card(card);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 7 : 14, 0);
    lv_obj_set_scrollable(card, false);
    lv_obj_t* heading = make_translated_label(card, title, ColorRole::Accent);
    lv_obj_set_width(heading, kSmallLandscape ? 198 : 300);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
    }
    lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);
    lv_obj_t* close = lv_button_create(card);
    lv_obj_set_size(close, kSmallLandscape ? 34 : 40,
                    kSmallLandscape ? 28 : 32);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, -4);
    themed_background(close, ColorRole::Primary);
    skin_adapter.bindAction(close, app::ui_contract::ActionId::CloseOverlay);
    add_focus(overlay_focus_groups[app::ui_contract::index(overlay)], close);
    lv_obj_t* close_icon = make_label(close, LV_SYMBOL_CLOSE, ColorRole::OnPrimary);
    lv_obj_set_style_text_font(close_icon, &lv_font_montserrat_14, 0);
    lv_obj_center(close_icon);
    lv_obj_t* body = make_translated_label(card, message, ColorRole::Text);
    lv_obj_set_size(body, kSmallLandscape ? 242 : 350,
                    kSmallLandscape ? 82 : 90);
    lv_obj_align(body, LV_ALIGN_CENTER, 0, kSmallLandscape ? 17 : 22);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(body, &fusionbeat_font_latin_12, 0);
    }
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(body, LV_TEXT_ALIGN_CENTER, 0);
    ui_build_yield();
    return body;
#endif
}

void render_bluetooth_settings() {
    if (!bluetooth_settings_overlay) return;

    const bool sink_role = !shown_bluetooth_role_transitioning &&
        shown_bluetooth_role == app::BluetoothRole::Sink;
    const bool source_role = !shown_bluetooth_role_transitioning &&
        shown_bluetooth_role == app::BluetoothRole::Source;
    if (!sink_role && bluetooth_keyboard &&
        !lv_obj_is_hidden(bluetooth_keyboard)) {
        bluetooth_alias_keyboard_hide();
    }

    for (lv_obj_t* control : {bluetooth_alias_label, bluetooth_alias_input,
                              bluetooth_discoverable_label,
                              bluetooth_discoverable_switch}) {
        if (control) lv_obj_set_hidden(control, !sink_role);
    }
    if (bluetooth_paired_heading) {
        lv_obj_set_hidden(bluetooth_paired_heading, !source_role);
    }
    if (bluetooth_paired_list) {
        lv_obj_set_hidden(bluetooth_paired_list, !source_role);
    }

#if !defined(FUSIONBEAT_DISPLAY_SSD1322)
    if (bluetooth_settings_status) {
        lv_obj_set_pos(bluetooth_settings_status,
                       kSmallLandscape ? 4 : 12,
                       sink_role ? (kSmallLandscape ? 76 : 125)
                                 : (kSmallLandscape ? 25 : 63));
        lv_obj_set_width(bluetooth_settings_status,
                         sink_role ? (kSmallLandscape ? 224 : 330)
                                   : (kSmallLandscape ? 156 : 216));
    }
    if (bluetooth_refresh_button) {
        lv_obj_set_pos(bluetooth_refresh_button,
                       kSmallLandscape ? 232 : 350,
                       sink_role ? (kSmallLandscape ? 72 : 120)
                                 : (kSmallLandscape ? 20 : 58));
    }
    if (bluetooth_scan_button) {
        lv_obj_set_hidden(bluetooth_scan_button, !source_role);
        lv_obj_set_pos(bluetooth_scan_button,
                       kSmallLandscape ? 164 : 236,
                       kSmallLandscape ? 20 : 58);
    }
    if (bluetooth_paired_heading) {
        lv_obj_set_pos(bluetooth_paired_heading,
                       kSmallLandscape ? 4 : 12,
                       kSmallLandscape ? 52 : 96);
        set_translated_label(bluetooth_paired_heading,
                             app::TextId::BluetoothDevices);
    }
#else
    if (bluetooth_scan_button) {
        lv_obj_set_hidden(bluetooth_scan_button, !source_role);
    }
#endif
    if (sink_role && bluetooth_alias_input &&
        (!bluetooth_keyboard || lv_obj_is_hidden(bluetooth_keyboard))) {
        lv_textarea_set_text(bluetooth_alias_input, shown_bluetooth_alias);
    }
    if (bluetooth_discoverable_switch) {
        applying_bluetooth_switch = true;
        if (shown_bluetooth_discoverable) {
            lv_obj_add_state(bluetooth_discoverable_switch, LV_STATE_CHECKED);
        } else {
            lv_obj_remove_state(bluetooth_discoverable_switch, LV_STATE_CHECKED);
        }
        applying_bluetooth_switch = false;
    }

    if (bluetooth_settings_connection) {
        char detail[160]{};
        const app::TextId role = sink_role
            ? app::TextId::BluetoothRoleSink
            : source_role ? app::TextId::BluetoothRoleSource
                          : app::TextId::BluetoothRoleUnknown;
        const app::TextId state = !shown_bluetooth_available
            ? app::TextId::BluetoothUnavailable
            : !shown_bluetooth_connected
                ? app::TextId::BluetoothDisconnected
                : (source_role && shown_bluetooth_source_relay_active &&
                   shown_player_playback == app::Playback::Playing)
                    ? app::TextId::BluetoothOutputPlaying
                : shown_bluetooth_playback == app::Playback::Playing
                    ? app::TextId::BluetoothPlaying
                    : app::TextId::BluetoothConnected;
        if (shown_bluetooth_device[0] || shown_bluetooth_codec[0]) {
            std::snprintf(detail, sizeof(detail), "%s · %s · %s%s%s",
                          translated(role), translated(state),
                          shown_bluetooth_device[0] ? shown_bluetooth_device : "Bluetooth",
                          shown_bluetooth_codec[0] ? " · " : "",
                          shown_bluetooth_codec);
            lv_label_set_text(bluetooth_settings_connection, detail);
        } else {
            std::snprintf(detail, sizeof(detail), "%s · %s",
                          translated(role), translated(state));
            lv_label_set_text(bluetooth_settings_connection, detail);
        }
    }

    if (bluetooth_settings_status) {
        const app::TextId status = shown_bluetooth_scanning
            ? app::TextId::BluetoothScanning
            : shown_bluetooth_settings_busy
            ? app::TextId::BluetoothSettingsBusy
            : !shown_bluetooth_settings_last_ok
                ? app::TextId::BluetoothSettingsFailed
                : shown_bluetooth_settings_ready
                    ? app::TextId::BluetoothSettingsReady
                    : app::TextId::BluetoothUnavailable;
        set_translated_label(bluetooth_settings_status, status);
    }

    const bool controls_enabled = shown_bluetooth_available &&
                                  shown_bluetooth_settings_ready &&
                                  !shown_bluetooth_settings_busy &&
                                  !shown_bluetooth_role_transitioning;
    const bool device_actions_enabled = controls_enabled && source_role &&
                                        !shown_bluetooth_scanning;
    for (lv_obj_t* control : {bluetooth_alias_input,
                              bluetooth_discoverable_switch}) {
        if (!control) continue;
        if (controls_enabled && sink_role) {
            lv_obj_remove_state(control, LV_STATE_DISABLED);
        }
        else lv_obj_add_state(control, LV_STATE_DISABLED);
    }
    if (bluetooth_refresh_button) {
        if (controls_enabled && (sink_role || source_role)) {
            lv_obj_remove_state(bluetooth_refresh_button, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(bluetooth_refresh_button, LV_STATE_DISABLED);
        }
    }
    if (bluetooth_scan_button) {
        if (controls_enabled && source_role && !shown_bluetooth_scanning) {
            lv_obj_remove_state(bluetooth_scan_button, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(bluetooth_scan_button, LV_STATE_DISABLED);
        }
    }

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    constexpr lv_coord_t kBtRowPitch = 15;
#else
    constexpr lv_coord_t kBtRowPitch =
        kBluetoothDeviceRowHeight + kBluetoothDeviceRowGap;
#endif
    size_t visible_row_count = 0;
    for (size_t index = 0; index < kBluetoothPairedDeviceLimit; ++index) {
        const bool visible = source_role &&
                             index < shown_bluetooth_paired_count &&
                             shown_bluetooth_paired[index].address[0];
        if (bluetooth_pair_rows[index]) {
            lv_obj_set_hidden(bluetooth_pair_rows[index], !visible);
        }
        if (!visible) continue;
        lv_obj_set_pos(bluetooth_pair_rows[index], 0,
                       static_cast<lv_coord_t>(visible_row_count * kBtRowPitch));
        ++visible_row_count;
        char row[112]{};
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        std::snprintf(row, sizeof(row), "%s%s",
                      shown_bluetooth_paired[index].name,
                      shown_bluetooth_paired[index].connected ? " *" : "");
#else
        if (shown_bluetooth_paired[index].connected) {
            std::snprintf(row, sizeof(row), "%s · %s\n%s",
                          shown_bluetooth_paired[index].name,
                          translated(app::TextId::BluetoothConnected),
                          shown_bluetooth_paired[index].address);
        } else {
            std::snprintf(row, sizeof(row), "%s\n%s",
                          shown_bluetooth_paired[index].name,
                          shown_bluetooth_paired[index].address);
        }
#endif
        lv_label_set_text(bluetooth_pair_labels[index], row);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        // The entire OLED row is the action. It has no separate buttons.
        lv_obj_set_state(bluetooth_pair_rows[index], LV_STATE_DISABLED, !device_actions_enabled);
#else
        lv_label_set_text(bluetooth_pair_connect_labels[index],
                          shown_bluetooth_paired[index].connected
                              ? LV_SYMBOL_CLOSE
                              : LV_SYMBOL_BLUETOOTH);
        const bool can_forget = device_actions_enabled &&
                                !shown_bluetooth_paired[index].connected;
        if (can_forget) {
            lv_obj_remove_state(bluetooth_forget_buttons[index], LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(bluetooth_forget_buttons[index], LV_STATE_DISABLED);
        }
        if (device_actions_enabled) {
            lv_obj_remove_state(bluetooth_pair_rows[index], LV_STATE_DISABLED);
            lv_obj_remove_state(bluetooth_pair_connect_buttons[index],
                                LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(bluetooth_pair_rows[index], LV_STATE_DISABLED);
            lv_obj_add_state(bluetooth_pair_connect_buttons[index],
                             LV_STATE_DISABLED);
        }
#endif
    }

    for (size_t index = 0; index < kBluetoothScanDeviceLimit; ++index) {
        bool duplicate = false;
        if (index < shown_bluetooth_scan_count &&
            shown_bluetooth_scanned[index].address[0]) {
            for (size_t paired = 0; paired < shown_bluetooth_paired_count;
                 ++paired) {
                if (std::strcmp(shown_bluetooth_scanned[index].address,
                                shown_bluetooth_paired[paired].address) == 0) {
                    duplicate = true;
                    break;
                }
            }
        }
        const bool visible = source_role && !duplicate &&
            index < shown_bluetooth_scan_count &&
            shown_bluetooth_scanned[index].address[0];
        if (bluetooth_scan_rows[index]) {
            lv_obj_set_hidden(bluetooth_scan_rows[index], !visible);
        }
        if (!visible) continue;
        lv_obj_set_pos(bluetooth_scan_rows[index], 0,
                       static_cast<lv_coord_t>(visible_row_count * kBtRowPitch));
        ++visible_row_count;
        char row[112]{};
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        std::snprintf(row, sizeof(row), "%s (%d dBm)",
                      shown_bluetooth_scanned[index].name,
                      static_cast<int>(shown_bluetooth_scanned[index].rssi_dbm));
#else
        std::snprintf(row, sizeof(row), "%s · %d dBm\n%s",
                      shown_bluetooth_scanned[index].name,
                      static_cast<int>(shown_bluetooth_scanned[index].rssi_dbm),
                      shown_bluetooth_scanned[index].address);
#endif
        lv_label_set_text(bluetooth_scan_labels[index], row);








  if (device_actions_enabled) {
            lv_obj_remove_state(bluetooth_scan_connect_buttons[index],
                                LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(bluetooth_scan_connect_buttons[index],
                             LV_STATE_DISABLED);
        }
    }
  if (bluetooth_no_paired_label) {
        lv_obj_set_hidden(bluetooth_no_paired_label,
                          !source_role || visible_row_count != 0 ||
                              shown_bluetooth_scanning);
        set_translated_label(bluetooth_no_paired_label,
                             app::TextId::BluetoothNoDevices);
    }
    if (bluetooth_paired_list) {
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        lv_obj_set_height(bluetooth_paired_list,
                          std::max<int32_t>(16, static_cast<int32_t>(visible_row_count) * 15));
        lv_obj_set_scrollable(bluetooth_paired_list, false);
        if (lv_group_t* bt_grp = overlay_focus_groups[app::ui_contract::index(
                app::ui_contract::OverlayId::BluetoothSettings)]) {
            lv_obj_t* prev_focused = lv_group_get_focused(bt_grp);
            lv_group_remove_all_objs(bt_grp);
            lv_obj_t* hdr = lv_obj_get_child(bluetooth_settings_overlay, 0);
            if (hdr && lv_obj_get_child_count(hdr) > 0) {
                add_focus(bt_grp, lv_obj_get_child(hdr, 0));
            }
            if (bluetooth_refresh_button && !lv_obj_is_hidden(bluetooth_refresh_button))
                add_focus(bt_grp, bluetooth_refresh_button);
            if (bluetooth_scan_button && !lv_obj_is_hidden(bluetooth_scan_button))
                add_focus(bt_grp, bluetooth_scan_button);
            for (size_t idx = 0; idx < kBluetoothPairedDeviceLimit; ++idx) {
                if (bluetooth_pair_rows[idx] && !lv_obj_is_hidden(bluetooth_pair_rows[idx])) {
                    add_focus(bt_grp, bluetooth_pair_rows[idx]);
                }
            }
            for (size_t idx = 0; idx < kBluetoothScanDeviceLimit; ++idx) {
                if (bluetooth_scan_rows[idx] && !lv_obj_is_hidden(bluetooth_scan_rows[idx])) {
                    add_focus(bt_grp, bluetooth_scan_connect_buttons[idx]);
                }
            }
            if (prev_focused && lv_obj_is_valid(prev_focused) && !lv_obj_is_hidden(prev_focused)) {
                lv_group_focus_obj(prev_focused);
            }
        }
#endif
        lv_obj_update_layout(bluetooth_paired_list);
    }
}
void bluetooth_alias_keyboard_hide() {
    if (!bluetooth_keyboard) return;
    leave_keyboard(bluetooth_keyboard);
    lv_obj_set_hidden(bluetooth_keyboard, true);
    lv_keyboard_set_textarea(bluetooth_keyboard, nullptr);
}

void bluetooth_alias_focus_cb(lv_event_t*) {
    if (!bluetooth_keyboard || !bluetooth_alias_input) return;
    lv_keyboard_set_textarea(bluetooth_keyboard, bluetooth_alias_input);
    lv_keyboard_set_mode(bluetooth_keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_set_hidden(bluetooth_keyboard, false);
    lv_obj_move_foreground(bluetooth_keyboard);
}

void bluetooth_alias_save_cb(lv_event_t*) {
    const char* alias = bluetooth_alias_input
        ? lv_textarea_get_text(bluetooth_alias_input) : nullptr;
    const size_t length = alias ? std::strlen(alias) : 0;
    bool valid = length > 0 && length <= 31;
    for (size_t index = 0; valid && index < length; ++index) {
        const unsigned char byte = static_cast<unsigned char>(alias[index]);
        if (byte < 0x20 || byte == ',') valid = false;
    }
    if (!valid) {
        set_translated_label(bluetooth_settings_status,
                             app::TextId::BluetoothAliasInvalid);
        return;
    }
    app::Command command{};
    command.kind = app::CommandKind::BluetoothSetAlias;
    std::snprintf(command.bluetooth_alias, sizeof(command.bluetooth_alias),
                  "%s", alias);
    if (app::post_command(command)) bluetooth_alias_keyboard_hide();
}

void bluetooth_alias_keyboard_cancel_cb(lv_event_t*) {
    if (bluetooth_alias_input) {
        lv_textarea_set_text(bluetooth_alias_input, shown_bluetooth_alias);
    }
    bluetooth_alias_keyboard_hide();
}

void bluetooth_discoverable_cb(lv_event_t*) {
    if (applying_bluetooth_switch || !bluetooth_discoverable_switch) return;
    app::Command command{};
    command.kind = app::CommandKind::BluetoothSetDiscoverable;
    command.enabled = lv_obj_has_state(bluetooth_discoverable_switch,
                                       LV_STATE_CHECKED);
    if (!app::post_command(command)) render_bluetooth_settings();
}

void bluetooth_refresh_cb(lv_event_t*) {
    if (shown_bluetooth_role_transitioning ||
        shown_bluetooth_settings_busy || shown_bluetooth_scanning) return;
    app::post_command({app::CommandKind::BluetoothRefreshSettings});
}

void bluetooth_scan_cb(lv_event_t*) {
    if (shown_bluetooth_role_transitioning ||
        shown_bluetooth_settings_busy || shown_bluetooth_scanning ||
        shown_bluetooth_role != app::BluetoothRole::Source) return;
    app::post_command({app::CommandKind::BluetoothScanDevices});
}

void bluetooth_paired_activate_cb(lv_event_t* event) {
    if (shown_bluetooth_role_transitioning ||
        shown_bluetooth_settings_busy || shown_bluetooth_scanning ||
        !shown_bluetooth_settings_ready ||
        shown_bluetooth_role != app::BluetoothRole::Source) return;
    const size_t index = reinterpret_cast<uintptr_t>(
        lv_event_get_user_data(event));
    if (index >= shown_bluetooth_paired_count ||
        index >= kBluetoothPairedDeviceLimit) return;
    app::Command command{};
    if (shown_bluetooth_paired[index].connected) {
        command.kind = app::CommandKind::BluetoothDisconnectDevice;
    } else {
        command.kind = app::CommandKind::BluetoothConnectDevice;
        std::snprintf(command.bluetooth_address,
                      sizeof(command.bluetooth_address), "%s",
                      shown_bluetooth_paired[index].address);
    }
    app::post_command(command);
}

void bluetooth_scan_connect_cb(lv_event_t* event) {
    if (shown_bluetooth_role_transitioning ||
        shown_bluetooth_settings_busy || shown_bluetooth_scanning ||
        !shown_bluetooth_settings_ready ||
        shown_bluetooth_role != app::BluetoothRole::Source) return;
    const size_t index = reinterpret_cast<uintptr_t>(
        lv_event_get_user_data(event));
    if (index >= shown_bluetooth_scan_count ||
        index >= kBluetoothScanDeviceLimit) return;
    app::Command command{};
    command.kind = app::CommandKind::BluetoothConnectDevice;
    std::snprintf(command.bluetooth_address,
                  sizeof(command.bluetooth_address), "%s",
                  shown_bluetooth_scanned[index].address);
    app::post_command(command);
}

void bluetooth_forget_cb(lv_event_t* event) {
    if (shown_bluetooth_role_transitioning ||
        shown_bluetooth_settings_busy || shown_bluetooth_scanning ||
        !shown_bluetooth_settings_ready ||
        shown_bluetooth_role != app::BluetoothRole::Source) return;
    const size_t index = reinterpret_cast<uintptr_t>(
        lv_event_get_user_data(event));
    if (index >= shown_bluetooth_paired_count ||
        index >= kBluetoothPairedDeviceLimit ||
        shown_bluetooth_paired[index].connected) {
        set_translated_label(bluetooth_settings_status,
                             app::TextId::BluetoothDisconnectBeforeForget);
        return;
    }
    app::Command command{};
    command.kind = app::CommandKind::BluetoothForgetDevice;
    std::snprintf(command.bluetooth_address, sizeof(command.bluetooth_address),
                  "%s", shown_bluetooth_paired[index].address);
    app::post_command(command);
}

void build_bluetooth_settings_overlay() {
    using app::ui_contract::OverlayId;
    lv_group_t* group = overlay_focus_groups[app::ui_contract::index(
        OverlayId::BluetoothSettings)];

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    bluetooth_settings_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(bluetooth_settings_overlay, 256, 64);
    lv_obj_set_pos(bluetooth_settings_overlay, 0, 0);
    lv_obj_set_style_bg_color(bluetooth_settings_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(bluetooth_settings_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bluetooth_settings_overlay, 0, 0);
    lv_obj_set_style_pad_all(bluetooth_settings_overlay, 1, 0);
    lv_obj_set_scrollable(bluetooth_settings_overlay, false);
    lv_obj_set_hidden(bluetooth_settings_overlay, true);
    bind_overlay(OverlayId::BluetoothSettings, bluetooth_settings_overlay);

    lv_obj_t* header = lv_obj_create(bluetooth_settings_overlay);
    lv_obj_remove_style_all(header);
    lv_obj_set_size(header, 254, 15);
    lv_obj_set_pos(header, 0, 0);
    lv_obj_t* back = make_icon_button(header, LV_SYMBOL_LEFT, 22, 15,
        app::ui_contract::ControlId::Back, app::ui_contract::ActionId::Back, group);
    lv_obj_set_pos(back, 0, 0);
    style_header_button(back);
    lv_obj_t* heading = make_translated_label(header, app::TextId::BluetoothSettingsLabel, ColorRole::Accent);
    lv_obj_set_size(heading, 200, 15);
    lv_obj_set_pos(heading, 26, 0);
    lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
    lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, 0);

    lv_obj_t* card = lv_obj_create(bluetooth_settings_overlay);
    lv_obj_set_size(card, 254, 46);
    lv_obj_set_pos(card, 0, 16);
    lv_obj_set_style_bg_color(card, lv_color_black(), 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_pad_all(card, 1, 0);
    lv_obj_set_style_pad_row(card, 1, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(card, LV_DIR_VER);

    bluetooth_settings_connection = make_label(card, "", ColorRole::Text);
    lv_obj_set_width(bluetooth_settings_connection, 244);
    lv_obj_set_style_text_color(bluetooth_settings_connection, lv_color_white(), 0);
    lv_obj_set_style_text_font(bluetooth_settings_connection, &fusionbeat_font_latin_12, 0);

    bluetooth_settings_status = make_translated_label(card, app::TextId::BluetoothSettingsBusy, ColorRole::Muted);
    lv_obj_set_width(bluetooth_settings_status, 244);
    lv_obj_set_style_text_font(bluetooth_settings_status, &fusionbeat_font_latin_12, 0);

 bluetooth_refresh_button = lv_button_create(card);
    lv_obj_set_size(bluetooth_refresh_button, 244, 14);
    lv_obj_set_style_bg_color(bluetooth_refresh_button, lv_color_black(), 0);
    lv_obj_set_style_border_color(bluetooth_refresh_button, lv_color_make(80, 80, 80), 0);
    lv_obj_set_style_border_width(bluetooth_refresh_button, 1, 0);
    lv_obj_add_event_cb(bluetooth_refresh_button, bluetooth_refresh_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* r_lbl = make_translated_label(bluetooth_refresh_button, app::TextId::BluetoothRefresh, ColorRole::Text);
    lv_obj_set_style_text_color(r_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(r_lbl, &fusionbeat_font_latin_12, 0);
    lv_obj_center(r_lbl);
    add_focus(group, bluetooth_refresh_button);

    bluetooth_scan_button = lv_button_create(card);
    lv_obj_set_size(bluetooth_scan_button, 244, 14);
    lv_obj_set_style_bg_color(bluetooth_scan_button, lv_color_black(), 0);
    lv_obj_set_style_border_color(bluetooth_scan_button, lv_color_make(80, 80, 80), 0);
    lv_obj_set_style_border_width(bluetooth_scan_button, 1, 0);
    lv_obj_add_event_cb(bluetooth_scan_button, bluetooth_scan_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* s_lbl = make_translated_label(bluetooth_scan_button, app::TextId::BluetoothScan, ColorRole::Text);
    lv_obj_set_style_text_color(s_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(s_lbl, &fusionbeat_font_latin_12, 0);
    lv_obj_center(s_lbl);
    add_focus(group, bluetooth_scan_button);

    bluetooth_paired_list = lv_obj_create(card);
    lv_obj_set_size(bluetooth_paired_list, 244, 45);
    lv_obj_set_style_bg_color(bluetooth_paired_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(bluetooth_paired_list, 0, 0);
    lv_obj_set_style_pad_all(bluetooth_paired_list, 0, 0);
    lv_obj_set_layout(bluetooth_paired_list, LV_LAYOUT_NONE);
    lv_obj_set_scroll_dir(bluetooth_paired_list, LV_DIR_VER);

  for (size_t index = 0; index < kBluetoothScanDeviceLimit; ++index) {
        bluetooth_scan_rows[index] = lv_button_create(bluetooth_paired_list);
        lv_obj_set_size(bluetooth_scan_rows[index], 244, 15);
        lv_obj_set_style_bg_color(bluetooth_scan_rows[index], lv_color_black(), 0);
        lv_obj_set_style_bg_opa(bluetooth_scan_rows[index], LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(bluetooth_scan_rows[index], lv_color_make(80, 80, 80), 0);
        lv_obj_set_style_border_width(bluetooth_scan_rows[index], 1, 0);
        lv_obj_set_style_radius(bluetooth_scan_rows[index], 2, 0);
        lv_obj_set_style_pad_all(bluetooth_scan_rows[index], 0, 0);
        lv_obj_add_event_cb(bluetooth_scan_rows[index], bluetooth_scan_connect_cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(index));

        bluetooth_scan_labels[index] = lv_label_create(bluetooth_scan_rows[index]);
        lv_label_set_text(bluetooth_scan_labels[index], "");
        lv_obj_set_width(bluetooth_scan_labels[index], 234);
        lv_obj_set_style_text_color(bluetooth_scan_labels[index], lv_color_white(), 0);
        lv_obj_set_style_text_color(bluetooth_scan_labels[index], lv_color_black(), LV_STATE_USER_1);
        lv_obj_set_style_text_font(bluetooth_scan_labels[index], &fusionbeat_font_latin_12, 0);
        lv_label_set_long_mode(bluetooth_scan_labels[index], LV_LABEL_LONG_DOT);
        lv_obj_align(bluetooth_scan_labels[index], LV_ALIGN_LEFT_MID, 4, 0);

        bluetooth_scan_connect_buttons[index] = bluetooth_scan_rows[index];
        add_focus(group, bluetooth_scan_rows[index]);
        lv_obj_set_hidden(bluetooth_scan_rows[index], true);
    }
    for (size_t index = 0; index < kBluetoothPairedDeviceLimit; ++index) {
        bluetooth_pair_rows[index] = lv_button_create(bluetooth_paired_list);
        lv_obj_set_size(bluetooth_pair_rows[index], 244, 15);
        lv_obj_set_style_bg_color(bluetooth_pair_rows[index], lv_color_black(), 0);
        lv_obj_set_style_bg_opa(bluetooth_pair_rows[index], LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(bluetooth_pair_rows[index], lv_color_make(80, 80, 80), 0);
        lv_obj_set_style_border_width(bluetooth_pair_rows[index], 1, 0);
        lv_obj_set_style_radius(bluetooth_pair_rows[index], 2, 0);
        lv_obj_set_style_pad_all(bluetooth_pair_rows[index], 0, 0);
        lv_obj_add_event_cb(bluetooth_pair_rows[index], bluetooth_paired_activate_cb, LV_EVENT_CLICKED, reinterpret_cast<void*>(index));

        bluetooth_pair_labels[index] = lv_label_create(bluetooth_pair_rows[index]);
        lv_label_set_text(bluetooth_pair_labels[index], "");
        lv_obj_set_width(bluetooth_pair_labels[index], 234);
        lv_obj_set_style_text_color(bluetooth_pair_labels[index], lv_color_white(), 0);
        lv_obj_set_style_text_color(bluetooth_pair_labels[index], lv_color_black(), LV_STATE_USER_1);
        lv_obj_set_style_text_font(bluetooth_pair_labels[index], &fusionbeat_font_latin_12, 0);
        lv_label_set_long_mode(bluetooth_pair_labels[index], LV_LABEL_LONG_DOT);
        lv_obj_align(bluetooth_pair_labels[index], LV_ALIGN_LEFT_MID, 4, 0);

        add_focus(group, bluetooth_pair_rows[index]);
        lv_obj_set_hidden(bluetooth_pair_rows[index], true);
    }





bluetooth_no_paired_label = make_translated_label(bluetooth_paired_list, app::TextId::BluetoothNoDevices, ColorRole::Muted);
    lv_obj_set_style_text_font(bluetooth_no_paired_label, &fusionbeat_font_latin_12, 0);
    lv_obj_center(bluetooth_no_paired_label);
    render_bluetooth_settings();
    return;

#else

   bluetooth_settings_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(bluetooth_settings_overlay, board::kWidth, board::kHeight);
    lv_obj_set_pos(bluetooth_settings_overlay, 0, 0);
    themed_background(bluetooth_settings_overlay, ColorRole::Background);
    lv_obj_set_style_bg_opa(bluetooth_settings_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(bluetooth_settings_overlay, 0, 0);
    lv_obj_set_style_pad_all(bluetooth_settings_overlay, kPageOuterPadding, 0);
    lv_obj_set_scrollable(bluetooth_settings_overlay, false);
    lv_obj_set_hidden(bluetooth_settings_overlay, true);
    bind_overlay(OverlayId::BluetoothSettings, bluetooth_settings_overlay);

    lv_obj_t* header = lv_obj_create(bluetooth_settings_overlay);
    lv_obj_set_size(header, lv_pct(100), kPageHeaderHeight);
    lv_obj_set_pos(header, 0, 0);
    themed_background(header, ColorRole::Surface);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_radius(header, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(header,
                             (kCompactLandscape || kSmallLandscape) ? 0 : 2, 0);
    lv_obj_set_scrollable(header, false);

    lv_obj_t* card = lv_obj_create(bluetooth_settings_overlay);
    lv_obj_set_size(card, lv_pct(100), kPageContentHeight);
    lv_obj_set_pos(card, 0, kPageContentY);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_radius(card, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_scrollable(card, false);

    lv_obj_t* heading = make_translated_label(
        header, app::TextId::BluetoothSettingsLabel, ColorRole::Accent);
    lv_obj_set_size(heading, kSmallLandscape ? 150 : 236, 22);
    lv_obj_align(heading, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
    }

    lv_obj_t* back = make_icon_button(
        header, LV_SYMBOL_LEFT, kSmallLandscape ? 38 : 58,
        kSmallLandscape ? 28 : 34,
        app::ui_contract::ControlId::Back,
        app::ui_contract::ActionId::Back, group);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_ext_click_area(back, 12);
    style_header_button(back);
    extend_small_back_target(card, back, true);

    lv_obj_t* home = make_icon_button(
        header, LV_SYMBOL_HOME, kSmallLandscape ? 32 : 42,
        kSmallLandscape ? 28 : 34,
        app::ui_contract::ControlId::Home,
        app::ui_contract::ActionId::OpenPlayer, group);
    lv_obj_align(home, LV_ALIGN_LEFT_MID, kSmallLandscape ? 39 : 60, 0);
    lv_obj_set_ext_click_area(home, 3);
    style_header_button(home);

    lv_obj_t* page_clock = make_label(header, "--:--", ColorRole::Text);
    lv_obj_set_size(page_clock, kSmallLandscape ? 58 : 76, 22);
    lv_obj_align(page_clock, LV_ALIGN_RIGHT_MID, -4, 0);
    lv_obj_set_style_text_align(page_clock, LV_TEXT_ALIGN_RIGHT, 0);
    bind_value(app::ui_contract::ValueId::Clock, page_clock);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(page_clock, &fusionbeat_font_latin_12, 0);
    }

    bluetooth_settings_connection = make_label(card, "", ColorRole::Text);
    lv_obj_set_pos(bluetooth_settings_connection,
                   kSmallLandscape ? 4 : 12, 2);
    lv_obj_set_size(bluetooth_settings_connection,
                    kSmallLandscape ? 292 : 442, 18);
    lv_label_set_long_mode(bluetooth_settings_connection, LV_LABEL_LONG_DOT);

    bluetooth_alias_label = make_translated_label(
        card, app::TextId::BluetoothAliasLabel, ColorRole::Muted);
    lv_obj_set_pos(bluetooth_alias_label,
                   kSmallLandscape ? 4 : 12,
                   kSmallLandscape ? 25 : 28);
    lv_obj_set_size(bluetooth_alias_label,
                    kSmallLandscape ? 58 : 122, 20);
    bluetooth_alias_input = lv_textarea_create(card);
    lv_obj_set_size(bluetooth_alias_input,
                    kSmallLandscape ? 232 : 319,
                    kSmallLandscape ? 28 : 34);
    lv_obj_set_pos(bluetooth_alias_input,
                   kSmallLandscape ? 64 : 137,
                   kSmallLandscape ? 20 : 21);
    lv_textarea_set_one_line(bluetooth_alias_input, true);
    lv_textarea_set_max_length(bluetooth_alias_input, 31);
    lv_textarea_set_placeholder_text(
        bluetooth_alias_input,
        translated(app::TextId::BluetoothAliasPlaceholder));
    lv_obj_set_scroll_on_focus(bluetooth_alias_input, false);
    lv_obj_add_event_cb(bluetooth_alias_input, bluetooth_alias_focus_cb,
                        LV_EVENT_CLICKED, nullptr);
    add_focus(group, bluetooth_alias_input);

    bluetooth_discoverable_label = make_translated_label(
        card, app::TextId::BluetoothDiscoverableLabel, ColorRole::Text);
    lv_obj_set_pos(bluetooth_discoverable_label,
                   kSmallLandscape ? 4 : 12,
                   kSmallLandscape ? 54 : 62);
    lv_obj_set_size(bluetooth_discoverable_label,
                    kSmallLandscape ? 224 : 370, 20);
    bluetooth_discoverable_switch = lv_switch_create(card);
    lv_obj_set_size(bluetooth_discoverable_switch,
                    kSmallLandscape ? 40 : 52,
                    kSmallLandscape ? 20 : 28);
    lv_obj_set_pos(bluetooth_discoverable_switch,
                   kSmallLandscape ? 256 : 402,
                   kSmallLandscape ? 51 : 57);
    themed_background(bluetooth_discoverable_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));
    lv_obj_add_event_cb(bluetooth_discoverable_switch,
                        bluetooth_discoverable_cb, LV_EVENT_VALUE_CHANGED,
                        nullptr);
    add_focus(group, bluetooth_discoverable_switch);

    bluetooth_settings_status = make_translated_label(
        card, app::TextId::BluetoothSettingsBusy, ColorRole::Muted);
    lv_obj_set_pos(bluetooth_settings_status, 12, 91);
    lv_obj_set_size(bluetooth_settings_status,
                    kSmallLandscape ? 224 : 330, 18);
    lv_label_set_long_mode(bluetooth_settings_status, LV_LABEL_LONG_DOT);
    bluetooth_refresh_button = lv_button_create(card);
    lv_obj_set_size(bluetooth_refresh_button,
                    kSmallLandscape ? 64 : 106,
                    kSmallLandscape ? 26 : 30);
    lv_obj_set_pos(bluetooth_refresh_button, 350, 86);
    themed_background(bluetooth_refresh_button, ColorRole::Primary);
    lv_obj_set_style_border_width(bluetooth_refresh_button, 0, 0);
    lv_obj_set_style_radius(bluetooth_refresh_button, 6, 0);
    lv_obj_add_event_cb(bluetooth_refresh_button, bluetooth_refresh_cb,
                        LV_EVENT_CLICKED, nullptr);
    add_focus(group, bluetooth_refresh_button);
    lv_obj_center(make_translated_label(bluetooth_refresh_button,
                                        app::TextId::BluetoothRefresh,
                                        ColorRole::OnPrimary));

    bluetooth_scan_button = lv_button_create(card);
    lv_obj_set_size(bluetooth_scan_button,
                    kSmallLandscape ? 64 : 106,
                    kSmallLandscape ? 26 : 30);
    lv_obj_set_pos(bluetooth_scan_button, 236, 24);
    themed_background(bluetooth_scan_button, ColorRole::Accent);
    lv_obj_set_style_border_width(bluetooth_scan_button, 0, 0);
    lv_obj_set_style_radius(bluetooth_scan_button, 6, 0);
    lv_obj_set_style_opa(bluetooth_scan_button, LV_OPA_40,
                         LV_STATE_DISABLED);
    lv_obj_add_event_cb(bluetooth_scan_button, bluetooth_scan_cb,
                        LV_EVENT_CLICKED, nullptr);
    add_focus(group, bluetooth_scan_button);
    lv_obj_center(make_translated_label(bluetooth_scan_button,
                                        app::TextId::BluetoothScan,
                                        ColorRole::OnPrimary));

    bluetooth_paired_heading = make_translated_label(
        card, app::TextId::BluetoothDevices, ColorRole::Accent);
    lv_obj_set_pos(bluetooth_paired_heading, 12, 119);
    lv_obj_set_size(bluetooth_paired_heading,
                    kSmallLandscape ? 156 : 300, 18);

    bluetooth_paired_list = lv_obj_create(card);
    constexpr int list_top = kSmallLandscape ? 70 : 117;
    lv_obj_set_size(bluetooth_paired_list,
                    kSmallLandscape ? 296 : 448,
                    kPageContentHeight - list_top - 3);
    lv_obj_set_pos(bluetooth_paired_list, kSmallLandscape ? 2 : 10, list_top);
    themed_background(bluetooth_paired_list, ColorRole::Background);
    lv_obj_set_style_border_width(bluetooth_paired_list, 0, 0);
    lv_obj_set_style_radius(bluetooth_paired_list, 6, 0);
    lv_obj_set_style_pad_all(bluetooth_paired_list, 4, 0);
    lv_obj_set_layout(bluetooth_paired_list, LV_LAYOUT_NONE);
    lv_obj_set_scroll_momentum(bluetooth_paired_list, false);
    lv_obj_set_scroll_dir(bluetooth_paired_list, LV_DIR_VER);

 for (size_t index = 0; index < kBluetoothScanDeviceLimit; ++index) {
        bluetooth_scan_rows[index] = lv_obj_create(bluetooth_paired_list);
        lv_obj_set_size(bluetooth_scan_rows[index], lv_pct(100),
                        kBluetoothDeviceRowHeight);
        themed_background(bluetooth_scan_rows[index], ColorRole::Primary);
        lv_obj_set_style_border_width(bluetooth_scan_rows[index], 0, 0);
        lv_obj_set_style_radius(bluetooth_scan_rows[index], 5, 0);
        lv_obj_set_style_pad_all(bluetooth_scan_rows[index], 3, 0);
        lv_obj_set_scrollable(bluetooth_scan_rows[index], false);
        bluetooth_scan_labels[index] = make_label(
            bluetooth_scan_rows[index], "", ColorRole::OnPrimary);
        lv_obj_set_pos(bluetooth_scan_labels[index], 5, 1);
        lv_obj_set_size(bluetooth_scan_labels[index],
                        kSmallLandscape ? 244 : 300,
                        kSmallLandscape ? 28 : 38);
        lv_label_set_long_mode(bluetooth_scan_labels[index], LV_LABEL_LONG_DOT);
        bluetooth_scan_connect_buttons[index] = lv_button_create(
            bluetooth_scan_rows[index]);
        lv_obj_set_size(bluetooth_scan_connect_buttons[index],
                        kSmallLandscape ? 30 : 40,
                        kSmallLandscape ? 28 : 34);
        lv_obj_align(bluetooth_scan_connect_buttons[index], LV_ALIGN_RIGHT_MID,
                     -2, 0);
        themed_background(bluetooth_scan_connect_buttons[index],
                          ColorRole::Surface);
        lv_obj_set_style_border_width(bluetooth_scan_connect_buttons[index], 0, 0);
        lv_obj_set_style_radius(bluetooth_scan_connect_buttons[index], 5, 0);
        lv_obj_set_style_opa(bluetooth_scan_connect_buttons[index], LV_OPA_40,
                             LV_STATE_DISABLED);
        lv_obj_add_event_cb(bluetooth_scan_connect_buttons[index],
                            bluetooth_scan_connect_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(index));
        add_focus(group, bluetooth_scan_connect_buttons[index]);
        lv_obj_t* connect_icon = make_label(
            bluetooth_scan_connect_buttons[index], LV_SYMBOL_BLUETOOTH,
            ColorRole::Text);
        lv_obj_set_style_text_font(connect_icon, &lv_font_montserrat_14, 0);
        lv_obj_center(connect_icon);
        lv_obj_set_hidden(bluetooth_scan_rows[index], true);
        ui_build_yield();
    }

    for (size_t index = 0; index < kBluetoothPairedDeviceLimit; ++index) {
        bluetooth_pair_rows[index] = lv_obj_create(bluetooth_paired_list);
        lv_obj_set_size(bluetooth_pair_rows[index], lv_pct(100),
                        kBluetoothDeviceRowHeight);
        themed_background(bluetooth_pair_rows[index], ColorRole::Primary);
        lv_obj_set_style_border_width(bluetooth_pair_rows[index], 0, 0);
        lv_obj_set_style_radius(bluetooth_pair_rows[index], 5, 0);
        lv_obj_set_style_opa(bluetooth_pair_rows[index], LV_OPA_40,
                             LV_STATE_DISABLED);
        lv_obj_set_style_pad_all(bluetooth_pair_rows[index], 3, 0);
        lv_obj_set_scrollable(bluetooth_pair_rows[index], false);
        lv_obj_set_clickable(bluetooth_pair_rows[index], true);
        lv_obj_add_event_cb(bluetooth_pair_rows[index],
                            bluetooth_paired_activate_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(index));
        add_focus(group, bluetooth_pair_rows[index]);
        bluetooth_pair_labels[index] = make_label(
            bluetooth_pair_rows[index], "", ColorRole::OnPrimary);
        lv_obj_set_pos(bluetooth_pair_labels[index], 5, 1);
        lv_obj_set_size(bluetooth_pair_labels[index],
                        kSmallLandscape ? 202 : 342,
                        kSmallLandscape ? 28 : 38);
        lv_label_set_long_mode(bluetooth_pair_labels[index], LV_LABEL_LONG_DOT);
        bluetooth_pair_connect_buttons[index] = lv_button_create(
            bluetooth_pair_rows[index]);
        lv_obj_set_size(bluetooth_pair_connect_buttons[index],
                        kSmallLandscape ? 30 : 40,
                        kSmallLandscape ? 28 : 34);
        lv_obj_align(bluetooth_pair_connect_buttons[index], LV_ALIGN_RIGHT_MID,
                     kSmallLandscape ? -34 : -46, 0);
        themed_background(bluetooth_pair_connect_buttons[index],
                          ColorRole::Surface);
        lv_obj_set_style_border_width(bluetooth_pair_connect_buttons[index], 0, 0);
        lv_obj_set_style_radius(bluetooth_pair_connect_buttons[index], 5, 0);
        lv_obj_add_event_cb(bluetooth_pair_connect_buttons[index],
                            bluetooth_paired_activate_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(index));
        add_focus(group, bluetooth_pair_connect_buttons[index]);
        bluetooth_pair_connect_labels[index] = make_label(
            bluetooth_pair_connect_buttons[index], LV_SYMBOL_BLUETOOTH,
            ColorRole::Text);
        lv_obj_set_style_text_font(bluetooth_pair_connect_labels[index],
                                   &lv_font_montserrat_14, 0);
        lv_obj_center(bluetooth_pair_connect_labels[index]);
        bluetooth_forget_buttons[index] = lv_button_create(
            bluetooth_pair_rows[index]);
        lv_obj_set_size(bluetooth_forget_buttons[index],
                        kSmallLandscape ? 30 : 40,
                        kSmallLandscape ? 28 : 34);
        lv_obj_align(bluetooth_forget_buttons[index], LV_ALIGN_RIGHT_MID, -2, 0);
        themed_background(bluetooth_forget_buttons[index], ColorRole::Surface);
        lv_obj_set_style_border_width(bluetooth_forget_buttons[index], 0, 0);
        lv_obj_set_style_radius(bluetooth_forget_buttons[index], 5, 0);
        lv_obj_add_event_cb(bluetooth_forget_buttons[index], bluetooth_forget_cb,
                            LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(index));
        add_focus(group, bluetooth_forget_buttons[index]);
        lv_obj_t* forget_icon = make_label(
            bluetooth_forget_buttons[index], LV_SYMBOL_TRASH, ColorRole::Text);
        lv_obj_set_style_text_font(forget_icon, &lv_font_montserrat_14, 0);
        lv_obj_center(forget_icon);
        lv_obj_set_hidden(bluetooth_pair_rows[index], true);
        ui_build_yield();
    }
    bluetooth_no_paired_label = make_translated_label(
        bluetooth_paired_list, app::TextId::BluetoothNoDevices,
        ColorRole::Muted);
    lv_obj_center(bluetooth_no_paired_label);

    if constexpr (kSmallLandscape) {
        for (lv_obj_t* object : {bluetooth_settings_connection,
                                 bluetooth_alias_label,
                                 bluetooth_alias_input,
                                 bluetooth_discoverable_label,
                                 bluetooth_settings_status,
                                 bluetooth_paired_heading,
                                 bluetooth_no_paired_label}) {
            lv_obj_set_style_text_font(object, &fusionbeat_font_latin_12, 0);
        }
        for (size_t index = 0; index < kBluetoothScanDeviceLimit; ++index) {
            lv_obj_set_style_text_font(bluetooth_scan_labels[index],
                                       &fusionbeat_font_latin_12, 0);
        }
        for (size_t index = 0; index < kBluetoothPairedDeviceLimit; ++index) {
            lv_obj_set_style_text_font(bluetooth_pair_labels[index],
                                       &fusionbeat_font_latin_12, 0);
        }
    }

    bluetooth_keyboard = lv_keyboard_create(card);
    // Keep the alias field above the first key on all three panel heights.
    constexpr int keyboard_top = kSmallLandscape ? 90 : 60;
    constexpr int keyboard_bottom_gap = kSmallLandscape ? 0 : 4;
    lv_obj_set_size(bluetooth_keyboard,
                    kSmallLandscape ? 300 : 448,
                    kPageContentHeight - keyboard_top - keyboard_bottom_gap);
    lv_obj_align(bluetooth_keyboard, LV_ALIGN_BOTTOM_MID, 0, -keyboard_bottom_gap);
    lv_obj_set_style_bg_opa(bluetooth_keyboard, LV_OPA_COVER, 0);
    // Backspace, shift, left/right and enter are LVGL symbols, not characters
    // from the runtime language font.
    lv_obj_set_style_text_font(bluetooth_keyboard, &lv_font_montserrat_14,
                               LV_PART_ITEMS);
    lv_obj_add_event_cb(bluetooth_keyboard, bluetooth_alias_save_cb,
                        LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(bluetooth_keyboard, bluetooth_alias_keyboard_cancel_cb,
                        LV_EVENT_CANCEL, nullptr);
    add_focus(group, bluetooth_keyboard);
    lv_obj_set_hidden(bluetooth_keyboard, true);
    render_bluetooth_settings();
#endif
}

void weather_keyboard_hide() {
    if (!settings_weather_keyboard) return;
    leave_keyboard(settings_weather_keyboard);
    lv_obj_set_hidden(settings_weather_keyboard, true);
    lv_keyboard_set_textarea(settings_weather_keyboard, nullptr);
}

void weather_location_focus_cb(lv_event_t*) {
    if (!settings_weather_keyboard || !settings_weather_input) return;
    lv_keyboard_set_textarea(settings_weather_keyboard, settings_weather_input);
    lv_keyboard_set_mode(settings_weather_keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_set_hidden(settings_weather_keyboard, false);
    lv_obj_move_foreground(settings_weather_keyboard);
}

void weather_location_clear_cb(lv_event_t*) {
    if (!settings_weather_input) return;
    lv_textarea_set_text(settings_weather_input, "");
    lv_textarea_set_cursor_pos(settings_weather_input, LV_TEXTAREA_CURSOR_LAST);
    weather_location_focus_cb(nullptr);
}

void weather_location_save_cb(lv_event_t*) {
    const char* query = settings_weather_input
        ? lv_textarea_get_text(settings_weather_input) : nullptr;
    if (!net::validWeatherQuery(query)) {
        set_translated_label(settings_weather_status,
                             app::TextId::WeatherLocationNotFound);
        return;
    }
    app::Command command{};
    command.kind = app::CommandKind::SetWeatherLocation;
    if (settings_weather_country &&
        !app::weatherCountryCodeAt(
            lv_dropdown_get_selected(settings_weather_country),
            command.weather_country_code)) {
        set_translated_label(settings_weather_status,
                             app::TextId::SettingsSaveFailed);
        return;
    }
    std::snprintf(command.weather_location, sizeof(command.weather_location),
                  "%s", query);
    if (app::post_command(command)) {
        set_translated_label(settings_weather_status,
                             app::TextId::WeatherLocationSearching);
        weather_keyboard_hide();
    }
}

void weather_keyboard_cancel_cb(lv_event_t*) {
    if (settings_weather_input) {
        lv_textarea_set_text(settings_weather_input, shown_weather.query);
    }
    weather_keyboard_hide();
}

void apply_small_settings_menu_layout() {
    if constexpr (!kSmallLandscape) return;

    auto font12 = [](lv_obj_t* object) {
        if (object) {
            lv_obj_set_style_text_font(object, &fusionbeat_font_latin_12, 0);
        }
    };
    auto dropdown_font12 = [](lv_obj_t* object) {
        if (!object) return;
        lv_obj_set_style_text_font(object, &fusionbeat_font_latin_12,
                                   LV_PART_MAIN);
        lv_obj_set_style_text_font(object, &lv_font_montserrat_14,
                                   LV_PART_INDICATOR);
    };

    font12(settings_menu_title);
    lv_obj_set_size(settings_menu_message, 288, 42);
    lv_obj_set_pos(settings_menu_message, 5, 4);
    font12(settings_menu_message);
    lv_obj_set_size(settings_menu_language_dropdown, 288, 30);
    lv_obj_set_pos(settings_menu_language_dropdown, 5, 52);
    dropdown_font12(settings_menu_language_dropdown);

    // Display: seven controls fit without scrolling in a 198 px content
    // area. Sliders remain tall enough to touch because their extended click
    // area is independent from the visible 8 px track.
    lv_obj_set_size(settings_display_theme_label, 218, 18);
    lv_obj_set_pos(settings_display_theme_label, 4, 2);
    font12(settings_display_theme_label);
    lv_obj_set_size(settings_theme_switch, 40, 20);
    lv_obj_set_pos(settings_theme_switch, 258, 0);
    lv_obj_set_size(settings_display_automatic_theme_label, 232, 18);
    lv_obj_set_pos(settings_display_automatic_theme_label, 4, 27);
    font12(settings_display_automatic_theme_label);
    lv_obj_set_size(settings_automatic_theme_switch, 40, 20);
    lv_obj_set_pos(settings_automatic_theme_switch, 258, 25);
    lv_obj_set_size(settings_display_dim_label, 102, 18);
    lv_obj_set_pos(settings_display_dim_label, 4, 55);
    font12(settings_display_dim_label);
    lv_obj_set_size(settings_display_dim_dropdown, 188, 27);
    lv_obj_set_pos(settings_display_dim_dropdown, 110, 49);
    dropdown_font12(settings_display_dim_dropdown);

    struct SliderRow {
        lv_obj_t* label;
        lv_obj_t* slider;
        lv_obj_t* value;
        int y;
    };
    const SliderRow display_rows[] = {
        {settings_display_brightness_label,
         settings_display_brightness_slider,
         settings_display_brightness_value, 82},
        {settings_display_reduced_brightness_label,
         settings_display_reduced_brightness_slider,
         settings_display_reduced_brightness_value, 109},
    };
    for (const SliderRow& row : display_rows) {
        lv_obj_set_size(row.label, 102, 18);
        lv_obj_set_pos(row.label, 4, row.y);
        font12(row.label);
        lv_obj_set_size(row.slider, 142, 8);
        lv_obj_set_pos(row.slider, 110, row.y + 5);
        lv_obj_set_ext_click_area(row.slider, 7);
        lv_obj_set_size(row.value, 42, 18);
        lv_obj_set_pos(row.value, 256, row.y);
        font12(row.value);
    }
    lv_obj_set_size(settings_display_automatic_brightness_label, 232, 18);
    lv_obj_set_pos(settings_display_automatic_brightness_label, 4, 137);
    font12(settings_display_automatic_brightness_label);
    lv_obj_set_size(settings_automatic_brightness_switch, 40, 20);
    lv_obj_set_pos(settings_automatic_brightness_switch, 258, 134);
    lv_obj_set_size(settings_display_screensaver_label, 102, 18);
    lv_obj_set_pos(settings_display_screensaver_label, 4, 169);
    font12(settings_display_screensaver_label);
    lv_obj_set_size(settings_display_screensaver_dropdown, 188, 27);
    lv_obj_set_pos(settings_display_screensaver_dropdown, 110, 162);
    dropdown_font12(settings_display_screensaver_dropdown);

    // Saved networks use dense native rows rather than scaled 480 px cards.
    lv_obj_set_size(settings_network_status, 296, 18);
    lv_obj_set_pos(settings_network_status, 3, 1);
    font12(settings_network_status);
    lv_obj_set_size(settings_network_list, 300, 174);
    lv_obj_set_pos(settings_network_list, 1, 22);
    lv_obj_set_style_pad_all(settings_network_list, 3, 0);
    for (size_t index = 0; index < std::size(settings_network_rows); ++index) {
        lv_obj_set_size(settings_network_rows[index], 288, 30);
        lv_obj_set_pos(settings_network_rows[index], 0,
                       static_cast<int32_t>(index * 33));
        lv_obj_set_size(settings_network_labels[index], 244, 18);
        lv_obj_align(settings_network_labels[index], LV_ALIGN_LEFT_MID, 4, 0);
        font12(settings_network_labels[index]);
        lv_obj_set_size(settings_network_forget_buttons[index], 30, 24);
        lv_obj_align(settings_network_forget_buttons[index],
                     LV_ALIGN_RIGHT_MID, -1, 0);
    }
    lv_obj_set_size(settings_network_empty_label, 280, 20);
    font12(settings_network_empty_label);

    // DLNA discovery shares the same compact list geometry.
    lv_obj_set_size(settings_dlna_status, 198, 20);
    lv_obj_set_pos(settings_dlna_status, 2, 3);
    font12(settings_dlna_status);
    lv_obj_set_size(settings_dlna_scan, 94, 27);
    lv_obj_set_pos(settings_dlna_scan, 204, 0);
    if (lv_obj_get_child_count(settings_dlna_scan)) {
        font12(lv_obj_get_child(settings_dlna_scan, 0));
    }
    lv_obj_set_size(settings_dlna_list, 300, 122);
    lv_obj_set_pos(settings_dlna_list, 1, 31);
    lv_obj_set_style_pad_all(settings_dlna_list, 3, 0);
    for (size_t index = 0; index < net::DlnaService::kMaximumServers; ++index) {
        lv_obj_set_size(settings_dlna_rows[index], 288, 40);
        lv_obj_set_pos(settings_dlna_rows[index], 0,
                       static_cast<int32_t>(index * 43));
        lv_obj_set_size(settings_dlna_labels[index], 276, 34);
        font12(settings_dlna_labels[index]);
    }
    lv_obj_set_size(settings_dlna_open, 190, 27);
    lv_obj_set_pos(settings_dlna_open, 55, 158);
    if (lv_obj_get_child_count(settings_dlna_open)) {
        font12(lv_obj_get_child(settings_dlna_open, 0));
    }
    lv_obj_set_size(settings_dlna_hint, 296, 16);
    lv_obj_set_pos(settings_dlna_hint, 3, 184);
    font12(settings_dlna_hint);

    // Weather input already has small geometry; match its typography too.
    for (lv_obj_t* object : {settings_weather_country_label,
                             settings_weather_status,
                             settings_weather_provider}) {
        font12(object);
    }
    lv_obj_set_style_text_font(settings_weather_input,
                               &fusionbeat_font_latin_12, LV_PART_MAIN);
    dropdown_font12(settings_weather_country);

    // LED controls use the same label/field grid as Display.
    lv_obj_set_size(settings_led_enabled_label, 230, 18);
    lv_obj_set_pos(settings_led_enabled_label, 4, 4);
    font12(settings_led_enabled_label);
    lv_obj_set_size(settings_led_enabled_switch, 40, 20);
    lv_obj_set_pos(settings_led_enabled_switch, 258, 1);
    lv_obj_set_size(settings_led_effect_label, 102, 18);
    lv_obj_set_pos(settings_led_effect_label, 4, 35);
    font12(settings_led_effect_label);
    lv_obj_set_size(settings_led_effect_dropdown, 188, 27);
    lv_obj_set_pos(settings_led_effect_dropdown, 110, 29);
    dropdown_font12(settings_led_effect_dropdown);
    const SliderRow led_rows[] = {
        {settings_led_brightness_label, settings_led_brightness_slider,
         settings_led_brightness_value, 70},
        {settings_led_count_label, settings_led_count_slider,
         settings_led_count_value, 106},
    };
    for (const SliderRow& row : led_rows) {
        lv_obj_set_size(row.label, 102, 18);
        lv_obj_set_pos(row.label, 4, row.y);
        font12(row.label);
        lv_obj_set_size(row.slider, 142, 8);
        lv_obj_set_pos(row.slider, 110, row.y + 5);
        lv_obj_set_ext_click_area(row.slider, 7);
        lv_obj_set_size(row.value, 42, 18);
        lv_obj_set_pos(row.value, 256, row.y);
        font12(row.value);
    }
    lv_obj_set_size(settings_led_screensaver_label, 230, 18);
    lv_obj_set_pos(settings_led_screensaver_label, 4, 147);
    font12(settings_led_screensaver_label);
    lv_obj_set_size(settings_led_screensaver_switch, 40, 20);
    lv_obj_set_pos(settings_led_screensaver_switch, 258, 144);

    // About page: one compact, readable line per diagnostic value.
    lv_obj_set_size(settings_diagnostics_about, 296, 22);
    lv_obj_set_pos(settings_diagnostics_about, 3, 2);
    lv_obj_set_style_text_font(settings_diagnostics_about,
                               &fusionbeat_font_latin_14, 0);
    lv_obj_t* diagnostic_lines[] = {
        settings_diagnostics_firmware, settings_diagnostics_build,
        settings_diagnostics_chip, settings_diagnostics_memory,
        settings_diagnostics_temperature,
    };
    for (size_t index = 0; index < std::size(diagnostic_lines); ++index) {
        lv_obj_set_size(diagnostic_lines[index], 296, 21);
        lv_obj_set_pos(diagnostic_lines[index], 3,
                       26 + static_cast<int32_t>(index * 25));
        font12(diagnostic_lines[index]);
    }

    // Additional features: preserve every TTS control without relying on a
    // scrollable page.
    lv_obj_set_size(settings_namedays_label, 220, 18);
    lv_obj_set_pos(settings_namedays_label, 4, 2);
    font12(settings_namedays_label);
    lv_obj_set_size(settings_namedays_switch, 40, 20);
    lv_obj_set_pos(settings_namedays_switch, 258, 0);
    lv_obj_set_size(settings_namedays_status, 296, 18);
    lv_obj_set_pos(settings_namedays_status, 3, 25);
    font12(settings_namedays_status);
    lv_obj_set_size(settings_clock_tts_label, 220, 18);
    lv_obj_set_pos(settings_clock_tts_label, 4, 49);
    font12(settings_clock_tts_label);
    lv_obj_set_size(settings_clock_tts_switch, 40, 20);
    lv_obj_set_pos(settings_clock_tts_switch, 258, 47);
    lv_obj_set_size(settings_clock_tts_interval_label, 132, 18);
    lv_obj_set_pos(settings_clock_tts_interval_label, 4, 78);
    font12(settings_clock_tts_interval_label);
    lv_obj_set_size(settings_clock_tts_interval_dropdown, 150, 27);
    lv_obj_set_pos(settings_clock_tts_interval_dropdown, 148, 72);
    dropdown_font12(settings_clock_tts_interval_dropdown);
    lv_obj_set_size(settings_clock_tts_quiet_label, 220, 18);
    lv_obj_set_pos(settings_clock_tts_quiet_label, 4, 108);
    font12(settings_clock_tts_quiet_label);
    lv_obj_set_size(settings_clock_tts_quiet_switch, 40, 20);
    lv_obj_set_pos(settings_clock_tts_quiet_switch, 258, 105);
    lv_obj_set_size(settings_clock_tts_from_dropdown, 72, 27);
    lv_obj_set_pos(settings_clock_tts_from_dropdown, 4, 137);
    dropdown_font12(settings_clock_tts_from_dropdown);
    lv_obj_set_size(settings_clock_tts_from_label, 24, 18);
    lv_obj_set_pos(settings_clock_tts_from_label, 78, 143);
    font12(settings_clock_tts_from_label);
    lv_obj_set_size(settings_clock_tts_to_dropdown, 72, 27);
    lv_obj_set_pos(settings_clock_tts_to_dropdown, 105, 137);
    dropdown_font12(settings_clock_tts_to_dropdown);
    lv_obj_set_size(settings_clock_tts_to_label, 22, 18);
    lv_obj_set_pos(settings_clock_tts_to_label, 180, 143);
    font12(settings_clock_tts_to_label);
    lv_obj_set_size(settings_clock_tts_test, 88, 27);
    lv_obj_set_pos(settings_clock_tts_test, 210, 137);
    font12(settings_clock_tts_test_label);
}

void build_settings_menu_overlay() {
    using app::ui_contract::OverlayId;
    lv_group_t* group = overlay_focus_groups[app::ui_contract::index(
        OverlayId::SettingsMenu)];

    lv_obj_t* root = lv_obj_create(lv_layer_top());
    lv_obj_set_size(root, board::kWidth, board::kHeight);
    lv_obj_set_pos(root, 0, 0);
    themed_background(root, ColorRole::Background);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    if constexpr (kCompactLandscape || kSmallLandscape)
        lv_obj_set_style_pad_all(root, kPageOuterPadding, 0);
    else
        lv_obj_set_style_pad_all(root, 8, 0);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_hidden(root, true);
    bind_overlay(OverlayId::SettingsMenu, root);

    lv_obj_t* header = lv_obj_create(root);
    lv_obj_set_size(header, lv_pct(100), kPageHeaderHeight);
    lv_obj_set_pos(header, 0, 0);
    themed_background(header, ColorRole::Surface);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_radius(header, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(header,
                             (kCompactLandscape || kSmallLandscape) ? 0 : 2,
                             0);
    lv_obj_set_scrollable(header, false);

    lv_obj_t* card = lv_obj_create(root);
    settings_menu_card = card;
    lv_obj_set_size(card, lv_pct(100), kPageContentHeight);
    lv_obj_set_pos(card, 0, kPageContentY);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_radius(card, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 3 :
                             (kCompactLandscape ? 4 : 12), 0);
    lv_obj_set_scrollable(card, false);

    settings_menu_title = make_translated_label(
        header, app::TextId::LanguageLabel, ColorRole::Accent);
    lv_obj_set_size(settings_menu_title, kSmallLandscape ? 150 : 236, 22);
    lv_obj_align(settings_menu_title, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_text_align(settings_menu_title, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(settings_menu_title, LV_LABEL_LONG_DOT);

    lv_obj_t* page_clock = make_label(header, "--:--", ColorRole::Text);
    lv_obj_set_size(page_clock, kSmallLandscape ? 54 : 76, 22);
    lv_obj_align(page_clock, LV_ALIGN_RIGHT_MID, -4, 0);
    lv_obj_set_style_text_align(page_clock, LV_TEXT_ALIGN_RIGHT, 0);
    bind_value(app::ui_contract::ValueId::Clock, page_clock);

    settings_menu_close = make_icon_button(
        header, LV_SYMBOL_LEFT, kSmallLandscape ? 44 : 58,
        kSmallLandscape ? 30 : 34,
        app::ui_contract::ControlId::Back,
        app::ui_contract::ActionId::Back, group);
    lv_obj_align(settings_menu_close, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_ext_click_area(settings_menu_close, 12);
    style_header_button(settings_menu_close);
    extend_small_back_target(card, settings_menu_close, true);

    settings_menu_home = make_icon_button(
        header, LV_SYMBOL_HOME, kSmallLandscape ? 36 : 42,
        kSmallLandscape ? 30 : 34,
        app::ui_contract::ControlId::Home,
        app::ui_contract::ActionId::OpenPlayer, group);
    lv_obj_align(settings_menu_home, LV_ALIGN_LEFT_MID,
                 kSmallLandscape ? 44 : 60, 0);
    lv_obj_set_ext_click_area(settings_menu_home, 3);
    style_header_button(settings_menu_home);

    settings_menu_message = make_translated_label(
        card, app::TextId::SettingsChooseLanguage, ColorRole::Text);
    lv_obj_set_size(settings_menu_message, kSmallLandscape ? 294 : 420,
                    kSmallLandscape ? 92 : 100);
    lv_obj_set_pos(settings_menu_message, kSmallLandscape ? 4 : 10,
                   kSmallLandscape ? 54 : 88);
    lv_label_set_long_mode(settings_menu_message, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(settings_menu_message, LV_TEXT_ALIGN_CENTER, 0);

    settings_namedays_label = make_translated_label(
        card, app::TextId::NamedaysEnabledLabel, ColorRole::Text);
    lv_obj_set_size(settings_namedays_label, 330, 28);
    lv_obj_set_pos(settings_namedays_label, 12, 38);
    settings_namedays_switch = lv_switch_create(card);
    lv_obj_set_size(settings_namedays_switch,
                    kCompactLandscape ? 46 : 54,
                    kCompactLandscape ? 24 : 28);
    lv_obj_set_pos(settings_namedays_switch, 356, 36);
    themed_background(settings_namedays_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));
    lv_obj_set_style_opa(settings_namedays_switch, LV_OPA_40,
                         LV_STATE_DISABLED);
    lv_obj_add_event_cb(settings_namedays_switch, namedays_switch_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(group, settings_namedays_switch);

    settings_namedays_status = make_translated_label(
        card, app::TextId::NamedaysMissing, ColorRole::Accent);
    lv_obj_set_size(settings_namedays_status, 420, 30);
    lv_obj_set_pos(settings_namedays_status, 6, 88);
    lv_obj_set_style_text_align(settings_namedays_status,
                                LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(settings_namedays_status, LV_LABEL_LONG_DOT);
    settings_namedays_hint = make_translated_label(
        card, app::TextId::NamedaysWebHint, ColorRole::Muted);
    lv_obj_set_size(settings_namedays_hint, 420, 54);
    lv_obj_set_pos(settings_namedays_hint, 6, 132);
    lv_obj_set_style_text_align(settings_namedays_hint,
                                LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(settings_namedays_hint, LV_LABEL_LONG_WRAP);

    // Additional features deliberately share one compact, non-scrolling
    // page. Name days occupy the upper strip; the TTS clock retains enough
    // space for touch and encoder operation below it.
    lv_obj_set_pos(settings_namedays_label, 12, 2);
    lv_obj_set_pos(settings_namedays_switch, 356, 0);
    lv_obj_set_size(settings_namedays_status, 420, 24);
    lv_obj_set_pos(settings_namedays_status, 6, 35);

    settings_clock_tts_label = make_translated_label(
        card, app::TextId::ClockTtsEnabledLabel, ColorRole::Text);
    lv_obj_set_size(settings_clock_tts_label, 330, 28);
    lv_obj_set_pos(settings_clock_tts_label, 12, 65);
    settings_clock_tts_switch = lv_switch_create(card);
    lv_obj_set_size(settings_clock_tts_switch,
                    kCompactLandscape ? 46 : 54,
                    kCompactLandscape ? 24 : 28);
    lv_obj_set_pos(settings_clock_tts_switch, 356, 63);
    themed_background(settings_clock_tts_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));
    lv_obj_add_event_cb(settings_clock_tts_switch, clock_tts_enabled_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);

    settings_clock_tts_interval_label = make_translated_label(
        card, app::TextId::ClockTtsIntervalLabel, ColorRole::Text);
    lv_obj_set_size(settings_clock_tts_interval_label, 195, 28);
    lv_obj_set_pos(settings_clock_tts_interval_label, 12, 105);
    settings_clock_tts_interval_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_clock_tts_interval_dropdown, 190, 34);
    lv_obj_set_pos(settings_clock_tts_interval_dropdown, 220, 98);
    lv_dropdown_set_options(settings_clock_tts_interval_dropdown,
                            "15 min\n30 min\n60 min");
    lv_obj_add_event_cb(settings_clock_tts_interval_dropdown,
                        clock_tts_interval_cb, LV_EVENT_VALUE_CHANGED,
                        nullptr);

    settings_clock_tts_quiet_label = make_translated_label(
        card, app::TextId::ClockTtsQuietLabel, ColorRole::Text);
    lv_obj_set_size(settings_clock_tts_quiet_label, 330, 28);
    lv_obj_set_pos(settings_clock_tts_quiet_label, 12, 147);
    settings_clock_tts_quiet_switch = lv_switch_create(card);
    lv_obj_set_size(settings_clock_tts_quiet_switch,
                    kCompactLandscape ? 46 : 54,
                    kCompactLandscape ? 24 : 28);
    lv_obj_set_pos(settings_clock_tts_quiet_switch, 356, 143);
    themed_background(settings_clock_tts_quiet_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));
    lv_obj_add_event_cb(settings_clock_tts_quiet_switch, clock_tts_quiet_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);

    char time_options[289]{};
    size_t time_options_used = 0;
    for (uint16_t slot = 0; slot < 48; ++slot) {
        time_options_used += static_cast<size_t>(std::snprintf(
            time_options + time_options_used,
            sizeof(time_options) - time_options_used,
            slot == 47 ? "%02u:%02u" : "%02u:%02u\n",
            static_cast<unsigned>(slot / 2),
            static_cast<unsigned>((slot % 2) * 30)));
    }
    settings_clock_tts_from_label = make_translated_label(
        card, app::TextId::ClockTtsFromLabel, ColorRole::Muted);
    lv_obj_set_size(settings_clock_tts_from_label, 42, 24);
    lv_obj_set_pos(settings_clock_tts_from_label, 120, 191);
    settings_clock_tts_from_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_clock_tts_from_dropdown, 104,
                    kClockTtsFieldHeight);
    lv_obj_set_pos(settings_clock_tts_from_dropdown, 12, 183);
    lv_dropdown_set_options(settings_clock_tts_from_dropdown, time_options);
    lv_obj_add_event_cb(settings_clock_tts_from_dropdown,
                        clock_tts_quiet_time_cb, LV_EVENT_VALUE_CHANGED,
                        nullptr);
    settings_clock_tts_to_label = make_translated_label(
        card, app::TextId::ClockTtsToLabel, ColorRole::Muted);
    lv_obj_set_size(settings_clock_tts_to_label, 36, 24);
    lv_obj_set_pos(settings_clock_tts_to_label, 280, 191);
    settings_clock_tts_to_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_clock_tts_to_dropdown, 104,
                    kClockTtsFieldHeight);
    lv_obj_set_pos(settings_clock_tts_to_dropdown, 170, 183);
    lv_dropdown_set_options(settings_clock_tts_to_dropdown, time_options);
    lv_obj_add_event_cb(settings_clock_tts_to_dropdown,
                        clock_tts_quiet_time_cb, LV_EVENT_VALUE_CHANGED,
                        nullptr);

    settings_clock_tts_test = lv_button_create(card);
    lv_obj_set_size(settings_clock_tts_test, 82, kClockTtsFieldHeight);
    lv_obj_set_pos(settings_clock_tts_test, 328, 183);
    themed_background(settings_clock_tts_test, ColorRole::Primary);
    lv_obj_set_style_border_width(settings_clock_tts_test, 0, 0);
    lv_obj_set_style_radius(settings_clock_tts_test, 6, 0);
    // LVGL's button theme adds a shadow and inner padding that make a button
    // look taller than an adjacent dropdown even when their object heights
    // are identical.  Keep this field-row action visually flush on every
    // supported display profile.
    lv_obj_set_style_shadow_width(settings_clock_tts_test, 0, 0);
    lv_obj_set_style_pad_all(settings_clock_tts_test, 0, 0);
    lv_obj_add_event_cb(settings_clock_tts_test, clock_tts_test_cb,
                        LV_EVENT_CLICKED, nullptr);
    settings_clock_tts_test_label = make_translated_label(
        settings_clock_tts_test, app::TextId::ClockTtsTest,
        ColorRole::OnPrimary);
    lv_obj_center(settings_clock_tts_test_label);

    settings_network_status = make_translated_label(
        card, app::TextId::WifiSavedNetworks, ColorRole::Muted);
    lv_obj_set_size(settings_network_status, 350, 20);
    lv_obj_set_pos(settings_network_status, 10, 39);
    lv_label_set_long_mode(settings_network_status, LV_LABEL_LONG_DOT);

    settings_network_list = lv_obj_create(card);
    lv_obj_set_size(settings_network_list, 380, 160);
    lv_obj_set_pos(settings_network_list, 6, 62);
    themed_background(settings_network_list, ColorRole::Background);
    lv_obj_set_style_border_width(settings_network_list, 0, 0);
    lv_obj_set_style_radius(settings_network_list, 6, 0);
    lv_obj_set_style_pad_all(settings_network_list, 4, 0);
    lv_obj_set_scroll_dir(settings_network_list, LV_DIR_VER);
    lv_obj_set_scroll_momentum(settings_network_list, false);

    for (size_t index = 0; index < std::size(settings_network_rows); ++index) {
        settings_network_rows[index] = lv_obj_create(settings_network_list);
        lv_obj_set_size(settings_network_rows[index], 362, 38);
        lv_obj_set_pos(settings_network_rows[index], 0,
                       static_cast<int32_t>(index * 42));
        themed_background(settings_network_rows[index], ColorRole::Primary);
        lv_obj_set_style_border_width(settings_network_rows[index], 0, 0);
        lv_obj_set_style_radius(settings_network_rows[index], 5, 0);
        lv_obj_set_style_pad_all(settings_network_rows[index], 3, 0);
        lv_obj_set_scrollable(settings_network_rows[index], false);
        settings_network_labels[index] = make_label(
            settings_network_rows[index], "", ColorRole::OnPrimary);
        lv_obj_set_size(settings_network_labels[index], 300, 24);
        lv_obj_align(settings_network_labels[index], LV_ALIGN_LEFT_MID, 5, 0);
        lv_label_set_long_mode(settings_network_labels[index],
                               LV_LABEL_LONG_DOT);

        settings_network_forget_buttons[index] = lv_button_create(
            settings_network_rows[index]);
        lv_obj_set_size(settings_network_forget_buttons[index], 38, 30);
        lv_obj_align(settings_network_forget_buttons[index],
                     LV_ALIGN_RIGHT_MID, -1, 0);
        themed_background(settings_network_forget_buttons[index],
                          ColorRole::Surface);
        lv_obj_set_style_border_width(settings_network_forget_buttons[index],
                                      0, 0);
        lv_obj_set_style_radius(settings_network_forget_buttons[index], 5, 0);
        lv_obj_add_event_cb(settings_network_forget_buttons[index],
                            settings_network_forget_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(index));
        lv_obj_t* trash = make_label(settings_network_forget_buttons[index],
                                     LV_SYMBOL_TRASH, ColorRole::Text);
        lv_obj_set_style_text_font(trash, &lv_font_montserrat_14, 0);
        lv_obj_center(trash);
        lv_obj_set_hidden(settings_network_rows[index], true);
    }
    settings_network_empty_label = make_translated_label(
        settings_network_list, app::TextId::WifiNoSavedNetworks,
        ColorRole::Muted);
    lv_obj_set_size(settings_network_empty_label, 340, 24);
    lv_obj_set_style_text_align(settings_network_empty_label,
                                LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(settings_network_empty_label, LV_ALIGN_CENTER, 0, 0);

    settings_dlna_status = make_translated_label(
        card, app::TextId::DlnaNotScanned, ColorRole::Muted);
    lv_obj_set_size(settings_dlna_status, 310, 24);
    lv_obj_set_pos(settings_dlna_status, 6, 7);
    lv_label_set_long_mode(settings_dlna_status, LV_LABEL_LONG_DOT);

    settings_dlna_scan = lv_button_create(card);
    lv_obj_set_size(settings_dlna_scan, 104, 34);
    lv_obj_set_pos(settings_dlna_scan, 324, 1);
    themed_background(settings_dlna_scan, ColorRole::Primary);
    lv_obj_set_style_border_width(settings_dlna_scan, 0, 0);
    lv_obj_set_style_radius(settings_dlna_scan, 6, 0);
    lv_obj_add_event_cb(settings_dlna_scan, settings_dlna_scan_cb,
                        LV_EVENT_CLICKED, nullptr);
    lv_obj_t* dlna_scan_label = make_translated_label(
        settings_dlna_scan, app::TextId::DlnaScanLabel,
        ColorRole::OnPrimary);
    lv_obj_center(dlna_scan_label);

    settings_dlna_list = lv_obj_create(card);
    lv_obj_set_size(settings_dlna_list, 428, 126);
    lv_obj_set_pos(settings_dlna_list, 6, 40);
    themed_background(settings_dlna_list, ColorRole::Background);
    lv_obj_set_style_border_width(settings_dlna_list, 0, 0);
    lv_obj_set_style_radius(settings_dlna_list, 6, 0);
    lv_obj_set_style_pad_all(settings_dlna_list, 4, 0);
    lv_obj_set_scroll_dir(settings_dlna_list, LV_DIR_VER);
    lv_obj_set_scroll_momentum(settings_dlna_list, false);
    lv_obj_set_scroll_elastic(settings_dlna_list, false);
    for (size_t index = 0; index < net::DlnaService::kMaximumServers; ++index) {
        settings_dlna_rows[index] = lv_button_create(settings_dlna_list);
        lv_obj_set_size(settings_dlna_rows[index], 410, 50);
        lv_obj_set_pos(settings_dlna_rows[index], 0,
                       static_cast<int32_t>(index * 54));
        themed_background(settings_dlna_rows[index], ColorRole::Primary);
        themed_background(settings_dlna_rows[index], ColorRole::Active,
                          LV_STATE_CHECKED);
        lv_obj_set_style_border_width(settings_dlna_rows[index], 0, 0);
        lv_obj_set_style_radius(settings_dlna_rows[index], 5, 0);
        lv_obj_set_scrollable(settings_dlna_rows[index], false);
        lv_obj_add_event_cb(settings_dlna_rows[index],
                            settings_dlna_server_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(index));
        settings_dlna_labels[index] = make_label(
            settings_dlna_rows[index], "", ColorRole::OnPrimary);
        lv_obj_set_size(settings_dlna_labels[index], 390, 42);
        lv_obj_align(settings_dlna_labels[index], LV_ALIGN_LEFT_MID, 2, 0);
        lv_label_set_long_mode(settings_dlna_labels[index], LV_LABEL_LONG_DOT);
        lv_obj_set_hidden(settings_dlna_rows[index], true);
    }

    settings_dlna_open = lv_button_create(card);
    lv_obj_set_size(settings_dlna_open, 220, 34);
    lv_obj_set_pos(settings_dlna_open, 110, 171);
    themed_background(settings_dlna_open, ColorRole::Primary);
    lv_obj_set_style_border_width(settings_dlna_open, 0, 0);
    lv_obj_set_style_radius(settings_dlna_open, 6, 0);
    lv_obj_add_event_cb(settings_dlna_open, settings_dlna_open_cb,
                        LV_EVENT_CLICKED, nullptr);
    lv_obj_t* dlna_open_label = make_translated_label(
        settings_dlna_open, app::TextId::DlnaOpenLibrary,
        ColorRole::OnPrimary);
    lv_obj_center(dlna_open_label);
    lv_obj_set_hidden(settings_dlna_open, true);

    settings_dlna_hint = make_translated_label(
        card, app::TextId::DlnaBrowseHint, ColorRole::Muted);
    lv_obj_set_size(settings_dlna_hint, 420, 34);
    lv_obj_set_pos(settings_dlna_hint, 10, 209);
    lv_label_set_long_mode(settings_dlna_hint, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(settings_dlna_hint, LV_TEXT_ALIGN_CENTER, 0);

    settings_weather_country_label = make_translated_label(
        card, app::TextId::WeatherCountryLabel, ColorRole::Muted);
    lv_obj_set_size(settings_weather_country_label,
                    kSmallLandscape ? 68 : 95, 20);
    lv_obj_set_pos(settings_weather_country_label,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 0 : 18);

    settings_weather_country = lv_dropdown_create(card);
    lv_obj_set_size(settings_weather_country,
                    kSmallLandscape ? 70 : 95,
                    kSmallLandscape ? 32 : 40);
    lv_obj_set_pos(settings_weather_country,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 20 : 42);
    lv_obj_set_style_text_font(settings_weather_country,
                               &fusionbeat_font_latin_14, LV_PART_MAIN);
    // The dropdown caption uses the extended Latin font, but its chevron is
    // an LVGL symbol and must be rendered with the symbol-bearing font.
    lv_obj_set_style_text_font(settings_weather_country,
                               &lv_font_montserrat_14, LV_PART_INDICATOR);
    themed_background(settings_weather_country, ColorRole::Primary);
    themed_text(settings_weather_country, ColorRole::OnPrimary);
    lv_obj_set_style_radius(settings_weather_country, 6, 0);
    lv_dropdown_set_dir(settings_weather_country, LV_DIR_BOTTOM);
    lv_obj_add_event_cb(settings_weather_country, weather_country_changed_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);
    update_weather_country_options();

    settings_weather_input = lv_textarea_create(card);
    lv_obj_set_size(settings_weather_input,
                    kSmallLandscape ? 154 : 190,
                    kSmallLandscape ? 32 : 40);
    lv_obj_set_pos(settings_weather_input,
                   kSmallLandscape ? 76 : 107,
                   kSmallLandscape ? 20 : 42);
    lv_textarea_set_one_line(settings_weather_input, true);
    lv_textarea_set_max_length(settings_weather_input, 63);
    lv_textarea_set_placeholder_text(
        settings_weather_input,
        translated(app::TextId::WeatherLocationPrompt));
    lv_obj_set_style_text_font(settings_weather_input,
                               &fusionbeat_font_latin_14, LV_PART_MAIN);
    // Match the adjacent dropdown and buttons exactly.  Keeping the field
    // visually flat also prevents LVGL's default textarea border from making
    // this one control appear taller than the rest of the row.
    themed_background(settings_weather_input, ColorRole::Surface);
    themed_text(settings_weather_input, ColorRole::Text);
    lv_obj_set_style_border_width(settings_weather_input, 0, 0);
    lv_obj_set_style_radius(settings_weather_input, 6, 0);
    lv_obj_set_style_pad_all(settings_weather_input,
                             kSmallLandscape ? 5 : 8, 0);
    lv_obj_set_scroll_on_focus(settings_weather_input, false);
    lv_obj_add_event_cb(settings_weather_input, weather_location_focus_cb,
                        LV_EVENT_CLICKED, nullptr);

    settings_weather_clear = lv_button_create(card);
    lv_obj_set_size(settings_weather_clear,
                    kSmallLandscape ? 32 : 38,
                    kSmallLandscape ? 32 : 40);
    lv_obj_set_pos(settings_weather_clear,
                   kSmallLandscape ? 234 : 303,
                   kSmallLandscape ? 20 : 42);
    themed_background(settings_weather_clear, ColorRole::Surface);
    lv_obj_set_style_border_width(settings_weather_clear, 0, 0);
    lv_obj_set_style_radius(settings_weather_clear, 6, 0);
    lv_obj_add_event_cb(settings_weather_clear, weather_location_clear_cb,
                        LV_EVENT_CLICKED, nullptr);
    lv_obj_t* weather_clear_icon = make_label(
        settings_weather_clear, LV_SYMBOL_CLOSE, ColorRole::Text);
    lv_obj_set_style_text_font(weather_clear_icon, &lv_font_montserrat_14, 0);
    lv_obj_center(weather_clear_icon);

    settings_weather_save = lv_button_create(card);
    lv_obj_set_size(settings_weather_save,
                    kSmallLandscape ? 32 : 40,
                    kSmallLandscape ? 32 : 40);
    lv_obj_set_pos(settings_weather_save,
                   kSmallLandscape ? 270 : 347,
                   kSmallLandscape ? 20 : 42);
    themed_background(settings_weather_save, ColorRole::Primary);
    lv_obj_set_style_border_width(settings_weather_save, 0, 0);
    lv_obj_set_style_radius(settings_weather_save, 6, 0);
    lv_obj_add_event_cb(settings_weather_save, weather_location_save_cb,
                        LV_EVENT_CLICKED, nullptr);
    // LVGL has no stock search symbol.  Draw a tiny theme-aware vector lens so
    // the action stays language-independent and remains crisp on the ST7796.
    lv_obj_t* weather_search_lens = lv_obj_create(settings_weather_save);
    lv_obj_set_size(weather_search_lens, 16, 16);
    lv_obj_align(weather_search_lens, LV_ALIGN_CENTER, -3, -3);
    lv_obj_set_style_bg_opa(weather_search_lens, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(weather_search_lens, 0, 0);
    lv_obj_set_style_radius(weather_search_lens, LV_RADIUS_CIRCLE, 0);
    themed_outline(weather_search_lens, ColorRole::OnPrimary);
    lv_obj_set_style_outline_width(weather_search_lens, 2, 0);
    lv_obj_set_style_outline_pad(weather_search_lens, 0, 0);
    lv_obj_set_clickable(weather_search_lens, false);
    lv_obj_set_scrollable(weather_search_lens, false);

    static lv_point_precise_t weather_search_handle_points[] = {
        {0, 0}, {7, 7},
    };
    lv_obj_t* weather_search_handle = lv_line_create(settings_weather_save);
    lv_line_set_points(weather_search_handle, weather_search_handle_points,
                       std::size(weather_search_handle_points));
    themed_line(weather_search_handle, ColorRole::OnPrimary);
    lv_obj_set_style_line_width(weather_search_handle, 3, 0);
    lv_obj_set_style_line_rounded(weather_search_handle, true, 0);
    lv_obj_align(weather_search_handle, LV_ALIGN_CENTER, 7, 7);
    lv_obj_set_clickable(weather_search_handle, false);
    lv_obj_set_scrollable(weather_search_handle, false);

    settings_weather_status = make_translated_label(
        card, app::TextId::WeatherConfigure, ColorRole::Text);
    lv_obj_set_size(settings_weather_status,
                    kSmallLandscape ? 300 : 370,
                    kSmallLandscape ? 38 : 42);
    lv_obj_set_pos(settings_weather_status,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 58 : 94);
    lv_label_set_long_mode(settings_weather_status, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(settings_weather_status, LV_TEXT_ALIGN_CENTER, 0);

    const int units_y = kSmallLandscape ? 100 : 140;
    settings_weather_units_label = make_translated_label(
        card, app::TextId::WeatherUnitsLabel, ColorRole::Text);
    lv_obj_set_size(settings_weather_units_label, kSmallLandscape ? 144 : 185, 22);
    lv_obj_set_pos(settings_weather_units_label, kSmallLandscape ? 2 : 6,
                   units_y + (kSmallLandscape ? 6 : 10));
    lv_obj_set_style_text_font(settings_weather_units_label, &fusionbeat_font_latin_14, 0);
    settings_weather_units = lv_dropdown_create(card);
    lv_obj_set_size(settings_weather_units, kSmallLandscape ? 155 : 180, kSmallLandscape ? 32 : 40);
    lv_obj_set_pos(settings_weather_units, kSmallLandscape ? 148 : 196, units_y);
    lv_obj_set_style_text_font(settings_weather_units, &fusionbeat_font_latin_14, LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_weather_units, &lv_font_montserrat_14, LV_PART_INDICATOR);
    themed_background(settings_weather_units, ColorRole::Primary);
    themed_text(settings_weather_units, ColorRole::OnPrimary);
    lv_dropdown_set_dir(settings_weather_units, LV_DIR_TOP);
    lv_obj_add_event_cb(settings_weather_units, weather_units_changed_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    update_weather_country_options();

    settings_weather_provider = make_translated_label(
        card, app::TextId::WeatherProviderNote, ColorRole::Muted);
    lv_obj_set_size(settings_weather_provider,
                    kSmallLandscape ? 300 : 370, 20);
    lv_obj_set_pos(settings_weather_provider,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 102 : 155);
    lv_obj_set_style_text_align(settings_weather_provider,
                                LV_TEXT_ALIGN_CENTER, 0);

    settings_menu_language_dropdown = make_language_dropdown(card, group);
    lv_obj_set_size(settings_menu_language_dropdown, 300, 38);
    lv_obj_align(settings_menu_language_dropdown, LV_ALIGN_TOP_MID, 0, 22);

    settings_theme_switch = lv_switch_create(card);
    lv_obj_set_size(settings_theme_switch, kCompactLandscape ? 46 : 54,
                    kCompactLandscape ? 24 : 30);
    lv_obj_set_pos(settings_theme_switch,
                   kCompactLandscape ? 368 : 360,
                   kCompactLandscape ? 2 : 6);
    themed_background(settings_theme_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));
    lv_obj_add_event_cb(settings_theme_switch, theme_switch_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(group, settings_theme_switch);

    settings_display_theme_label = make_translated_label(
        card, app::TextId::DisplayThemeLabel, ColorRole::Muted);
    lv_obj_set_size(settings_display_theme_label, 126, 22);
    lv_obj_set_pos(settings_display_theme_label, 6,
                   kCompactLandscape ? 4 : 12);
    lv_obj_set_style_opa(settings_display_theme_label, LV_OPA_40,
                         LV_STATE_DISABLED);

    settings_automatic_theme_switch = lv_switch_create(card);
    lv_obj_set_size(settings_automatic_theme_switch,
                    kCompactLandscape ? 46 : 54,
                    kCompactLandscape ? 24 : 30);
    lv_obj_set_pos(settings_automatic_theme_switch,
                   kCompactLandscape ? 368 : 360,
                   kCompactLandscape ? 31 : 38);
    themed_background(settings_automatic_theme_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));
    lv_obj_add_event_cb(settings_automatic_theme_switch,
                        automatic_theme_switch_cb, LV_EVENT_VALUE_CHANGED,
                        nullptr);
    add_focus(group, settings_automatic_theme_switch);

    settings_display_automatic_theme_label = make_translated_label(
        card, app::TextId::DisplayAutomaticThemeLabel, ColorRole::Muted);
    lv_obj_set_size(settings_display_automatic_theme_label, 220, 22);
    lv_obj_set_pos(settings_display_automatic_theme_label, 6,
                   kCompactLandscape ? 33 : 44);
    lv_obj_set_style_opa(settings_display_automatic_theme_label, LV_OPA_40,
                         LV_STATE_DISABLED);

    settings_display_dim_label = make_translated_label(
        card, app::TextId::DisplayDimAfterLabel, ColorRole::Muted);
    lv_obj_set_size(settings_display_dim_label, 126, 22);
    lv_obj_set_pos(settings_display_dim_label, 6,
                   kCompactLandscape ? 65 : 77);
    settings_display_dim_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_display_dim_dropdown, 240,
                    kCompactLandscape ? 28 : 32);
    lv_obj_set_pos(settings_display_dim_dropdown, 140,
                   kCompactLandscape ? 59 : 70);
    lv_obj_set_style_text_font(settings_display_dim_dropdown,
                               &fusionbeat_font_latin_14, LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_display_dim_dropdown,
                               &lv_font_montserrat_14, LV_PART_INDICATOR);
    themed_background(settings_display_dim_dropdown, ColorRole::Primary);
    themed_text(settings_display_dim_dropdown, ColorRole::OnPrimary);
    lv_obj_set_style_radius(settings_display_dim_dropdown, 6, 0);
    lv_obj_add_event_cb(settings_display_dim_dropdown, display_dim_changed_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);

    settings_display_brightness_label = make_translated_label(
        card, app::TextId::DisplayBrightnessLabel, ColorRole::Muted);
    lv_obj_set_size(settings_display_brightness_label, 126, 22);
    lv_obj_set_pos(settings_display_brightness_label, 6,
                   kCompactLandscape ? 96 : 110);
    lv_obj_set_style_opa(settings_display_brightness_label, LV_OPA_40,
                         LV_STATE_DISABLED);
    settings_display_brightness_slider = lv_slider_create(card);
    lv_obj_set_size(settings_display_brightness_slider, 190,
                    kCompactLandscape ? 10 : 18);
    lv_obj_set_pos(settings_display_brightness_slider, 140,
                   kCompactLandscape ? 101 : 111);
    lv_slider_set_range(settings_display_brightness_slider, 10, 100);
    lv_obj_set_style_opa(settings_display_brightness_slider, LV_OPA_40,
                         LV_STATE_DISABLED);
    lv_obj_add_event_cb(settings_display_brightness_slider,
                        display_brightness_changed_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);
    settings_display_brightness_value = make_label(card, "100%",
                                                    ColorRole::Text);
    lv_obj_set_size(settings_display_brightness_value, 46, 22);
    lv_obj_set_pos(settings_display_brightness_value, 338,
                   kCompactLandscape ? 94 : 108);
    lv_obj_set_style_text_align(settings_display_brightness_value,
                                LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_opa(settings_display_brightness_value, LV_OPA_40,
                         LV_STATE_DISABLED);

    settings_display_reduced_brightness_label = make_translated_label(
        card, app::TextId::DisplayReducedBrightnessLabel, ColorRole::Muted);
    lv_obj_set_size(settings_display_reduced_brightness_label, 126, 22);
    lv_obj_set_pos(settings_display_reduced_brightness_label, 6,
                   kCompactLandscape ? 124 : 141);
    lv_obj_set_style_opa(settings_display_reduced_brightness_label, LV_OPA_40,
                         LV_STATE_DISABLED);
    settings_display_reduced_brightness_slider = lv_slider_create(card);
    lv_obj_set_size(settings_display_reduced_brightness_slider, 190,
                    kCompactLandscape ? 10 : 18);
    lv_obj_set_pos(settings_display_reduced_brightness_slider, 140,
                   kCompactLandscape ? 129 : 142);
    lv_slider_set_range(settings_display_reduced_brightness_slider, 1, 100);
    lv_obj_set_style_opa(settings_display_reduced_brightness_slider, LV_OPA_40,
                         LV_STATE_DISABLED);
    lv_obj_add_event_cb(settings_display_reduced_brightness_slider,
                        display_reduced_brightness_changed_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);
    settings_display_reduced_brightness_value = make_label(
        card, "20%", ColorRole::Text);
    lv_obj_set_size(settings_display_reduced_brightness_value, 46, 22);
    lv_obj_set_pos(settings_display_reduced_brightness_value, 338,
                   kCompactLandscape ? 122 : 139);
    lv_obj_set_style_text_align(settings_display_reduced_brightness_value,
                                LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_opa(settings_display_reduced_brightness_value, LV_OPA_40,
                         LV_STATE_DISABLED);

    settings_automatic_brightness_switch = lv_switch_create(card);
    lv_obj_set_size(settings_automatic_brightness_switch,
                    kCompactLandscape ? 46 : 54,
                    kCompactLandscape ? 24 : 28);
    lv_obj_set_pos(settings_automatic_brightness_switch,
                   kCompactLandscape ? 368 : 360,
                   kCompactLandscape ? 148 : 165);
    themed_background(settings_automatic_brightness_switch,
                      ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));
    lv_obj_add_event_cb(settings_automatic_brightness_switch,
                        automatic_brightness_switch_cb,
                        LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(group, settings_automatic_brightness_switch);

    settings_display_automatic_brightness_label = make_translated_label(
        card, app::TextId::DisplayAutomaticBrightnessLabel,
        ColorRole::Muted);
    lv_obj_set_size(settings_display_automatic_brightness_label, 280, 22);
    lv_obj_set_pos(settings_display_automatic_brightness_label, 6,
                   kCompactLandscape ? 150 : 170);
    lv_obj_set_style_opa(settings_display_automatic_brightness_label,
                         LV_OPA_40, LV_STATE_DISABLED);

    settings_display_screensaver_label = make_translated_label(
        card, app::TextId::DisplayScreensaverAfterLabel, ColorRole::Muted);
    lv_obj_set_size(settings_display_screensaver_label, 126, 22);
    lv_obj_set_pos(settings_display_screensaver_label, 6,
                   kCompactLandscape ? 184 : 207);
    settings_display_screensaver_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_display_screensaver_dropdown, 240,
                    kCompactLandscape ? 28 : 32);
    lv_obj_set_pos(settings_display_screensaver_dropdown, 140,
                   kCompactLandscape ? 178 : 200);
    lv_obj_set_style_text_font(settings_display_screensaver_dropdown,
                               &fusionbeat_font_latin_14, LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_display_screensaver_dropdown,
                               &lv_font_montserrat_14, LV_PART_INDICATOR);
    themed_background(settings_display_screensaver_dropdown,
                      ColorRole::Primary);
    themed_text(settings_display_screensaver_dropdown, ColorRole::OnPrimary);
    lv_obj_set_style_radius(settings_display_screensaver_dropdown, 6, 0);

    refresh_display_settings_controls();

    settings_clock_ntp_label = make_translated_label(
        card, app::TextId::ClockNtpServerLabel, ColorRole::Muted);
    lv_obj_set_size(settings_clock_ntp_label,
                    kSmallLandscape ? 72 : 126, 22);
    lv_obj_set_pos(settings_clock_ntp_label,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 8 : 14);
    settings_clock_ntp_input = lv_textarea_create(card);
    lv_obj_set_size(settings_clock_ntp_input,
                    kSmallLandscape ? 220 : 274,
                    kSmallLandscape ? 32 : 36);
    lv_obj_set_pos(settings_clock_ntp_input,
                   kSmallLandscape ? 80 : 140,
                   kSmallLandscape ? 2 : 6);
    lv_textarea_set_one_line(settings_clock_ntp_input, true);
    lv_textarea_set_max_length(settings_clock_ntp_input, 63);
    lv_obj_set_scroll_on_focus(settings_clock_ntp_input, false);
    lv_obj_set_style_text_font(settings_clock_ntp_input,
                               &fusionbeat_font_latin_14, LV_PART_MAIN);
    lv_obj_add_event_cb(settings_clock_ntp_input, clock_ntp_focus_cb,
                        LV_EVENT_CLICKED, nullptr);

    settings_clock_region_label = make_translated_label(
        card, app::TextId::ClockContinent, ColorRole::Muted);
    lv_obj_set_size(settings_clock_region_label,
                    kSmallLandscape ? 92 : 126, 22);
    lv_obj_set_pos(settings_clock_region_label,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 45 : 57);
    settings_clock_region_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_clock_region_dropdown,
                    kSmallLandscape ? 204 : 274,
                    kSmallLandscape ? 32 : 36);
    lv_obj_set_pos(settings_clock_region_dropdown,
                   kSmallLandscape ? 96 : 140,
                   kSmallLandscape ? 39 : 49);
    themed_background(settings_clock_region_dropdown, ColorRole::Primary);
    themed_text(settings_clock_region_dropdown, ColorRole::OnPrimary);
    lv_obj_set_style_radius(settings_clock_region_dropdown, 6, 0);

    settings_clock_zone_label = make_translated_label(
        card, app::TextId::ClockCity, ColorRole::Muted);
    lv_obj_set_size(settings_clock_zone_label,
                    kSmallLandscape ? 66 : 100, 22);
    lv_obj_set_pos(settings_clock_zone_label,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 83 : 100);
    settings_clock_zone_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_clock_zone_dropdown,
                    kSmallLandscape ? 230 : 300,
                    kSmallLandscape ? 32 : 36);
    lv_obj_set_pos(settings_clock_zone_dropdown,
                   kSmallLandscape ? 70 : 114,
                   kSmallLandscape ? 77 : 92);
    themed_background(settings_clock_zone_dropdown, ColorRole::Primary);
    themed_text(settings_clock_zone_dropdown, ColorRole::OnPrimary);
    lv_obj_set_style_radius(settings_clock_zone_dropdown, 6, 0);

    lv_obj_set_style_text_font(settings_clock_zone_dropdown,
        kSmallLandscape ? &fusionbeat_font_latin_12 : &fusionbeat_font_latin_14, LV_PART_MAIN);
    lv_obj_add_event_cb(settings_clock_region_dropdown, [](lv_event_t*) {
        refresh_clock_cities();
    }, LV_EVENT_VALUE_CHANGED, nullptr);

    settings_clock_format_label = make_translated_label(
        card, app::TextId::ClockFormatLabel, ColorRole::Muted);
    lv_obj_set_size(settings_clock_format_label,
                    kSmallLandscape ? 92 : 126, 22);
    lv_obj_set_pos(settings_clock_format_label,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 121 : 143);
    settings_clock_format_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_clock_format_dropdown,
                    kSmallLandscape ? 204 : 274,
                    kSmallLandscape ? 32 : 36);
    lv_obj_set_pos(settings_clock_format_dropdown,
                   kSmallLandscape ? 96 : 140,
                   kSmallLandscape ? 114 : 135);
    themed_background(settings_clock_format_dropdown, ColorRole::Primary);
    themed_text(settings_clock_format_dropdown, ColorRole::OnPrimary);
    lv_obj_set_style_radius(settings_clock_format_dropdown, 6, 0);

    settings_clock_dst_label = make_translated_label(
        card, app::TextId::ClockDstAutomatic, ColorRole::Muted);
    lv_obj_set_size(settings_clock_dst_label,
                    kSmallLandscape ? 300 : 408,
                    kSmallLandscape ? 38 : 48);
    lv_obj_set_pos(settings_clock_dst_label,
                   kSmallLandscape ? 2 : 6,
                   kSmallLandscape ? 150 : 176);
    lv_label_set_long_mode(settings_clock_dst_label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_align(settings_clock_dst_label,
                                LV_TEXT_ALIGN_CENTER, 0);
    refresh_clock_settings_controls();

    settings_led_enabled_label = make_translated_label(
        card, app::TextId::LedStripEnabledLabel, ColorRole::Muted);
    lv_obj_set_size(settings_led_enabled_label, 300, 22);
    lv_obj_set_pos(settings_led_enabled_label, 6, 36);
    settings_led_enabled_switch = lv_switch_create(card);
    lv_obj_set_size(settings_led_enabled_switch,
                    kCompactLandscape ? 44 : 48,
                    kCompactLandscape ? 22 : 26);
    lv_obj_set_pos(settings_led_enabled_switch, 332, 31);
    themed_background(settings_led_enabled_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));

    settings_led_effect_label = make_translated_label(
        card, app::TextId::LedStripEffectLabel, ColorRole::Muted);
    lv_obj_set_size(settings_led_effect_label, 126, 22);
    lv_obj_set_pos(settings_led_effect_label, 6, 72);
    settings_led_effect_dropdown = make_stable_dropdown(card);
    lv_obj_set_size(settings_led_effect_dropdown, 240, 34);
    lv_obj_set_pos(settings_led_effect_dropdown, 140, 65);
    lv_obj_set_style_text_font(settings_led_effect_dropdown,
                               &fusionbeat_font_latin_14, LV_PART_MAIN);
    lv_obj_set_style_text_font(settings_led_effect_dropdown,
                               &lv_font_montserrat_14, LV_PART_INDICATOR);
    themed_background(settings_led_effect_dropdown, ColorRole::Primary);
    themed_text(settings_led_effect_dropdown, ColorRole::OnPrimary);
    lv_obj_set_style_radius(settings_led_effect_dropdown, 6, 0);

    settings_led_brightness_label = make_translated_label(
        card, app::TextId::LedStripBrightnessLabel, ColorRole::Muted);
    lv_obj_set_size(settings_led_brightness_label, 126, 22);
    lv_obj_set_pos(settings_led_brightness_label, 6, 112);
    settings_led_brightness_slider = lv_slider_create(card);
    lv_obj_set_size(settings_led_brightness_slider, 190,
                    kCompactLandscape ? 10 : 18);
    lv_obj_set_pos(settings_led_brightness_slider, 140, 112);
    lv_slider_set_range(settings_led_brightness_slider, 0, 100);
    lv_obj_add_event_cb(settings_led_brightness_slider,
                        led_strip_value_changed_cb, LV_EVENT_VALUE_CHANGED,
                        nullptr);
    settings_led_brightness_value = make_label(card, "60%", ColorRole::Text);
    lv_obj_set_size(settings_led_brightness_value, 46, 22);
    lv_obj_set_pos(settings_led_brightness_value, 338, 108);
    lv_obj_set_style_text_align(settings_led_brightness_value,
                                LV_TEXT_ALIGN_RIGHT, 0);

    settings_led_count_label = make_translated_label(
        card, app::TextId::LedStripCountLabel, ColorRole::Muted);
    lv_obj_set_size(settings_led_count_label, 126, 22);
    lv_obj_set_pos(settings_led_count_label, 6, 150);
    settings_led_count_slider = lv_slider_create(card);
    lv_obj_set_size(settings_led_count_slider, 190,
                    kCompactLandscape ? 10 : 18);
    lv_obj_set_pos(settings_led_count_slider, 140, 150);
    lv_slider_set_range(settings_led_count_slider, 1, kUiLedMaxCount);
    lv_obj_add_event_cb(settings_led_count_slider,
                        led_strip_value_changed_cb, LV_EVENT_VALUE_CHANGED,
                        nullptr);
    settings_led_count_value = make_label(card, "1", ColorRole::Text);
    lv_obj_set_size(settings_led_count_value, 46, 22);
    lv_obj_set_pos(settings_led_count_value, 338, 146);
    lv_obj_set_style_text_align(settings_led_count_value,
                                LV_TEXT_ALIGN_RIGHT, 0);

    settings_led_screensaver_label = make_translated_label(
        card, app::TextId::LedStripScreensaverLabel, ColorRole::Muted);
    lv_obj_set_size(settings_led_screensaver_label, 300, 22);
    lv_obj_set_pos(settings_led_screensaver_label, 6, 187);
    settings_led_screensaver_switch = lv_switch_create(card);
    lv_obj_set_size(settings_led_screensaver_switch,
                    kCompactLandscape ? 44 : 48,
                    kCompactLandscape ? 22 : 26);
    lv_obj_set_pos(settings_led_screensaver_switch, 332, 182);
    themed_background(settings_led_screensaver_switch, ColorRole::Active,
                      static_cast<lv_style_selector_t>(
                          static_cast<uint32_t>(LV_PART_INDICATOR) |
                          static_cast<uint32_t>(LV_STATE_CHECKED)));

    refresh_led_strip_settings_controls();

    settings_diagnostics_about = make_translated_label(
        card, app::TextId::AboutTitle, ColorRole::Accent);
    lv_obj_set_size(settings_diagnostics_about, 420, 28);
    lv_obj_set_pos(settings_diagnostics_about, 6, 1);
    lv_obj_set_style_text_font(settings_diagnostics_about,
                               &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_align(settings_diagnostics_about,
                                LV_TEXT_ALIGN_CENTER, 0);
    settings_diagnostics_firmware = make_label(card, "", ColorRole::Text);
    settings_diagnostics_build = make_label(card, "", ColorRole::Muted);
    settings_diagnostics_chip = make_label(card, "", ColorRole::Text);
    settings_diagnostics_memory = make_label(card, "", ColorRole::Text);
    settings_diagnostics_temperature = make_label(card, "", ColorRole::Text);
    lv_obj_t* diagnostics_labels[] = {
        settings_diagnostics_firmware, settings_diagnostics_build,
        settings_diagnostics_chip, settings_diagnostics_memory,
        settings_diagnostics_temperature,
    };
    for (size_t index = 0; index < std::size(diagnostics_labels); ++index) {
        lv_obj_set_size(diagnostics_labels[index], 420, 28);
        lv_obj_set_pos(diagnostics_labels[index], 6,
                       32 + static_cast<int32_t>(index * 30));
        lv_label_set_long_mode(diagnostics_labels[index], LV_LABEL_LONG_DOT);
        lv_obj_set_style_text_align(diagnostics_labels[index],
                                    LV_TEXT_ALIGN_CENTER, 0);
    }

    settings_restart = lv_button_create(card);
    lv_obj_set_size(settings_restart, kSmallLandscape ? 160 : 180, kSmallLandscape ? 32 : 38);
    lv_obj_align(settings_restart, LV_ALIGN_BOTTOM_MID, 0, -2);
    themed_background(settings_restart, ColorRole::Primary);
    lv_obj_set_style_border_width(settings_restart, 0, 0);
    lv_obj_set_style_radius(settings_restart, 6, 0);
    lv_obj_set_style_pad_all(settings_restart, 0, 0);
    auto* restart_label = make_translated_label(settings_restart, app::TextId::AboutRestart, ColorRole::OnPrimary);
    lv_obj_set_style_text_font(restart_label, &fusionbeat_font_latin_16, 0);
    lv_obj_center(restart_label);
    lv_obj_add_event_cb(settings_restart, [](lv_event_t*) {
        app::post_command({app::CommandKind::Restart});
    }, LV_EVENT_CLICKED, nullptr);

    settings_weather_keyboard = lv_keyboard_create(root);
    lv_obj_set_size(settings_weather_keyboard,
                    kSmallLandscape ? 316 : 472,
                    kSmallLandscape ? 112 :
                    (kCompactLandscape ? 132 : 166));
    lv_obj_align(settings_weather_keyboard, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_set_style_bg_opa(settings_weather_keyboard, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(settings_weather_keyboard,
                               &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_add_event_cb(settings_weather_keyboard, weather_location_save_cb,
                        LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(settings_weather_keyboard, weather_keyboard_cancel_cb,
                        LV_EVENT_CANCEL, nullptr);
    lv_obj_set_hidden(settings_weather_keyboard, true);

    settings_clock_keyboard = lv_keyboard_create(root);
    lv_obj_set_size(settings_clock_keyboard,
                    kSmallLandscape ? 316 : 472,
                    kSmallLandscape ? 112 :
                    (kCompactLandscape ? 132 : 166));
    lv_obj_align(settings_clock_keyboard, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_set_style_bg_opa(settings_clock_keyboard, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(settings_clock_keyboard,
                               &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_add_event_cb(settings_clock_keyboard, clock_keyboard_ready_cb,
                        LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(settings_clock_keyboard, clock_keyboard_cancel_cb,
                        LV_EVENT_CANCEL, nullptr);
    lv_obj_set_hidden(settings_clock_keyboard, true);

    apply_small_settings_menu_layout();

    lv_obj_set_hidden(settings_menu_language_dropdown, true);
    lv_obj_set_hidden(settings_namedays_label, true);
    lv_obj_set_hidden(settings_namedays_switch, true);
    lv_obj_set_hidden(settings_namedays_status, true);
    lv_obj_set_hidden(settings_namedays_hint, true);
    lv_obj_set_hidden(settings_clock_tts_label, true);
    lv_obj_set_hidden(settings_clock_tts_switch, true);
    lv_obj_set_hidden(settings_clock_tts_interval_label, true);
    lv_obj_set_hidden(settings_clock_tts_interval_dropdown, true);
    lv_obj_set_hidden(settings_clock_tts_quiet_label, true);
    lv_obj_set_hidden(settings_clock_tts_quiet_switch, true);
    lv_obj_set_hidden(settings_clock_tts_from_label, true);
    lv_obj_set_hidden(settings_clock_tts_from_dropdown, true);
    lv_obj_set_hidden(settings_clock_tts_to_label, true);
    lv_obj_set_hidden(settings_clock_tts_to_dropdown, true);
    lv_obj_set_hidden(settings_clock_tts_test, true);
    lv_obj_set_hidden(settings_theme_switch, true);
    lv_obj_set_hidden(settings_display_theme_label, true);
    lv_obj_set_hidden(settings_automatic_theme_switch, true);
    lv_obj_set_hidden(settings_display_automatic_theme_label, true);
    lv_obj_set_hidden(settings_automatic_brightness_switch, true);
    lv_obj_set_hidden(settings_display_automatic_brightness_label, true);
    lv_obj_set_hidden(settings_display_brightness_label, true);
    lv_obj_set_hidden(settings_display_brightness_slider, true);
    lv_obj_set_hidden(settings_display_brightness_value, true);
    lv_obj_set_hidden(settings_display_reduced_brightness_label, true);
    lv_obj_set_hidden(settings_display_reduced_brightness_slider, true);
    lv_obj_set_hidden(settings_display_reduced_brightness_value, true);
    lv_obj_set_hidden(settings_display_dim_label, true);
    lv_obj_set_hidden(settings_display_dim_dropdown, true);
    lv_obj_set_hidden(settings_display_screensaver_label, true);
    lv_obj_set_hidden(settings_display_screensaver_dropdown, true);
    lv_obj_set_hidden(settings_clock_ntp_label, true);
    lv_obj_set_hidden(settings_clock_ntp_input, true);
    lv_obj_set_hidden(settings_clock_region_label, true);
    lv_obj_set_hidden(settings_clock_zone_label, true);
    lv_obj_set_hidden(settings_clock_region_dropdown, true);
    lv_obj_set_hidden(settings_clock_zone_dropdown, true);
    lv_obj_set_hidden(settings_clock_format_label, true);
    lv_obj_set_hidden(settings_clock_format_dropdown, true);
    lv_obj_set_hidden(settings_clock_dst_label, true);
    lv_obj_set_hidden(settings_led_enabled_label, true);
    lv_obj_set_hidden(settings_led_enabled_switch, true);
    lv_obj_set_hidden(settings_led_effect_label, true);
    lv_obj_set_hidden(settings_led_effect_dropdown, true);
    lv_obj_set_hidden(settings_led_brightness_label, true);
    lv_obj_set_hidden(settings_led_brightness_slider, true);
    lv_obj_set_hidden(settings_led_brightness_value, true);
    lv_obj_set_hidden(settings_led_count_label, true);
    lv_obj_set_hidden(settings_led_count_slider, true);
    lv_obj_set_hidden(settings_led_count_value, true);
    lv_obj_set_hidden(settings_led_screensaver_label, true);
    lv_obj_set_hidden(settings_led_screensaver_switch, true);
    lv_obj_set_hidden(settings_diagnostics_about, true);
    lv_obj_set_hidden(settings_diagnostics_firmware, true);
    lv_obj_set_hidden(settings_diagnostics_build, true);
    lv_obj_set_hidden(settings_diagnostics_chip, true);
    lv_obj_set_hidden(settings_diagnostics_memory, true);
    lv_obj_set_hidden(settings_diagnostics_temperature, true);
    lv_obj_set_hidden(settings_restart, true);
    lv_obj_set_hidden(settings_weather_country_label, true);
    lv_obj_set_hidden(settings_weather_units_label, true);
    lv_obj_set_hidden(settings_weather_units, true);
    lv_obj_set_hidden(settings_weather_country, true);
    lv_obj_set_hidden(settings_network_status, true);
    lv_obj_set_hidden(settings_network_list, true);
    lv_obj_set_hidden(settings_dlna_status, true);
    lv_obj_set_hidden(settings_dlna_scan, true);
    lv_obj_set_hidden(settings_dlna_list, true);
    lv_obj_set_hidden(settings_dlna_open, true);
    lv_obj_set_hidden(settings_dlna_hint, true);
    lv_obj_set_hidden(settings_weather_input, true);
    lv_obj_set_hidden(settings_weather_clear, true);
    lv_obj_set_hidden(settings_weather_save, true);
    lv_obj_set_hidden(settings_weather_status, true);
    lv_obj_set_hidden(settings_weather_provider, true);
    lv_group_remove_all_objs(group);
    ui_build_yield();
}

lv_obj_t* make_source_option(lv_obj_t* parent, app::ui_contract::MediaSource source,
                             const char* symbol, app::ui_contract::ActionId action,
                             bool enabled) {
    lv_obj_t* button = lv_button_create(parent);
    if constexpr (kSmallLandscape) {
        lv_obj_set_size(button, 266, 34);
        lv_obj_set_pos(button, 4,
                       28 + static_cast<int>(source) * 40);
    } else if constexpr (kCompactLandscape) {
        lv_obj_set_size(button, 370, 40);
        lv_obj_set_pos(button, 11,
                       38 + static_cast<int>(source) * 45);
    } else {
        lv_obj_set_size(button, 370, 48);
        lv_obj_set_pos(button, 11,
                       46 + static_cast<int>(source) * 57);
    }
    themed_background(button, ColorRole::Primary);
    themed_background(button, ColorRole::Active, LV_STATE_CHECKED);
    lv_obj_set_style_radius(button, 8, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    skin_adapter.bindAction(button, action);
    lv_obj_t* icon = make_label(button, symbol, ColorRole::OnPrimary);
    lv_obj_set_style_text_font(icon, &lv_font_montserrat_14, 0);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 15, 0);
    lv_obj_t* label = make_translated_label(button, source_text(source),
                                            ColorRole::OnPrimary);
    lv_obj_center(label);
    lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
    lv_obj_set_width(label, kSmallLandscape ? 204 : 300);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(label, &fusionbeat_font_latin_12, 0);
    }
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_opa(button, LV_OPA_40, LV_STATE_DISABLED);
    if (!enabled) lv_obj_add_state(button, LV_STATE_DISABLED);
    source_option_buttons[static_cast<size_t>(source)] = button;
    add_focus(overlay_focus_groups[app::ui_contract::index(
                  app::ui_contract::OverlayId::SourcePicker)], button);
    return button;
}

void build_source_picker() {
    using app::ui_contract::ActionId;
    using app::ui_contract::MediaSource;
    using app::ui_contract::OverlayId;

    lv_obj_t* root = lv_obj_create(lv_layer_top());
    lv_obj_set_size(root, board::kWidth, board::kHeight);
    lv_obj_set_pos(root, 0, 0);
    themed_background(root, ColorRole::Background);
    lv_obj_set_style_bg_opa(root, LV_OPA_80, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_hidden(root, true);
    bind_overlay(OverlayId::SourcePicker, root);

    lv_obj_t* card = lv_obj_create(root);
    lv_obj_set_size(card, kSmallLandscape ? 286 : 420,
                    kSmallLandscape ? 204 :
                    (kCompactLandscape ? 236 : 300));
    lv_obj_center(card);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    style_modal_card(card);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 6 : 14, 0);
    lv_obj_set_scrollable(card, false);
    lv_obj_t* heading = make_translated_label(
        card, app::TextId::SourcePickerHeader, ColorRole::Accent);
    lv_obj_set_width(heading, kSmallLandscape ? 206 : 320);
    lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
    }

    lv_obj_t* close = lv_button_create(card);
    lv_obj_set_size(close, kSmallLandscape ? 34 : 40,
                    kSmallLandscape ? 28 : 32);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, -4);
    themed_background(close, ColorRole::Primary);
    skin_adapter.bindAction(close, ActionId::CloseOverlay);
    add_focus(overlay_focus_groups[app::ui_contract::index(OverlayId::SourcePicker)],
              close);
    lv_obj_t* close_icon = make_label(close, LV_SYMBOL_CLOSE, ColorRole::OnPrimary);
    lv_obj_set_style_text_font(close_icon, &lv_font_montserrat_14, 0);
    lv_obj_center(close_icon);

    make_source_option(card, MediaSource::Web, LV_SYMBOL_WIFI,
                       ActionId::SelectSourceWeb, true);
    make_source_option(card, MediaSource::Sd, LV_SYMBOL_SD_CARD,
                       ActionId::SelectSourceSd, ui_capabilities.sd);
    make_source_option(card, MediaSource::Dlna, LV_SYMBOL_DIRECTORY,
                       ActionId::SelectSourceDlna, ui_capabilities.dlna);
    make_source_option(card, MediaSource::Bluetooth, LV_SYMBOL_BLUETOOTH,
                       ActionId::SelectSourceBluetooth, ui_capabilities.bluetooth);
    lv_obj_add_state(source_option_buttons[static_cast<size_t>(shown_media_source)],
                     LV_STATE_CHECKED);
    ui_build_yield();
}

void build_output_picker() {
    using app::ui_contract::ActionId;
    using app::ui_contract::AudioOutput;
    using app::ui_contract::OverlayId;
    lv_group_t* group = overlay_focus_groups[app::ui_contract::index(
        OverlayId::OutputPicker)];

    lv_obj_t* root = lv_obj_create(lv_layer_top());
    lv_obj_set_size(root, board::kWidth, board::kHeight);
    lv_obj_set_pos(root, 0, 0);
    themed_background(root, ColorRole::Background);
    lv_obj_set_style_bg_opa(root, LV_OPA_80, 0);
    lv_obj_set_style_border_width(root, 0, 0);
    lv_obj_set_style_pad_all(root, 0, 0);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_hidden(root, true);
    bind_overlay(OverlayId::OutputPicker, root);

    lv_obj_t* card = lv_obj_create(root);
    lv_obj_set_size(card, kSmallLandscape ? 286 : 420,
                    kSmallLandscape ? 184 : 250);
    lv_obj_center(card);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    style_modal_card(card);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 6 : 14, 0);
    lv_obj_set_scrollable(card, false);
    lv_obj_t* heading = make_translated_label(
        card, app::TextId::OutputPickerHeader, ColorRole::Accent);
    lv_obj_set_width(heading, kSmallLandscape ? 206 : 320);
    lv_label_set_long_mode(heading, LV_LABEL_LONG_DOT);
    if constexpr (kSmallLandscape) {
        lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
    }

    lv_obj_t* close = lv_button_create(card);
    lv_obj_set_size(close, kSmallLandscape ? 34 : 40,
                    kSmallLandscape ? 28 : 32);
    lv_obj_align(close, LV_ALIGN_TOP_RIGHT, 0, -4);
    themed_background(close, ColorRole::Primary);
    skin_adapter.bindAction(close, ActionId::CloseOverlay);
    add_focus(group, close);
    lv_obj_t* close_icon = make_label(close, LV_SYMBOL_CLOSE,
                                      ColorRole::OnPrimary);
    lv_obj_set_style_text_font(close_icon, &lv_font_montserrat_14, 0);
    lv_obj_center(close_icon);

    struct Option {
        AudioOutput output;
        app::TextId text;
        ActionId action;
    };
    constexpr Option options[] = {
        {AudioOutput::DacAndBluetooth, app::TextId::OutputDacAndBluetooth,
         ActionId::SelectOutputDacAndBluetooth},
        {AudioOutput::DacOnly, app::TextId::OutputDacOnly,
         ActionId::SelectOutputDacOnly},
        {AudioOutput::BluetoothOnly, app::TextId::OutputBluetoothOnly,
         ActionId::SelectOutputBluetoothOnly},
    };
    for (size_t index = 0; index < std::size(options); ++index) {
        lv_obj_t* button = lv_button_create(card);
        lv_obj_set_size(button, kSmallLandscape ? 262 : 370,
                        kSmallLandscape ? 36 : 48);
        lv_obj_set_pos(button, kSmallLandscape ? 4 : 11,
                       (kSmallLandscape ? 36 : 46) +
                           static_cast<int>(index) *
                               (kSmallLandscape ? 42 : 57));
        themed_background(button, ColorRole::Primary);
        themed_background(button, ColorRole::Active, LV_STATE_CHECKED);
        lv_obj_set_style_border_width(button, 0, 0);
        lv_obj_set_style_radius(button, 8, 0);
        skin_adapter.bindAction(button, options[index].action);
        lv_obj_t* label = make_translated_label(button, options[index].text,
                                                ColorRole::OnPrimary);
        if constexpr (kSmallLandscape) {
            lv_obj_set_style_text_font(label, &fusionbeat_font_latin_12, 0);
        }
        lv_obj_center(label);
        if (!ui_capabilities.bluetooth &&
            options[index].output != AudioOutput::DacOnly) {
            lv_obj_add_state(button, LV_STATE_DISABLED);
        }
        output_option_buttons[static_cast<size_t>(options[index].output)] = button;
        add_focus(group, button);
    }
    render_audio_output();
    ui_build_yield();
}

void alarm_snooze_cb(lv_event_t*) {
    app::post_command({app::CommandKind::SnoozeAlarm});
}

void alarm_stop_cb(lv_event_t*) {
    app::post_command({app::CommandKind::DismissAlarm});
}

void build_alarm_overlay() {
    using app::ui_contract::OverlayId;
    lv_group_t* group = overlay_focus_groups[app::ui_contract::index(OverlayId::Alarm)];
    alarm_overlay_root = lv_obj_create(lv_layer_top());
    lv_obj_set_size(alarm_overlay_root, board::kWidth, board::kHeight);
    lv_obj_set_pos(alarm_overlay_root, 0, 0);
    themed_background(alarm_overlay_root, ColorRole::Background);
    lv_obj_set_style_bg_opa(alarm_overlay_root, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(alarm_overlay_root, 0, 0);
    lv_obj_set_style_pad_all(alarm_overlay_root, 0, 0);
    lv_obj_set_scrollable(alarm_overlay_root, false);
    lv_obj_set_hidden(alarm_overlay_root, true);
    bind_overlay(OverlayId::Alarm, alarm_overlay_root);

    lv_obj_t* card = lv_obj_create(alarm_overlay_root);
    lv_obj_set_size(card, kSmallLandscape ? 306 : 430,
                    kSmallLandscape ? 218 : 286);
    lv_obj_center(card);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card,
                                  lv_color_hex(theme_color(ColorRole::Accent)), 0);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 7 : 12, 0);
    lv_obj_set_scrollable(card, false);

    alarm_overlay_title = make_translated_label(
        card, app::TextId::AlarmRinging, ColorRole::Accent);
    lv_obj_set_size(alarm_overlay_title,
                    kSmallLandscape ? 288 : 400, 24);
    lv_obj_set_style_text_align(alarm_overlay_title, LV_TEXT_ALIGN_CENTER, 0);
    alarm_overlay_time = make_label(card, "07:00", ColorRole::Text);
    lv_obj_set_style_text_font(alarm_overlay_time,
                               kSmallLandscape ? &lv_font_montserrat_48
                                               : &fusionbeat_clock_96, 0);
    lv_obj_set_size(alarm_overlay_time,
                    kSmallLandscape ? 288 : 390,
                    kSmallLandscape ? 58 : 108);
    lv_obj_set_pos(alarm_overlay_time,
                   kSmallLandscape ? 0 : 8,
                   kSmallLandscape ? 24 : 28);
    lv_obj_set_style_text_align(alarm_overlay_time, LV_TEXT_ALIGN_CENTER, 0);
    alarm_overlay_source = make_label(card, "", ColorRole::Muted);
    lv_obj_set_size(alarm_overlay_source,
                    kSmallLandscape ? 288 : 390, 24);
    lv_obj_set_pos(alarm_overlay_source,
                   kSmallLandscape ? 0 : 8,
                   kSmallLandscape ? 84 : 141);
    lv_obj_set_style_text_align(alarm_overlay_source, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(alarm_overlay_source, LV_LABEL_LONG_DOT);

    alarm_overlay_snooze = lv_button_create(card);
    lv_obj_set_size(alarm_overlay_snooze,
                    kSmallLandscape ? 132 : 180,
                    kSmallLandscape ? 52 : 60);
    lv_obj_set_pos(alarm_overlay_snooze,
                   kSmallLandscape ? 8 : 12,
                   kSmallLandscape ? 137 : 190);
    themed_background(alarm_overlay_snooze, ColorRole::Primary);
    lv_obj_set_style_border_width(alarm_overlay_snooze, 0, 0);
    lv_obj_set_style_radius(alarm_overlay_snooze, 10, 0);
    lv_obj_add_event_cb(alarm_overlay_snooze, alarm_snooze_cb,
                        LV_EVENT_CLICKED, nullptr);
    lv_obj_center(make_translated_label(alarm_overlay_snooze,
                                        app::TextId::AlarmSnooze,
                                        ColorRole::OnPrimary));
    add_focus(group, alarm_overlay_snooze);

    alarm_overlay_stop = lv_button_create(card);
    lv_obj_set_size(alarm_overlay_stop,
                    kSmallLandscape ? 132 : 180,
                    kSmallLandscape ? 52 : 60);
    lv_obj_set_pos(alarm_overlay_stop,
                   kSmallLandscape ? 150 : 214,
                   kSmallLandscape ? 137 : 190);
    themed_background(alarm_overlay_stop, ColorRole::Accent);
    lv_obj_set_style_border_width(alarm_overlay_stop, 0, 0);
    lv_obj_set_style_radius(alarm_overlay_stop, 10, 0);
    lv_obj_add_event_cb(alarm_overlay_stop, alarm_stop_cb,
                        LV_EVENT_CLICKED, nullptr);
    lv_obj_center(make_translated_label(alarm_overlay_stop,
                                        app::TextId::AlarmStop,
                                        ColorRole::OnPrimary));
    add_focus(group, alarm_overlay_stop);
}

void show_alarm(const app::AlarmConfig& alarm, uint8_t index) {
    alarm_active = true;
    const int64_t now_us = esp_timer_get_time();
    if (display_idle_stage == DisplayIdleStage::Screensaver) {
        set_screensaver_visible(false, now_us);
    }
    display_idle_stage = DisplayIdleStage::Active;
    last_display_activity_us = now_us;
    begin_backlight_fade(active_backlight_target(), 250000, now_us);
    char title[48];
    std::snprintf(title, sizeof(title), "%s  %u",
                  translated(app::TextId::AlarmRinging),
                  static_cast<unsigned>(index + 1));
    lv_label_set_text(alarm_overlay_title, title);
    char time[8];
    std::snprintf(time, sizeof(time), "%02u:%02u", alarm.hour, alarm.minute);
    lv_label_set_text(alarm_overlay_time, time);
    if (alarm.media_mode == app::AlarmMediaMode::WebStation &&
        alarm.station_index != app::kAlarmCurrentStation && web_playlist_names) {
        char source[96]{};
        if (web_playlist_names->copyName(alarm.station_index, source, sizeof(source))) {
            lv_label_set_text(alarm_overlay_source, source);
        } else {
            set_translated_label(alarm_overlay_source,
                                 app::TextId::AlarmLastUsedSource);
        }
    } else {
        set_translated_label(alarm_overlay_source,
                             app::TextId::AlarmLastUsedSource);
    }
    show_overlay(app::ui_contract::OverlayId::Alarm);
    lv_group_focus_obj(alarm_overlay_snooze);
}

void hide_alarm() {
    alarm_active = false;
    if (active_overlay == app::ui_contract::OverlayId::Alarm) close_overlays();
}

void build_power_notice_overlay() {
    power_notice_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(power_notice_overlay, board::kWidth, board::kHeight);
    lv_obj_set_pos(power_notice_overlay, 0, 0);
    themed_background(power_notice_overlay, ColorRole::Background);
    lv_obj_set_style_bg_opa(power_notice_overlay, LV_OPA_70, 0);
    lv_obj_set_style_border_width(power_notice_overlay, 0, 0);
    lv_obj_set_style_pad_all(power_notice_overlay, 0, 0);
    lv_obj_set_scrollable(power_notice_overlay, false);
    lv_obj_set_clickable(power_notice_overlay, true);
    lv_obj_set_hidden(power_notice_overlay, true);

    lv_obj_t* card = lv_obj_create(power_notice_overlay);
    lv_obj_set_size(card, kSmallLandscape ? 282 : 320,
                    kSmallLandscape ? 102 : 116);
    lv_obj_center(card);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_radius(card, 16, 0);
    lv_obj_set_style_pad_all(card, 12, 0);
    lv_obj_set_scrollable(card, false);
    style_modal_card(card);

    power_notice_label = make_translated_label(
        card, app::TextId::EnteringStandby, ColorRole::Text);
    lv_obj_set_size(power_notice_label, lv_pct(100), 44);
    lv_obj_center(power_notice_label);
    lv_obj_set_style_text_font(power_notice_label,
                               &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_align(power_notice_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(power_notice_label, LV_LABEL_LONG_WRAP);
}

void show_power_notice(app::TextId text_id) {
    if (!power_notice_overlay || !power_notice_label) return;
    set_translated_label(power_notice_label, text_id);
    power_notice_active = true;
    lv_obj_set_hidden(power_notice_overlay, false);
    lv_obj_move_foreground(power_notice_overlay);
}

void hide_power_notice() {
    power_notice_active = false;
    if (power_notice_overlay) lv_obj_set_hidden(power_notice_overlay, true);
}

// Render on the LVGL task, before other queued updates. A delayed frame
// can only acknowledge its own session, even across a rapid end/begin.
void sync_station_manager_overlay() {
    const auto session = app::station_manager_session();
    if (session == manager_overlay_session || !station_manager_overlay) return;
    if (!session) {
        lv_obj_set_hidden(station_manager_overlay, true);
        manager_overlay_session = 0;
        ESP_LOGI(kTag, "Station Manager overlay hidden");
        return;
    }
    if (!standby_active) {
        handle_display_activity(esp_timer_get_time());
        lv_obj_set_hidden(station_manager_overlay, false);
        lv_obj_move_foreground(station_manager_overlay);
        lv_obj_invalidate(station_manager_overlay);
        manager_flush_failed = manager_frame_submitted = false;
        lv_refr_now(ui_display);
        flush_wait_cb(ui_display);
        if (manager_flush_failed || !manager_frame_submitted) {
            lv_obj_set_hidden(station_manager_overlay, true);
            return;
        }
    }
    manager_overlay_session = session;
    app::acknowledge_station_manager(session);
    ESP_LOGI(kTag, "Station Manager overlay %s session=%lu",
             standby_active ? "bypassed (standby)" : "drawn", static_cast<unsigned long>(session));
}

void build_station_manager_overlay() {
    station_manager_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(station_manager_overlay, board::kWidth, board::kHeight);
    lv_obj_set_pos(station_manager_overlay, 0, 0);
    themed_background(station_manager_overlay, ColorRole::Background);
    lv_obj_set_style_bg_opa(station_manager_overlay, LV_OPA_80, 0);
    lv_obj_set_style_border_width(station_manager_overlay, 0, 0);
    lv_obj_set_style_pad_all(station_manager_overlay, 0, 0);
    lv_obj_set_scrollable(station_manager_overlay, false);
    lv_obj_set_clickable(station_manager_overlay, true);
    lv_obj_set_hidden(station_manager_overlay, true);

    lv_obj_t* card = lv_obj_create(station_manager_overlay);
    lv_obj_set_size(card, kSmallLandscape ? 296 : 390,
                    kSmallLandscape ? 170 : 190);
    lv_obj_center(card);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 10 : 18, 0);
    lv_obj_set_scrollable(card, false);

    lv_obj_t* title = make_translated_label(
        card, app::TextId::StationManagerTitle, ColorRole::Accent);
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_style_text_font(title, &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 2);

    lv_obj_t* spinner = lv_spinner_create(card);
    lv_obj_set_size(spinner, 38, 38);
    lv_obj_align(spinner, LV_ALIGN_CENTER, 0, -2);
    lv_spinner_set_anim_duration(spinner, 900);
    lv_spinner_set_arc_sweep(spinner, 220);
    lv_obj_set_style_arc_width(spinner, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(spinner, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(spinner,
                               lv_color_hex(theme_color(ColorRole::Muted)),
                               LV_PART_MAIN);
    lv_obj_set_style_arc_color(spinner,
                               lv_color_hex(theme_color(ColorRole::Accent)),
                               LV_PART_INDICATOR);

    lv_obj_t* message = make_translated_label(
        card, app::TextId::StationManagerActive, ColorRole::Text);
    lv_obj_set_size(message, lv_pct(100), 44);
    lv_obj_set_style_text_font(message, &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(message, LV_LABEL_LONG_WRAP);
    lv_obj_align(message, LV_ALIGN_BOTTOM_MID, 0, -2);
    ui_build_yield();
}

void build_firmware_update_overlay() {
    firmware_update_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(firmware_update_overlay, board::kWidth, board::kHeight);
    lv_obj_set_pos(firmware_update_overlay, 0, 0);
    themed_background(firmware_update_overlay, ColorRole::Background);
    lv_obj_set_style_bg_opa(firmware_update_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(firmware_update_overlay, 0, 0);
    lv_obj_set_style_pad_all(firmware_update_overlay, 0, 0);
    lv_obj_set_scrollable(firmware_update_overlay, false);
    lv_obj_set_clickable(firmware_update_overlay, true);
    lv_obj_set_hidden(firmware_update_overlay, true);

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_obj_t* card = lv_obj_create(firmware_update_overlay);
    lv_obj_set_size(card, 254, 62);
    lv_obj_center(card);
    lv_obj_set_style_bg_color(card, lv_color_black(), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_white(), 0);
    lv_obj_set_style_radius(card, 4, 0);
    lv_obj_set_style_pad_all(card, 3, 0);
    lv_obj_set_scrollable(card, false);

    lv_obj_t* spinner = lv_spinner_create(card);
    lv_obj_set_size(spinner, 24, 24);
    lv_obj_align(spinner, LV_ALIGN_LEFT_MID, 4, 0);
    lv_spinner_set_anim_duration(spinner, 850);
    lv_spinner_set_arc_sweep(spinner, 220);
    lv_obj_set_style_arc_width(spinner, 3, LV_PART_MAIN);
    lv_obj_set_style_arc_width(spinner, 3, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(spinner, lv_color_make(60, 60, 60), LV_PART_MAIN);
    lv_obj_set_style_arc_color(spinner, lv_color_white(), LV_PART_INDICATOR);

    lv_obj_t* title = make_translated_label(
        card, app::TextId::FirmwareUpdateTitle, ColorRole::Accent);
    lv_obj_set_size(title, 210, 15);
    lv_obj_set_pos(title, 34, 2);
    lv_obj_set_style_text_color(title, lv_color_white(), 0);
    lv_obj_set_style_text_font(title, &fusionbeat_font_latin_12, 0);

    lv_obj_t* message = make_translated_label(
        card, app::TextId::FirmwareUpdateActive, ColorRole::Text);
    lv_obj_set_size(message, 210, 36);
    lv_obj_set_pos(message, 34, 18);
    lv_obj_set_style_text_color(message, lv_color_white(), 0);
    lv_obj_set_style_text_font(message, &fusionbeat_font_latin_12, 0);
    lv_label_set_long_mode(message, LV_LABEL_LONG_WRAP);
    ui_build_yield();
    return;
#else

    lv_obj_t* card = lv_obj_create(firmware_update_overlay);
    lv_obj_set_size(card, kSmallLandscape ? 300 : 410,
                    kSmallLandscape ? 184 : 210);
    lv_obj_center(card);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 10 : 18, 0);
    lv_obj_set_scrollable(card, false);

    lv_obj_t* title = make_translated_label(
        card, app::TextId::FirmwareUpdateTitle, ColorRole::Accent);
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_style_text_font(title, &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 2);

    lv_obj_t* spinner = lv_spinner_create(card);
    lv_obj_set_size(spinner, 42, 42);
    lv_obj_align(spinner, LV_ALIGN_CENTER, 0, -4);
    lv_spinner_set_anim_duration(spinner, 850);
    lv_spinner_set_arc_sweep(spinner, 220);
    lv_obj_set_style_arc_width(spinner, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(spinner, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(spinner,
                               lv_color_hex(theme_color(ColorRole::Muted)),
                               LV_PART_MAIN);
    lv_obj_set_style_arc_color(spinner,
                               lv_color_hex(theme_color(ColorRole::Accent)),
                               LV_PART_INDICATOR);

    lv_obj_t* message = make_translated_label(
        card, app::TextId::FirmwareUpdateActive, ColorRole::Text);
    lv_obj_set_size(message, lv_pct(100), 58);
    lv_obj_set_style_text_font(message, &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(message, LV_LABEL_LONG_WRAP);
    lv_obj_align(message, LV_ALIGN_BOTTOM_MID, 0, -2);
    ui_build_yield();
#endif

}

void build_language_install_overlay() {
    language_install_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(language_install_overlay, board::kWidth, board::kHeight);
    lv_obj_set_pos(language_install_overlay, 0, 0);
    themed_background(language_install_overlay, ColorRole::Background);
    lv_obj_set_style_bg_opa(language_install_overlay, LV_OPA_80, 0);
    lv_obj_set_style_border_width(language_install_overlay, 0, 0);
    lv_obj_set_style_pad_all(language_install_overlay, 0, 0);
    lv_obj_set_scrollable(language_install_overlay, false);
    lv_obj_set_clickable(language_install_overlay, true);
    lv_obj_set_hidden(language_install_overlay, true);

    lv_obj_t* card = lv_obj_create(language_install_overlay);
    lv_obj_set_size(card, kSmallLandscape ? 300 : 410,
                    kSmallLandscape ? 170 : 190);
    lv_obj_center(card);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_radius(card, 12, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 10 : 18, 0);
    lv_obj_set_scrollable(card, false);
    style_modal_card(card);

    lv_obj_t* title = make_translated_label(
        card, app::TextId::WebImportLanguage, ColorRole::Accent);
    lv_obj_set_width(title, lv_pct(100));
    lv_obj_set_style_text_font(title, &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_align(title, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 2);

    lv_obj_t* spinner = lv_spinner_create(card);
    lv_obj_set_size(spinner, 38, 38);
    lv_obj_align(spinner, LV_ALIGN_CENTER, 0, -2);
    lv_spinner_set_anim_duration(spinner, 900);
    lv_spinner_set_arc_sweep(spinner, 220);
    lv_obj_set_style_arc_width(spinner, 4, LV_PART_MAIN);
    lv_obj_set_style_arc_width(spinner, 4, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(spinner,
                               lv_color_hex(theme_color(ColorRole::Muted)),
                               LV_PART_MAIN);
    lv_obj_set_style_arc_color(spinner,
                               lv_color_hex(theme_color(ColorRole::Accent)),
                               LV_PART_INDICATOR);

    lv_obj_t* message = make_translated_label(
        card, app::TextId::WebUserLanguageLoading, ColorRole::Text);
    lv_obj_set_size(message, lv_pct(100), 44);
    lv_obj_set_style_text_font(message, &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_align(message, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(message, LV_LABEL_LONG_WRAP);
    lv_obj_align(message, LV_ALIGN_BOTTOM_MID, 0, -2);
    ui_build_yield();
}

void build_artwork_detail_overlay() {
    using app::ui_contract::ActionId;
    using app::ui_contract::ControlId;
    using app::ui_contract::OverlayId;
    lv_group_t* group = overlay_focus_groups[app::ui_contract::index(
        OverlayId::ArtworkDetail)];
    artwork_detail_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(artwork_detail_overlay);
    lv_obj_set_size(artwork_detail_overlay, board::kWidth, board::kHeight);
    lv_obj_set_pos(artwork_detail_overlay, 0, 0);
    themed_background(artwork_detail_overlay, kCompactLandscape ? ColorRole::Surface
                                                               : ColorRole::Background);
    lv_obj_set_style_bg_opa(artwork_detail_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(artwork_detail_overlay, 0, 0);
    lv_obj_set_style_pad_all(artwork_detail_overlay, 0, 0);
    lv_obj_set_scrollable(artwork_detail_overlay, false);
    lv_obj_set_clickable(artwork_detail_overlay, true);
    skin_adapter.bindAction(artwork_detail_overlay, ActionId::CloseOverlay);
    lv_obj_set_hidden(artwork_detail_overlay, true);
    bind_overlay(OverlayId::ArtworkDetail, artwork_detail_overlay);
    // The whole backdrop is a close target. Show focus only along its edge.
    if (group) lv_group_add_obj(group, artwork_detail_overlay);
    themed_outline(artwork_detail_overlay, ColorRole::Active, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_width(artwork_detail_overlay, 1, LV_STATE_FOCUS_KEY);
    lv_obj_set_style_outline_pad(artwork_detail_overlay, -1, LV_STATE_FOCUS_KEY);

    if (kSmallLandscape) {
        // The 172 px cover is vertically centred on the 240 px display.
        // Give its entire visual column a neutral gallery-like backdrop so
        // the letterbox bands belong to the artwork rather than the theme.
        lv_obj_t* artwork_backdrop = lv_obj_create(artwork_detail_overlay);
        lv_obj_remove_style_all(artwork_backdrop);
        lv_obj_set_size(artwork_backdrop, kArtworkDetailVisualSize,
                        board::kHeight);
        lv_obj_align(artwork_backdrop, LV_ALIGN_LEFT_MID, 0, 0);
        // This must be visibly black in both themes. Panels such as ST7789
        // use inverted physical polarity, so a raw lv_color_black() would be
        // rendered as white there.
        lv_obj_set_style_bg_color(artwork_backdrop,
                                  screensaver_background_color(), 0);
        lv_obj_set_style_bg_opa(artwork_backdrop, LV_OPA_COVER, 0);
        lv_obj_set_scrollable(artwork_backdrop, false);
        lv_obj_set_clickable(artwork_backdrop, false);
    }

    artwork_detail_image = lv_image_create(artwork_detail_overlay);
    lv_obj_align(artwork_detail_image, LV_ALIGN_TOP_LEFT, 0,
                 kArtworkDetailVisualY);
    lv_obj_set_clickable(artwork_detail_image, false);
    lv_obj_set_hidden(artwork_detail_image, true);
    bind_value(app::ui_contract::ValueId::ArtworkDetail,
               artwork_detail_image);

    lv_obj_t* information = lv_obj_create(artwork_detail_overlay);
    lv_obj_set_size(information, kArtworkDetailInfoWidth, board::kHeight);
    lv_obj_align(information, LV_ALIGN_RIGHT_MID, 0, 0);
    themed_background(information, ColorRole::Surface);
    lv_obj_set_style_bg_opa(information, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(information, 0, 0);
    lv_obj_set_style_radius(information, 0, 0);
    lv_obj_set_style_pad_all(information, kArtworkDetailInfoPadding, 0);
    lv_obj_set_scrollable(information, false);
#if defined(FUSIONBEAT_TOUCH_AXS15231B)
    // Taps between the transport buttons belong to the sidebar, not the dismiss backdrop.
    lv_obj_set_clickable(information, true);
#else
    lv_obj_set_clickable(information, false);
#endif

    artwork_detail_station = lv_label_create(information);
    lv_obj_set_size(artwork_detail_station, kArtworkDetailContentWidth,
                    kSmallLandscape ? 34 : (kCompactLandscape ? 38 : 48));
    lv_obj_set_pos(artwork_detail_station, 0, 0);
    themed_text(artwork_detail_station, ColorRole::Text);
    lv_obj_set_style_text_font(artwork_detail_station,
                               kSmallLandscape ? &fusionbeat_font_latin_12
                                               : &fusionbeat_font_latin_14,
                               0);
    lv_label_set_long_mode(artwork_detail_station, LV_LABEL_LONG_WRAP);
    lv_obj_set_clickable(artwork_detail_station, false);
    bind_value(app::ui_contract::ValueId::StationName,
               artwork_detail_station);

    lv_obj_t* separator = lv_obj_create(information);
    lv_obj_remove_style_all(separator);
    lv_obj_set_size(separator, kArtworkDetailContentWidth, 1);
    lv_obj_set_pos(separator, 0,
                   kSmallLandscape ? 36 : (kCompactLandscape ? 40 : 52));
    themed_background(separator, ColorRole::Muted);
    lv_obj_set_style_bg_opa(separator, LV_OPA_50, 0);
    lv_obj_set_clickable(separator, false);

    artwork_detail_artist = lv_label_create(information);
    lv_obj_set_size(artwork_detail_artist, kArtworkDetailContentWidth,
                    kSmallLandscape ? 32 : (kCompactLandscape ? 36 : 52));
    lv_obj_set_pos(artwork_detail_artist, 0,
                   kSmallLandscape ? 41 : (kCompactLandscape ? 46 : 64));
    themed_text(artwork_detail_artist, ColorRole::Muted);
    lv_obj_set_style_text_font(artwork_detail_artist,
                               kSmallLandscape ? &fusionbeat_font_latin_12
                                               : &fusionbeat_font_latin_14,
                               0);
    lv_label_set_long_mode(artwork_detail_artist, LV_LABEL_LONG_WRAP);
    lv_obj_set_clickable(artwork_detail_artist, false);
    bind_value(app::ui_contract::ValueId::Artist, artwork_detail_artist);

    artwork_detail_title = lv_label_create(information);
    lv_obj_set_size(artwork_detail_title, kArtworkDetailContentWidth,
                    kSmallLandscape ? 56 : (kCompactLandscape ? 66 : 82));
    lv_obj_set_pos(artwork_detail_title, 0,
                   kSmallLandscape ? 77 : (kCompactLandscape ? 86 : 122));
    themed_text(artwork_detail_title, ColorRole::Text);
    lv_obj_set_style_text_font(artwork_detail_title,
                               kSmallLandscape ? &fusionbeat_font_latin_14
                                               : &fusionbeat_font_latin_16,
                               0);
    // Long remix/remaster suffixes must remain inside this fixed metadata
    // area instead of painting into the telemetry row below it.
    lv_label_set_long_mode(artwork_detail_title, LV_LABEL_LONG_DOT);
    lv_obj_set_clickable(artwork_detail_title, false);
    bind_value(app::ui_contract::ValueId::Title, artwork_detail_title);

    artwork_detail_audio = lv_label_create(information);
    lv_obj_set_size(artwork_detail_audio, kArtworkDetailContentWidth,
                    2 * lv_font_get_line_height(&fusionbeat_font_latin_12));
    lv_obj_set_style_text_line_space(artwork_detail_audio, 0, 0);
    lv_obj_set_pos(artwork_detail_audio, 0,
                   kSmallLandscape ? 139 : (kCompactLandscape ? 158 : 220));
    themed_text(artwork_detail_audio, ColorRole::Muted);
    lv_obj_set_style_text_font(artwork_detail_audio,
                               &fusionbeat_font_latin_12, 0);
    lv_label_set_long_mode(artwork_detail_audio, LV_LABEL_LONG_WRAP);
    lv_obj_set_clickable(artwork_detail_audio, false);
    bind_value(app::ui_contract::ValueId::AudioInfo,
               artwork_detail_audio);

    lv_obj_t* transport = lv_obj_create(information);
    lv_obj_remove_style_all(transport);
    lv_obj_set_size(transport, kArtworkDetailContentWidth,
                    kSmallLandscape ? 36 : 40);
    lv_obj_set_pos(transport, 0,
                   kSmallLandscape ? 190 : (kCompactLandscape ? 207 : 258));
    lv_obj_set_style_bg_opa(transport, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(transport, 0, 0);
    lv_obj_set_style_pad_all(transport, 0, 0);
    constexpr bool center_controls = kSmallLandscape || kCompactLandscape;
    if (center_controls) {
        lv_obj_set_style_pad_column(transport, kCompactLandscape ? 10 : 4, 0);
    }
    lv_obj_set_flex_flow(transport, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(transport,
                          center_controls ? LV_FLEX_ALIGN_CENTER
                                          : LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(transport, false);
    lv_obj_set_clickable(transport, false);

#if defined(FUSIONBEAT_TOUCH_AXS15231B)
    // Preserve the visible controls and their centres, but let the transport row
    // receive touches below the glyphs right down to the physical glass edge.
    lv_obj_set_height(transport, 62);
    lv_obj_set_y(transport, 247);
#endif
    const int detail_button_width = 40;
    const int detail_button_height = kSmallLandscape ? 34 : 38;
    make_icon_button(transport, LV_SYMBOL_PREV, detail_button_width,
                     detail_button_height,
                     ControlId::Previous, ActionId::Previous, group);
    lv_obj_t* detail_play = make_icon_button(
        transport, LV_SYMBOL_PLAY, detail_button_width, detail_button_height,
        ControlId::PlayPause, ActionId::TogglePlayPause, group);
    artwork_detail_play_label = lv_obj_get_child(detail_play, 0);
    make_icon_button(transport, LV_SYMBOL_NEXT, detail_button_width,
                     detail_button_height,
                     ControlId::Next, ActionId::Next, group);
#if defined(FUSIONBEAT_TOUCH_AXS15231B)
    for (uint32_t i = 0; i < lv_obj_get_child_count(transport); ++i) {
        lv_obj_set_ext_click_area(lv_obj_get_child(transport, i), 8);
    }
#endif
}

void build_skeleton_overlays() {
    using app::ui_contract::OverlayId;
    build_artwork_detail_overlay();

#if !defined(FUSIONBEAT_DISPLAY_SSD1322)
    build_source_picker();
    build_output_picker();
#endif
  build_alarm_overlay();
    build_settings_menu_overlay();
    build_station_manager_overlay();
    build_firmware_update_overlay();
    build_language_install_overlay();
    build_power_notice_overlay();
    wifi_details_label = create_modal(OverlayId::WifiDetails,
                                      app::TextId::WifiDetailsHeader,
                                      app::TextId::WifiDisconnected);
     bluetooth_details_label = create_modal(
        OverlayId::BluetoothDetails, app::TextId::BluetoothDetailsHeader,
        app::TextId::BluetoothDisconnected);
    lv_obj_t* bt_card = lv_obj_get_parent(bluetooth_details_label);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_obj_set_size(bt_card, 254, 62);
    lv_obj_set_size(bluetooth_details_label, 246, 24);
    lv_obj_set_pos(bluetooth_details_label, 0, 13);
    lv_obj_set_style_text_font(bluetooth_details_label, &fusionbeat_font_latin_12, 0);
    bluetooth_trim_value = make_label(bt_card, "", ColorRole::Text);
    lv_obj_set_style_text_font(bluetooth_trim_value, &fusionbeat_font_latin_12, 0);
    lv_obj_set_pos(bluetooth_trim_value, 2, 39);
    bluetooth_trim_slider = lv_slider_create(bt_card);
    lv_obj_set_size(bluetooth_trim_slider, 130, 8);
    lv_obj_set_pos(bluetooth_trim_slider, 112, 41);
    lv_slider_set_range(bluetooth_trim_slider, audio::kMinBtTrimDb, audio::kMaxBtTrimDb);
    lv_slider_set_value(bluetooth_trim_slider, audio::bluetoothOutputTrimDb.load(), LV_ANIM_OFF);
    lv_obj_add_event_cb(bluetooth_trim_slider, [](lv_event_t* event) {
        const int db = lv_slider_get_value(lv_event_get_target_obj(event));
        audio::bluetoothOutputTrimDb.store(db);
        lv_label_set_text_fmt(bluetooth_trim_value, "BT %d dB", db);
    }, LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(overlay_focus_groups[app::ui_contract::index(OverlayId::BluetoothDetails)], bluetooth_trim_slider);


#else
    lv_obj_set_size(bluetooth_details_label,
                    kSmallLandscape ? 268 : 350,
                    kSmallLandscape ? 100 : 106);
    lv_obj_set_height(bt_card, kSmallLandscape ? 206 : 234);
    lv_obj_align(bluetooth_details_label, LV_ALIGN_TOP_MID, 0, kSmallLandscape ? 32 : 38);
    bluetooth_trim_value = make_label(bt_card, "", ColorRole::Text);
    lv_obj_align(bluetooth_trim_value, LV_ALIGN_BOTTOM_MID, 0, -29);
    bluetooth_trim_slider = lv_slider_create(bt_card);
    lv_obj_set_size(bluetooth_trim_slider, kSmallLandscape ? 204 : 280, 10);
    lv_obj_align(bluetooth_trim_slider, LV_ALIGN_BOTTOM_MID, 0, -10);
    lv_slider_set_range(bluetooth_trim_slider, audio::kMinBtTrimDb, audio::kMaxBtTrimDb);
    lv_slider_set_value(bluetooth_trim_slider, audio::bluetoothOutputTrimDb.load(), LV_ANIM_OFF);
    lv_obj_add_event_cb(bluetooth_trim_slider, [](lv_event_t* event) {
        const int db = lv_slider_get_value(lv_event_get_target_obj(event));
        audio::bluetoothOutputTrimDb.store(db);
        lv_label_set_text_fmt(bluetooth_trim_value, "BT OUT  %d dB", db);
    }, LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(overlay_focus_groups[app::ui_contract::index(OverlayId::BluetoothDetails)], bluetooth_trim_slider);
#endif


 build_bluetooth_settings_overlay();
    battery_details_label = create_modal(
        OverlayId::BatteryDetails, app::TextId::BatteryDetailsHeader,
        app::TextId::BatteryUnavailable);
    render_header_battery(false);
    create_modal(OverlayId::Confirmation, app::TextId::SettingsHeader,
                 app::TextId::NotAvailableYet);
    create_modal(OverlayId::Notification, app::TextId::SettingsHeader,
                 app::TextId::NotAvailableYet);
}

void wifi_show_form(const char* ssid) {
    wifi_form_open = true;
    lv_textarea_set_text(wifi_name_input, ssid ? ssid : "");
    std::snprintf(wifi_selected_ssid, sizeof(wifi_selected_ssid), "%s", ssid ? ssid : "");
    if (ssid) {
        char title[64];
        std::snprintf(title, sizeof(title), translated(app::TextId::SelectedSsidFormat), ssid);
        lv_label_set_text(wifi_selected_name_label, title);
        lv_obj_set_hidden(wifi_selected_name_label, false);
        lv_obj_set_hidden(wifi_name_input, true);
    } else {
        lv_obj_set_hidden(wifi_selected_name_label, true);
        lv_obj_set_hidden(wifi_name_input, false);
    }
    lv_textarea_set_text(wifi_password_input, "");
    set_wifi_password_status(app::TextId::PasswordRequirements);
    lv_obj_set_hidden(wifi_overlay, true);
    lv_obj_set_hidden(wifi_password_screen, false);
    lv_keyboard_set_textarea(wifi_keyboard, ssid ? wifi_password_input : wifi_name_input);
    lv_keyboard_set_mode(wifi_keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_obj_set_hidden(wifi_keyboard, true);
    if (wifi_password_input) {
        lv_obj_set_pos(wifi_password_input, 1, 19);
        lv_obj_set_width(wifi_password_input, 252);
    }
#else
    lv_obj_move_foreground(wifi_keyboard);
#endif
    activate_encoder_group(wifi_password_focus_group);
    lv_group_focus_obj(ssid ? wifi_password_input : wifi_name_input);
}

void wifi_select_cb(lv_event_t* event) {
    const size_t index = reinterpret_cast<uintptr_t>(lv_event_get_user_data(event)) - 1;
    if (index >= 12 || !wifi_visible_names[index][0]) return;
    if (wifi_manager && wifi_manager->submitSaved(wifi_visible_names[index])) {
        wifi_form_open = false;
        return;
    }
    wifi_show_form(wifi_visible_names[index]);
}

void wifi_manual_cb(lv_event_t*) { wifi_show_form(nullptr); }

void wifi_back_cb(lv_event_t*) {
    wifi_form_open = false;
    wifi_selected_ssid[0] = '\0';
    lv_textarea_set_text(wifi_password_input, "");
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    if (wifi_keyboard) lv_obj_set_hidden(wifi_keyboard, true);
    if (wifi_password_input) {
        lv_obj_set_pos(wifi_password_input, 1, 19);
        lv_obj_set_width(wifi_password_input, 252);
    }
#endif
    lv_obj_set_hidden(wifi_password_screen, true);
    lv_obj_set_hidden(wifi_overlay, false);
    activate_encoder_group(wifi_scan_focus_group);
}

void wifi_focus_cb(lv_event_t* event) {
    lv_obj_t* target = lv_event_get_target_obj(event);
    lv_keyboard_set_textarea(wifi_keyboard, target);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    if (wifi_password_input && target == wifi_password_input) {
        lv_obj_set_pos(wifi_password_input, 26, 0);
        lv_obj_set_width(wifi_password_input, 226);
        if (wifi_selected_name_label) lv_obj_set_hidden(wifi_selected_name_label, true);
    }
    lv_obj_set_hidden(wifi_keyboard, false);
    lv_obj_move_foreground(wifi_keyboard);
#endif
}















void wifi_submit_cb(lv_event_t*) {
    const char* ssid = lv_textarea_get_text(wifi_name_input);
    const char* password = lv_textarea_get_text(wifi_password_input);
    if (!wifi_manager || !wifi_manager->submit(ssid, password)) {
        set_wifi_password_status(app::TextId::InvalidWifiCredentials);
        return;
    }
    lv_textarea_set_text(wifi_password_input, "");
    set_wifi_password_status(app::TextId::Connecting);
}

void initialize_boot_logo_descriptor(lv_image_dsc_t& descriptor,
                                     const uint8_t* start,
                                     const uint8_t* end) {
    descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
    descriptor.header.cf = LV_COLOR_FORMAT_RGB565A8;
    descriptor.header.flags = 0;
    descriptor.header.w = 400;
    descriptor.header.h = 250;
    descriptor.header.stride = 400 * 2;
    descriptor.data_size = static_cast<uint32_t>(end - start);
    descriptor.data = start;
}

bool update_boot_logo_profile() {
    if (!boot_logo_descriptor.data_size) return true;
    lv_image_cache_drop(&boot_logo_descriptor);
    if (hal::image_color_profile::embeddedAssetUsesOriginal(
            display_inverted, FUSIONBEAT_BOOT_LOGO_COLOR_ADJUST)) {
        boot_logo_descriptor.data = boot_logo_rgb565a8_start;
        return true;
    }
    if (!boot_logo_alternate) {
        boot_logo_alternate = static_cast<uint8_t*>(heap_caps_malloc(
            boot_logo_descriptor.data_size,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!boot_logo_alternate) return false;
    }
    hal::image_color_profile::convertEmbeddedRgb565A8(
        boot_logo_alternate, boot_logo_rgb565a8_start,
        boot_logo_descriptor.data_size, 400U * 250U * 2U,
        display_inverted, FUSIONBEAT_BOOT_LOGO_COLOR_ADJUST);
    boot_logo_descriptor.data = boot_logo_alternate;
    return true;
}

void apply_boot_theme() {
    if (!boot_overlay) return;
    const bool light = rendered_theme(current_theme) == app::ThemeMode::Light;
    lv_obj_set_style_bg_color(boot_overlay,
                              light ? lv_color_white() : lv_color_black(), 0);
    if (boot_logo) {
        lv_image_set_src(boot_logo, &boot_logo_descriptor);
    }
    if (boot_spinner) {
        lv_obj_set_style_arc_color(boot_spinner,
                                   lv_color_hex(light ? 0xC8E9F2 : 0x163A55),
                                   LV_PART_MAIN);
        lv_obj_set_style_arc_color(boot_spinner,
                                   lv_color_hex(light ? 0x087DA5 : 0x27D7FF),
                                   LV_PART_INDICATOR);
    }
    if (boot_status_label) {
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
        const auto color = theme_color(kPlayerInfoRole);
#else
        const auto color = light ? 0x12485D : 0xD8F7FF;
#endif
        lv_obj_set_style_text_color(boot_status_label, lv_color_hex(color), 0);
    }
}

void build_boot_screen() {
    boot_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(boot_overlay, board::kWidth, board::kHeight);
    lv_obj_set_pos(boot_overlay, 0, 0);
    lv_obj_set_style_bg_color(boot_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(boot_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(boot_overlay, 0, 0);
    lv_obj_set_style_pad_all(boot_overlay, 0, 0);
    lv_obj_set_scrollable(boot_overlay, false);

    initialize_boot_logo_descriptor(boot_logo_descriptor,
                                    boot_logo_rgb565a8_start,
                                    boot_logo_rgb565a8_end);
    if (!update_boot_logo_profile()) {
        ESP_LOGE(kTag, "could not allocate alternate boot-logo profile");
    }
    boot_logo = lv_image_create(boot_overlay);
    constexpr int statusTop = kSmallLandscape ? 210 : (kCompactLandscape ? 228 : 278);
    constexpr int logoScale = kSmallLandscape ? 205 : (kCompactLandscape ? 224 : 256);
    // The final 17 rows of the 400x250 asset are transparent.
    constexpr int visibleLogoHeight = (233 * logoScale + 128) / 256;
    if constexpr (kCompactLandscape) {
        lv_obj_align(boot_logo, LV_ALIGN_TOP_MID, 0, 0);
    } else {
        lv_image_set_pivot(boot_logo, 200, 0);
        lv_obj_align(boot_logo, LV_ALIGN_TOP_MID, 0, (statusTop - visibleLogoHeight) / 2);
    }
    lv_image_set_scale(boot_logo, logoScale);

    boot_spinner = lv_spinner_create(boot_overlay);
    const int boot_spinner_size = kSmallLandscape ? 20 : 28;
    lv_obj_set_size(boot_spinner, boot_spinner_size, boot_spinner_size);
    lv_obj_set_pos(boot_spinner, kSmallLandscape ? 34 : 70,
                   kSmallLandscape ? 211 : (kCompactLandscape ? 224 : 274));
    lv_spinner_set_anim_duration(boot_spinner, 900);
    lv_spinner_set_arc_sweep(boot_spinner, 210);
    const int boot_spinner_arc_width = kSmallLandscape ? 2 : 3;
    lv_obj_set_style_arc_width(boot_spinner, boot_spinner_arc_width,
                               LV_PART_MAIN);
    lv_obj_set_style_arc_width(boot_spinner, boot_spinner_arc_width,
                               LV_PART_INDICATOR);

    boot_status_label = make_translated_label(
        boot_overlay, app::TextId::WifiSearchingSaved, ColorRole::Accent);
    lv_obj_set_pos(boot_status_label, 0, statusTop);
    lv_obj_set_size(boot_status_label, board::kWidth, 22);
    lv_obj_set_style_text_align(boot_status_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(boot_status_label, LV_LABEL_LONG_MODE_DOTS);
    apply_boot_theme();
}

void build_screensaver() {
    screensaver_overlay = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(screensaver_overlay);
    lv_obj_set_size(screensaver_overlay, board::kWidth, board::kHeight);
    lv_obj_set_pos(screensaver_overlay, 0, 0);
    // A screensaver is deliberately independent from the selected UI theme:
    // black emits the least light and gives the clock maximum contrast.
    lv_obj_set_style_bg_color(screensaver_overlay,
                              screensaver_background_color(), 0);
    lv_obj_set_style_bg_opa(screensaver_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(screensaver_overlay, 0, 0);
    lv_obj_set_style_pad_all(screensaver_overlay, 0, 0);
    lv_obj_set_scrollable(screensaver_overlay, false);

    // LVGL transforms do not enlarge an object's layout box.  A dedicated
    // clipping parent therefore guarantees a real 10 px safety margin around
    // the scaled clock, regardless of its current position.
    screensaver_safe_area = lv_obj_create(screensaver_overlay);
    lv_obj_remove_style_all(screensaver_safe_area);
    lv_obj_set_pos(screensaver_safe_area, 10, 10);
    lv_obj_set_size(screensaver_safe_area, board::kWidth - 20,
                    board::kHeight - 20);
    lv_obj_set_style_bg_opa(screensaver_safe_area, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(screensaver_safe_area, 0, 0);
    lv_obj_set_style_pad_all(screensaver_safe_area, 0, 0);
    lv_obj_set_scrollable(screensaver_safe_area, false);
    lv_obj_set_overflow_visible(screensaver_safe_area, false);

    screensaver_clock_group = lv_obj_create(screensaver_safe_area);
    lv_obj_remove_style_all(screensaver_clock_group);
    lv_obj_set_size(screensaver_clock_group,
                    kSmallLandscape ? 296 : 420,
                    kSmallLandscape ? 76 : 118);
    lv_obj_set_style_bg_opa(screensaver_clock_group, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(screensaver_clock_group, 0, 0);
    lv_obj_set_style_pad_all(screensaver_clock_group, 0, 0);
    lv_obj_set_style_pad_column(screensaver_clock_group,
                                kSmallLandscape ? 5 : 10, 0);
    lv_obj_set_scrollable(screensaver_clock_group, false);
    lv_obj_set_flex_flow(screensaver_clock_group, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(screensaver_clock_group, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);

    // This is a native 96 px bitmap font.  Unlike transform_scale it needs no
    // intermediate image layer, so RGB565 byte order and clipping stay exact.
    screensaver_clock = lv_label_create(screensaver_clock_group);
    lv_obj_remove_style_all(screensaver_clock);
    lv_label_set_text(screensaver_clock, "00:00");
    lv_obj_set_style_bg_opa(screensaver_clock, LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_color(screensaver_clock,
                                screensaver_foreground_color(), 0);
    lv_obj_set_style_text_font(screensaver_clock,
                               kSmallLandscape ? &lv_font_montserrat_48
                                               : &fusionbeat_clock_96, 0);
    lv_obj_set_size(screensaver_clock, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_text_align(screensaver_clock, LV_TEXT_ALIGN_CENTER, 0);

    screensaver_period = lv_label_create(screensaver_clock_group);
    lv_obj_remove_style_all(screensaver_period);
    lv_label_set_text(screensaver_period, "PM");
    lv_obj_set_style_bg_opa(screensaver_period, LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_color(screensaver_period,
                                screensaver_foreground_color(), 0);
    lv_obj_set_style_text_font(screensaver_period,
                               kSmallLandscape ? &fusionbeat_font_latin_16
                                               : &lv_font_montserrat_48, 0);
    lv_obj_set_size(screensaver_period, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_hidden(screensaver_period, true);

    lv_obj_center(screensaver_clock_group);
    enforce_screensaver_palette();
    lv_obj_set_hidden(screensaver_overlay, true);
}

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
// Version 3 code (29 modules) at 2 px/module = 58 px + 1 px quiet border = 60 px
constexpr int32_t kWifiQrSize = 58;
constexpr int32_t kWifiQrPad = 1;
constexpr int32_t kWifiQrCardSize = 60;
constexpr int32_t kWifiListY = 15;
constexpr int32_t kWifiListHeight = 60;
constexpr int32_t kWifiListPad = 1;
#else
// Version 3 codes (29 modules) scale by whole pixels: 3, 4 and 5 px/module.
constexpr int32_t kWifiQrSize = kSmallLandscape ? 99 : (kCompactLandscape ? 132 : 165);
constexpr int32_t kWifiQrPad = kSmallLandscape ? 6 : (kCompactLandscape ? 8 : 10); // Two extra white modules.
constexpr int32_t kWifiQrCardSize = kWifiQrSize + 2 * kWifiQrPad;
constexpr int32_t kWifiListY = kSmallLandscape ? 84 : (kCompactLandscape ? 84 : 88);
constexpr int32_t kWifiListHeight = kSmallLandscape ? 116 : (kCompactLandscape ? 151 : 190);
constexpr int32_t kWifiListPad = kSmallLandscape ? 3 : 5;
#endif
static_assert(kWifiQrCardSize <= kWifiListHeight, "QR card must fit beside the AP list");
// Appends text to a WIFI: QR payload. Field values (escape = true) get the
// standard escaping of \\ ; , : " ; the literal syntax is copied as is.
bool append_wifi_qr(char* out, size_t capacity, size_t& used, const char* text, bool escape) {
    for (const char* p = text; *p; ++p) {
        const bool special = escape &&
            (*p == '\\' || *p == ';' || *p == ',' || *p == ':' || *p == '"');
        if (used + (special ? 2 : 1) >= capacity) return false;
        if (special) out[used++] = '\\';
        out[used++] = *p;
    }
    out[used] = '\0';
    return true;
}

// WIFI:T:nopass;S:<ssid>;; for the open AP, WIFI:T:WPA;S:<ssid>;P:<key>;; otherwise.
bool build_wifi_qr_payload(const net::WifiSnapshot& wifi, char* out, size_t capacity) {
    if (!out || capacity == 0 || wifi.ap_ssid[0] == '\0') return false;
    size_t used = 0;
    out[0] = '\0';
    const bool open = wifi.ap_password[0] == '\0';
    if (!append_wifi_qr(out, capacity, used, open ? "WIFI:T:nopass;S:" : "WIFI:T:WPA;S:", false) ||
        !append_wifi_qr(out, capacity, used, wifi.ap_ssid, true)) return false;
    if (!open && (!append_wifi_qr(out, capacity, used, ";P:", false) ||
                  !append_wifi_qr(out, capacity, used, wifi.ap_password, true))) return false;
    return append_wifi_qr(out, capacity, used, ";;", false);
}

#if LV_USE_QRCODE
bool render_wifi_qr(const char* payload) {
    // Keep the modules visibly black and the quiet zone and card white,
    // independent of the UI theme and the panel's electrical inversion mode.
    const bool reversed = visual_polarity_inverted();
    const lv_color_t dark = reversed ? lv_color_white() : lv_color_black();
    const lv_color_t light = reversed ? lv_color_black() : lv_color_white();
    lv_obj_set_style_bg_color(wifi_qr_card, light, 0);
    lv_qrcode_set_dark_color(wifi_qr_code, dark);
    lv_qrcode_set_light_color(wifi_qr_code, light);
    return lv_qrcode_update(wifi_qr_code, payload, std::strlen(payload)) == LV_RESULT_OK;
}
#endif

void update_wifi_qr(const net::WifiSnapshot& wifi) {
#if LV_USE_QRCODE
    if (!wifi_qr_card) return;
    char payload[sizeof(wifi_qr_payload)];
    if (!build_wifi_qr_payload(wifi, payload, sizeof(payload))) {
        lv_obj_set_hidden(wifi_qr_card, true);
        return;
    }
    if (wifi_qr_code && std::strcmp(payload, wifi_qr_payload) == 0) {
        lv_obj_set_hidden(wifi_qr_card, false);
        return;
    }
    if (!wifi_qr_code) {
        // Created lazily: only devices that actually show the AP screen pay
        // for the bitmap (about 2 KB, LVGL heap = PSRAM).
        wifi_qr_code = lv_qrcode_create(wifi_qr_card);
        if (!wifi_qr_code) return;
        lv_qrcode_set_size(wifi_qr_code, kWifiQrSize);
        lv_qrcode_set_quiet_zone(wifi_qr_code, true);
        lv_obj_set_clickable(wifi_qr_code, false);
        lv_obj_center(wifi_qr_code);
    }
    if (!render_wifi_qr(payload)) {
        wifi_qr_payload[0] = '\0';
        lv_obj_set_hidden(wifi_qr_card, true);
        return;
    }
    ESP_LOGI(kTag, "AP Wi-Fi QR ready (%d px)", int(kWifiQrSize));
    std::snprintf(wifi_qr_payload, sizeof(wifi_qr_payload), "%s", payload);
    lv_obj_set_hidden(wifi_qr_card, false);
#else
    (void)wifi;
#endif
}


#if defined(FUSIONBEAT_DISPLAY_SSD1322)
static lv_obj_t* g_oled_wifi_qr_overlay = nullptr;
static lv_obj_t* g_oled_wifi_qr_info = nullptr;
static lv_group_t* g_oled_wifi_qr_group = nullptr;

static void oled_open_wifi_qr() {
    if (!g_oled_wifi_qr_overlay) return;
    if (wifi_manager) {
        const net::WifiSnapshot wifi = wifi_manager->snapshot();
        if (g_oled_wifi_qr_info) {
            char info[128]{};
            if (wifi.ap_password[0]) {
                std::snprintf(info, sizeof(info), "AP:\n%s\n\nPW:\n%s",
                              wifi.ap_ssid, wifi.ap_password);
            } else {
                std::snprintf(info, sizeof(info), "AP:\n%s", wifi.ap_ssid);
            }
            lv_label_set_text(g_oled_wifi_qr_info, info);
        }
    }
    lv_obj_set_hidden(g_oled_wifi_qr_overlay, false);
    lv_obj_move_foreground(g_oled_wifi_qr_overlay);
    if (g_oled_wifi_qr_group) activate_encoder_group(g_oled_wifi_qr_group);
}

static void oled_close_wifi_qr() {
    if (g_oled_wifi_qr_overlay) lv_obj_set_hidden(g_oled_wifi_qr_overlay, true);
    restore_encoder_focus_group();
}
#endif

void build_wifi_screen() {
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    // --- 1. FŐ WI-FI LISTA KÉPERNYŐ (teljes 256x64 szélesség) ---
    wifi_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(wifi_overlay, 256, 64);
    lv_obj_set_pos(wifi_overlay, 0, 0);
    lv_obj_set_style_bg_color(wifi_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(wifi_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(wifi_overlay, 0, 0);
    lv_obj_set_style_pad_all(wifi_overlay, 1, 0);
    lv_obj_set_scrollable(wifi_overlay, false);
    lv_obj_set_hidden(wifi_overlay, true);

    // Felső sor: AP név/jelszó balra + QR gomb jobbra
    wifi_ap_label = make_translated_label(wifi_overlay, app::TextId::WifiStarting, ColorRole::Text);
    lv_obj_set_pos(wifi_ap_label, 2, 1);
    lv_obj_set_size(wifi_ap_label, 214, 14);
    lv_obj_set_style_text_color(wifi_ap_label, lv_color_white(), 0);
    lv_obj_set_style_text_font(wifi_ap_label, &fusionbeat_font_latin_12, 0);
    lv_label_set_long_mode(wifi_ap_label, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);

    lv_obj_t* qr_btn = lv_button_create(wifi_overlay);
    lv_obj_set_size(qr_btn, 34, 14);
    lv_obj_set_pos(qr_btn, 220, 0);
    lv_obj_set_style_bg_color(qr_btn, lv_color_black(), 0);
    lv_obj_set_style_border_color(qr_btn, lv_color_white(), 0);
    lv_obj_set_style_border_width(qr_btn, 1, 0);
    lv_obj_set_style_radius(qr_btn, 2, 0);
    lv_obj_set_style_pad_all(qr_btn, 0, 0);
    lv_obj_t* qr_btn_lbl = make_label(qr_btn, "QR", ColorRole::Text);
    lv_obj_set_style_text_color(qr_btn_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(qr_btn_lbl, &fusionbeat_font_latin_12, 0);
    lv_obj_center(qr_btn_lbl);
    lv_obj_add_event_cb(qr_btn, [](lv_event_t*) { oled_open_wifi_qr(); }, LV_EVENT_CLICKED, nullptr);
    add_focus(wifi_scan_focus_group, qr_btn);

    wifi_ap_key_label = make_translated_label(wifi_overlay, app::TextId::WebAddress, ColorRole::Muted);
    lv_obj_set_size(wifi_ap_key_label, 1, 1);
    lv_obj_set_hidden(wifi_ap_key_label, true);

    wifi_status_label = make_translated_label(wifi_overlay, app::TextId::WifiScanning, ColorRole::Muted);
    lv_obj_set_size(wifi_status_label, 1, 1);
    lv_obj_set_hidden(wifi_status_label, true);

    // Teljes szélességű görgethető hálózatlista (3 sor látszik tisztán)
    wifi_list = lv_obj_create(wifi_overlay);
    lv_obj_set_size(wifi_list, 254, 47);
    lv_obj_set_pos(wifi_list, 0, 16);
    lv_obj_set_style_bg_color(wifi_list, lv_color_black(), 0);
    lv_obj_set_style_border_width(wifi_list, 0, 0);
    lv_obj_set_style_pad_all(wifi_list, 0, 0);
    lv_obj_set_style_pad_row(wifi_list, 1, 0);
    lv_obj_set_flex_flow(wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(wifi_list, LV_DIR_VER);
    lv_obj_set_scroll_momentum(wifi_list, false);

    if (ui_capabilities.sd || ui_capabilities.bluetooth) {
        lv_obj_t* offline = lv_button_create(wifi_list);
        lv_obj_set_size(offline, 250, 15);
        lv_obj_set_style_bg_color(offline, lv_color_black(), 0);
        lv_obj_set_style_border_color(offline, lv_color_make(80, 80, 80), 0);
        lv_obj_set_style_border_width(offline, 1, 0);
        lv_obj_set_style_radius(offline, 2, 0);
        lv_obj_set_style_pad_all(offline, 0, 0);
        lv_obj_t* off_lbl = make_translated_label(offline, app::TextId::StartReducedMode, ColorRole::Text);
        lv_obj_set_style_text_color(off_lbl, lv_color_white(), 0);
        lv_obj_set_style_text_font(off_lbl, &fusionbeat_font_latin_12, 0);
        lv_obj_align(off_lbl, LV_ALIGN_LEFT_MID, 4, 0);
        lv_obj_add_event_cb(offline, [](lv_event_t*) {
            if (wifi_manager) wifi_manager->requestReducedMode();
        }, LV_EVENT_CLICKED, nullptr);
        add_focus(wifi_scan_focus_group, offline);
    }

    for (size_t i = 0; i < std::size(wifi_row_buttons); ++i) {
        wifi_row_buttons[i] = lv_button_create(wifi_list);
        lv_obj_set_size(wifi_row_buttons[i], 250, 15);
        lv_obj_set_style_bg_color(wifi_row_buttons[i], lv_color_black(), 0);
        lv_obj_set_style_border_color(wifi_row_buttons[i], lv_color_make(80, 80, 80), 0);
        lv_obj_set_style_border_width(wifi_row_buttons[i], 1, 0);
        lv_obj_set_style_radius(wifi_row_buttons[i], 2, 0);
        lv_obj_set_style_pad_all(wifi_row_buttons[i], 0, 0);
        lv_obj_add_event_cb(wifi_row_buttons[i], wifi_select_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1)));
        wifi_row_labels[i] = make_label(wifi_row_buttons[i], "", ColorRole::Text);
        lv_obj_set_width(wifi_row_labels[i], 242);
        lv_obj_set_style_text_color(wifi_row_labels[i], lv_color_white(), 0);
        lv_obj_set_style_text_font(wifi_row_labels[i], &fusionbeat_font_latin_12, 0);
        lv_obj_set_style_text_align(wifi_row_labels[i], LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_long_mode(wifi_row_labels[i], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(wifi_row_labels[i], LV_ALIGN_LEFT_MID, 4, 0);
        add_focus(wifi_scan_focus_group, wifi_row_buttons[i]);
        lv_obj_set_hidden(wifi_row_buttons[i], true);
        ui_build_yield();
    }

    wifi_scanning_label = make_translated_label(wifi_list, app::TextId::WifiScanningNearby, ColorRole::Muted);
    lv_obj_set_style_text_color(wifi_scanning_label, lv_color_white(), 0);
    lv_obj_set_style_text_font(wifi_scanning_label, &fusionbeat_font_latin_12, 0);

    // Rejtett SSID gomb a lista végén (görgethető, nem vesz el helyet felülről)
    wifi_manual_button = lv_button_create(wifi_list);
    lv_obj_set_size(wifi_manual_button, 250, 15);
    lv_obj_set_style_bg_color(wifi_manual_button, lv_color_black(), 0);
    lv_obj_set_style_border_color(wifi_manual_button, lv_color_make(80, 80, 80), 0);
    lv_obj_set_style_border_width(wifi_manual_button, 1, 0);
    lv_obj_set_style_radius(wifi_manual_button, 2, 0);
    lv_obj_set_style_pad_all(wifi_manual_button, 0, 0);
    lv_obj_add_event_cb(wifi_manual_button, wifi_manual_cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_t* man_lbl = make_translated_label(wifi_manual_button, app::TextId::HiddenSsid, ColorRole::Text);
    lv_obj_set_style_text_color(man_lbl, lv_color_white(), 0);
    lv_obj_set_style_text_font(man_lbl, &fusionbeat_font_latin_12, 0);
    lv_obj_align(man_lbl, LV_ALIGN_LEFT_MID, 4, 0);
    add_focus(wifi_scan_focus_group, wifi_manual_button);

    // --- 2. DEDIKÁLT QR-KÓD ABLAK (csak ha a QR gombra nyomsz) ---
    g_oled_wifi_qr_group = lv_group_create();
    g_oled_wifi_qr_overlay = lv_obj_create(lv_layer_top());
    lv_obj_set_size(g_oled_wifi_qr_overlay, 256, 64);
    lv_obj_set_pos(g_oled_wifi_qr_overlay, 0, 0);
    lv_obj_set_style_bg_color(g_oled_wifi_qr_overlay, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(g_oled_wifi_qr_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(g_oled_wifi_qr_overlay, 0, 0);
    lv_obj_set_style_pad_all(g_oled_wifi_qr_overlay, 1, 0);
    lv_obj_set_scrollable(g_oled_wifi_qr_overlay, false);
    lv_obj_set_hidden(g_oled_wifi_qr_overlay, true);

    lv_obj_t* qr_back = make_icon_button(g_oled_wifi_qr_overlay, LV_SYMBOL_LEFT, 24, 15,
        app::ui_contract::ControlId::Back, app::ui_contract::ActionId::Back, g_oled_wifi_qr_group);
    lv_obj_set_pos(qr_back, 1, 1);
    style_header_button(qr_back);
    lv_obj_add_event_cb(qr_back, [](lv_event_t*) { oled_close_wifi_qr(); }, LV_EVENT_CLICKED, nullptr);

    g_oled_wifi_qr_info = make_label(g_oled_wifi_qr_overlay, "AP", ColorRole::Text);
    lv_obj_set_pos(g_oled_wifi_qr_info, 2, 17);
    lv_obj_set_size(g_oled_wifi_qr_info, 188, 46);
    lv_obj_set_style_text_color(g_oled_wifi_qr_info, lv_color_white(), 0);
    lv_obj_set_style_text_font(g_oled_wifi_qr_info, &fusionbeat_font_latin_12, 0);
    lv_label_set_long_mode(g_oled_wifi_qr_info, LV_LABEL_LONG_WRAP);

#if LV_USE_QRCODE
    wifi_qr_card = lv_obj_create(g_oled_wifi_qr_overlay);
    lv_obj_set_size(wifi_qr_card, kWifiQrCardSize, kWifiQrCardSize);
    lv_obj_align(wifi_qr_card, LV_ALIGN_RIGHT_MID, -1, 0);
    lv_obj_set_style_bg_opa(wifi_qr_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(wifi_qr_card, 0, 0);
    lv_obj_set_style_radius(wifi_qr_card, 2, 0);
    lv_obj_set_style_pad_all(wifi_qr_card, 0, 0);
    lv_obj_set_scrollable(wifi_qr_card, false);
    lv_obj_set_clickable(wifi_qr_card, false);
    lv_obj_set_hidden(wifi_qr_card, true);
#endif

    // --- 3. JELSZÓBEVITELI KÉPERNYŐ (tiszta sorok, előhívható billentyűzettel) ---
    wifi_password_screen = lv_obj_create(lv_layer_top());
    lv_obj_set_size(wifi_password_screen, 256, 64);
    lv_obj_set_pos(wifi_password_screen, 0, 0);
    lv_obj_set_style_bg_color(wifi_password_screen, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(wifi_password_screen, LV_OPA_COVER, 0);
lv_obj_set_style_border_width(wifi_password_screen, 0, 0);
lv_obj_set_style_pad_all(wifi_password_screen, 1, 0);
lv_obj_set_scrollable(wifi_password_screen, false);
lv_obj_set_hidden(wifi_password_screen, true);
// 1. sor (y=0..15): Vissza gomb + Hálózat neve
lv_obj_t* back = lv_button_create(wifi_password_screen);
lv_obj_set_size(back, 22, 15);
lv_obj_set_pos(back, 1, 0);
lv_obj_set_style_bg_color(back, lv_color_black(), 0);
lv_obj_set_style_border_color(back, lv_color_white(), 0);
lv_obj_set_style_border_width(back, 1, 0);
lv_obj_set_style_pad_all(back, 0, 0);
lv_obj_add_event_cb(back, wifi_back_cb, LV_EVENT_CLICKED, nullptr);
lv_obj_t* back_lbl = make_label(back, LV_SYMBOL_LEFT, ColorRole::Text);
lv_obj_set_style_text_color(back_lbl, lv_color_white(), 0);
lv_obj_center(back_lbl);
add_focus(wifi_password_focus_group, back);
wifi_selected_name_label = make_label(wifi_password_screen, "", ColorRole::Accent);
lv_obj_set_pos(wifi_selected_name_label, 26, 1);
lv_obj_set_size(wifi_selected_name_label, 226, 14);
lv_obj_set_style_text_color(wifi_selected_name_label, lv_color_white(), 0);
lv_obj_set_style_text_font(wifi_selected_name_label, &fusionbeat_font_latin_12, 0);
lv_label_set_long_mode(wifi_selected_name_label, LV_LABEL_LONG_MODE_DOTS);
lv_obj_set_hidden(wifi_selected_name_label, true);
wifi_name_input = lv_textarea_create(wifi_password_screen);
lv_obj_set_size(wifi_name_input, 226, 18);
lv_obj_set_pos(wifi_name_input, 26, 0);
lv_textarea_set_one_line(wifi_name_input, true);
lv_textarea_set_max_length(wifi_name_input, 32);
lv_obj_set_style_text_font(wifi_name_input, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_pad_ver(wifi_name_input, 1, 0);
lv_obj_set_style_pad_hor(wifi_name_input, 3, 0);
lv_obj_add_event_cb(wifi_name_input, wifi_focus_cb, LV_EVENT_CLICKED, nullptr);
add_focus(wifi_password_focus_group, wifi_name_input);
lv_obj_set_hidden(wifi_name_input, true);
// 2. sor (y=19..38): Jelszó mező (20 px magas, így nem vágja le a betűk alját!)
wifi_password_input = lv_textarea_create(wifi_password_screen);
lv_obj_set_size(wifi_password_input, 252, 20);
lv_obj_set_pos(wifi_password_input, 1, 19);
lv_textarea_set_one_line(wifi_password_input, true);
lv_textarea_set_max_length(wifi_password_input, 63);
lv_textarea_set_password_mode(wifi_password_input, false);
lv_obj_set_style_bg_color(wifi_password_input, lv_color_black(), 0);
lv_obj_set_style_text_color(wifi_password_input, lv_color_white(), 0);
lv_obj_set_style_border_color(wifi_password_input, lv_color_white(), 0);
lv_obj_set_style_border_width(wifi_password_input, 1, 0);
lv_obj_set_style_text_font(wifi_password_input, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_pad_ver(wifi_password_input, 2, 0);
lv_obj_set_style_pad_hor(wifi_password_input, 4, 0);
lv_obj_add_event_cb(wifi_password_input, wifi_focus_cb, LV_EVENT_CLICKED, nullptr);
add_focus(wifi_password_focus_group, wifi_password_input);
// 3. sor (y=41..55): Csatlakozás gomb + Státusz (csak ha a billentyűzet rejtve van)
lv_obj_t* connect = lv_button_create(wifi_password_screen);
lv_obj_set_size(connect, 110, 15);
lv_obj_set_pos(connect, 1, 42);
lv_obj_set_style_bg_color(connect, lv_color_black(), 0);
lv_obj_set_style_border_color(connect, lv_color_white(), 0);
lv_obj_set_style_border_width(connect, 1, 0);
lv_obj_set_style_pad_all(connect, 0, 0);
lv_obj_add_event_cb(connect, wifi_submit_cb, LV_EVENT_CLICKED, nullptr);
lv_obj_t* conn_lbl = make_translated_label(connect, app::TextId::Connect, ColorRole::Text);
lv_obj_set_style_text_color(conn_lbl, lv_color_white(), 0);
lv_obj_set_style_text_font(conn_lbl, &fusionbeat_font_latin_12, 0);
lv_obj_center(conn_lbl);
add_focus(wifi_password_focus_group, connect);
wifi_password_status_label = make_translated_label(wifi_password_screen, app::TextId::PasswordRequirements, ColorRole::Muted);
lv_obj_set_pos(wifi_password_status_label, 115, 43);
lv_obj_set_size(wifi_password_status_label, 138, 14);
lv_obj_set_style_text_color(wifi_password_status_label, lv_color_white(), 0);
lv_obj_set_style_text_font(wifi_password_status_label, &fusionbeat_font_latin_12, 0);
lv_label_set_long_mode(wifi_password_status_label, LV_LABEL_LONG_MODE_DOTS);
// Billentyűzet: alapból REJTVE van, csak akkor ugrik fel, ha a mezőre kattintasz!
   wifi_keyboard = lv_keyboard_create(wifi_password_screen);
    lv_keyboard_set_map(wifi_keyboard, LV_KEYBOARD_MODE_SPECIAL, wifi_special_keys, wifi_special_ctrl);
    lv_obj_set_size(wifi_keyboard, 256, 44);
    lv_obj_set_style_text_font(wifi_keyboard, &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_align(wifi_keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_hidden(wifi_keyboard, true);
    lv_obj_add_event_cb(wifi_keyboard, [](lv_event_t*) {
        auto* field = lv_keyboard_get_textarea(wifi_keyboard);
        leave_keyboard(wifi_keyboard);
        lv_obj_set_hidden(wifi_keyboard, true);
        if (wifi_password_input) {
            lv_obj_set_pos(wifi_password_input, 1, 19);
            lv_obj_set_width(wifi_password_input, 252);
        }
        if (wifi_selected_ssid[0] && wifi_selected_name_label) {
            lv_obj_set_hidden(wifi_selected_name_label, false);
        }
        if (field == wifi_name_input && wifi_password_input) {
            lv_group_focus_obj(wifi_password_input);
        }
    }, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(wifi_keyboard, [](lv_event_t*) {
        leave_keyboard(wifi_keyboard);
        lv_obj_set_hidden(wifi_keyboard, true);
        if (wifi_password_input) {
            lv_obj_set_pos(wifi_password_input, 1, 19);
            lv_obj_set_width(wifi_password_input, 252);
        }
        if (wifi_selected_ssid[0] && wifi_selected_name_label) {
            lv_obj_set_hidden(wifi_selected_name_label, false);
        }
    }, LV_EVENT_CANCEL, nullptr);
    add_focus(wifi_password_focus_group, wifi_keyboard);
    return;
#else





wifi_overlay = lv_obj_create(lv_layer_top());
lv_obj_set_size(wifi_overlay, board::kWidth, board::kHeight);
 lv_obj_set_pos(wifi_overlay, 0, 0);
    themed_background(wifi_overlay, ColorRole::Background);
    lv_obj_set_style_bg_opa(wifi_overlay, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(wifi_overlay, 0, 0);
    lv_obj_set_style_pad_all(wifi_overlay,
                             kPageOuterPadding, 0);
    lv_obj_set_scrollable(wifi_overlay, false);
    lv_obj_set_hidden(wifi_overlay, true);

    lv_obj_t* heading = make_translated_label(wifi_overlay, app::TextId::WifiSetupHeader,
                                              ColorRole::Accent);
    lv_obj_set_pos(heading, kSmallLandscape ? 4 : (kCompactLandscape ? 4 : 8),
                   (kCompactLandscape || kSmallLandscape) ? 2 : 4);
    lv_obj_set_width(heading, kSmallLandscape ? 180 : 320);
    lv_obj_t* wifi_language_dropdown = make_language_dropdown(
        wifi_overlay, wifi_scan_focus_group);
    if constexpr (kSmallLandscape) {
        lv_obj_set_size(wifi_language_dropdown, 122, 28);
    }
    lv_obj_align(wifi_language_dropdown, LV_ALIGN_TOP_RIGHT, 0, 0);
    wifi_ap_label = make_translated_label(wifi_overlay, app::TextId::WifiStarting,
                                          ColorRole::Text);
    lv_obj_set_pos(wifi_ap_label, kSmallLandscape ? 4 : (kCompactLandscape ? 4 : 8),
                   kSmallLandscape ? 29 : (kCompactLandscape ? 25 : 27));
    lv_obj_set_size(wifi_ap_label, kSmallLandscape ? 308 : 450, 18);
    lv_label_set_long_mode(wifi_ap_label, LV_LABEL_LONG_MODE_DOTS);
    wifi_ap_key_label = make_translated_label(wifi_overlay, app::TextId::WebAddress,
                                              ColorRole::Muted);
    lv_obj_set_pos(wifi_ap_key_label, kSmallLandscape ? 4 : (kCompactLandscape ? 4 : 8),
                   kSmallLandscape ? 47 : (kCompactLandscape ? 44 : 47));
    lv_obj_set_size(wifi_ap_key_label, kSmallLandscape ? 308 : 450, 18);
    lv_label_set_long_mode(wifi_ap_key_label, LV_LABEL_LONG_MODE_DOTS);
    wifi_status_label = make_translated_label(wifi_overlay, app::TextId::WifiScanning,
                                              ColorRole::Muted);
    lv_obj_set_pos(wifi_status_label, kSmallLandscape ? 4 : (kCompactLandscape ? 4 : 8),
                   kSmallLandscape ? 65 : (kCompactLandscape ? 63 : 67));
    lv_obj_set_size(wifi_status_label, kSmallLandscape ? 308 : 450, 18);
    lv_label_set_long_mode(wifi_status_label, LV_LABEL_LONG_MODE_DOTS);

    wifi_list = lv_obj_create(wifi_overlay);
    lv_obj_set_size(wifi_list,
                    lv_pct(100),
                    kSmallLandscape ? 116 : (kCompactLandscape ? 151 : 190));
    lv_obj_set_pos(wifi_list, 0,
                   kSmallLandscape ? 84 : (kCompactLandscape ? 84 : 88));
    themed_background(wifi_list, ColorRole::Surface);
    lv_obj_set_style_border_width(wifi_list, 0, 0);
    lv_obj_set_style_shadow_width(wifi_list, 0, 0);
    lv_obj_set_style_pad_all(wifi_list, kSmallLandscape ? 3 : 5, 0);
    lv_obj_set_style_pad_row(wifi_list, kSmallLandscape ? 3 : 5, 0);
    lv_obj_set_flex_flow(wifi_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(wifi_list, LV_DIR_VER);
    lv_obj_set_scroll_momentum(wifi_list, false);
#if LV_USE_QRCODE
    // Rows end left of the QR card; the list itself keeps its full width.
    lv_obj_set_style_pad_right(wifi_list, kWifiQrCardSize + 2 * kWifiListPad, 0);
    wifi_qr_card = lv_obj_create(wifi_overlay);
    lv_obj_set_size(wifi_qr_card, kWifiQrCardSize, kWifiQrCardSize);
    lv_obj_align(wifi_qr_card, LV_ALIGN_TOP_RIGHT, -kWifiListPad,
                 kWifiListY + (kWifiListHeight - kWifiQrCardSize) / 2);
    lv_obj_set_style_bg_opa(wifi_qr_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(wifi_qr_card, 0, 0);
    lv_obj_set_style_shadow_width(wifi_qr_card, 0, 0);
    lv_obj_set_style_radius(wifi_qr_card, 4, 0);
    lv_obj_set_style_pad_all(wifi_qr_card, 0, 0);
    lv_obj_set_scrollable(wifi_qr_card, false);
    lv_obj_set_clickable(wifi_qr_card, false);
    lv_obj_set_hidden(wifi_qr_card, true);
#endif
    if (ui_capabilities.sd || ui_capabilities.bluetooth) {
        lv_obj_t* offline = lv_button_create(wifi_list);
        lv_obj_set_size(offline, lv_pct(100), kSmallLandscape ? 30 : 34);
        themed_background(offline, ColorRole::Primary);
        lv_obj_set_style_radius(offline, 4, 0);
        lv_obj_center(make_translated_label(offline, app::TextId::StartReducedMode,
                                            ColorRole::OnPrimary));
        lv_obj_add_event_cb(offline, [](lv_event_t*) {
            if (wifi_manager) wifi_manager->requestReducedMode();
        }, LV_EVENT_CLICKED, nullptr);
        add_focus(wifi_scan_focus_group, offline);
    }
    for (size_t i = 0; i < std::size(wifi_row_buttons); ++i) {
        wifi_row_buttons[i] = lv_button_create(wifi_list);
        lv_obj_set_size(wifi_row_buttons[i], lv_pct(100),
                        kSmallLandscape ? 30 : 34);
        themed_background(wifi_row_buttons[i], ColorRole::Primary);
        lv_obj_set_style_radius(wifi_row_buttons[i], 4, 0);
        lv_obj_set_style_border_width(wifi_row_buttons[i], 0, 0);
        lv_obj_set_style_shadow_width(wifi_row_buttons[i], 0, 0);
        lv_obj_set_style_outline_width(wifi_row_buttons[i], 0, 0);
        lv_obj_add_event_cb(wifi_row_buttons[i], wifi_select_cb, LV_EVENT_CLICKED,
                            reinterpret_cast<void*>(static_cast<uintptr_t>(i + 1)));
        add_focus(wifi_scan_focus_group, wifi_row_buttons[i]);
        wifi_row_labels[i] = make_label(wifi_row_buttons[i], "", ColorRole::OnPrimary);
        lv_obj_set_width(wifi_row_labels[i], lv_pct(100));
        lv_obj_set_style_text_align(wifi_row_labels[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(wifi_row_labels[i], LV_LABEL_LONG_MODE_DOTS);
        lv_obj_center(wifi_row_labels[i]);
        lv_obj_set_hidden(wifi_row_buttons[i], true);
        ui_build_yield();
    }
    wifi_scanning_label = make_translated_label(wifi_list, app::TextId::WifiScanningNearby,
                                                ColorRole::Muted);
    wifi_manual_button = lv_button_create(wifi_overlay);
    lv_obj_set_size(wifi_manual_button,
                    lv_pct(100),
                    kSmallLandscape ? 30 : (kCompactLandscape ? 28 : 30));
    lv_obj_set_pos(wifi_manual_button, 0,
                   kSmallLandscape ? 204 : (kCompactLandscape ? 240 : 282));
    themed_background(wifi_manual_button, ColorRole::Primary);
    lv_obj_add_event_cb(wifi_manual_button, wifi_manual_cb, LV_EVENT_CLICKED, nullptr);
    add_focus(wifi_scan_focus_group, wifi_manual_button);
    lv_obj_center(make_translated_label(wifi_manual_button, app::TextId::HiddenSsid,
                                        ColorRole::OnPrimary));

    // Separate full-screen password page: the keyboard is always visible here.
    wifi_password_screen = lv_obj_create(lv_layer_top());
    lv_obj_set_size(wifi_password_screen, board::kWidth, board::kHeight);
    lv_obj_set_pos(wifi_password_screen, 0, 0);
    themed_background(wifi_password_screen, ColorRole::Background);
    lv_obj_set_style_bg_opa(wifi_password_screen, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(wifi_password_screen, 0, 0);
    lv_obj_set_style_pad_all(wifi_password_screen, 0, 0);
    lv_obj_set_scrollable(wifi_password_screen, false);
    lv_obj_set_hidden(wifi_password_screen, true);
    wifi_selected_name_label = make_label(wifi_password_screen, "", ColorRole::Accent);
    lv_obj_set_pos(wifi_selected_name_label, kSmallLandscape ? 4 : 8,
                   kSmallLandscape ? 7 : 10);
    lv_obj_set_size(wifi_selected_name_label,
                    kSmallLandscape ? 208 : 330, 22);
    lv_label_set_long_mode(wifi_selected_name_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_hidden(wifi_selected_name_label, true);
    wifi_name_input = lv_textarea_create(wifi_password_screen);
    lv_obj_set_size(wifi_name_input, kSmallLandscape ? 208 : 330, 32);
    lv_obj_set_pos(wifi_name_input, kSmallLandscape ? 4 : 8, 4);
    lv_textarea_set_one_line(wifi_name_input, true);
    lv_textarea_set_max_length(wifi_name_input, 32);
    lv_textarea_set_placeholder_text(wifi_name_input, translated(app::TextId::WifiNamePlaceholder));
    lv_obj_set_scroll_on_focus(wifi_name_input, false);
    lv_obj_add_event_cb(wifi_name_input, wifi_focus_cb, LV_EVENT_CLICKED, nullptr);
    add_focus(wifi_password_focus_group, wifi_name_input);
    lv_obj_set_scroll_on_focus(wifi_name_input, false);
    lv_obj_set_hidden(wifi_name_input, true);
    wifi_password_input = lv_textarea_create(wifi_password_screen);
    lv_obj_set_size(wifi_password_input, kSmallLandscape ? 208 : 330, 32);
    lv_obj_set_pos(wifi_password_input, kSmallLandscape ? 4 : 8,
                   kSmallLandscape ? 38 : 44);
    lv_textarea_set_one_line(wifi_password_input, true);
    lv_textarea_set_max_length(wifi_password_input, 63);
    // The user needs to spot accidental double taps on the small touch keyboard.
    lv_textarea_set_password_mode(wifi_password_input, false);
    lv_textarea_set_placeholder_text(wifi_password_input,
                                     translated(app::TextId::WifiPasswordPlaceholder));
    if (settings_weather_input) {
        lv_textarea_set_placeholder_text(
            settings_weather_input,
            translated(app::TextId::WeatherLocationPrompt));
    }
    if (bluetooth_alias_input) {
        lv_textarea_set_placeholder_text(
            bluetooth_alias_input,
            translated(app::TextId::BluetoothAliasPlaceholder));
    }
    lv_obj_set_scroll_on_focus(wifi_password_input, false);
    lv_obj_add_event_cb(wifi_password_input, wifi_focus_cb, LV_EVENT_CLICKED, nullptr);
    add_focus(wifi_password_focus_group, wifi_password_input);
    lv_obj_set_scroll_on_focus(wifi_password_input, false);
    lv_obj_t* back = lv_button_create(wifi_password_screen);
    lv_obj_set_size(back, kSmallLandscape ? 100 : 126, 32);
    lv_obj_set_pos(back, kSmallLandscape ? 216 : 346, 4);
    themed_background(back, ColorRole::Primary);
    lv_obj_add_event_cb(back, wifi_back_cb, LV_EVENT_CLICKED, nullptr);
    add_focus(wifi_password_focus_group, back);
    lv_obj_center(make_translated_label(back, app::TextId::Back, ColorRole::OnPrimary));
    lv_obj_t* connect = lv_button_create(wifi_password_screen);
    lv_obj_set_size(connect, kSmallLandscape ? 100 : 126, 32);
    lv_obj_set_pos(connect, kSmallLandscape ? 216 : 346,
                   kSmallLandscape ? 38 : 44);
    themed_background(connect, ColorRole::Primary);
    lv_obj_add_event_cb(connect, wifi_submit_cb, LV_EVENT_CLICKED, nullptr);
    add_focus(wifi_password_focus_group, connect);
    lv_obj_center(make_translated_label(connect, app::TextId::Connect, ColorRole::OnPrimary));
    lv_obj_t* status_strip = lv_obj_create(wifi_password_screen);
    lv_obj_set_pos(status_strip, kSmallLandscape ? 4 : 8,
                   kSmallLandscape ? 72 : 82);
    lv_obj_set_size(status_strip, kSmallLandscape ? 312 : 464, 23);
    themed_background(status_strip, ColorRole::Surface);
    lv_obj_set_style_bg_opa(status_strip, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(status_strip, 0, 0);
    lv_obj_set_style_radius(status_strip, 0, 0);
    lv_obj_set_style_pad_all(status_strip, 0, 0);
    lv_obj_set_scrollable(status_strip, false);
    wifi_password_status_label = make_translated_label(
        status_strip, app::TextId::PasswordRequirements, ColorRole::Muted);
    lv_obj_set_pos(wifi_password_status_label, 4, 3);
    lv_obj_set_size(wifi_password_status_label,
                    kSmallLandscape ? 304 : 456, 18);
    lv_label_set_long_mode(wifi_password_status_label, LV_LABEL_LONG_MODE_DOTS);

    wifi_keyboard = lv_keyboard_create(wifi_password_screen);
    lv_keyboard_set_map(wifi_keyboard, LV_KEYBOARD_MODE_SPECIAL, wifi_special_keys, wifi_special_ctrl);
    lv_obj_set_size(wifi_keyboard, kSmallLandscape ? 312 : 464,
                    kSmallLandscape ? 142 : (kCompactLandscape ? 162 : 208));
    lv_obj_set_style_text_font(wifi_keyboard, &lv_font_montserrat_14,
                               LV_PART_ITEMS);
    // lv_keyboard_create() aligns to BOTTOM_MID; set_pos() alone retains that
    // alignment and puts it below the screen, making the parent scroll.
    lv_obj_align(wifi_keyboard, LV_ALIGN_TOP_LEFT, kSmallLandscape ? 4 : 8,
                 kSmallLandscape ? 96 : (kCompactLandscape ? 106 : 108));
    lv_obj_set_style_bg_opa(wifi_keyboard, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(wifi_keyboard, [](lv_event_t* e) {
        auto* field = lv_keyboard_get_textarea(wifi_keyboard);
        const bool encoder_edit = focused_encoder_editor() == wifi_keyboard;
        if (encoder_edit) leave_keyboard(wifi_keyboard);
        if (encoder_edit && field == wifi_name_input) {
            lv_group_focus_obj(wifi_password_input);
            lv_keyboard_set_textarea(wifi_keyboard, wifi_password_input);
        } else wifi_submit_cb(e);
    }, LV_EVENT_READY, nullptr);
    lv_obj_add_event_cb(wifi_keyboard, [](lv_event_t*) { leave_keyboard(wifi_keyboard); },
                        LV_EVENT_CANCEL, nullptr);
    add_focus(wifi_password_focus_group, wifi_keyboard);
#endif
}

void update_wifi_screen() {
    if (!wifi_manager) return;
    const net::WifiSnapshot wifi = wifi_manager->snapshot();
    render_network_settings(wifi);
    if (wifi_manager->reducedMode()) {
        for (size_t i = 0; i < std::size(source_option_buttons); ++i) {
            if (source_option_buttons[i] &&
                app::ui_contract::requiresNetwork(static_cast<app::ui_contract::MediaSource>(i)))
                lv_obj_add_state(source_option_buttons[i], LV_STATE_DISABLED);
        }
    }
    const bool boot_active = !wifi.boot_complete &&
        (!wifi.ap_active || wifi.connected);
    if (boot_overlay) lv_obj_set_hidden(boot_overlay, !boot_active);
    if (boot_active) {
        lv_obj_set_hidden(wifi_overlay, true);
        lv_obj_set_hidden(wifi_password_screen, true);
        return;
    }
   if (!wifi.ap_active || wifi.connected) {
        lv_obj_set_hidden(wifi_overlay, true);
        lv_obj_set_hidden(wifi_password_screen, true);
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (g_oled_wifi_qr_overlay) lv_obj_set_hidden(g_oled_wifi_qr_overlay, true);
#endif
        if (wifi.boot_complete || wifi.connected) wifi_form_open = false;


 if (wifi_setup_active) {
            wifi_setup_active = false;
            restore_encoder_focus_group();
        }
        return;
    }
    if (!wifi_setup_active) {
        wifi_setup_active = true;
        restore_encoder_focus_group();
    }
    if (wifi_form_open) lv_obj_set_hidden(wifi_password_screen, false);
    else lv_obj_set_hidden(wifi_overlay, false);
    if (wifi_shown_revision != wifi.revision) {
        wifi_shown_revision = wifi.revision;
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        char ap_text[96];
        if (wifi.ap_password[0]) {
            std::snprintf(ap_text, sizeof(ap_text), "AP: %s | %s", wifi.ap_ssid, wifi.ap_password);
        } else {
            std::snprintf(ap_text, sizeof(ap_text), "AP: %s", wifi.ap_ssid);
        }
#else
        char ap_text[80];
        std::snprintf(ap_text, sizeof(ap_text), translated(app::TextId::AccessPointFormat),
                      wifi.ap_ssid);
#endif
        if (std::strcmp(lv_label_get_text(wifi_ap_label), ap_text) != 0) lv_label_set_text(wifi_ap_label, ap_text);




  char ap_key_text[64];
        std::snprintf(ap_key_text, sizeof(ap_key_text),
                      translated(app::TextId::AccessPointKeyFormat), wifi.ap_password);
        if (std::strcmp(lv_label_get_text(wifi_ap_key_label), ap_key_text) != 0) lv_label_set_text(wifi_ap_key_label, ap_key_text);
        lv_obj_set_hidden(wifi_ap_key_label, wifi.ap_password[0] == '\0');
        update_wifi_qr(wifi);
        char message[128];
        if (wifi.message_detail[0]) {
            std::snprintf(message, sizeof(message), translated(wifi.message_id), wifi.message_detail);
        } else {
            std::snprintf(message, sizeof(message), "%s", translated(wifi.message_id));
        }
        if (std::strcmp(lv_label_get_text(wifi_status_label), message) != 0) {
            lv_label_set_text(wifi_status_label, message);
        }
        if (wifi_form_open && wifi.message_id != app::TextId::WifiSelectNetwork) {
            set_wifi_password_status(wifi.message_id, wifi.message_detail);
        }
    }
    if (wifi_form_open) return;
    if (wifi_list_revision == wifi.revision || lv_obj_is_scrolling(wifi_list)) return;
    wifi_list_revision = wifi.revision;
    const int32_t scroll_y = lv_obj_get_scroll_y(wifi_list);
    bool list_structure_changed = false;
    // Keep existing SSIDs in their current order. RSSI fluctuations must not
    // move a button under the user's finger when a new scan arrives.
    const size_t network_count = std::min<size_t>(wifi.count, std::size(wifi_row_buttons));
    std::array<uint8_t, 12> order{};
    std::array<bool, 12> used{};
    size_t ordered_count = 0;
    for (const auto& visible_name : wifi_visible_names) {
        if (!visible_name[0]) continue;
        for (size_t i = 0; i < network_count; ++i) {
            if (!used[i] && std::strcmp(visible_name, wifi.networks[i].ssid) == 0) {
                order[ordered_count++] = static_cast<uint8_t>(i);
                used[i] = true;
                break;
            }
        }
    }
    for (size_t i = 0; i < network_count; ++i) {
        if (!used[i]) order[ordered_count++] = static_cast<uint8_t>(i);
    }
    for (size_t i = 0; i < ordered_count; ++i) {
        const net::WifiNetwork& network = wifi.networks[order[i]];
        const bool name_changed = std::strcmp(wifi_visible_names[i], network.ssid) != 0;
        const bool security_changed = wifi_visible_secure[i] != network.secure;
        const bool saved_changed = wifi_visible_saved[i] != network.saved;
        const int rssi_change = static_cast<int>(network.rssi) - wifi_visible_rssi[i];
        const bool rssi_changed = rssi_change <= -5 || rssi_change >= 5;
        list_structure_changed |= name_changed || lv_obj_is_hidden(wifi_row_buttons[i]);
        std::snprintf(wifi_visible_names[i], sizeof(wifi_visible_names[i]), "%s",
                      network.ssid);
        lv_obj_set_hidden(wifi_row_buttons[i], false);
         if (name_changed || security_changed || saved_changed || rssi_changed) {
            char title[75];
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
            std::snprintf(title, sizeof(title), "%s%s", network.ssid, network.secure ? " *" : "");
            lv_label_set_text(wifi_row_labels[i], title);
            lv_obj_align(wifi_row_labels[i], LV_ALIGN_LEFT_MID, 4, 0);
#else
            std::snprintf(title, sizeof(title), "%s  (%d dBm)%s", network.ssid,
                          network.rssi, network.secure ? " *" : "");
            lv_label_set_text(wifi_row_labels[i], title);
            lv_obj_center(wifi_row_labels[i]);
#endif
            wifi_visible_rssi[i] = network.rssi;
            wifi_visible_secure[i] = network.secure;
            wifi_visible_saved[i] = network.saved;
        }
    }
    for (size_t i = ordered_count; i < std::size(wifi_row_buttons); ++i) {
        list_structure_changed |= !lv_obj_is_hidden(wifi_row_buttons[i]);
        lv_obj_set_hidden(wifi_row_buttons[i], true);
        wifi_visible_names[i][0] = '\0';
        wifi_visible_saved[i] = false;
    }
    const bool hide_scanning = ordered_count != 0;
    if (lv_obj_is_hidden(wifi_scanning_label) != hide_scanning) {
        list_structure_changed = true;
        lv_obj_set_hidden(wifi_scanning_label, hide_scanning);
    }
    if (list_structure_changed) {
        lv_obj_update_layout(wifi_list);
        lv_obj_scroll_to_y(wifi_list, scroll_y, LV_ANIM_OFF);
    }
}

#include <player_layout.inc>

void apply_theme(app::ThemeMode mode) {
    if (mode != app::ThemeMode::Dark && mode != app::ThemeMode::Light) return;
    const int64_t started_us = esp_timer_get_time();
    current_theme = mode;
    // All FusionBeat widgets reference the same small set of color-only
    // styles. Updating those values is constant-time and avoids rebuilding
    // LVGL's default theme (which walks the complete object tree) or touching
    // every widget individually.
    refresh_theme_style_colors();
    apply_boot_theme();
    enforce_screensaver_palette();
    refresh_display_settings_controls();
    weather_country_changed_cb(nullptr);
    render_favorite();
    // The playlist/favorites surface is custom-drawn. Invalidate it directly
    // as well as the screen so a theme switch cannot leave an old or empty
    // cached draw layer behind the moving player sheet.
    if (playlist_list) {
        lv_obj_invalidate(playlist_list);
        if (playlist_favorites_selected) schedule_favorite_artwork();
    }
    lv_obj_invalidate(lv_screen_active());
    lv_obj_invalidate(lv_layer_top());
    ESP_LOGI(kTag, "theme applied: %s bindings=%u elapsed=%lld us",
             current_theme == app::ThemeMode::Light ? "light" : "dark",
             static_cast<unsigned>(theme_binding_count),
             static_cast<long long>(esp_timer_get_time() - started_us));
}

void update_day_night_automation(bool force) {
    if (!automatic_theme_enabled && !automatic_brightness_enabled) return;
    const int64_t now_us = esp_timer_get_time();
    if (!force && now_us < next_day_night_check_us) return;
    next_day_night_check_us = now_us + 30 * 1000000LL;

    const std::time_t now = std::time(nullptr);
    const bool previous_valid = solar_period_valid;
    const bool previous_daytime = solar_daytime;
    solar_period_valid = false;
    solar_daytime = true;
    if (shown_weather.updated_epoch != 0 && now >= 1600000000) {
        solar_daytime = false;
        for (const auto& day : shown_weather.days) {
            if (day.sunrise_epoch == 0 || day.sunset_epoch == 0) continue;
            solar_period_valid = true;
            if (now >= static_cast<std::time_t>(day.sunrise_epoch) &&
                now < static_cast<std::time_t>(day.sunset_epoch)) {
                solar_daytime = true;
                break;
            }
        }
    }

    if (automatic_theme_enabled && solar_period_valid) {
        const app::ThemeMode target = solar_daytime
            ? app::ThemeMode::Light : app::ThemeMode::Dark;
        // Keep the last theme selected by the day/night automation in the
        // normal persistent theme field as well.  The next boot can then draw
        // its first frame with the last known visual theme instead of always
        // starting with the old manual selection and visibly changing after
        // NTP and the weather forecast become available.
        if (target != configured_theme) {
            app::Command command{};
            command.kind = app::CommandKind::SetTheme;
            command.theme = target;
            if (!app::post_command(command)) {
                ESP_LOGW(kTag, "could not queue automatic theme persistence");
            }
        }
        if (target != current_theme) {
            ESP_LOGI(kTag, "automatic day/night theme: %s",
                     target == app::ThemeMode::Light ? "light" : "dark");
            apply_theme(target);
        }
    }
    if (automatic_brightness_enabled && !standby_active &&
        display_idle_stage == DisplayIdleStage::Active) {
        begin_backlight_fade(active_backlight_target(), 1000000, now_us);
    }
    if (solar_period_valid &&
        (force || !previous_valid || previous_daytime != solar_daytime)) {
        ESP_LOGI(kTag, "solar period: %s; active brightness=%u%%",
                 solar_daytime ? "day" : "night",
                 static_cast<unsigned>(active_backlight_target()));
    }
}

void render_header_battery(bool sources_changed) {
    if (!battery_button || !battery_source_label || !battery_icon_label ||
        !battery_percent_label) return;
    const bool local_valid = board::kHasBattery && shown_battery_available;
    const bool bluetooth_valid = shown_bluetooth_battery_available;
    const bool visible = board::kHasBattery || bluetooth_valid;
    lv_obj_set_hidden(battery_button, !visible);

    const uint32_t now = tick_ms();
    if (local_valid && bluetooth_valid) {
        if (sources_changed || battery_next_rotation_ms == 0) {
            battery_showing_bluetooth = false;
            battery_next_rotation_ms = now + 5000;
        }
    } else {
        battery_showing_bluetooth = bluetooth_valid && !local_valid;
        battery_next_rotation_ms = 0;
    }

    const bool reading_available = battery_showing_bluetooth
        ? bluetooth_valid : local_valid;
    const uint8_t percent = battery_showing_bluetooth
        ? shown_bluetooth_battery_percent : shown_battery_percent;
    const char* source_icon = ui::icon::radio;
    if (battery_showing_bluetooth) {
        source_icon = nullptr;
        if (!shown_bluetooth_role_transitioning) {
            if (shown_bluetooth_role == app::BluetoothRole::Sink)
                source_icon = ui::icon::mobile_charge;
            else if (shown_bluetooth_role == app::BluetoothRole::Source)
                source_icon = ui::icon::headphones;
        }
    }
    lv_obj_set_hidden(battery_source_label, source_icon == nullptr);
    if (source_icon) lv_label_set_text_static(battery_source_label, source_icon);
    char value[16] = "--%";
    if (reading_available) {
        std::snprintf(value, sizeof(value), "%u%%",
                      static_cast<unsigned>(percent));
    } else if (!battery_showing_bluetooth && shown_battery_vbus_present) {
        std::snprintf(value, sizeof(value), "USB");
    }
    lv_label_set_text(battery_percent_label, value);

    const char* symbol = LV_SYMBOL_BATTERY_EMPTY;
    if (!battery_showing_bluetooth && shown_battery_charging && reading_available) {
        symbol = LV_SYMBOL_CHARGE;
    } else if (!battery_showing_bluetooth && !reading_available &&
               shown_battery_vbus_present) {
        symbol = LV_SYMBOL_USB;
    } else if (reading_available) {
        symbol = percent >= 88 ? LV_SYMBOL_BATTERY_FULL
               : percent >= 63 ? LV_SYMBOL_BATTERY_3
               : percent >= 38 ? LV_SYMBOL_BATTERY_2
               : percent >= 13 ? LV_SYMBOL_BATTERY_1
                               : LV_SYMBOL_BATTERY_EMPTY;
    }
    const bool icon_active = reading_available ||
        (!battery_showing_bluetooth && shown_battery_vbus_present);
    lv_label_set_text(battery_icon_label, symbol);
    lv_obj_set_style_opa(battery_icon_label,
                         icon_active ? LV_OPA_COVER : LV_OPA_40, 0);
    lv_obj_set_style_opa(battery_percent_label,
                         icon_active ? LV_OPA_COVER : LV_OPA_40, 0);

    if (!battery_details_label) return;
    char detail[256]{};
    size_t used = 0;
    if (board::kHasBattery) {
        if (local_valid) {
            char percent_text[8];
            char voltage_text[12];
            std::snprintf(percent_text, sizeof(percent_text), "%u",
                          static_cast<unsigned>(shown_battery_percent));
            std::snprintf(voltage_text, sizeof(voltage_text), "%u.%02u",
                          static_cast<unsigned>(shown_battery_voltage_mv / 1000),
                          static_cast<unsigned>((shown_battery_voltage_mv % 1000) / 10));
            used = static_cast<size_t>(std::snprintf(
                detail, sizeof(detail),
                translated(app::TextId::BatteryLocalFormat),
                percent_text, voltage_text));
            if (shown_battery_charging && used < sizeof(detail)) {
                used += static_cast<size_t>(std::snprintf(
                    detail + used, sizeof(detail) - used, " · %s",
                    translated(app::TextId::BatteryCharging)));
            }
        } else {
            used = static_cast<size_t>(std::snprintf(
                detail, sizeof(detail), "%s",
                translated(app::TextId::BatteryLocalUnavailable)));
        }
        if (shown_battery_vbus_present && used < sizeof(detail)) {
            used += static_cast<size_t>(std::snprintf(
                detail + used, sizeof(detail) - used, "\n%s",
                translated(app::TextId::BatteryVbusPresent)));
        }
    }
    if (bluetooth_valid && used < sizeof(detail)) {
        char percent_text[8];
        std::snprintf(percent_text, sizeof(percent_text), "%u",
                      static_cast<unsigned>(shown_bluetooth_battery_percent));
        std::snprintf(detail + used, sizeof(detail) - used, "%s%s",
                      used ? "\n" : "",
                      "");
        used = std::strlen(detail);
        std::snprintf(detail + used, sizeof(detail) - used,
                      translated(app::TextId::BatteryBluetoothFormat),
                      percent_text);
    }
    if (detail[0]) lv_label_set_text(battery_details_label, detail);
    else set_translated_label(battery_details_label,
                              app::TextId::BatteryUnavailable);
}

void update_header_battery_rotation() {
    if (!shown_battery_available || !shown_bluetooth_battery_available ||
        battery_next_rotation_ms == 0) return;
    const uint32_t now = tick_ms();
    if (static_cast<int32_t>(now - battery_next_rotation_ms) < 0) return;
    battery_showing_bluetooth = !battery_showing_bluetooth;
    battery_next_rotation_ms = now + 5000;
    render_header_battery(false);
}

void render_telemetry() {
    if (shown_pcm_percent != 255) {
        char fill_text[24];
        std::snprintf(fill_text, sizeof(fill_text), translated(app::TextId::BufferFormat),
                      shown_pcm_percent);
        lv_label_set_text(buffer_label, fill_text);
        lv_bar_set_value(buffer_bar, shown_pcm_percent, LV_ANIM_OFF);
    }
    const uint8_t level = wifi_signal_level(shown_wifi_connected, shown_wifi_rssi_dbm,
                                            shown_wifi_level);
    if (level != shown_wifi_level) {
        shown_wifi_level = level;
        if (wifi_signal_icon) lv_obj_invalidate(wifi_signal_icon);
    }
    if (wifi_details_label) {
        if (shown_wifi_connected) {
            char rssi[8];
            char connection[64];
            char detail[160];
            std::snprintf(rssi, sizeof(rssi), "%d", shown_wifi_rssi_dbm);
            std::snprintf(connection, sizeof(connection),
                          translated(app::TextId::WifiConnectedFormat), rssi);
     #if defined(FUSIONBEAT_DISPLAY_SSD1322)
            std::snprintf(detail, sizeof(detail), "%s (%d dBm)\nIP: %s",
                          shown_wifi_ssid[0] ? shown_wifi_ssid : "-",
                          static_cast<int>(shown_wifi_rssi_dbm),
                          shown_wifi_ip_address[0]
                              ? shown_wifi_ip_address : "-");
#else
            std::snprintf(detail, sizeof(detail), "SSID: %s\nIP: %s\n%s",
                          shown_wifi_ssid[0] ? shown_wifi_ssid : "-",
                          shown_wifi_ip_address[0]
                              ? shown_wifi_ip_address : "-",
                          connection);
#endif
            lv_label_set_text(wifi_details_label, detail);
     } else {
            set_translated_label(wifi_details_label, wifi_manager && wifi_manager->reducedMode()
                ? app::TextId::ReducedMode : app::TextId::WifiDisconnected);
        }
    }
}

void render_bluetooth() {
    if (bluetooth_icon_label) {
        lv_obj_set_style_opa(
            bluetooth_icon_label,
            !shown_bluetooth_available ? LV_OPA_20
            : shown_bluetooth_connected ? LV_OPA_COVER : LV_OPA_40,
            0);
    }
    if (!bluetooth_details_label) return;
    const int trim_db = audio::bluetoothOutputTrimDb.load();
    lv_slider_set_value(bluetooth_trim_slider, trim_db, LV_ANIM_OFF);
    #if defined(FUSIONBEAT_DISPLAY_SSD1322)
    lv_label_set_text_fmt(bluetooth_trim_value, "BT %d dB", trim_db);
#else
    lv_label_set_text_fmt(bluetooth_trim_value, "BT OUT  %d dB", trim_db);
#endif
    const bool source_output_playing =
        shown_bluetooth_role == app::BluetoothRole::Source &&
        shown_bluetooth_source_relay_active &&
        shown_player_playback == app::Playback::Playing;
    const bool bluetooth_playing =
        shown_bluetooth_playback == app::Playback::Playing ||
        source_output_playing;
    // In Source/output mode a connected speaker is not "paused" merely
    // because its A2DP connection status is idle.  Only a Sink/input source
    // reports a meaningful remote play/pause state.
    const bool bluetooth_paused =
        shown_bluetooth_role == app::BluetoothRole::Sink &&
        shown_bluetooth_playback == app::Playback::Paused;
    const app::TextId state = !shown_bluetooth_available
        ? app::TextId::BluetoothUnavailable
        : !shown_bluetooth_connected
            ? app::TextId::BluetoothDisconnected
            : bluetooth_playing
                ? source_output_playing
                    ? app::TextId::BluetoothOutputPlaying
                    : app::TextId::BluetoothPlaying
                : bluetooth_paused
                    ? app::TextId::BluetoothPaused
                    : app::TextId::BluetoothConnected;
    char detail[256];
    if (shown_bluetooth_connected) {
        char rssi[24] = "--";
        char battery[16] = "--";
        char address[18] = "--";
        if (shown_bluetooth_rssi_available) {
            std::snprintf(rssi, sizeof(rssi), "%d dBm",
                          static_cast<int>(shown_bluetooth_rssi_dbm));
        }
        if (shown_bluetooth_battery_available) {
            std::snprintf(battery, sizeof(battery), "%u%%",
                          static_cast<unsigned>(shown_bluetooth_battery_percent));
        }
        if (std::strlen(shown_bluetooth_address) == 12) {
            std::snprintf(address, sizeof(address),
                          "%.2s:%.2s:%.2s:%.2s:%.2s:%.2s",
                          shown_bluetooth_address,
                          shown_bluetooth_address + 2,
                          shown_bluetooth_address + 4,
                          shown_bluetooth_address + 6,
                          shown_bluetooth_address + 8,
                          shown_bluetooth_address + 10);
        }
      #if defined(FUSIONBEAT_DISPLAY_SSD1322)
        std::snprintf(detail, sizeof(detail), "%s · %s\n%s · %s",
                      translated(state),
                      shown_bluetooth_device[0] ? shown_bluetooth_device : "--",
                      rssi, battery);
#else
        std::snprintf(detail, sizeof(detail),
                      translated(app::TextId::BluetoothInfoFormat),
                      translated(state),
                      shown_bluetooth_device[0] ? shown_bluetooth_device : "--",
                      rssi, battery,
                      address);
#endif
        lv_label_set_text(bluetooth_details_label, detail);
    } else {
        set_translated_label(bluetooth_details_label, state);
    }
    render_bluetooth_settings();
}

void vu_meter_draw_cb(lv_event_t* event) {
    fusionbeat_skin_draw_meter(event, vu_meter_style, vu_levels, vu_peaks,
                              lv_color_hex(theme_color(ColorRole::Primary)),
                              lv_color_hex(theme_color(ColorRole::Text)));
}

void waveform_draw_cb(lv_event_t* event) {
    lv_obj_t* object = lv_event_get_target_obj(event);
    lv_layer_t* layer = lv_event_get_layer(event);
    if (!object || !layer) return;
    lv_area_t area{};
    lv_obj_get_coords(object, &area);
    const int32_t center_y = (area.y1 + area.y2) / 2;
    const int32_t usable_width = lv_area_get_width(&area) - 6;
    lv_draw_line_dsc_t line{};
    lv_draw_line_dsc_init(&line);
    line.color = lv_obj_get_style_line_color_filtered(object, LV_PART_MAIN);
    line.opa = lv_obj_get_style_line_opa(object, LV_PART_MAIN);
    line.width = lv_obj_get_style_line_width(object, LV_PART_MAIN);
    line.round_start = true;
    line.round_end = true;
    for (size_t i = 0; i < kWaveformBarCount; ++i) {
        const int32_t x = area.x1 + 3 + static_cast<int32_t>(
            i * usable_width / (kWaveformBarCount - 1));
        const int32_t amplitude = waveform_amplitudes[i];
        line.p1 = {x, center_y - amplitude};
        line.p2 = {x, center_y + amplitude};
        lv_draw_line(layer, &line);
    }
}

void render_waveform(uint8_t level) {
    if (!waveform_line || (!waveform_playback_active && !waveform_tone_active)) return;

    if (level > 1) {
        waveform_silence_ticks = 0;
        if (!waveform_signal_visible) {
            waveform_signal_visible = true;
            lv_obj_set_hidden(waveform_line, false);
        }
    } else {
        waveform_silence_ticks = std::min<uint8_t>(
            static_cast<uint8_t>(waveform_silence_ticks + 1), 5);
        if (!waveform_signal_visible) return;
        if (waveform_silence_ticks >= 5) {
            waveform_signal_visible = false;
            std::fill(std::begin(waveform_amplitudes),
                      std::end(waveform_amplitudes), 0);
            lv_obj_set_hidden(waveform_line, true);
            return;
        }
    }

    // Every bar owns a fixed x position.  Generate a fresh, spatially smooth
    // height profile and ease each bar toward it; never shift the array.  This
    // makes the waveform breathe in place instead of running left-to-right.
    const uint32_t expanded = static_cast<uint32_t>(level) * level;
    const uint32_t energy = 1 + expanded * 28 / 10000;
    uint8_t raw[kWaveformBarCount]{};
    for (size_t i = 0; i < kWaveformBarCount; ++i) {
        // Xorshift32 is deliberately tiny: this is decorative motion, not a
        // spectrum analyser or a source of cryptographic randomness.
        waveform_random_state ^= waveform_random_state << 13;
        waveform_random_state ^= waveform_random_state >> 17;
        waveform_random_state ^= waveform_random_state << 5;
        const uint32_t variation = 42 + waveform_random_state % 95;
        const size_t edge_distance = std::min(i, kWaveformBarCount - 1 - i);
        const uint32_t edge_envelope = std::min<uint32_t>(
            100, 35 + static_cast<uint32_t>(edge_distance) * 15);
        raw[i] = static_cast<uint8_t>(std::clamp<uint32_t>(
            energy * variation * edge_envelope / 10000, 1, 22));
    }

    for (size_t i = 0; i < kWaveformBarCount; ++i) {
        const uint32_t left = raw[i == 0 ? i : i - 1];
        const uint32_t center = raw[i];
        const uint32_t right = raw[i + 1 < kWaveformBarCount ? i + 1 : i];
        const int32_t target = static_cast<int32_t>(
            (left + 2 * center + right + 2) / 4);
        const int32_t current = waveform_amplitudes[i];
        const int32_t delta = target - current;
        if (delta > 0) {
            // Fast attack makes peaks readable; the slower release keeps the
            // motion fluid at the 10 Hz audio-level update rate.
            waveform_amplitudes[i] = static_cast<uint8_t>(
                current + std::max<int32_t>(1, (3 * delta + 3) / 4));
        } else if (delta < 0) {
            waveform_amplitudes[i] = static_cast<uint8_t>(
                current - std::max<int32_t>(1, (-delta + 1) / 2));
        }
    }
  
#if !defined(FUSIONBEAT_DISPLAY_SSD1322)
  if (vu_meter_panel) {
        const uint8_t boosted = std::min<uint8_t>(100, static_cast<uint32_t>(level) * 118 / 100);
        const int jitter = static_cast<int>(waveform_random_state % 9) - 4;
        const uint8_t target_l = boosted;
        const uint8_t target_r = static_cast<uint8_t>(std::clamp<int>(static_cast<int>(boosted) + jitter, 0, 100));
        vu_levels[0] = (target_l > vu_levels[0]) ? target_l : (vu_levels[0] > 5 ? vu_levels[0] - 5 : 0);
        vu_levels[1] = (target_r > vu_levels[1]) ? target_r : (vu_levels[1] > 5 ? vu_levels[1] - 5 : 0);

        if (vu_levels[0] >= vu_peaks[0]) { vu_peaks[0] = vu_levels[0]; vu_hold[0] = 8; }
        else if (vu_hold[0] > 0) { --vu_hold[0]; }
        else if (vu_peaks[0] > 2) { vu_peaks[0] -= 2; }
        else { vu_peaks[0] = 0; }

        if (vu_levels[1] >= vu_peaks[1]) { vu_peaks[1] = vu_levels[1]; vu_hold[1] = 8; }
        else if (vu_hold[1] > 0) { --vu_hold[1]; }
        else if (vu_peaks[1] > 2) { vu_peaks[1] -= 2; }
        else { vu_peaks[1] = 0; }

        lv_obj_invalidate(vu_meter_panel);
    }
#endif
    lv_obj_invalidate(waveform_line);
}

void update_waveform_playback_state() {
    if (!waveform_playback_active && !waveform_tone_active) {
        update_stereo_meter(0, 0, true);

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        oled_reset_meters();
        if (vu_meter_panel) lv_obj_invalidate(vu_meter_panel);
#endif
    }

    if (!waveform_line) return;
    const bool active = waveform_playback_active || waveform_tone_active;
    if (active) {
        // Wait for a real non-zero level event.  "Connecting" and PCM
        // prefill therefore never appear as a row of idle dots.
        waveform_signal_visible = false;
        waveform_silence_ticks = 0;
        std::fill(std::begin(waveform_amplitudes),
                  std::end(waveform_amplitudes), 0);
        lv_obj_set_hidden(waveform_line, true);
        return;
    }
    waveform_signal_visible = false;
    waveform_silence_ticks = 0;
    std::fill(std::begin(waveform_amplitudes),
              std::end(waveform_amplitudes), 0);
    lv_obj_set_hidden(waveform_line, true);
}

void render_audio_format(const app::UiEvent& event) {
    if (!audio_info_label) return;
    char rate[16]{};
    if (event.sample_rate_hz % 1000 == 0) {
        std::snprintf(rate, sizeof(rate), "%lukHz",
                      static_cast<unsigned long>(event.sample_rate_hz / 1000));
    } else {
        std::snprintf(rate, sizeof(rate), "%lu.%lukHz",
                      static_cast<unsigned long>(event.sample_rate_hz / 1000),
                      static_cast<unsigned long>((event.sample_rate_hz % 1000) / 100));
    }
    char text[96]{};
    const unsigned long bitrate_kbps = event.bitrate_bps / 1000;
    if (bitrate_kbps > 0) {
        char bitrate[24]{};
        if (bitrate_kbps >= 1000) {
            const unsigned long hundredths = (bitrate_kbps + 5) / 10;
            std::snprintf(bitrate, sizeof(bitrate), "%lu.%02luMb/s", hundredths / 100, hundredths % 100);
        } else {
            std::snprintf(bitrate, sizeof(bitrate), "%lukb/s", bitrate_kbps);
        }
        std::snprintf(text, sizeof(text), "%s | %s | %ubit | %u.0 ch | %s",
                      event.text, rate, event.bits_per_sample, event.channels, bitrate);
    } else {
        std::snprintf(text, sizeof(text), "%s | %s | %ubit | %u.0 ch",
                      event.text, rate, event.bits_per_sample, event.channels);
    }
    lv_label_set_text(audio_info_label, text);
}

void apply_language(app::LanguageIndex language_index) {
    const app::LanguageInfo* language = language_registry
        ? language_registry->at(language_index) : nullptr;
    if (!language) return;
    current_language = language_index;
    lv_translation_set_language(language->code);
    update_language_dropdowns();
    refresh_display_settings_controls();
    refresh_clock_settings_controls();
    refresh_led_strip_settings_controls();
    update_equalizer_preset_options();
    refresh_equalizer_controls();
    refresh_alarm_language();
    update_weather_country_options();
    lv_textarea_set_placeholder_text(wifi_name_input,
                                     translated(app::TextId::WifiNamePlaceholder));
    lv_textarea_set_placeholder_text(wifi_password_input,
                                     translated(app::TextId::WifiPasswordPlaceholder));
    set_formatted_label(state_label, state_text_id, state_text_detail);
    set_formatted_label(wifi_password_status_label, wifi_password_status_id,
                        wifi_password_status_detail);
    if (metadata_is_placeholder) show_metadata_placeholder();
    if (wifi_selected_ssid[0]) {
        char title[64];
        std::snprintf(title, sizeof(title), translated(app::TextId::SelectedSsidFormat),
                      wifi_selected_ssid);
        lv_label_set_text(wifi_selected_name_label, title);
    }
    render_telemetry();
    render_bluetooth();
    render_header_battery(false);
    render_weather();
    refresh_diagnostics(true);
    // Formatted AP/status labels are refreshed from their typed snapshot.
    wifi_shown_revision = wifi_manager ? wifi_manager->snapshot().revision + 1 : UINT32_MAX;
}

void apply_event(const app::UiEvent& event) {
    if (event.kind == app::UiEventKind::StandbyChanged) {
        hide_power_notice();
        if (standby_active == event.standby) return;
        standby_active = event.standby;
        standby_wake_requested = false;
        backlight_fade_active = false;
        if (display_idle_stage == DisplayIdleStage::Screensaver) {
            set_screensaver_visible(false, esp_timer_get_time());
        }
        display_idle_stage = DisplayIdleStage::Active;
        const esp_err_t result = panel.setPower(!standby_active);
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "display power transition failed: %s",
                     esp_err_to_name(result));
        }
        if (!standby_active) {
            const uint8_t target = active_backlight_target();
            panel.setBrightness(target);
            current_backlight_percent = target;
            hal::setCurrentDisplayBrightness(target);
            last_display_activity_us = esp_timer_get_time();
            lv_obj_invalidate(lv_screen_active());
            lv_obj_invalidate(lv_layer_top());
        }
        ESP_LOGI(kTag, "soft standby %s", standby_active ? "ON" : "OFF");
        return;
    }
    if (event.kind == app::UiEventKind::SourceChanged) {
        if (event.generation < active_generation) return;
        active_generation = event.generation;
        shown_station_number = event.station_number;
        shown_station_total = event.station_total;
        if (event.media_source == app::ui_contract::MediaSource::Dlna &&
            dlna_playback_queue_count() != 0 &&
            (active_page != app::ui_contract::PageId::Playlist ||
             !dlna_browse_selected)) {
            // A freshly built queue should be the default next time Playlist
            // opens. Do not pull the rug from under a user who is currently
            // browsing another DLNA folder while automatic Next advances.
            select_playlist_tab(false);
        }
        station_name_forced = event.media_source ==
                                  app::ui_contract::MediaSource::Web &&
                              event.text_id == app::TextId::None &&
                              event.text[0] == '.';
        if (event.text_id != app::TextId::None) {
            set_translated_label(title_label, event.text_id);
        } else {
            lv_label_set_text(title_label,
                              station_name_forced ? event.text + 1 : event.text);
        }
        show_metadata_placeholder();
        shown_favorite = current_item_is_favorite();
        render_favorite();
        shown_position_ms = 0;
        shown_duration_ms = 0;
        render_progress();
        if (audio_info_label) lv_label_set_text(audio_info_label, "--");

#if !defined(FUSIONBEAT_DISPLAY_SSD1322)
        char position[24];
        std::snprintf(position, sizeof(position), "%u / %u",
                      event.station_number, event.station_total);
        lv_label_set_text(station_label, position);
#else
        if (g_oled_ch_label) {
            char ch_txt[8];
            if (event.station_number > 0) {
                std::snprintf(ch_txt, sizeof(ch_txt), "%02u", static_cast<unsigned>(event.station_number));
            } else {
                std::snprintf(ch_txt, sizeof(ch_txt), "--");
            }
            lv_label_set_text(g_oled_ch_label, ch_txt);
        }
#endif

   if (active_page == app::ui_contract::PageId::Playlist) {
            refresh_playlist_layout(false);
        }
        // Keep the full-screen cover open when its own Previous/Next controls
        // change tracks. The image is cleared below and the new station logo
        // or album cover replaces it as soon as the artwork worker publishes.
        clear_artwork_detail();
        media::ArtworkFrame* previous = shown_artwork_frame;
        shown_artwork_frame = nullptr;
        show_source_fallback(event.media_source);
        media::releaseArtworkFrame(previous);
        if (active_overlay == app::ui_contract::OverlayId::ArtworkDetail) {
            show_artwork_detail_preview();
        }
        return;
    }
    if ((event.kind == app::UiEventKind::CoverChanged ||
         event.kind == app::UiEventKind::CoverDetailChanged) &&
        event.generation != active_generation) {
        media::releaseArtworkFrame(reinterpret_cast<media::ArtworkFrame*>(
            event.artwork_handle));
        return;
    }
    if (event.kind == app::UiEventKind::FavoriteArtworkChanged &&
        event.generation != favorite_artwork_generation) {
        media::releaseArtworkFrame(reinterpret_cast<media::ArtworkFrame*>(
            event.artwork_handle));
        return;
    }
    if ((event.kind == app::UiEventKind::StationNameChanged ||
         event.kind == app::UiEventKind::MetadataChanged ||
         event.kind == app::UiEventKind::PlaybackProgress ||
         event.kind == app::UiEventKind::AudioFormatChanged) &&
        event.generation != active_generation) return;
    switch (event.kind) {
    case app::UiEventKind::StandbyChanged:
        break;
    case app::UiEventKind::PowerNoticeChanged:
        set_state_text(event.text_id, event.text);
        show_power_notice(event.text_id);
        break;
    case app::UiEventKind::PlaybackChanged:
        shown_player_playback = event.playback;
        waveform_playback_active = event.playback == app::Playback::Playing;
        update_waveform_playback_state();
        set_state_text(
            shown_media_source == app::ui_contract::MediaSource::Sd
                ? (event.playback == app::Playback::Playing
                       ? app::TextId::SdStarting : app::TextId::SdPaused)
            : shown_media_source == app::ui_contract::MediaSource::Bluetooth
                ? (event.playback == app::Playback::Playing
                       ? app::TextId::BluetoothPlaying : app::TextId::BluetoothPaused)
            : shown_media_source == app::ui_contract::MediaSource::Dlna
                ? app::TextId::DlnaReady
                : (event.playback == app::Playback::Playing
                       ? app::TextId::ConnectingRadio : app::TextId::RadioStopped));
        if (play_label) {
            lv_label_set_text(play_label, event.playback == app::Playback::Playing
                                          ? LV_SYMBOL_STOP : LV_SYMBOL_PLAY);
            lv_obj_center(play_label);
        }
        if (artwork_detail_play_label) {
            lv_label_set_text(artwork_detail_play_label,
                              event.playback == app::Playback::Playing
                                  ? LV_SYMBOL_PAUSE : LV_SYMBOL_PLAY);
            lv_obj_center(artwork_detail_play_label);
        }
        render_bluetooth();
        break;
    case app::UiEventKind::PlaybackProgress:
        shown_position_ms = event.position_ms;
        shown_duration_ms = event.duration_ms;
        render_progress();
        break;
    case app::UiEventKind::StationNameChanged:
        if (shown_media_source == app::ui_contract::MediaSource::Web &&
            !station_name_forced && event.text[0]) {
            lv_label_set_text(title_label, event.text);
        }
        break;
     case app::UiEventKind::MediaSourceChanged: {
        clear_favorite_artwork_cache();
        shown_media_source = event.media_source;

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (g_oled_src_badge_label) {
            const char* tag = shown_media_source == app::ui_contract::MediaSource::Sd ? "SD"
                            : shown_media_source == app::ui_contract::MediaSource::Dlna ? "DLNA"
                            : shown_media_source == app::ui_contract::MediaSource::Bluetooth ? "BT"
                            : "WEB";
            lv_label_set_text(g_oled_src_badge_label, tag);
        }
        if (g_oled_src_box) lv_obj_invalidate(g_oled_src_box);
#endif

        lv_obj_set_hidden(buffer_label, shown_media_source == app::ui_contract::MediaSource::Bluetooth);
        lv_obj_set_hidden(buffer_bar, shown_media_source == app::ui_contract::MediaSource::Bluetooth);
        if (shown_media_source == app::ui_contract::MediaSource::Dlna) {
            // Station counters still describe the previous source until the
            // first DLNA track starts. Clear them so an old service queue
            // cannot masquerade as the active queue on source entry.
            shown_station_number = 0;
            shown_station_total = 0;
            if (dlna_service && dlna_service->copySnapshot(shown_dlna)) {
                dlna_history_server = shown_dlna.selected_server;
            }
            dlna_history_depth = 0;
            reset_dlna_context_title();
            dlna_restore_cursor_pending = false;
        }
        shown_shuffle = false;
        shown_repeat = app::ui_contract::RepeatMode::Off;
        for (size_t i = 0; i < static_cast<size_t>(
                 app::ui_contract::MediaSource::Count); ++i) {
            if (source_option_buttons[i]) {
                if (i == static_cast<size_t>(shown_media_source)) {
                    lv_obj_add_state(source_option_buttons[i], LV_STATE_CHECKED);
                } else {
                    lv_obj_remove_state(source_option_buttons[i], LV_STATE_CHECKED);
                }
            }
        }
        for (lv_obj_t* object : skin_bindings.values[app::ui_contract::index(
                 app::ui_contract::ValueId::SourceName)].objects) {
            set_translated_label(object, source_text(shown_media_source));
        }
        select_playlist_tab(false);
        render_queue_mode();
        render_progress();
        shown_favorite = current_item_is_favorite();
        render_favorite();
        const bool saved_dlna_queue_pending =
            shown_media_source == app::ui_contract::MediaSource::Dlna &&
            shown_dlna.queue_saved;
        if (shown_media_source == app::ui_contract::MediaSource::Dlna &&
            (!dlna_service || (dlna_service->queueCount() == 0 &&
                               !saved_dlna_queue_pending))) {
            // First-time DLNA setup needs the browser.  Once a persistent
            // queue exists (including while it is being rebuilt
            // asynchronously), source selection stays on the standard Player.
            open_playlist_page(true);
        }
        break;
    }
    case app::UiEventKind::QueueModeChanged:
        if (event.media_source == shown_media_source) {
            shown_shuffle = event.shuffle;
            shown_repeat = event.repeat_mode;
            render_queue_mode();
        }
        break;
    case app::UiEventKind::FavoritesChanged:
        clear_favorite_artwork_cache();
        shown_favorite = event.favorite;
        render_favorite();
        if (active_page == app::ui_contract::PageId::Playlist) {
            refresh_playlist_layout(true);
        }
        break;
    case app::UiEventKind::ToneChanged:
        waveform_tone_active = event.playback == app::Playback::Playing;
        update_waveform_playback_state();
        set_translated_label(tone_label, event.playback == app::Playback::Playing
                                            ? app::TextId::StopTestTone : app::TextId::TestTone);
        lv_obj_center(tone_label);
        if (event.playback == app::Playback::Playing) {
            set_state_text(app::TextId::TestTonePlaying);
        }
        break;
    case app::UiEventKind::VolumeChanged:
        shown_volume_percent = std::min<uint8_t>(event.volume_percent, 100);
        shown_muted = event.muted;
        render_volume();

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (g_oled_vol_box) lv_obj_invalidate(g_oled_vol_box);
#endif

        break;
    case app::UiEventKind::AudioFormatChanged:
        render_audio_format(event);

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (g_oled_fmt_box) lv_obj_invalidate(g_oled_fmt_box);
#endif

        if (active_overlay == app::ui_contract::OverlayId::ArtworkDetail)
            refresh_artwork_detail_text();
        break;

    case app::UiEventKind::AudioLevelChanged:
        if (manager_overlay_session) break;
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (!waveform_playback_active && !waveform_tone_active) break;
        update_stereo_meter(event.audio_left, event.audio_right);
        oled_update_fft_bars(event.audio_level);
#else
        render_waveform(event.audio_level);
#endif
        break;

 case app::UiEventKind::MetadataChanged:
        if (event.text_id == app::TextId::NoTrackInfo) {
            show_metadata_placeholder();
        } else {
            show_track_metadata(event);
        }

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (g_oled_title_box) lv_obj_invalidate(g_oled_title_box);
#endif

 clear_artwork_detail();
        if (active_overlay == app::ui_contract::OverlayId::ArtworkDetail) {
            show_artwork_detail_preview();
            refresh_artwork_detail_text();
        }
        break;
    case app::UiEventKind::StatusChanged:
        if (event.text_id != app::TextId::None) {
            set_state_text(event.text_id, event.text);
            if (event.text_id == app::TextId::SettingsSaveFailed) {
                update_language_dropdowns();
                refresh_display_settings_controls();
                set_settings_status(app::TextId::SettingsSaveFailed);
            }
            if (active_settings_menu == SettingsMenuId::Network &&
                active_overlay == app::ui_contract::OverlayId::SettingsMenu &&
                (event.text_id == app::TextId::WifiForgottenReboot ||
                 event.text_id == app::TextId::WifiForgetBusy ||
                 event.text_id == app::TextId::WifiForgetFailed)) {
                set_translated_label(settings_network_status, event.text_id);
            }
        }
        break;
    case app::UiEventKind::TelemetryChanged:
        {
        if (bluetooth_trim_slider &&
            lv_slider_get_value(bluetooth_trim_slider) != audio::bluetoothOutputTrimDb.load()) {
            render_bluetooth();
        }
        const bool battery_source_changed =
            shown_battery_available != event.battery_available;
        const bool battery_changed = battery_source_changed ||
            shown_battery_percent != event.battery_percent ||
            shown_battery_voltage_mv != event.battery_voltage_mv ||
            shown_battery_charging != event.battery_charging ||
            shown_battery_vbus_present != event.battery_vbus_present;
        if (shown_pcm_percent != event.pcm_percent ||
            shown_wifi_connected != event.wifi_connected ||
            shown_wifi_rssi_dbm != event.wifi_rssi_dbm ||
            std::strcmp(shown_wifi_ssid, event.text) != 0 ||
            std::strcmp(shown_wifi_ip_address, event.secondary_text) != 0) {
            shown_pcm_percent = event.pcm_percent;
            shown_wifi_connected = event.wifi_connected;
            shown_wifi_rssi_dbm = event.wifi_rssi_dbm;
            std::snprintf(shown_wifi_ssid, sizeof(shown_wifi_ssid),
                          "%s", event.text);
            std::snprintf(shown_wifi_ip_address,
                          sizeof(shown_wifi_ip_address), "%s",
                          event.secondary_text);
            render_telemetry();

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (g_oled_buf_box) lv_obj_invalidate(g_oled_buf_box);
#endif

   }
        if (battery_changed) {
            shown_battery_available = event.battery_available;
            shown_battery_percent = event.battery_percent;
            shown_battery_voltage_mv = event.battery_voltage_mv;
            shown_battery_charging = event.battery_charging;
            shown_battery_vbus_present = event.battery_vbus_present;
            render_header_battery(battery_source_changed);
        }
        }
        break;
    case app::UiEventKind::BluetoothChanged:
        shown_bluetooth_available = event.bluetooth_available;
        shown_bluetooth_connected = event.bluetooth_connected;
        shown_bluetooth_source_relay_active =
            event.bluetooth_source_relay_active;
        shown_bluetooth_playback = event.playback;
        shown_bluetooth_sample_rate = event.sample_rate_hz;
        shown_bluetooth_bits = event.bits_per_sample;
        std::snprintf(shown_bluetooth_codec, sizeof(shown_bluetooth_codec),
                      "%s", event.text);
        render_bluetooth();
        break;
    case app::UiEventKind::BluetoothSettingsChanged:
        {
        const bool battery_source_changed =
            shown_bluetooth_battery_available !=
                event.bluetooth_battery_available;
        shown_bluetooth_settings_ready = event.bluetooth_settings_ready;
        shown_bluetooth_settings_busy = event.bluetooth_settings_busy;
        shown_bluetooth_settings_last_ok = event.bluetooth_settings_last_ok;
        shown_bluetooth_discoverable = event.bluetooth_discoverable;
        shown_bluetooth_role = event.bluetooth_role;
        shown_bluetooth_role_transitioning =
            event.bluetooth_role_transitioning;
        shown_bluetooth_scanning = event.bluetooth_scanning;
        shown_bluetooth_rssi_available = event.bluetooth_rssi_available;
        shown_bluetooth_battery_available = event.bluetooth_battery_available;
        shown_bluetooth_rssi_dbm = event.bluetooth_rssi_dbm;
        shown_bluetooth_battery_percent = event.bluetooth_battery_percent;
        std::snprintf(shown_bluetooth_alias, sizeof(shown_bluetooth_alias),
                      "%s", event.text);
        std::snprintf(shown_bluetooth_device, sizeof(shown_bluetooth_device),
                      "%s", event.secondary_text);
        std::snprintf(shown_bluetooth_address,
                      sizeof(shown_bluetooth_address), "%s", event.address);
        shown_bluetooth_paired_count = 0;
        std::fill(std::begin(shown_bluetooth_paired),
                  std::end(shown_bluetooth_paired), BluetoothPairedView{});
        // A2DPDEV is authoritative. Seed the connected endpoint directly
        // from the settings header so it cannot disappear if a later PLIST
        // item event is delayed or dropped under UI load.
        if (shown_bluetooth_role == app::BluetoothRole::Source &&
            event.address[0]) {
            BluetoothPairedView& active = shown_bluetooth_paired[0];
            active.connected = true;
            std::snprintf(active.address, sizeof(active.address), "%s",
                          event.address);
            std::snprintf(active.name, sizeof(active.name), "%s",
                          event.secondary_text[0] ? event.secondary_text
                                                  : event.address);
            shown_bluetooth_paired_count = 1;
        }
        shown_bluetooth_scan_count = 0;
        std::fill(std::begin(shown_bluetooth_scanned),
                  std::end(shown_bluetooth_scanned), BluetoothScanView{});
        render_bluetooth();
        render_header_battery(battery_source_changed);
        if (bluetooth_paired_list) {
            lv_obj_scroll_to_y(bluetooth_paired_list, 0, LV_ANIM_OFF);
        }
        }
        break;
    case app::UiEventKind::BluetoothPairedDeviceChanged:
        if (event.address[0]) {
            size_t target = shown_bluetooth_paired_count;
            for (size_t index = 0; index < shown_bluetooth_paired_count;
                 ++index) {
                if (std::strcmp(shown_bluetooth_paired[index].address,
                                event.address) == 0) {
                    target = index;
                    break;
                }
            }
            if (target < kBluetoothPairedDeviceLimit) {
                BluetoothPairedView updated{};
                updated.connected = event.bluetooth_device_connected ||
                    (target < shown_bluetooth_paired_count &&
                     shown_bluetooth_paired[target].connected);
                std::snprintf(updated.address, sizeof(updated.address), "%s",
                              event.address);
                std::snprintf(updated.name, sizeof(updated.name), "%s",
                              event.text[0] ? event.text : event.address);
                if (target == shown_bluetooth_paired_count) {
                    ++shown_bluetooth_paired_count;
                }
                if (updated.connected && target > 0) {
                    for (size_t index = target; index > 0; --index) {
                        shown_bluetooth_paired[index] =
                            shown_bluetooth_paired[index - 1];
                    }
                    target = 0;
                }
                shown_bluetooth_paired[target] = updated;
            }
            render_bluetooth_settings();
        }
        break;
    case app::UiEventKind::BluetoothScanDeviceChanged:
        if (event.item_index < kBluetoothScanDeviceLimit) {
            BluetoothScanView& device =
                shown_bluetooth_scanned[event.item_index];
            device.rssi_dbm = event.wifi_rssi_dbm;
            std::snprintf(device.address, sizeof(device.address), "%s",
                          event.address);
            std::snprintf(device.name, sizeof(device.name), "%s", event.text);
            shown_bluetooth_scan_count = std::max<uint8_t>(
                shown_bluetooth_scan_count,
                static_cast<uint8_t>(event.item_index + 1));
            render_bluetooth_settings();
        }
        break;
    case app::UiEventKind::AudioOutputChanged:
        shown_audio_output = event.audio_output;
        render_audio_output();
        break;
    case app::UiEventKind::LanguageChanged:
        apply_language(event.language_index);
        refresh_nameday_controls();
        set_settings_status(app::TextId::SettingsInstant);
        break;
    case app::UiEventKind::ThemeChanged:
        configured_theme = event.theme;
        if (!automatic_theme_enabled) apply_theme(event.theme);
        set_settings_status(app::TextId::SettingsInstant);
        break;
    case app::UiEventKind::ThemeAutomationChanged:
        automatic_theme_enabled = event.automatic_theme;
        next_day_night_check_us = 0;
        refresh_display_settings_controls();
        if (automatic_theme_enabled) update_day_night_automation(true);
        else apply_theme(configured_theme);
        set_settings_status(app::TextId::SettingsInstant);
        break;
    case app::UiEventKind::BrightnessAutomationChanged: {
        automatic_brightness_enabled = event.automatic_brightness;
        next_day_night_check_us = 0;
        refresh_display_settings_controls();
        const int64_t now_us = esp_timer_get_time();
        if (automatic_brightness_enabled) {
            update_day_night_automation(true);
        } else if (!standby_active &&
                   display_idle_stage == DisplayIdleStage::Active) {
            begin_backlight_fade(display_brightness_percent, 1000000, now_us);
        }
        set_settings_status(app::TextId::SettingsInstant);
        break;
    }
    case app::UiEventKind::NamedaysChanged:
        namedays_available = event.namedays_available;
        namedays_enabled = event.namedays_enabled && event.namedays_available;
        std::snprintf(namedays_name, sizeof(namedays_name), "%s", event.text);
        refresh_nameday_controls();
        render_weather();
        set_settings_status(app::TextId::SettingsInstant);
        break;
    case app::UiEventKind::ClockTtsSettingsChanged:
        clock_tts_settings = event.clock_tts;
        refresh_clock_tts_controls();
        set_settings_status(app::TextId::SettingsInstant);
        break;
    case app::UiEventKind::ClockTtsStateChanged:
        clock_tts_active = event.clock_tts_active;
        refresh_clock_tts_controls();
        break;
    case app::UiEventKind::DisplaySettingsChanged: {
        display_brightness_percent = event.display_brightness_percent;
        display_dim_percent = event.display_dim_percent;
        display_dim_timeout_seconds = event.display_dim_timeout_seconds;
        screensaver_timeout_seconds = event.screensaver_timeout_seconds;
        screensaver_idle_only = event.screensaver_idle_only;
        screensaver_move = event.screensaver_move;
        screensaver_font = event.screensaver_font;
        apply_screensaver_font();
        const int64_t now_us = esp_timer_get_time();
        if (display_idle_stage == DisplayIdleStage::Screensaver) {
            set_screensaver_visible(false, now_us);
        }
        display_idle_stage = DisplayIdleStage::Active;
        last_display_activity_us = now_us;
        begin_backlight_fade(active_backlight_target(), 350000, now_us);
        refresh_display_settings_controls();
        set_settings_status(app::TextId::SettingsInstant);
        break;
    }
    case app::UiEventKind::CurrentDisplayBrightnessChanged:
        backlight_fade_active = false;
        set_backlight_percent(event.display_brightness_percent);
        break;
    case app::UiEventKind::DisplayRotationChanged: {
        display_rotation_180 = event.display_rotation_180;
        // MADCTL must not change while a DMA transfer still owns the panel.
        // LVGL keeps the same logical geometry for a half turn, so a full
        // invalidation is sufficient after rotating both LCD and touch.
        if (panel_flush_pending) flush_wait_cb(ui_display);
        const bool effective_rotation = effective_display_rotation_180();
        const esp_err_t rotation_result =
            panel.setRotation180(effective_rotation);
        if (rotation_result != ESP_OK) {
            ESP_LOGE(kTag, "display rotation failed: %s",
                     esp_err_to_name(rotation_result));
        }
#if FUSIONBEAT_HAS_TOUCH
        touch.setRotation180(effective_rotation);
#endif
        lv_obj_invalidate(lv_screen_active());
        lv_obj_invalidate(lv_layer_top());
        set_settings_status(rotation_result == ESP_OK
                                 ? app::TextId::SettingsInstant
                                 : app::TextId::SettingsSaveFailed);
        break;
    }
    case app::UiEventKind::DisplayInversionChanged: {
        display_inverted = event.display_inverted;
        // INVON/INVOFF and the following full redraw must not race a DMA
        // transfer that still owns the panel.
        if (panel_flush_pending) flush_wait_cb(ui_display);
        const esp_err_t inversion_result = panel.setInverted(display_inverted);
        bool images_ready = true;
        if (inversion_result == ESP_OK) {
#if LV_USE_QRCODE
            // A cached QR bitmap also needs the new palette on the next AP visit.
            if (wifi_qr_code && wifi_qr_payload[0] && !render_wifi_qr(wifi_qr_payload)) {
                wifi_qr_payload[0] = 0;
                lv_obj_set_hidden(wifi_qr_card, true);
            }
#endif
            images_ready = update_boot_logo_profile();
            images_ready = ui::setWeatherIconsInverted(display_inverted) &&
                           images_ready;
            images_ready = ui::setSourceFallbacksInverted(display_inverted) &&
                           images_ready;
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
            for (const auto& badge : settings_badges) {
                if (badge.object)
                    lv_obj_set_style_bg_color(badge.object, lv_color_hex(panel_ui_color(badge.color)), 0);
            }
#endif
            apply_theme(current_theme);
        }
        lv_obj_invalidate(lv_screen_active());
        lv_obj_invalidate(lv_layer_top());
        set_settings_status(inversion_result == ESP_OK && images_ready
                ? app::TextId::SettingsInstant
                : app::TextId::SettingsSaveFailed);
        break;
    }
    case app::UiEventKind::TouchCalibrationStart:
#if defined(FUSIONBEAT_TOUCH_XPT2046)
        begin_touch_calibration();
#endif
        break;
    case app::UiEventKind::TouchCalibrationReset:
#if defined(FUSIONBEAT_TOUCH_XPT2046)
        reset_touch_calibration();
#endif
        break;
    case app::UiEventKind::EqualizerChanged:
        equalizer_settings = event.equalizer;
        refresh_equalizer_controls();
        set_settings_status(app::TextId::SettingsInstant);
        break;
    case app::UiEventKind::LedStripSettingsChanged:
        led_strip_settings = event.led_strip;
        refresh_led_strip_settings_controls();
        set_settings_status(app::TextId::SettingsInstant);
        break;
    case app::UiEventKind::AlarmConfigChanged:
        if (event.alarm_index < app::kAlarmCount) {
            alarm_profiles[event.alarm_index] = event.alarm;
            refresh_alarm_editor();
            if (alarm_status_label &&
                event.alarm_index == selected_alarm_index &&
                event.text_id != app::TextId::None) {
                set_translated_label(alarm_status_label, event.text_id);
            }
        }
        break;
    case app::UiEventKind::AlarmStateChanged:
        if (event.alarm_active) show_alarm(event.alarm, event.alarm_index);
        else hide_alarm();
        break;
    case app::UiEventKind::ClockChanged:
        for (lv_obj_t* object :
             skin_bindings.values[app::ui_contract::index(
                 app::ui_contract::ValueId::Clock)].objects) {
            if (object) lv_label_set_text(object, event.text);
        }
        set_screensaver_clock_text(event.text);
        break;
    case app::UiEventKind::WeatherChanged:
        shown_weather = event.weather;
        shown_weather_status_id = event.text_id;
        render_weather();
        refresh_display_settings_controls();
        next_day_night_check_us = 0;
        update_day_night_automation(true);
        break;
    case app::UiEventKind::DlnaChanged:
        if (dlna_service) {
            if (dlna_service->copySnapshot(shown_dlna)) {
                const bool server_changed = dlna_history_server != UINT8_MAX &&
                    shown_dlna.selected_server != dlna_history_server;
                if (server_changed) {
                    dlna_history_depth = 0;
                    reset_dlna_context_title();
                    dlna_restore_cursor_pending = false;
                }
                dlna_history_server = shown_dlna.selected_server;
                if (shown_media_source ==
                        app::ui_contract::MediaSource::Dlna &&
                    active_page == app::ui_contract::PageId::Playlist) {
                    if (shown_dlna.state == net::DlnaState::Ready) {
                        if (dlna_restore_cursor_pending) {
                            const size_t total = active_playlist_count();
                            playlist_cursor_index = total
                                ? std::min(dlna_restore_cursor, total - 1) : 0;
                            dlna_restore_cursor_pending = false;
                            refresh_playlist_layout(false);
                            move_playlist_cursor(0);
                        } else {
                            playlist_cursor_index = 0;
                            refresh_playlist_layout(false);
                            if (playlist_list) {
                                lv_obj_scroll_to_y(playlist_list, 0,
                                                   LV_ANIM_OFF);
                            }
                        }
                    } else {
                        refresh_playlist_layout(false);
                    }
                }
            }
        }
        render_dlna_settings();
        break;
    case app::UiEventKind::StationManagerSessionChanged:
        sync_station_manager_overlay();
        break;
    case app::UiEventKind::FirmwareUpdateSessionChanged:
        if (firmware_update_overlay) {
            lv_obj_set_hidden(firmware_update_overlay,
                              !event.firmware_update_active);
            if (event.firmware_update_active) {
                lv_obj_move_foreground(firmware_update_overlay);
            }
        }
        break;
    case app::UiEventKind::LanguageInstallSessionChanged:
        if (language_install_overlay) {
            lv_obj_set_hidden(language_install_overlay,
                              !event.language_install_active);
            if (event.language_install_active) {
                lv_obj_move_foreground(language_install_overlay);
            }
        }
        break;
    case app::UiEventKind::RemoteAction:
        dispatch_remote_action(event.remote_action);
        break;
 case app::UiEventKind::CoverChanged: {
        auto* frame = reinterpret_cast<media::ArtworkFrame*>(
            event.artwork_handle);
        media::ArtworkFrame* previous = shown_artwork_frame;
        if (!frame || !artwork_image) {
  shown_artwork_frame = nullptr;
            show_source_fallback(artwork_source);
            if (active_overlay == app::ui_contract::OverlayId::ArtworkDetail &&
                !shown_artwork_detail_frame) {
                show_artwork_detail_preview();
            }
            media::releaseArtworkFrame(previous);
            break;
        }
        artwork_descriptor_index ^= 1u;
        lv_image_dsc_t& descriptor =
            artwork_descriptors[artwork_descriptor_index];
        descriptor = {};
        descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        descriptor.header.cf = LV_COLOR_FORMAT_ARGB8888;
        descriptor.header.flags = 0;
        descriptor.header.w = frame->width;
        descriptor.header.h = frame->height;
        descriptor.header.stride = frame->stride;
        descriptor.data_size = frame->data_size;
        descriptor.data = frame->pixels;
        lv_image_set_src(artwork_image, &descriptor);
        lv_image_set_pivot(artwork_image, 0, 0);
        lv_image_set_scale(
            artwork_image,
            frame->width
                ? static_cast<uint16_t>(kMainArtworkSize * LV_SCALE_NONE /
                                        frame->width)
                : LV_SCALE_NONE);
        lv_obj_center(artwork_image);
        lv_obj_set_hidden(artwork_image, false);
        if (artwork_placeholder) lv_obj_set_hidden(artwork_placeholder, true);
        shown_artwork_fallback = nullptr;
        shown_artwork_frame = frame;
        if (active_overlay == app::ui_contract::OverlayId::ArtworkDetail &&
            !shown_artwork_detail_frame) {
            show_artwork_detail_preview();
        }
        media::releaseArtworkFrame(previous);
        ESP_LOGI(kTag, "artwork displayed: %ux%u generation=%lu "
                 "checksum=%08lx head=%02x%02x%02x%02x",
                 static_cast<unsigned>(frame->width),
                 static_cast<unsigned>(frame->height),
                 static_cast<unsigned long>(event.generation),
                 static_cast<unsigned long>(
                     media::artworkFrameChecksum(frame)),
                 frame->pixels[0], frame->pixels[1], frame->pixels[2],
                 frame->pixels[3]);
        break;
    }
    case app::UiEventKind::CoverDetailChanged: {
        auto* frame = reinterpret_cast<media::ArtworkFrame*>(
            event.artwork_handle);
        if (!frame || !artwork_detail_image) {
            media::releaseArtworkFrame(frame);
            break;
        }
        media::ArtworkFrame* previous = shown_artwork_detail_frame;
        artwork_detail_descriptor_index ^= 1u;
        lv_image_dsc_t& descriptor =
            artwork_detail_descriptors[artwork_detail_descriptor_index];
        descriptor = {};
        descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        descriptor.header.cf = LV_COLOR_FORMAT_ARGB8888;
        descriptor.header.w = frame->width;
        descriptor.header.h = frame->height;
        descriptor.header.stride = frame->stride;
        descriptor.data_size = frame->data_size;
        descriptor.data = frame->pixels;
        shown_artwork_detail_frame = frame;
        if (active_overlay == app::ui_contract::OverlayId::ArtworkDetail)
            show_artwork_detail_preview();
        media::releaseArtworkFrame(previous);
        ESP_LOGI(kTag, "artwork detail displayed: %ux%u generation=%lu",
                 static_cast<unsigned>(frame->width),
                 static_cast<unsigned>(frame->height),
                 static_cast<unsigned long>(event.generation));
        break;
    }
    case app::UiEventKind::FavoriteArtworkChanged: {
        auto* frame = reinterpret_cast<media::ArtworkFrame*>(
            event.artwork_handle);
        if (favorite_artwork_request_pending &&
            event.item_index == favorite_artwork_pending_item) {
            favorite_artwork_request_pending = false;
        }
        store_favorite_artwork(event.station_index, frame);
        if (playlist_favorites_selected &&
            active_page == app::ui_contract::PageId::Playlist) {
            invalidate_favorite_tile(event.item_index);
            schedule_favorite_artwork();
        }
        break;
    }
    case app::UiEventKind::SourceChanged:
    case app::UiEventKind::Count:
        break;
    }
}

void log_metrics() {
    const int64_t now_us = esp_timer_get_time();
    const uint64_t window_us = metrics_window_started_us > 0
        ? static_cast<uint64_t>(now_us - metrics_window_started_us) : 0;
    const uint64_t refresh_milli_fps = window_us
        ? static_cast<uint64_t>(frame_count) * 1000000000ULL / window_us : 0;
    const uint64_t flush_kib_per_second = window_us
        ? flush_total_bytes * 1000000ULL / window_us / 1024ULL : 0;
    ESP_LOGI(kTag,
        "UI frame avg=%lluus max=%uus n=%u rate=%llu.%03llu fps; handler avg=%lluus max=%uus; flush avg=%lluus max=%uus n=%u KiB=%llu rate=%llu KiB/s; draw=%u lines; stack_hwm=%u; queue_drop=%lu",
        static_cast<unsigned long long>(frame_count ? frame_total_us / frame_count : 0),
        frame_max_us,
        frame_count,
        static_cast<unsigned long long>(refresh_milli_fps / 1000ULL),
        static_cast<unsigned long long>(refresh_milli_fps % 1000ULL),
        static_cast<unsigned long long>(render_count ? render_total_us / render_count : 0),
        render_max_us,
        static_cast<unsigned long long>(flush_count ? flush_total_us / flush_count : 0),
        flush_max_us,
        flush_count,
        static_cast<unsigned long long>(flush_total_bytes / 1024),
        static_cast<unsigned long long>(flush_kib_per_second),
        static_cast<unsigned>(display_draw_lines),
        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
        static_cast<unsigned long>(app::dropped_ui_events()));
    ESP_LOGI(kTag,
        "MEM internal=%u largest=%u DMA=%u DMA_largest=%u PSRAM=%u PSRAM_largest=%u",
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DMA)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_DMA)),
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
        static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM)));
#if FUSIONBEAT_HAS_TOUCH
    ESP_LOGI(kTag, "INPUT touch=%s", esp_err_to_name(touch_status));
#endif
    render_count = flush_count = frame_count = 0;
    render_max_us = flush_max_us = frame_max_us = 0;
    render_total_us = flush_total_us = frame_total_us = flush_total_bytes = 0;
    metrics_window_started_us = now_us;
}

void bind_skin_page_focus(app::ui_contract::PageId page, lv_obj_t* object,
                          void*) {
    const size_t index = app::ui_contract::index(page);
    if (index < page_focus_groups.size()) add_focus(page_focus_groups[index], object);
}

void bind_skin_overlay_focus(app::ui_contract::OverlayId overlay,
                             lv_obj_t* object, void*) {
    const size_t index = app::ui_contract::index(overlay);
    if (index < overlay_focus_groups.size()) {
        add_focus(overlay_focus_groups[index], object);
    }
}

#if __has_include(<screens.inc>)
#include <screens.inc>
#else
bool build_builtin_landscape_skin(ui::skin::BuildContext& context) {
    if (context.width != board::kWidth || context.height != board::kHeight) {
        ESP_LOGE(kTag, "built-in skin expects %ux%u, got %ux%u",
                 static_cast<unsigned>(board::kWidth),
                 static_cast<unsigned>(board::kHeight),
                 static_cast<unsigned>(context.width),
                 static_cast<unsigned>(context.height));
        return false;
    }
    build_boot_screen();
    build_screensaver();
    lv_refr_now(context.display);
    build_player_screen();
    log_ui_memory("player screen");
    ui_build_yield();
    build_settings_screen();
    log_ui_memory("settings screen");
    ui_build_yield();
    build_skeleton_pages();
    log_ui_memory("content pages");
    ui_build_yield();
    build_skeleton_overlays();
    log_ui_memory("overlays");
    ui_build_yield();
    build_wifi_screen();
    log_ui_memory("Wi-Fi screens");
    ui_build_yield();
    return true;
}
#endif

#if FUSIONBEAT_LCD_WIDTH == 320 && FUSIONBEAT_LCD_HEIGHT == 240
constexpr ui::skin::Definition kBuiltinSkin{
    .api_version = ui::skin::Adapter::kApiVersion,
    .id = "fusionbeat-small-320x240",
    .display_class = "small-landscape-4x3",
    .build = build_builtin_landscape_skin,
};
#elif FUSIONBEAT_LCD_HEIGHT == 272
constexpr ui::skin::Definition kBuiltinSkin{
    .api_version = ui::skin::Adapter::kApiVersion,
    .id = "fusionbeat-compact-480x272",
    .display_class = "compact-landscape-16x9",
    .build = build_builtin_landscape_skin,
};
#else
constexpr ui::skin::Definition kBuiltinSkin{
    .api_version = ui::skin::Adapter::kApiVersion,
    .id = "fusionbeat-standard-480x320",
    .display_class = "standard-landscape-3x2",
    .build = build_builtin_landscape_skin,
};
#endif

void task(void* context) {
    wifi_manager = static_cast<net::SavedWifi*>(context);
    dlna_history = static_cast<DlnaHistoryEntry*>(heap_caps_calloc(
        kDlnaHistoryCapacity, sizeof(DlnaHistoryEntry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ESP_ERROR_CHECK(dlna_history ? ESP_OK : ESP_ERR_NO_MEM);
#if defined(FUSIONBEAT_TOUCH_XPT2046)
    // XPT2046, LCD and SD share one SPI bus on the reference resistive board.
    // Keep the touch controller deselected while the LCD initializes.
    ESP_ERROR_CHECK(touch.prepareChipSelect());
#endif
    ESP_ERROR_CHECK(panel.begin());
    ESP_ERROR_CHECK(panel.setRotation180(effective_display_rotation_180()));
    ESP_ERROR_CHECK(panel.setBrightness(display_brightness_percent));
    current_backlight_percent = display_brightness_percent;
    hal::setCurrentDisplayBrightness(current_backlight_percent);
    last_display_activity_us = esp_timer_get_time();
#if FUSIONBEAT_HAS_TOUCH
    touch.setRotation180(effective_display_rotation_180());
    touch_status = touch.begin();
    touch_ready = touch_status == ESP_OK;
    if (!touch_ready) ESP_LOGW(kTag, "touch unavailable: %s",
                               esp_err_to_name(touch_status));
#endif
#if FUSIONBEAT_HAS_ENCODER || FUSIONBEAT_HAS_PANEL_BUTTONS
    const esp_err_t encoder_result = encoder.begin();
    if (encoder_result != ESP_OK) {
        ESP_LOGW(kTag, "encoder unavailable: %s", esp_err_to_name(encoder_result));
    }
#endif
#if FUSIONBEAT_HAS_POWER_BUTTON
    const esp_err_t power_button_result = power_button.begin();
    const bool power_button_ready = power_button_result == ESP_OK;
    if (!power_button_ready) {
        ESP_LOGW(kTag, "power button unavailable: %s",
                 esp_err_to_name(power_button_result));
    }
#endif

    lv_init();
    if (!ui::setSourceFallbacksInverted(display_inverted)) {
        ESP_LOGE(kTag, "source fallback color profile initialization failed");
    }
    if (!ui::setWeatherIconsInverted(display_inverted)) {
        ESP_LOGE(kTag, "weather icon color profile initialization failed");
    }
    for (lv_group_t*& group : page_focus_groups) {
        group = lv_group_create();
        ESP_ERROR_CHECK(group ? ESP_OK : ESP_ERR_NO_MEM);
    }
    for (lv_group_t*& group : overlay_focus_groups) {
        group = lv_group_create();
        ESP_ERROR_CHECK(group ? ESP_OK : ESP_ERR_NO_MEM);
    }
    wifi_scan_focus_group = lv_group_create();
    wifi_password_focus_group = lv_group_create();
    ESP_ERROR_CHECK(wifi_scan_focus_group && wifi_password_focus_group
        ? ESP_OK : ESP_ERR_NO_MEM);
    player_focus_group = page_focus_groups[app::ui_contract::index(
        app::ui_contract::PageId::Player)];
    settings_focus_group = page_focus_groups[app::ui_contract::index(
        app::ui_contract::PageId::Settings)];
    ESP_ERROR_CHECK(lv_translation_add_static(app::kTranslationLanguages,
                                              app::kTranslationTags,
                                              app::kTranslationStrings)
                        ? ESP_OK : ESP_ERR_NO_MEM);
    if (language_registry &&
        language_registry->lvglLanguages(app::kUserLanguage)) {
        ESP_ERROR_CHECK(lv_translation_add_static(
                            language_registry->lvglLanguages(
                                app::kUserLanguage),
                            app::kTranslationTags,
                            language_registry->lvglTranslations(
                                app::kUserLanguage))
                            ? ESP_OK : ESP_ERR_NO_MEM);
    }
    current_language = configured_language;
    current_theme = configured_theme;
    const app::LanguageInfo* initial_language = language_registry
        ? language_registry->at(current_language) : nullptr;
    lv_translation_set_language(initial_language ? initial_language->code : "hu");
    lv_tick_set_cb(tick_ms);
    ui_display = lv_display_create(panel.width(), panel.height());
    if (!ui_display) ESP_LOGE(kTag, "LVGL display allocation failed");
    ESP_ERROR_CHECK(ui_display ? ESP_OK : ESP_ERR_NO_MEM);
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
    // The ILI9488 SPI driver reads the draw buffer as native uint16_t RGB565
    // before expanding every pixel to the controller's mandatory RGB666 wire
    // format. Supplying the ST7796 byte-swapped format here corrupts the
    // channel values during that conversion (blue becomes purple/brown).
    lv_display_set_color_format(ui_display, LV_COLOR_FORMAT_RGB565);
    constexpr const char* kDisplayColorFormatName = "RGB565 native";
#else
    // ST7796 consumes the two RGB565 bytes directly on SPI, so LVGL prepares
    // them in wire order and the flush path can remain copy-free.
    lv_display_set_color_format(ui_display, LV_COLOR_FORMAT_RGB565_SWAPPED);
    constexpr const char* kDisplayColorFormatName = "RGB565 swapped";
#endif
    const app::ThemeMode initial_visual_theme = rendered_theme(current_theme);
    lv_theme_t* initial_theme = lv_theme_default_init(
        ui_display, lv_color_hex(theme_color(ColorRole::Primary)),
        lv_color_hex(theme_color(ColorRole::Accent)),
        initial_visual_theme == app::ThemeMode::Dark,
        &fusionbeat_font_latin_14);
    if (initial_theme) lv_display_set_theme(ui_display, initial_theme);
    initialize_theme_styles();
    uint8_t* draw_buffer_first = nullptr;
    uint8_t* draw_buffer_second = nullptr;
    size_t buffer_bytes = 0;
    ESP_ERROR_CHECK(allocate_display_buffers(draw_buffer_first, draw_buffer_second,
                                             buffer_bytes, display_draw_lines)
                        ? ESP_OK : ESP_ERR_NO_MEM);

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    ESP_LOGI(kTag, "OLED LVGL PSRAM: 1 x %u lines (%u bytes), synchronous 4-bit transfer",
             unsigned(display_draw_lines), unsigned(buffer_bytes));
#else
    ESP_LOGI(kTag,
             "LVGL draw buffers: 2 x %u lines (%u bytes each), preferred=%d, "
             "%s, SPI=%s",
             static_cast<unsigned>(display_draw_lines),
             static_cast<unsigned>(buffer_bytes), board::kDrawLines,
             kDisplayColorFormatName,
             board::kStrictSharedSpiTransactions ? "strict" : "DMA-overlap");
#endif
    lv_display_set_buffers(ui_display, draw_buffer_first, draw_buffer_second, buffer_bytes,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(ui_display, flush_cb);
    lv_display_set_flush_wait_cb(ui_display, flush_wait_cb);
    lv_display_add_event_cb(ui_display, refresh_event_cb, LV_EVENT_REFR_START, nullptr);
    lv_display_add_event_cb(ui_display, refresh_event_cb, LV_EVENT_REFR_READY, nullptr);

#if FUSIONBEAT_HAS_TOUCH
    lv_indev_t* touch_input = lv_indev_create();
    ESP_ERROR_CHECK(touch_input ? ESP_OK : ESP_ERR_NO_MEM);
    lv_indev_set_type(touch_input, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(touch_input, touch_cb);
#endif
#if FUSIONBEAT_HAS_ENCODER || FUSIONBEAT_HAS_PANEL_BUTTONS
    {
        encoder_input = lv_indev_create();
        ESP_ERROR_CHECK(encoder_input ? ESP_OK : ESP_ERR_NO_MEM);
        lv_indev_set_type(encoder_input, LV_INDEV_TYPE_ENCODER);
#if FUSIONBEAT_HAS_PRIMARY_ENCODER
        lv_indev_set_read_cb(encoder_input, encoder_read_cb);
#else
        // Secondary and panel actions are dispatched in the UI task. Keep a
        // focus group for button-only menus without generating extra clicks.
        lv_indev_set_read_cb(encoder_input, [](lv_indev_t*, lv_indev_data_t* data) {
            data->enc_diff = 0;
            data->state = LV_INDEV_STATE_RELEASED;
        });
#endif
    }
#endif
    lv_obj_set_style_text_font(lv_screen_active(), &fusionbeat_font_latin_14, 0);
    // Overlays and dropdown lists are parented to the top layer rather than
    // the active screen, so they need the extended Latin font explicitly.
    lv_obj_set_style_text_font(lv_layer_top(), &fusionbeat_font_latin_14, 0);
    skin_adapter.setActionHandler(skin_action_handler);
    ui::skin::ValidationIssue binding_issue{};
    ui::skin::BuildContext skin_context{
        .adapter = skin_adapter,
        .display = ui_display,
        .root = lv_screen_active(),
        .capabilities = ui_capabilities,
        .width = static_cast<uint16_t>(panel.width()),
        .height = static_cast<uint16_t>(panel.height()),
        .add_page_focus = bind_skin_page_focus,
        .add_overlay_focus = bind_skin_overlay_focus,
    };
    const ui::skin::BuildResult skin_result = ui::skin::buildAndValidate(
        kBuiltinSkin, skin_context, &binding_issue);
    if (skin_result != ui::skin::BuildResult::Ok) {
        ESP_LOGE(kTag,
                 "skin build failed: id=%s result=%u binding=%s kind=%u index=%u",
                 kBuiltinSkin.id,
                 static_cast<unsigned>(skin_result),
                 binding_issue.semantic_name ? binding_issue.semantic_name : "unknown",
                 static_cast<unsigned>(binding_issue.kind),
                 static_cast<unsigned>(binding_issue.index));
        ESP_ERROR_CHECK(ESP_ERR_INVALID_STATE);
    }
    ESP_LOGI(kTag,
             "skin ready: id=%s class=%s api=%u pages=%u",
             kBuiltinSkin.id, kBuiltinSkin.display_class,
             static_cast<unsigned>(kBuiltinSkin.api_version),
             static_cast<unsigned>(app::ui_contract::index(
                 app::ui_contract::PageId::Count)));
    apply_theme(current_theme);
    apply_language(current_language);
    lv_obj_move_foreground(boot_overlay);
    restore_encoder_focus_group();
#if defined(FUSIONBEAT_TOUCH_XPT2046)
    // A full flash erase removes the affine XPT2046 transform from NVS. The
    // fallback raw limits are only suitable for reaching an already-built
    // calibration control, not for reliably typing Wi-Fi credentials. Put
    // the five-point overlay above the boot/AP UI before accepting normal
    // pointer input. Stored calibrations skip this path on ordinary boots.
    if (touch_ready && !touch.hasCalibration()) {
        ESP_LOGI(kTag, "no stored XPT2046 calibration; starting first-boot calibration");
        begin_touch_calibration();
    }
#endif

    // UiEvent carries the complete Bluetooth/Wi-Fi/weather snapshots.  Keep
    // the coalescing batch in PSRAM so it consumes neither the LVGL task stack
    // nor the scarce internal RAM needed by the audio task stacks.
    constexpr size_t kEventKinds = static_cast<size_t>(app::UiEventKind::Count);
    auto* event_scratch = static_cast<app::UiEvent*>(heap_caps_calloc(
        kEventKinds + 1, sizeof(app::UiEvent), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    ESP_ERROR_CHECK(event_scratch ? ESP_OK : ESP_ERR_NO_MEM);
    app::UiEvent& event = event_scratch[0];
    app::UiEvent* latest = event_scratch + 1;
    static std::array<bool, kEventKinds> present{};

    metrics_window_started_us = esp_timer_get_time();
    int64_t next_metrics = metrics_window_started_us + 5000000;
    int64_t next_wifi_refresh = 0;
    while (true) {
#if FUSIONBEAT_HAS_POWER_BUTTON
        if (power_button_ready && power_button.pollPressed() &&
            !power_notice_active) {
            if (!app::post_command({app::CommandKind::PowerButtonPressed})) {
                ESP_LOGW(kTag, "power button command queue full");
            }
        }
#endif
        sync_station_manager_overlay();
        if (app::receive_ui(event, pdMS_TO_TICKS(10))) {
            present.fill(false);
            do {
                // Button presses are ordered input, not state snapshots.  Do
                // not coalesce a quick series of remote-control actions.
                if (event.kind == app::UiEventKind::RemoteAction ||
                    event.kind == app::UiEventKind::AlarmConfigChanged ||
                    event.kind == app::UiEventKind::AlarmStateChanged ||
                    event.kind == app::UiEventKind::FavoriteArtworkChanged) {
                    apply_event(event);
                    continue;
                }
                if (event.kind == app::UiEventKind::SourceChanged) {
                    present[static_cast<size_t>(app::UiEventKind::MetadataChanged)] = false;
                    constexpr app::UiEventKind cover_kinds[] = {
                        app::UiEventKind::CoverChanged,
                        app::UiEventKind::CoverDetailChanged,
                    };
                    for (const app::UiEventKind cover_kind : cover_kinds) {
                        const size_t cover_slot = static_cast<size_t>(cover_kind);
                        if (present[cover_slot]) {
                            media::releaseArtworkFrame(
                                reinterpret_cast<media::ArtworkFrame*>(
                                    latest[cover_slot].artwork_handle));
                            present[cover_slot] = false;
                        }
                    }
                }
                const auto slot = static_cast<size_t>(event.kind);
                if (slot < kEventKinds) {
                    if ((event.kind == app::UiEventKind::CoverChanged ||
                         event.kind == app::UiEventKind::CoverDetailChanged) &&
                        present[slot]) {
                        media::releaseArtworkFrame(
                            reinterpret_cast<media::ArtworkFrame*>(
                                latest[slot].artwork_handle));
                    }
                    latest[slot] = event;
                    present[slot] = true;
                }
            } while (app::receive_ui(event, 0));
            for (size_t slot = 0; slot < kEventKinds; ++slot) {
                if (present[slot]) apply_event(latest[slot]);
            }
        }
        if (touch_playlist_gesture_begin_pending) {
            touch_playlist_gesture_begin_pending = false;
            begin_touch_playlist_gesture();
        }
        if (touch_playlist_gesture_finish_pending) {
            touch_playlist_gesture_finish_pending = false;
            finish_touch_playlist_gesture(touch_playlist_gesture_finish_open);
        }
#if FUSIONBEAT_HAS_EXTRA_CONTROLS
        poll_panel_controls();
#endif
        if (encoder_playlist_pending) {
            encoder_playlist_pending = false;
            const bool shortcut_allowed =
                active_page == app::ui_contract::PageId::Player &&
                active_overlay == app::ui_contract::OverlayId::Count &&
                !wifi_setup_active;
            if (shortcut_allowed) {
                dispatch_action(app::ui_contract::ActionId::OpenPlaylist);
                set_encoder_playlist_list_mode(true, true);
                ESP_LOGI(kTag, "encoder long press: Playlist");
            } else {
                ESP_LOGI(kTag, "encoder long press ignored on page=%u overlay=%u",
                         static_cast<unsigned>(active_page),
                         static_cast<unsigned>(active_overlay));
            }
        }
        if (encoder_mode_toggle_pending) {
            encoder_mode_toggle_pending = false;
            handle_encoder_mode_toggle();
        }
        if (encoder_playlist_delta_pending != 0) {
            const int32_t delta = encoder_playlist_delta_pending;
            encoder_playlist_delta_pending = 0;
            move_playlist_cursor(delta);
        }
        if (encoder_select_pending) {
            encoder_select_pending = false;
            if (encoder_navigation_mode || wifi_setup_active ||
                active_page != app::ui_contract::PageId::Player ||
                active_overlay != app::ui_contract::OverlayId::Count) {
                activate_encoder_selection();
            } else {
                dispatch_action(app::ui_contract::ActionId::TogglePlayPause);
            }
        }
        const int64_t started = esp_timer_get_time();
        finish_remote_number(started);
        if (started >= next_wifi_refresh) {
            update_wifi_screen();
            next_wifi_refresh = started + 500000;
        }
        update_header_battery_rotation();
        update_day_night_automation();
        refresh_diagnostics();
        if (manager_overlay_session) last_display_activity_us = started;
        update_display_idle(started);
#if defined(FUSIONBEAT_TOUCH_XPT2046)
        update_touch_calibration(started);
#endif
        schedule_favorite_artwork();
        lv_timer_handler();
        if (ui::shot::state.load() != ui::shot::State::Idle) {
            uint8_t format = visual_polarity_inverted() ? 2 : 0;
#if FUSIONBEAT_INVERTED_UI_COLOR_PROFILE
            if (visual_polarity_inverted()) format |= 8; // undo panel_ui_color R/B swap
#endif
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
            format |= 1; // little-endian RGB565
#elif defined(FUSIONBEAT_DISPLAY_SSD1322)
            format = 4 | (display_inverted ? 2 : 0);
#endif
            const bool low = shown_player_playback == app::Playback::Playing &&
                shown_media_source != app::ui_contract::MediaSource::Bluetooth && shown_pcm_percent < 35;
            ui::shot::service(standby_active || wifi_setup_active || wifi_form_open, low, format, [] {
                lv_obj_invalidate(lv_screen_active());
                lv_refr_now(ui_display);
                flush_wait_cb(ui_display); // Finish the final strip before publishing.
                if (wifi_setup_active || wifi_form_open || standby_active) ui::shot::failed = true;
            });
        }
        const uint32_t elapsed = static_cast<uint32_t>(esp_timer_get_time() - started);
        ++render_count;
        render_total_us += elapsed;
        render_max_us = std::max(render_max_us, elapsed);
        if (esp_timer_get_time() >= next_metrics) {
            log_metrics();
            next_metrics += 5000000;
        }

        // lv_timer_handler() may keep finding immediately due work while a
        // large popup/list is invalidated. The UI task runs above IDLE0, so
        // always block between frames. During rapid encoder browsing leave a
        // slightly wider scheduling window for Wi-Fi, BT relay and IDLE0;
        // cursor feedback is already limited by the display refresh rate.
        const TickType_t ui_yield = encoder_playlist_list_mode
            ? std::max<TickType_t>(1, pdMS_TO_TICKS(4))
            : 1;
        vTaskDelay(ui_yield);
    }
}

} // namespace

namespace ui {
bool start(net::SavedWifi& wifi, const app::LocalizationRegistry& languages,
           const app::NamedayRegistry& namedays,
           const net::DeviceSettingsSnapshot& settings,
           const media::PlaylistNameIndex& web_playlist,
           const media::PlaylistNameIndex* sd_playlist,
           const media::FavoriteIndex& favorites,
           media::StationArtworkService& artwork,
           net::DlnaService& dlna) {
    language_registry = &languages;
    nameday_registry = &namedays;
    web_playlist_names = &web_playlist;
    sd_playlist_names = sd_playlist;
    favorite_index = &favorites;
    station_artwork_service = &artwork;
    dlna_service = &dlna;
    configured_language = settings.language_index;
    configured_theme = settings.theme;
    automatic_theme_enabled = settings.automatic_theme;
    automatic_brightness_enabled = settings.automatic_brightness;
    const app::NamedayInfo nameday_info = namedays.snapshot();
    namedays_available = nameday_info.available;
    namedays_enabled = settings.namedays_enabled && namedays_available;
    clock_tts_settings = settings.clock_tts;
    std::snprintf(namedays_name, sizeof(namedays_name), "%s",
                  nameday_info.name);
    std::snprintf(configured_ntp_server, sizeof(configured_ntp_server), "%s",
                  settings.ntp_server);
    std::snprintf(configured_time_zone, sizeof(configured_time_zone), "%s",
                  settings.time_zone);
    configured_clock_format = settings.clock_format;
    display_brightness_percent = settings.display_brightness_percent;
    display_dim_percent = settings.display_dim_percent;
    display_dim_timeout_seconds = settings.display_dim_timeout_seconds;
    screensaver_timeout_seconds = settings.screensaver_timeout_seconds;
    screensaver_idle_only = settings.screensaver_idle_only;
    screensaver_move = settings.screensaver_move;
    screensaver_font = settings.screensaver_font;
    display_rotation_180 = settings.display_rotation_180;
    display_inverted = settings.display_inverted;
    hal::setDisplayInverted(display_inverted);
    led_strip_settings = settings.led_strip;
    equalizer_settings = settings.equalizer;
    return xTaskCreatePinnedToCore(task, "lvgl_ui", kUiStackBytes, &wifi,
                                   kUiPriority, nullptr, kUiCore) == pdPASS;
}
} // namespace ui

