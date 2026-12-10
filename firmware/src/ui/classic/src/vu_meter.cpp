#include "ui/skin_meter.h"
#include <algorithm>

LV_FONT_DECLARE(fusionbeat_font_latin_12);
LV_FONT_DECLARE(fusionbeat_font_latin_14);
LV_FONT_DECLARE(fusionbeat_font_latin_16);

void fusionbeat_skin_draw_meter(lv_event_t* event, uint8_t vu_meter_style,
                               const uint8_t levels[2], const uint8_t peaks[2],
                               lv_color_t cyan_color, lv_color_t white_color) {
    lv_obj_t* object = lv_event_get_target_obj(event);
    lv_layer_t* layer = lv_event_get_layer(event);
    if (!object || !layer) return;
    lv_area_t area{};
    lv_obj_get_coords(object, &area);

    const bool small_display = lv_display_get_horizontal_resolution(lv_obj_get_display(object)) <= 320;
    const char* ch_names[2] = {"L", "R"};

    if (vu_meter_style == 1 || vu_meter_style == 2) {
        constexpr int32_t kLabelAreaW = 20;
        const size_t kSegments = (vu_meter_style == 1) ? 44 : 20;
        const int32_t total_w = lv_area_get_width(&area) - kLabelAreaW - 8;
        const int32_t total_h = lv_area_get_height(&area) - 4;
        const int32_t bar_h = (vu_meter_style == 1)
            ? std::clamp<int32_t>((total_h - 4) / 2, 1, 9)
            : 6;
        const int32_t pitch_x = std::max<int32_t>(4, total_w / static_cast<int32_t>(kSegments));
        const int32_t seg_w = std::max<int32_t>(2, pitch_x - 2);
        const int32_t row_gap = (vu_meter_style == 2) ? 6 : 4;
        const int32_t y_offset = std::max<int32_t>(0, (total_h - 2 * bar_h - row_gap) / 2);

        lv_draw_label_dsc_t lbl{};
        lv_draw_label_dsc_init(&lbl);
        lbl.font = (vu_meter_style == 2) ? &lv_font_montserrat_14 : &fusionbeat_font_latin_14;
        if (small_display) lbl.font = &fusionbeat_font_latin_12;
        lbl.color = cyan_color;
        lbl.text_local = true;

        lv_draw_rect_dsc_t rect{};
        lv_draw_rect_dsc_init(&rect);
        rect.radius = 1;
        rect.bg_opa = LV_OPA_COVER;

        for (size_t ch = 0; ch < 2; ++ch) {
            const int32_t y1 = area.y1 + 2 + y_offset + static_cast<int32_t>(ch) * (bar_h + row_gap);
            const int32_t y2 = y1 + bar_h - 1;
            lbl.text = ch_names[ch];
            const int32_t lbl_y = y1 + (bar_h - lv_font_get_line_height(lbl.font)) / 2;
            const lv_area_t lbl_area{area.x1 + 3, lbl_y, area.x1 + kLabelAreaW - 2, lbl_y + lv_font_get_line_height(lbl.font) - 1};
            lv_draw_label(layer, &lbl, &lbl_area);

            const size_t lit_count = static_cast<size_t>(levels[ch]) * kSegments / 100U;
            for (size_t s = 0; s < lit_count; ++s) {
                const int32_t x1 = area.x1 + kLabelAreaW + static_cast<int32_t>(s) * pitch_x;
                const lv_area_t seg_area{x1, y1, x1 + seg_w - 1, y2};
                rect.bg_color = cyan_color;
                lv_draw_rect(layer, &rect, &seg_area);
            }

            if (peaks[ch] > 2) {
                const int32_t bar_end_x = area.x1 + kLabelAreaW + static_cast<int32_t>(kSegments) * pitch_x - 3;
                const int32_t px = std::min(bar_end_x,
                    area.x1 + kLabelAreaW + static_cast<int32_t>(peaks[ch]) * (bar_end_x - (area.x1 + kLabelAreaW)) / 100);
                rect.bg_color = white_color;
                const lv_area_t peak_line{px, y1, px, y2};
                lv_draw_rect(layer, &rect, &peak_line);
            }
        }
        return;
    }
   

    constexpr int32_t kLabelAreaW = 24;
    const int32_t box_x1 = area.x1 + kLabelAreaW;
    const int32_t box_x2 = area.x2 - 4;
    const int32_t total_h = lv_area_get_height(&area) - 2;
    const int32_t row_h = std::max<int32_t>(11, (total_h - 4) / 2);

    lv_draw_label_dsc_t lbl{};
    lv_draw_label_dsc_init(&lbl);
    lbl.font = small_display ? &fusionbeat_font_latin_12 : &fusionbeat_font_latin_16;
    lbl.color = cyan_color;
    lbl.text_local = true;

    lv_draw_rect_dsc_t frame{};
    lv_draw_rect_dsc_init(&frame);
    frame.bg_opa = LV_OPA_TRANSP;
    frame.border_color = cyan_color;
    frame.border_opa = LV_OPA_60;
    frame.border_width = 1;
    frame.radius = 2;

    lv_draw_line_dsc_t hatch{};
    lv_draw_line_dsc_init(&hatch);
    hatch.width = 2;
    hatch.opa = LV_OPA_COVER;

    for (size_t ch = 0; ch < 2; ++ch) {
        const int32_t y1 = area.y1 + 1 + static_cast<int32_t>(ch) * (row_h + 4);
        const int32_t y2 = y1 + row_h - 1;
        lbl.text = ch_names[ch];
        const int32_t label_height = lv_font_get_line_height(lbl.font);
        const int32_t label_y = y1 + (row_h - label_height) / 2;
        const lv_area_t lbl_area{area.x1 + 3, label_y, area.x1 + kLabelAreaW - 2, label_y + label_height - 1};
        lv_draw_label(layer, &lbl, &lbl_area);

        const lv_area_t box_area{box_x1, y1, box_x2, y2};
        lv_draw_rect(layer, &frame, &box_area);

        const int32_t inner_x1 = box_x1 + 2;
        const int32_t inner_x2 = box_x2 - 2;
        const int32_t inner_y1 = y1 + 2;
        const int32_t inner_y2 = y2 - 2;
        const int32_t inner_w = inner_x2 - inner_x1;
        const int32_t inner_h = inner_y2 - inner_y1;
        if (inner_w <= 0 || inner_h <= 0) continue;

        const int32_t fill_x = inner_x1 + static_cast<int32_t>(levels[ch]) * inner_w / 100;
        const int32_t white_zone_x = inner_x1 + inner_w * 90 / 100;

        constexpr int32_t kStep = 5;
        for (int32_t x = inner_x1 - inner_h; x < fill_x; x += kStep) {
            int32_t lx1 = x, ly1 = inner_y2, lx2 = x + inner_h, ly2 = inner_y1;
            if (lx1 < inner_x1) { ly1 -= (inner_x1 - lx1); lx1 = inner_x1; }
            if (lx2 > fill_x) { ly2 += (lx2 - fill_x); lx2 = fill_x; }
            if (lx1 <= lx2 && ly1 >= ly2) {
                hatch.color = (lx2 >= white_zone_x) ? white_color : cyan_color;
                hatch.p1 = {lx1, ly1};
                hatch.p2 = {lx2, ly2};
                lv_draw_line(layer, &hatch);
            }
        }

        if (peaks[ch] > 2) {
            const int32_t px = std::min(inner_x2, inner_x1 + static_cast<int32_t>(peaks[ch]) * inner_w / 100);
            hatch.color = white_color;
            hatch.p1 = {px, inner_y1};
            hatch.p2 = {px, inner_y2};
            lv_draw_line(layer, &hatch);
        }
    }
}
