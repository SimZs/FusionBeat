#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "hal/hardware_config.h"

// These panel profiles share the same visible palette under INVON.
#if defined(FUSIONBEAT_HARDWARE_ILI9488_XPT2046) || (defined(FUSIONBEAT_DISPLAY_ST7796) && (defined(FUSIONBEAT_TOUCH_XPT2046) || defined(FUSIONBEAT_TOUCH_FT6X36)))
#define FUSIONBEAT_INVERTED_PANEL_COLOR_PROFILE 1
#else
#define FUSIONBEAT_INVERTED_PANEL_COLOR_PROFILE 0
#endif

namespace hal::image_color_profile {

#ifndef FUSIONBEAT_WEATHER_COLOR_ADJUST
#define FUSIONBEAT_WEATHER_COLOR_ADJUST 0
#endif
#ifndef FUSIONBEAT_BOOT_LOGO_COLOR_ADJUST
#define FUSIONBEAT_BOOT_LOGO_COLOR_ADJUST 0
#endif
#ifndef FUSIONBEAT_STATION_LOGO_COLOR_ADJUST
#define FUSIONBEAT_STATION_LOGO_COLOR_ADJUST 0
#endif
#ifndef FUSIONBEAT_COVER_ART_COLOR_ADJUST
#define FUSIONBEAT_COVER_ART_COLOR_ADJUST 0
#endif

// Bit 0 complements the color channels, bit 1 exchanges red and blue.
inline void adjustChannels(uint8_t& red, uint8_t& green, uint8_t& blue, int adjustment) {
    if (adjustment & 1) { red ^= 255; green ^= 255; blue ^= 255; }
    if (adjustment & 2) std::swap(red, blue);
}

// Dynamic PNG/JPEG artwork is passed to LVGL as little-endian ARGB8888,
// therefore the normal byte order is B, G, R, A. The reference ST7796 needs
// its historical red/blue exchange while INVON is active. The resistive
// ILI9488 needs the same complemented R, G, B byte sequence for decoded
// artwork: INVON restores the polarity and the byte exchange restores the
// red/blue channel order. Other ILI9488 variants use LVGL's native B, G, R, A.
inline void writeArgb8888(uint8_t* destination, uint8_t red, uint8_t green,
                          uint8_t blue, uint8_t alpha,
                          bool panel_inverted, int adjustment = FUSIONBEAT_COVER_ART_COLOR_ADJUST) {
    adjustChannels(red, green, blue, adjustment);
#if defined(FUSIONBEAT_HARDWARE_ILI9488_XPT2046)
    if (panel_inverted) {
        destination[0] = static_cast<uint8_t>(255U - red);
        destination[1] = static_cast<uint8_t>(255U - green);
        destination[2] = static_cast<uint8_t>(255U - blue);
    } else {
        destination[0] = blue;
        destination[1] = green;
        destination[2] = red;
    }
#elif defined(FUSIONBEAT_DISPLAY_ST7789)
    // ST7789 INVON fixes the panel and the LVGL palette, but dynamically
    // decoded album art still arrives with the opposite visible polarity.
    // Compensate only this album-art writer; station PNGs use the dedicated
    // native writer below and are already correct on the tested module.
    if (panel_inverted) {
        // As on the resistive ILI9488, the complemented dynamic image also
        // needs an R/B exchange before LVGL's ARGB8888 conversion.  Keeping
        // normal BGRA order here turns the intended blue into orange.
        destination[0] = static_cast<uint8_t>(255U - red);
        destination[1] = static_cast<uint8_t>(255U - green);
        destination[2] = static_cast<uint8_t>(255U - blue);
    } else {
        destination[0] = blue;
        destination[1] = green;
        destination[2] = red;
    }
#elif defined(FUSIONBEAT_DISPLAY_ILI9341) || \
    defined(FUSIONBEAT_DISPLAY_ILI9488) || \
    defined(FUSIONBEAT_DISPLAY_NV3041A) || defined(FUSIONBEAT_DISPLAY_AXS15231B)
    (void)panel_inverted;
    destination[0] = blue;
    destination[1] = green;
    destination[2] = red;
#else
    if (panel_inverted) {
        destination[0] = static_cast<uint8_t>(255U - red);
        destination[1] = static_cast<uint8_t>(255U - green);
        destination[2] = static_cast<uint8_t>(255U - blue);
    } else {
        destination[0] = blue;
        destination[1] = green;
        destination[2] = red;
    }
#endif
    destination[3] = alpha;
}

// StationArtworkService calls LodePNG directly. Its draw buffer is tagged as
// ARGB8888, but the bytes are still LodePNG's original R, G, B, A output; the
// red/blue exchange performed by LVGL's normal PNG decoder wrapper has not run.
// Consequently station logos need the same output profile as album artwork.
inline void writeStationArgb8888(uint8_t* destination, uint8_t red,
                                 uint8_t green, uint8_t blue, uint8_t alpha,
                                 bool panel_inverted) {
#if defined(FUSIONBEAT_DISPLAY_ST7789)
    adjustChannels(red, green, blue, FUSIONBEAT_STATION_LOGO_COLOR_ADJUST);
    (void)panel_inverted;
    destination[0] = blue;
    destination[1] = green;
    destination[2] = red;
    destination[3] = alpha;
#else
    writeArgb8888(destination, red, green, blue, alpha, panel_inverted,
                  FUSIONBEAT_STATION_LOGO_COLOR_ADJUST);
#endif
}

// Firmware-embedded RGB565A8 images were generated for the proven ST7796
// INVON profile: their color plane contains complemented BGR565 pixels.  The
// ST7796 can keep using that data directly. ILI9488 needs an RGB-ordered copy;
// the resistive variant retains the baked complement while INVON is active.
inline bool embeddedAssetUsesOriginal(bool panel_inverted, int adjustment = 0) {
    if (adjustment) return false;
#if defined(FUSIONBEAT_HARDWARE_ILI9488_XPT2046) || \
    defined(FUSIONBEAT_DISPLAY_ST7789)
    return panel_inverted;
#elif defined(FUSIONBEAT_DISPLAY_ILI9341) || \
    defined(FUSIONBEAT_DISPLAY_ILI9488) || \
    defined(FUSIONBEAT_DISPLAY_NV3041A) || defined(FUSIONBEAT_DISPLAY_AXS15231B)
    (void)panel_inverted;
    return false;
#else
    return panel_inverted;
#endif
}

inline uint16_t exchangeRgb565RedBlue(uint16_t value) {
    return static_cast<uint16_t>(
        ((value & 0x001fU) << 11U) |
        (value & 0x07e0U) |
        ((value & 0xf800U) >> 11U));
}

inline void convertEmbeddedRgb565A8(uint8_t* destination,
                                    const uint8_t* source,
                                    size_t total_bytes,
                                    size_t color_plane_bytes,
                                    bool panel_inverted, int adjustment = 0) {
    if (!destination || !source || total_bytes == 0) return;
    std::memcpy(destination, source, total_bytes);
    const size_t plane = std::min(color_plane_bytes, total_bytes) & ~size_t{1};
#if defined(FUSIONBEAT_HARDWARE_ILI9488_XPT2046)
    for (size_t offset = 0; offset < plane; offset += 2U) {
        const uint16_t baked = static_cast<uint16_t>(source[offset]) |
            (static_cast<uint16_t>(source[offset + 1U]) << 8U);
        const uint16_t rgb565 = panel_inverted
            ? baked : static_cast<uint16_t>(~baked);
        destination[offset] = static_cast<uint8_t>(rgb565 & 0xffU);
        destination[offset + 1U] = static_cast<uint8_t>(rgb565 >> 8U);
    }
#elif defined(FUSIONBEAT_DISPLAY_ST7789)
    // These RGB565A8 assets were baked for the ST7796 INVON+BGR profile,
    // which is also the ST7789 module's verified electrical profile.  Keep
    // them byte-identical with INVON and only reverse their polarity when the
    // user explicitly selects INVOFF.
    if (!panel_inverted) {
        for (size_t offset = 0; offset < plane; ++offset) {
            destination[offset] ^= 0xffU;
        }
    }
#elif defined(FUSIONBEAT_DISPLAY_ILI9341) || \
    defined(FUSIONBEAT_DISPLAY_ILI9488) || \
    defined(FUSIONBEAT_DISPLAY_NV3041A) || defined(FUSIONBEAT_DISPLAY_AXS15231B)
    for (size_t offset = 0; offset < plane; offset += 2U) {
        const uint16_t baked = static_cast<uint16_t>(source[offset]) |
            (static_cast<uint16_t>(source[offset + 1U]) << 8U);
        const uint16_t bgr565 = static_cast<uint16_t>(~baked);
        const uint16_t rgb565 = exchangeRgb565RedBlue(bgr565);
        destination[offset] = static_cast<uint8_t>(rgb565 & 0xffU);
        destination[offset + 1U] = static_cast<uint8_t>(rgb565 >> 8U);
    }
#else
    if (!panel_inverted) {
        for (size_t offset = 0; offset < plane; ++offset) {
            destination[offset] ^= 0xffU;
        }
    }
#endif
    if (adjustment) {
        for (size_t offset = 0; offset < plane; offset += 2) {
            uint16_t pixel = destination[offset] | (uint16_t(destination[offset + 1]) << 8);
            if (adjustment & 1) pixel ^= 0xffff;
            if (adjustment & 2) pixel = exchangeRgb565RedBlue(pixel);
            destination[offset] = static_cast<uint8_t>(pixel);
            destination[offset + 1] = static_cast<uint8_t>(pixel >> 8);
        }
    }
}

} // namespace hal::image_color_profile
