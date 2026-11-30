#pragma once

#include <cstdint>

#include "app/model.h"

namespace ui::theme {

struct Palette {
    uint32_t background;
    uint32_t surface;
    uint32_t accent;
    uint32_t primary_button;
    uint32_t active_button;
    uint32_t text;
    uint32_t text_muted;
    uint32_t positive;
    uint32_t on_primary;
};

inline constexpr Palette dark{
    0x000000, 0x000000, 0x5dd6ff, 0x03a9f4, 0x1679a8,
    0xffffff, 0xa3b3c8, 0x8dffb3, 0xffffff,
};

inline constexpr Palette light{
    0xeef3f8, 0xeef3f8, 0x006f9e, 0x03a9f4, 0x1679a8,
    0x172235, 0x5b6978, 0x147a46, 0xffffff,
};

inline constexpr const Palette& palette(app::ThemeMode mode) {
    return mode == app::ThemeMode::Light ? light : dark;
}

constexpr int screen_padding = 12;
constexpr int section_gap = 9;
constexpr int corner_radius = 8;
} // namespace ui::theme

