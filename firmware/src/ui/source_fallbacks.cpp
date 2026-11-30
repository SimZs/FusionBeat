#include "ui/source_fallbacks.h"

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

#define SOURCE_FALLBACK_BINARY(name)                                      \
    extern const uint8_t source_##name##_start[]                           \
        asm("_binary_source_" #name "_rgb565a8_start");                  \
    extern const uint8_t source_##name##_end[]                             \
        asm("_binary_source_" #name "_rgb565a8_end")

SOURCE_FALLBACK_BINARY(web);
SOURCE_FALLBACK_BINARY(sd);
SOURCE_FALLBACK_BINARY(dlna);
SOURCE_FALLBACK_BINARY(bluetooth);

#undef SOURCE_FALLBACK_BINARY

struct EmbeddedFallback {
    const uint8_t* start;
    const uint8_t* end;
    uint8_t* alternate = nullptr;
    lv_image_dsc_t descriptor{};
};

constexpr char kTag[] = "fusionbeat_source_art";
constexpr uint32_t kDimension = 136;
constexpr size_t kColorPlaneBytes =
    static_cast<size_t>(kDimension) * kDimension * 2U;
bool descriptors_initialized = false;
bool requested_inversion = board::kLcdInvertColors;

std::array<EmbeddedFallback, 4> fallbacks{{
    {source_web_start, source_web_end},
    {source_sd_start, source_sd_end},
    {source_dlna_start, source_dlna_end},
    {source_bluetooth_start, source_bluetooth_end},
}};

bool selectData(EmbeddedFallback& fallback) {
    if (hal::image_color_profile::embeddedAssetUsesOriginal(
            requested_inversion)) {
        fallback.descriptor.data = fallback.start;
        return true;
    }
    const size_t size = static_cast<size_t>(fallback.end - fallback.start);
    if (!fallback.alternate) {
        fallback.alternate = static_cast<uint8_t*>(heap_caps_malloc(
            size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!fallback.alternate) return false;
    }
    hal::image_color_profile::convertEmbeddedRgb565A8(
        fallback.alternate, fallback.start, size, kColorPlaneBytes,
        requested_inversion);
    fallback.descriptor.data = fallback.alternate;
    return true;
}

bool initializeDescriptors() {
    if (descriptors_initialized) return true;
    bool okay = true;
    for (auto& fallback : fallbacks) {
        fallback.descriptor.header.magic = LV_IMAGE_HEADER_MAGIC;
        fallback.descriptor.header.cf = LV_COLOR_FORMAT_RGB565A8;
        fallback.descriptor.header.flags = 0;
        fallback.descriptor.header.w = kDimension;
        fallback.descriptor.header.h = kDimension;
        fallback.descriptor.header.stride = kDimension * 2U;
        fallback.descriptor.data_size = static_cast<uint32_t>(
            fallback.end - fallback.start);
        okay = selectData(fallback) && okay;
    }
    descriptors_initialized = true;
    return okay;
}

} // namespace

namespace ui {

const lv_image_dsc_t* sourceFallbackFor(
    app::ui_contract::MediaSource source) {
    initializeDescriptors();
    const size_t index = static_cast<size_t>(source);
    if (index >= fallbacks.size()) return &fallbacks[0].descriptor;
    return &fallbacks[index].descriptor;
}

bool setSourceFallbacksInverted(bool inverted) {
    requested_inversion = inverted;
    if (!descriptors_initialized) return true;
    bool okay = true;
    for (auto& fallback : fallbacks) {
        lv_image_cache_drop(&fallback.descriptor);
        okay = selectData(fallback) && okay;
    }
    if (!okay) {
        ESP_LOGE(kTag, "could not allocate alternate source artwork profile");
    }
    return okay;
}

} // namespace ui
