#include "ui/skin_meter.h"
#include "hal/hardware_config.h"
#include <algorithm>

LV_FONT_DECLARE(fusionbeat_font_latin_12);
LV_FONT_DECLARE(fusionbeat_font_latin_14);

static uint8_t g_oled_vu_style = 0; // 0 = szegmentalt, 1 = teli sav, 2 = vekony vonal

void fusionbeat_skin_draw_meter(lv_event_t* event, uint8_t /*style*/,
                               const uint8_t levels[2], const uint8_t peaks[2],
                               lv_color_t cyan_color, lv_color_t white_color) {
    lv_obj_t* object = lv_event_get_target_obj(event);
    lv_layer_t* layer = lv_event_get_layer(event);
    if (!object || !layer) return;
    lv_area_t area{};
    lv_obj_get_coords(object, &area);

    const char* ch_names[2] = {"L", "R"};

#if defined(FUSIONBEAT_DISPLAY_SSD1322)
    constexpr int32_t kLabelAreaW = 12;
    const size_t kSegments = 24;
    const int32_t total_w = lv_area_get_width(&area) - kLabelAreaW - 2;
    const int32_t total_h = lv_area_get_height(&area);
    const int32_t row_gap = 2;
    const int32_t base_bar_h = std::clamp<int32_t>((total_h - row_gap) / 2, 3, 7);
    const int32_t bar_h = (g_oled_vu_style == 2) ? 2 : base_bar_h;
    const int32_t pitch_x = std::max<int32_t>(3, total_w / static_cast<int32_t>(kSegments));
    const int32_t seg_w = (g_oled_vu_style == 1) ? pitch_x : std::max<int32_t>(2, pitch_x - 1);
    const int32_t y_offset = std::max<int32_t>(0, (total_h - 2 * bar_h - row_gap) / 2);

    lv_draw_label_dsc_t lbl{};
    lv_draw_label_dsc_init(&lbl);
    lbl.font = &fusionbeat_font_latin_12;
    lbl.color = white_color;
    lbl.text_local = true;
#else
    constexpr int32_t kLabelAreaW = 20;
    const size_t kSegments = 44;
    const int32_t total_w = lv_area_get_width(&area) - kLabelAreaW - 8;
    const int32_t total_h = lv_area_get_height(&area) - 4;
    const int32_t bar_h = std::clamp<int32_t>((total_h - 4) / 2, 1, 9);
    const int32_t pitch_x = std::max<int32_t>(4, total_w / static_cast<int32_t>(kSegments));
    const int32_t seg_w = std::max<int32_t>(2, pitch_x - 2);
    const int32_t row_gap = 4;
    const int32_t y_offset = std::max<int32_t>(0, (total_h - 2 * bar_h - row_gap) / 2);

    lv_draw_label_dsc_t lbl{};
    lv_draw_label_dsc_init(&lbl);
    lbl.font = &fusionbeat_font_latin_14;
    lbl.color = cyan_color;
    lbl.text_local = true;
#endif

    lv_draw_rect_dsc_t rect{};
    lv_draw_rect_dsc_init(&rect);
    rect.radius = 1;
    rect.bg_opa = LV_OPA_COVER;

    for (size_t ch = 0; ch < 2; ++ch) {
        const int32_t y1 = area.y1 + y_offset + static_cast<int32_t>(ch) * (bar_h + row_gap);
        const int32_t y2 = y1 + bar_h - 1;
        lbl.text = ch_names[ch];
        const int32_t lbl_y = y1 + (bar_h - lv_font_get_line_height(lbl.font)) / 2;
        const lv_area_t lbl_area{area.x1 + 1, lbl_y, area.x1 + kLabelAreaW - 1, lbl_y + 14};
        lv_draw_label(layer, &lbl, &lbl_area);

        const size_t lit_count = static_cast<size_t>(levels[ch]) * kSegments / 100U;
        for (size_t s = 0; s < lit_count; ++s) {
            const int32_t x1 = area.x1 + kLabelAreaW + static_cast<int32_t>(s) * pitch_x;
            const lv_area_t seg_area{x1, y1, x1 + seg_w - 1, y2};
            rect.bg_color = cyan_color;
            lv_draw_rect(layer, &rect, &seg_area);
        }

        if (peaks[ch] > 2) {
            const int32_t bar_end_x = area.x1 + kLabelAreaW + static_cast<int32_t>(kSegments) * pitch_x - 2;
            const int32_t px = std::min(bar_end_x,
                area.x1 + kLabelAreaW + static_cast<int32_t>(peaks[ch]) * (bar_end_x - (area.x1 + kLabelAreaW)) / 100);
            rect.bg_color = white_color;
            const lv_area_t peak_line{px, y1, px, y2};
            lv_draw_rect(layer, &rect, &peak_line);
        }
    }
}