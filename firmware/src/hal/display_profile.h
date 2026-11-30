#pragma once

#include <cstdint>

namespace hal {

// Runtime LCD controller inversion shared by the panel, LVGL theme adapter
// and image decoders.  The hardware profile supplies the boot default; the
// persisted WebUI setting can override it before any artwork worker starts.
bool displayInverted();
void setDisplayInverted(bool enabled);

// The actual PWM level currently presented by the LCD backlight.  Keeping
// this separate from the persisted day/night targets lets the WebUI provide
// a truthful, immediate brightness control without rewriting either target.
uint8_t currentDisplayBrightness();
void setCurrentDisplayBrightness(uint8_t percent);

} // namespace hal
