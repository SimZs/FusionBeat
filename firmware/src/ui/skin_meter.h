#pragma once
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

void fusionbeat_skin_draw_meter(lv_event_t *event, uint8_t style,
                               const uint8_t levels[2], const uint8_t peaks[2],
                               lv_color_t bar_color, lv_color_t peak_color);

#ifdef __cplusplus
}
#endif
