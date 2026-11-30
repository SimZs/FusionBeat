#pragma once

#include <cstdint>

#include "lvgl.h"

namespace ui {

// Maps Open-Meteo WMO weather codes and the current day/night state to the
// 64x64 FusionBeat icon set. Daily forecasts should request the day variant.
const lv_image_dsc_t* weatherIconForCode(uint16_t weather_code, bool is_day = true);

// Selects the RGB565A8 variant matching both the LCD controller and its
// current inversion state. Returns false only if the converted PSRAM copy
// could not be prepared.
bool setWeatherIconsInverted(bool inverted);

} // namespace ui
