#pragma once

#include "app/ui_contract.h"
#include "lvgl.h"

namespace ui {

// Returns the fixed 136x136 firmware artwork for a media source. These images
// are shown immediately while a station logo or album cover is unavailable.
const lv_image_dsc_t* sourceFallbackFor(
    app::ui_contract::MediaSource source);

// Selects the RGB565A8 variant matching both the LCD controller and its
// current inversion state. Returns false only if the converted PSRAM copy
// could not be prepared.
bool setSourceFallbacksInverted(bool inverted);

} // namespace ui
