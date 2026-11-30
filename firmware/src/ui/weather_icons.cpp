#include "ui/weather_icons.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hal/hardware_config.h"
#include "hal/image_color_profile.h"
#include "misc/cache/instance/lv_image_cache.h"

namespace {

#define WEATHER_ICON_BINARY(code)                                            \
    extern const uint8_t weather_##code##_start[]                            \
        asm("_binary_weather_" #code "_rgb565a8_start");                    \
    extern const uint8_t weather_##code##_end[]                              \
        asm("_binary_weather_" #code "_rgb565a8_end")

WEATHER_ICON_BINARY(01d);
WEATHER_ICON_BINARY(01n);
WEATHER_ICON_BINARY(02d);
WEATHER_ICON_BINARY(02n);
WEATHER_ICON_BINARY(03d);
WEATHER_ICON_BINARY(03n);
WEATHER_ICON_BINARY(04d);
WEATHER_ICON_BINARY(04n);
WEATHER_ICON_BINARY(09d);
WEATHER_ICON_BINARY(09n);
WEATHER_ICON_BINARY(10d);
WEATHER_ICON_BINARY(10n);
WEATHER_ICON_BINARY(11d);
WEATHER_ICON_BINARY(11n);
WEATHER_ICON_BINARY(13d);
WEATHER_ICON_BINARY(13n);
WEATHER_ICON_BINARY(50d);
WEATHER_ICON_BINARY(50n);
WEATHER_ICON_BINARY(97d);
WEATHER_ICON_BINARY(97n);

#undef WEATHER_ICON_BINARY

struct EmbeddedIcon {
    const uint8_t* start;
    const uint8_t* end;
    uint8_t* alternate = nullptr;
    lv_image_dsc_t descriptor{};
};

constexpr char kTag[] = "fusionbeat_weather_icons";
constexpr size_t kColorPlaneBytes = 64U * 64U * 2U;
bool descriptors_initialized = false;
bool requested_inversion = board::kLcdInvertColors;

std::array<EmbeddedIcon, 20> icons{{
    {weather_01d_start, weather_01d_end}, {weather_01n_start, weather_01n_end},
    {weather_02d_start, weather_02d_end}, {weather_02n_start, weather_02n_end},
    {weather_03d_start, weather_03d_end}, {weather_03n_start, weather_03n_end},
    {weather_04d_start, weather_04d_end}, {weather_04n_start, weather_04n_end},
    {weather_09d_start, weather_09d_end}, {weather_09n_start, weather_09n_end},
    {weather_10d_start, weather_10d_end}, {weather_10n_start, weather_10n_end},
    {weather_11d_start, weather_11d_end}, {weather_11n_start, weather_11n_end},
    {weather_13d_start, weather_13d_end}, {weather_13n_start, weather_13n_end},
    {weather_50d_start, weather_50d_end}, {weather_50n_start, weather_50n_end},
    {weather_97d_start, weather_97d_end}, {weather_97n_start, weather_97n_end},
}};

bool selectData(EmbeddedIcon& icon) {
    if (hal::image_color_profile::embeddedAssetUsesOriginal(
            requested_inversion, FUSIONBEAT_WEATHER_COLOR_ADJUST)) {
        icon.descriptor.data = icon.start;
        return true;
    }
    const size_t size = static_cast<size_t>(icon.end - icon.start);
    if (!icon.alternate) {
        icon.alternate = static_cast<uint8_t*>(heap_caps_malloc(
            size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!icon.alternate) return false;
    }
    hal::image_color_profile::convertEmbeddedRgb565A8(
        icon.alternate, icon.start, size, kColorPlaneBytes,
        requested_inversion, FUSIONBEAT_WEATHER_COLOR_ADJUST);
    icon.descriptor.data = icon.alternate;
    return true;
}

bool initializeDescriptors() {
    if (descriptors_initialized) return true;
    bool okay = true;
    for (auto& icon : icons) {
        icon.descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        icon.descriptor.header.cf = LV_COLOR_FORMAT_RGB565A8;
        icon.descriptor.header.flags = 0;
        icon.descriptor.header.w = 64;
        icon.descriptor.header.h = 64;
        icon.descriptor.header.stride = 64 * 2;
        icon.descriptor.data_size = static_cast<uint32_t>(icon.end - icon.start);
        okay = selectData(icon) && okay;
    }
    descriptors_initialized = true;
    return okay;
}

size_t iconIndex(uint16_t code) {
    if (code == 0) return 0;                         // clear sky
    if (code == 1) return 1;                         // mainly clear
    if (code == 2) return 2;                         // partly cloudy
    if (code == 3) return 3;                         // overcast
    if (code == 45 || code == 48) return 8;          // fog
    if (code >= 51 && code <= 57) return 4;          // drizzle
    if (code >= 61 && code <= 67) return 5;          // rain
    if ((code >= 71 && code <= 77) ||
        code == 85 || code == 86) return 7;          // snow
    if (code >= 80 && code <= 82) return 4;          // showers
    if (code == 95) return 6;                         // thunderstorm
    if (code == 96 || code == 99) return 9;           // strong/hail thunderstorm
    return 3;
}

} // namespace

namespace ui {

const lv_image_dsc_t* weatherIconForCode(uint16_t weather_code, bool is_day) {
    initializeDescriptors();
    const size_t variant = iconIndex(weather_code) * 2 + (is_day ? 0 : 1);
    return &icons[variant].descriptor;
}

bool setWeatherIconsInverted(bool inverted) {
    requested_inversion = inverted;
    if (!descriptors_initialized) return true;
    bool okay = true;
    for (auto& icon : icons) {
        lv_image_cache_drop(&icon.descriptor);
        okay = selectData(icon) && okay;
    }
    if (!okay) {
        ESP_LOGE(kTag, "could not allocate alternate weather icon profile");
    }
    return okay;
}

} // namespace ui
