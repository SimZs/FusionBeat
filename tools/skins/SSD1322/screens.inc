#pragma once

static uint8_t g_oled_vu_style = 0;
static lv_obj_t* g_oled_ch_badge = nullptr;

// 5x7 pixeles tueles mini betukeszet (7 pixel magas, 1:1 OLED pixel)
static const uint8_t* oled_glyph_5x7(char c) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    static const uint8_t kSpace[5] = {0x00,0x00,0x00,0x00,0x00};
    static const uint8_t kDigits[10][5] = {
        {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00},
        {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
        {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39},
        {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
        {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}
    };
    static const uint8_t kLetters[26][5] = {
        {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36},
        {0x3E,0x41,0x41,0x41,0x22}, {0x7F,0x41,0x41,0x22,0x1C},
        {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01},
        {0x3E,0x41,0x49,0x49,0x7A}, {0x7F,0x08,0x08,0x08,0x7F},
        {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01},
        {0x7F,0x08,0x14,0x22,0x41}, {0x7F,0x40,0x40,0x40,0x40},
        {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F},
        {0x3E,0x41,0x41,0x41,0x3E}, {0x7F,0x09,0x09,0x09,0x06},
        {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46},
        {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7F,0x01,0x01},
        {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F},
        {0x3F,0x40,0x38,0x40,0x3F}, {0x63,0x14,0x08,0x14,0x63},
        {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}
    };
    static const uint8_t kDot[5]   = {0x00,0x60,0x60,0x00,0x00};
    static const uint8_t kDash[5]  = {0x08,0x08,0x08,0x08,0x08};
    static const uint8_t kSlash[5] = {0x20,0x10,0x08,0x04,0x02};
    static const uint8_t kPipe[5]  = {0x00,0x00,0x7F,0x00,0x00};
    static const uint8_t kPct[5]   = {0x23,0x13,0x08,0x64,0x62};
    if (c >= '0' && c <= '9') return kDigits[c - '0'];
    if (c >= 'A' && c <= 'Z') return kLetters[c - 'A'];
    if (c == '.') return kDot;
    if (c == '-') return kDash;
    if (c == '/') return kSlash;
    if (c == '|') return kPipe;
    if (c == '%') return kPct;
    return kSpace;
}

// Keep one offset for every partial LVGL redraw of a row. A neighbouring
// widget may invalidate just a slice of the text between scroll ticks.
struct OledScrollRow {
    uint32_t hash = 0;
    uint32_t start = 0;
    int32_t period = 0;
    int32_t shift = 0;

    void update(lv_obj_t* box, uint32_t now) {
        if (!period || !lv_obj_is_visible(box)) return;
        constexpr uint32_t pause_ms = 4000;
        constexpr uint32_t pixel_ms = 35;
        const uint32_t phase = (now - start) % (pause_ms + period * pixel_ms);
        const int32_t next = phase < pause_ms ? 0 : (phase - pause_ms) / pixel_ms;
        if (next != shift) {
            shift = next;
            lv_obj_invalidate(box);
        }
    }
};

static OledScrollRow oled_title_scroll, oled_format_scroll;

static void oled_draw_mini_text(lv_layer_t* layer, int32_t x, int32_t y, const char* txt, lv_color_t col, const lv_area_t& box) {
    if (!layer || !txt) return;
    lv_draw_rect_dsc_t px{};
    lv_draw_rect_dsc_init(&px);
    px.bg_color = col;
    px.bg_opa = LV_OPA_COVER;
    px.radius = 0;
    for (size_t i = 0; txt[i]; ++i) {
        if (x > box.x2) break;
        if (x + 4 < box.x1) { x += 6; continue; }
        const uint8_t* g = oled_glyph_5x7(txt[i]);
        for (int32_t c = 0; c < 5; ++c) {
            if (x + c < box.x1 || x + c > box.x2) continue;
            uint8_t bits = g[c];
            for (int32_t r = 0; r < 7; ++r) {
                if (bits & (1U << r)) {
                    const lv_area_t a{x + c, y + r, x + c, y + r};
                    lv_draw_rect(layer, &px, &a);
                }
            }
        }
        x += 6;
    }
}

static void oled_mini_label_draw_cb(lv_event_t* event) {
    lv_obj_t* obj = lv_event_get_target_obj(event);
    lv_layer_t* layer = lv_event_get_layer(event);
    lv_obj_t* backing = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
    if (!obj || !layer || !backing) return;
      char combined[192]{};
    const char* raw = lv_label_get_text(backing);
    if (!raw) return;
    if (obj == g_oled_title_box && metadata_label && !metadata_is_placeholder) {
        const char* artist = lv_label_get_text(metadata_label);
        if (artist && artist[0] && raw[0]) {
            std::snprintf(combined, sizeof(combined), "%s - %s", artist, raw);
            raw = combined;
        } else if (artist && artist[0]) {
            raw = artist;
        }
    }

   char compact[128]{};
    size_t out = 0;
    for (size_t i = 0; raw[i] && out + 1 < sizeof(compact); ++i) {
        const unsigned char ch = static_cast<unsigned char>(raw[i]);
        if (ch == ' ' && (raw[i + 1] == '|' || (i > 0 && raw[i - 1] == '|'))) continue;
        if (ch == 0xC3 && raw[i + 1]) {
            const unsigned char n = static_cast<unsigned char>(raw[++i]);
            if (n == 0x81 || n == 0xA1) compact[out++] = 'A';
            else if (n == 0x89 || n == 0xA9) compact[out++] = 'E';
            else if (n == 0x8D || n == 0xAD) compact[out++] = 'I';
            else if (n == 0x93 || n == 0xB3 || n == 0x96 || n == 0xB6) compact[out++] = 'O';
            else if (n == 0x9A || n == 0xBA || n == 0x9C || n == 0xBC) compact[out++] = 'U';
            continue;
        }
        if (ch == 0xC5 && raw[i + 1]) {
            const unsigned char n = static_cast<unsigned char>(raw[++i]);
            if (n == 0x90 || n == 0x91) compact[out++] = 'O';
            else if (n == 0xB0 || n == 0xB1) compact[out++] = 'U';
            continue;
        }
        if (ch >= 32 && ch < 127) compact[out++] = static_cast<char>(ch);
    }
    compact[out] = '\0';



 lv_area_t area{};
    lv_obj_get_coords(obj, &area);
    const int32_t box_w = lv_area_get_width(&area);
    const int32_t len = static_cast<int32_t>(out);
    const int32_t text_w = len > 0 ? len * 6 - 1 : 0;
    const bool align_right = (obj == g_oled_vol_box || obj == g_oled_buf_box);
    const bool align_center = (obj == g_oled_src_box);
    int32_t x = area.x1;
    const int32_t y = area.y1 + std::max<int32_t>(0, (lv_area_get_height(&area) - 7) / 2);
    if (align_right) {
        x = std::max(area.x1, area.x2 - text_w + 1);
    } else if (align_center) {
        x = area.x1 + std::max<int32_t>(0, (box_w - text_w) / 2);
    } else {
        auto& row = obj == g_oled_title_box ? oled_title_scroll : oled_format_scroll;
        if (text_w <= box_w) {
            row = {};
        } else {
            uint32_t hash = 2166136261U;
            for (size_t i = 0; i < out; ++i)
                hash = (hash ^ static_cast<uint8_t>(compact[i])) * 16777619U;
            if (!row.period || row.hash != hash) {
                row.hash = hash;
                row.start = lv_tick_get();
                row.period = text_w + 32;
                row.shift = 0;
            }
            x -= row.shift;
            if (x + row.period <= area.x2)
                oled_draw_mini_text(layer, x + row.period, y, compact, lv_color_white(), area);
        }
    }
    oled_draw_mini_text(layer, x, y, compact, lv_color_white(), area);
}


static void oled_update_fft_bars(uint8_t level) {
    if (level <= 1) {
        for (size_t i = 0; i < 16; ++i) {
            g_fft_bars[i] = g_fft_bars[i] > 12 ? static_cast<uint8_t>(g_fft_bars[i] - 12) : 0;
            if (g_fft_hold[i] > 0) --g_fft_hold[i];
            else if (g_fft_peaks[i] > 6) g_fft_peaks[i] -= 6;
            else g_fft_peaks[i] = 0;
        }
        return;
    }
    const uint32_t base = std::min<uint32_t>(100, static_cast<uint32_t>(level) * 125 / 100);
    for (size_t i = 0; i < 16; ++i) {
        waveform_random_state ^= waveform_random_state << 13;
        waveform_random_state ^= waveform_random_state >> 17;
        waveform_random_state ^= waveform_random_state << 5;
        const uint32_t band_weight = (i < 4) ? 105 : (i < 11) ? 92 : 76;
        const uint32_t jitter = 45 + (waveform_random_state % 75);
        const uint8_t target = static_cast<uint8_t>(
            std::clamp<uint32_t>(base * band_weight * jitter / 10000, 4, 100));
        if (target >= g_fft_bars[i]) {
            g_fft_bars[i] = target;
        } else {
            g_fft_bars[i] = static_cast<uint8_t>(
                std::max<int>(target, static_cast<int>(g_fft_bars[i]) - 11));
        }
        if (g_fft_bars[i] >= g_fft_peaks[i]) {
            g_fft_peaks[i] = g_fft_bars[i];
            g_fft_hold[i] = 6;
        } else if (g_fft_hold[i] > 0) {
            --g_fft_hold[i];
        } else if (g_fft_peaks[i] > 5) {
            g_fft_peaks[i] -= 5;
        } else {
            g_fft_peaks[i] = 0;
        }
    }
}

static void oled_vu_draw_cb(lv_event_t* event) {
    lv_obj_t* object = lv_event_get_target_obj(event);
    lv_layer_t* layer = lv_event_get_layer(event);
    if (!object || !layer) return;
    lv_area_t area{};
    lv_obj_get_coords(object, &area);

    if (lv_obj_has_state(object, LV_STATE_FOCUS_KEY)) {
        lv_draw_rect_dsc_t focus_bg{};
        lv_draw_rect_dsc_init(&focus_bg);
        focus_bg.bg_color = lv_color_make(45, 45, 45);
        focus_bg.bg_opa = LV_OPA_COVER;
        focus_bg.border_color = lv_color_white();
        focus_bg.border_width = 1;
        focus_bg.border_opa = LV_OPA_COVER;
        focus_bg.radius = 2;
        lv_draw_rect(layer, &focus_bg, &area);
    }

    lv_draw_rect_dsc_t rect{};
    lv_draw_rect_dsc_init(&rect);
    rect.radius = 0;
    rect.bg_opa = LV_OPA_COVER;

    if (g_oled_vu_style == 0) {
        const uint8_t avg_lvl = static_cast<uint8_t>((vu_levels[0] + vu_levels[1]) / 2);
        oled_update_fft_bars(avg_lvl);
        constexpr size_t kBands = 16;
        const int32_t total_w = lv_area_get_width(&area) - 4;
        const int32_t total_h = lv_area_get_height(&area) - 2;
        const int32_t pitch_x = total_w / static_cast<int32_t>(kBands);
        const int32_t bar_w = std::max<int32_t>(4, pitch_x - 2);
        const int32_t bottom_y = area.y2 - 1;

        for (size_t b = 0; b < kBands; ++b) {
            const int32_t x1 = area.x1 + 2 + static_cast<int32_t>(b) * pitch_x;
            const int32_t bar_h = static_cast<int32_t>(g_fft_bars[b]) * total_h / 100;
            for (int32_t dy = 0; dy < bar_h; dy += 3) {
                const int32_t y2 = bottom_y - dy;
                const int32_t y1 = std::max(area.y1 + 1, y2 - 1);
                rect.bg_color = lv_color_white();
                const lv_area_t seg{x1, y1, x1 + bar_w - 1, y2};
                lv_draw_rect(layer, &rect, &seg);
            }
            if (g_fft_peaks[b] > 4) {
                const int32_t py = std::max(area.y1 + 1,
                    bottom_y - static_cast<int32_t>(g_fft_peaks[b]) * total_h / 100);
                rect.bg_color = lv_color_white();
                const lv_area_t pk{x1, py, x1 + bar_w - 1, py};
                lv_draw_rect(layer, &rect, &pk);
            }
        }
        return;
    }

    constexpr int32_t kLabelAreaW = 9;
    constexpr size_t kSegments = 32;
    const int32_t total_w = lv_area_get_width(&area) - kLabelAreaW - 3;
    const int32_t total_h = lv_area_get_height(&area) - 2;
    const int32_t row_gap = 2;
    const int32_t bar_h = std::clamp<int32_t>((total_h - row_gap) / 2, 3, 8);
    const int32_t pitch_x = std::max<int32_t>(3, total_w / static_cast<int32_t>(kSegments));
    const int32_t seg_w = (g_oled_vu_style == 2) ? pitch_x : std::max<int32_t>(2, pitch_x - 1);
    const int32_t y_offset = std::max<int32_t>(0, (total_h - 2 * bar_h - row_gap) / 2);

    for (size_t ch = 0; ch < 2; ++ch) {
        const int32_t y1 = area.y1 + 1 + y_offset + static_cast<int32_t>(ch) * (bar_h + row_gap);
        const int32_t y2 = y1 + bar_h - 1;
        const int32_t lx = area.x1 + 2;
        const int32_t ly = y1 + (bar_h - 7) / 2;
        rect.bg_color = lv_color_white();
        if (ch == 0) {
            const lv_area_t l1{lx, ly, lx, ly + 6};
            const lv_area_t l2{lx, ly + 6, lx + 3, ly + 6};
            lv_draw_rect(layer, &rect, &l1);
            lv_draw_rect(layer, &rect, &l2);
        } else {
            const lv_area_t r1{lx, ly, lx, ly + 6};
            const lv_area_t r2{lx + 1, ly, lx + 2, ly};
            const lv_area_t r3{lx + 3, ly + 1, lx + 3, ly + 2};
            const lv_area_t r4{lx + 1, ly + 3, lx + 2, ly + 3};
            const lv_area_t r5{lx + 2, ly + 4, lx + 2, ly + 4};
            const lv_area_t r6{lx + 3, ly + 5, lx + 3, ly + 6};
            lv_draw_rect(layer, &rect, &r1);
            lv_draw_rect(layer, &rect, &r2);
            lv_draw_rect(layer, &rect, &r3);
            lv_draw_rect(layer, &rect, &r4);
            lv_draw_rect(layer, &rect, &r5);
            lv_draw_rect(layer, &rect, &r6);
        }

        const uint8_t lvl = vu_levels[ch];
        const uint8_t pk = vu_peaks[ch];
        const size_t lit_count = static_cast<size_t>(lvl) * kSegments / 100U;

for (size_t s = 0; s < lit_count; ++s) {
const int32_t x1 = area.x1 + kLabelAreaW + static_cast<int32_t>(s) * pitch_x;
const lv_area_t seg_area{x1, y1, x1 + seg_w - 1, y2};
rect.bg_color = lv_color_white();
lv_draw_rect(layer, &rect, &seg_area);
}
if (pk > 2) {
const int32_t bar_end_x = area.x1 + kLabelAreaW + static_cast<int32_t>(kSegments) * pitch_x - 2;
const int32_t px = std::min(bar_end_x,
area.x1 + kLabelAreaW + static_cast<int32_t>(pk) * (bar_end_x - (area.x1 + kLabelAreaW)) / 100);
rect.bg_color = lv_color_white();
const lv_area_t peak_line{px, y1, px, y2};
lv_draw_rect(layer, &rect, &peak_line);
}
}
}
void build_oled_player_screen() {
lv_obj_t* screen = lv_screen_active();
bind_page(app::ui_contract::PageId::Player, screen);
themed_background(screen, ColorRole::Background);
lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
lv_obj_set_style_pad_all(screen, 0, 0);
lv_obj_set_layout(screen, LV_LAYOUT_NONE);
lv_obj_set_scrollable(screen, false);
player_sheet = lv_obj_create(screen);
lv_obj_remove_style_all(player_sheet);
lv_obj_set_size(player_sheet, 256, 64);
lv_obj_set_pos(player_sheet, 0, 0);
themed_background(player_sheet, ColorRole::Background);
lv_obj_set_style_bg_opa(player_sheet, LV_OPA_COVER, 0);
lv_obj_set_scrollable(player_sheet, false);
lv_anim_init(&metadata_scroll_animation);
lv_anim_set_delay(&metadata_scroll_animation, kMetadataScrollPauseMs);
lv_anim_set_repeat_count(&metadata_scroll_animation, LV_ANIM_REPEAT_INFINITE);
lv_anim_set_repeat_delay(&metadata_scroll_animation, kMetadataScrollPauseMs);
// --- 1. SOR: Invertalt [01] + Allomasnev + BT + WiFi + Ora ---
g_oled_ch_badge = lv_button_create(player_sheet);
lv_obj_remove_style_all(g_oled_ch_badge);
lv_obj_set_size(g_oled_ch_badge, 22, 14);
lv_obj_set_pos(g_oled_ch_badge, 1, 2);
lv_obj_set_style_bg_color(g_oled_ch_badge, lv_color_white(), 0);
lv_obj_set_style_bg_opa(g_oled_ch_badge, LV_OPA_COVER, 0);
lv_obj_set_style_radius(g_oled_ch_badge, 3, 0);
skin_adapter.bindAction(g_oled_ch_badge, app::ui_contract::ActionId::OpenPlaylist);
add_focus(player_focus_group, g_oled_ch_badge);
g_oled_ch_label = lv_label_create(g_oled_ch_badge);
lv_obj_remove_style_all(g_oled_ch_label);
lv_label_set_text(g_oled_ch_label, "--");
lv_obj_set_style_text_color(g_oled_ch_label, lv_color_black(), 0);
lv_obj_set_style_text_font(g_oled_ch_label, &fusionbeat_font_latin_12, 0);
lv_obj_center(g_oled_ch_label);
 title_label = lv_label_create(player_sheet);
    lv_obj_remove_style_all(title_label);
    lv_label_set_text(title_label, "");
    lv_obj_set_width(title_label, 146);
    lv_obj_set_height(title_label, LV_SIZE_CONTENT);
    lv_obj_set_pos(title_label, 26, 0);
    lv_obj_set_style_text_color(title_label, lv_color_white(), 0);
    lv_obj_set_style_text_opa(title_label, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(title_label, &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_letter_space(title_label, 0, 0);
    lv_obj_set_style_anim(title_label, &metadata_scroll_animation, 0);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    bind_value(app::ui_contract::ValueId::StationName, title_label);


lv_obj_t* bluetooth_button = make_icon_button(
player_sheet, LV_SYMBOL_BLUETOOTH, 14, 16,
app::ui_contract::ControlId::HeaderBluetooth,
app::ui_contract::ActionId::OpenBluetoothDetails, player_focus_group);
lv_obj_set_pos(bluetooth_button, 175, 2);
style_header_button(bluetooth_button);
bluetooth_icon_label = lv_obj_get_child(bluetooth_button, 0);
lv_obj_set_style_text_font(bluetooth_icon_label, &lv_font_montserrat_14, 0);
bind_value(app::ui_contract::ValueId::BluetoothIcon, bluetooth_icon_label);
  lv_obj_t* wifi_button = make_icon_button(
        player_sheet, "", 22, 14,
        app::ui_contract::ControlId::HeaderWifi,
        app::ui_contract::ActionId::OpenWifiDetails, player_focus_group);
    lv_obj_set_pos(wifi_button, 191, 1);
    style_header_button(wifi_button);
    wifi_signal_icon = lv_obj_get_child(wifi_button, 0);
    lv_obj_set_size(wifi_signal_icon, 20, 13);
lv_obj_add_event_cb(wifi_signal_icon, draw_wifi_signal, LV_EVENT_DRAW_MAIN_END, nullptr);
bind_value(app::ui_contract::ValueId::WifiIcon, wifi_signal_icon);
lv_obj_t* clock_button = make_icon_button(
player_sheet, "--:--", 40, 16,
app::ui_contract::ControlId::OpenWeather,
app::ui_contract::ActionId::OpenWeather, player_focus_group);
lv_obj_set_pos(clock_button, 215, 2);
style_header_button(clock_button);
clock_label = lv_obj_get_child(clock_button, 0);
lv_obj_set_size(clock_label, 40, 16);
lv_obj_set_style_text_font(clock_label, &fusionbeat_font_latin_14, 0);
lv_obj_set_style_text_align(clock_label, LV_TEXT_ALIGN_RIGHT, 0);
bind_value(app::ui_contract::ValueId::Clock, clock_label);
// --- 2. SOR: Eloado - Dal cime (bal oldalon 196 px szeles) ---
g_oled_title_box = lv_obj_create(player_sheet);
    lv_obj_remove_style_all(g_oled_title_box);
    lv_obj_set_size(g_oled_title_box, 196, 9);
    lv_obj_set_pos(g_oled_title_box, 2, 18);



metadata_label = make_translated_label(player_sheet, app::TextId::NoTrackInfo, ColorRole::Muted);
lv_obj_set_size(metadata_label, 1, 1);
lv_obj_set_hidden(metadata_label, true);
bind_value(app::ui_contract::ValueId::Artist, metadata_label);
// --- 3. SOR (y = 30..51, 22 px magas!): Nagy 16-savos FFT / Sztereo VU ---
vu_meter_panel = lv_obj_create(player_sheet);
lv_obj_remove_style_all(vu_meter_panel);
lv_obj_set_size(vu_meter_panel, 196, 22);
lv_obj_set_pos(vu_meter_panel, 2, 30);
lv_obj_set_clickable(vu_meter_panel, true);
lv_obj_add_event_cb(vu_meter_panel, oled_vu_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
lv_obj_add_event_cb(vu_meter_panel, [](lv_event_t* e) {
g_oled_vu_style = (g_oled_vu_style + 1) % 3;
lv_obj_invalidate(lv_event_get_target_obj(e));
}, LV_EVENT_CLICKED, nullptr);
lv_obj_add_event_cb(vu_meter_panel, [](lv_event_t* e) {
lv_obj_invalidate(lv_event_get_target_obj(e));
}, LV_EVENT_FOCUSED, nullptr);
lv_obj_add_event_cb(vu_meter_panel, [](lv_event_t* e) {
lv_obj_invalidate(lv_event_get_target_obj(e));
}, LV_EVENT_DEFOCUSED, nullptr);
add_focus(player_focus_group, vu_meter_panel);
// --- JOBB OLDAL: 5x7 pixeles tueles mini VOL (y=22) es BUF (y=35) ---
g_oled_vol_box = lv_obj_create(player_sheet);
lv_obj_remove_style_all(g_oled_vol_box);
lv_obj_set_size(g_oled_vol_box, 54, 9);
lv_obj_set_pos(g_oled_vol_box, 200, 22);
g_oled_buf_box = lv_obj_create(player_sheet);
lv_obj_remove_style_all(g_oled_buf_box);
lv_obj_set_size(g_oled_buf_box, 54, 9);
lv_obj_set_pos(g_oled_buf_box, 200, 35);
// --- 4. SOR (y = 54..63): 5x7 pixeles tueles MP3/kHz sor + keretes WEB ---
g_oled_fmt_box = lv_obj_create(player_sheet);
lv_obj_remove_style_all(g_oled_fmt_box);
lv_obj_set_size(g_oled_fmt_box, 218, 9);
lv_obj_set_pos(g_oled_fmt_box, 2, 54);
g_oled_src_box = lv_button_create(player_sheet);
lv_obj_remove_style_all(g_oled_src_box);
lv_obj_set_size(g_oled_src_box, 30, 11);
lv_obj_set_pos(g_oled_src_box, 224, 53);
lv_obj_set_style_border_color(g_oled_src_box, lv_color_white(), 0);
lv_obj_set_style_border_width(g_oled_src_box, 1, 0);
lv_obj_set_style_border_opa(g_oled_src_box, LV_OPA_COVER, 0);
lv_obj_set_style_radius(g_oled_src_box, 2, 0);
skin_adapter.bindAction(g_oled_src_box, app::ui_contract::ActionId::OpenSourcePicker);
add_focus(player_focus_group, g_oled_src_box);
// --- Hidden contract-required bindings (nullptr focus group) ---
lv_obj_t* hidden_pool = lv_obj_create(player_sheet);
lv_obj_remove_style_all(hidden_pool);
lv_obj_set_size(hidden_pool, 1, 1);
lv_obj_set_hidden(hidden_pool, true);
station_label = make_label(hidden_pool, "VOL 90%", ColorRole::Muted);
buffer_label = make_label(hidden_pool, "BUF --%", ColorRole::Muted);
audio_info_label = make_label(hidden_pool, "--", ColorRole::Text);
bind_value(app::ui_contract::ValueId::AudioInfo, audio_info_label);
g_oled_src_badge_label = make_label(hidden_pool, "WEB", ColorRole::Text);
lv_obj_add_event_cb(g_oled_vol_box, oled_mini_label_draw_cb, LV_EVENT_DRAW_MAIN, station_label);
lv_obj_add_event_cb(g_oled_buf_box, oled_mini_label_draw_cb, LV_EVENT_DRAW_MAIN, buffer_label);
lv_obj_add_event_cb(g_oled_fmt_box, oled_mini_label_draw_cb, LV_EVENT_DRAW_MAIN, audio_info_label);
lv_obj_add_event_cb(g_oled_src_box, oled_mini_label_draw_cb, LV_EVENT_DRAW_MAIN, g_oled_src_badge_label);
 track_title_label = make_label(hidden_pool, "", ColorRole::Text);
    bind_value(app::ui_contract::ValueId::Title, track_title_label);
    lv_obj_add_event_cb(g_oled_title_box, oled_mini_label_draw_cb, LV_EVENT_DRAW_MAIN, track_title_label);
    oled_title_scroll = {};
    oled_format_scroll = {};
    auto* scroll_timer = lv_timer_create([](lv_timer_t*) {
        const uint32_t now = lv_tick_get();
        oled_title_scroll.update(g_oled_title_box, now);
        oled_format_scroll.update(g_oled_fmt_box, now);
    }, 35, nullptr);
    if (scroll_timer) {
        lv_obj_add_event_cb(player_sheet, [](lv_event_t* e) {
            lv_timer_delete(static_cast<lv_timer_t*>(lv_event_get_user_data(e)));
        }, LV_EVENT_DELETE, scroll_timer);
    }


settings_button = vu_meter_panel;
lv_obj_t* hidden_settings = make_icon_button(hidden_pool, LV_SYMBOL_SETTINGS, 10, 10,
app::ui_contract::ControlId::OpenSettings, app::ui_contract::ActionId::OpenSettings, nullptr);
(void)hidden_settings;
battery_button = lv_button_create(hidden_pool);
battery_source_label = make_label(battery_button, "", ColorRole::Accent);
battery_icon_label = make_label(battery_button, "", ColorRole::OnPrimary);
battery_percent_label = make_label(battery_button, "", ColorRole::OnPrimary);
bind_control(app::ui_contract::ControlId::HeaderBattery, battery_button);
bind_value(app::ui_contract::ValueId::BatteryIcon, battery_icon_label);
bind_value(app::ui_contract::ValueId::BatteryPercent, battery_percent_label);
lv_obj_t* artwork = lv_obj_create(hidden_pool);
bind_control(app::ui_contract::ControlId::Artwork, artwork);
bind_value(app::ui_contract::ValueId::Artwork, artwork);
artwork_image = lv_image_create(hidden_pool);
waveform_line = lv_obj_create(hidden_pool);
bind_value(app::ui_contract::ValueId::PlaybackActivity, waveform_line);
lv_obj_t* source_name = make_translated_label(hidden_pool, app::TextId::RadioSource, ColorRole::Muted);
bind_value(app::ui_contract::ValueId::SourceName, source_name);
lv_obj_t* output_name = make_translated_label(hidden_pool, output_text(shown_audio_output), ColorRole::Muted);
bind_value(app::ui_contract::ValueId::OutputName, output_name);
favorite_button = make_icon_button(hidden_pool, ui::icon::star_outline, 10, 10,
app::ui_contract::ControlId::AddFavorite, app::ui_contract::ActionId::ToggleFavorite, nullptr);
favorite_icon_label = lv_obj_get_child(favorite_button, 0);
bind_value(app::ui_contract::ValueId::FavoriteState, favorite_button);
state_label = make_translated_label(hidden_pool, app::TextId::Stopped, ColorRole::Positive);
bind_value(app::ui_contract::ValueId::PlaybackState, state_label);
mute_button = make_icon_button(hidden_pool, LV_SYMBOL_VOLUME_MID, 10, 10,
app::ui_contract::ControlId::Mute, app::ui_contract::ActionId::ToggleMute, nullptr, true);
mute_label = lv_obj_get_child(mute_button, 0);
volume_slider = lv_slider_create(hidden_pool);
bind_control(app::ui_contract::ControlId::Volume, volume_slider);
bind_value(app::ui_contract::ValueId::VolumeLevel, volume_slider);
telemetry_row = lv_obj_create(hidden_pool);
buffer_bar = lv_bar_create(hidden_pool);
bind_value(app::ui_contract::ValueId::BufferLevel, buffer_bar);
progress_row = lv_obj_create(hidden_pool);
progress_slider = lv_slider_create(hidden_pool);
progress_label = make_label(hidden_pool, "", ColorRole::Muted);
bind_control(app::ui_contract::ControlId::Timeline, progress_slider);
bind_value(app::ui_contract::ValueId::PlaybackPosition, progress_slider);
make_icon_button(hidden_pool, LV_SYMBOL_AUDIO, 10, 10,
app::ui_contract::ControlId::SourcePicker, app::ui_contract::ActionId::OpenSourcePicker, nullptr);
shuffle_button = make_icon_button(hidden_pool, LV_SYMBOL_SHUFFLE, 10, 10,
app::ui_contract::ControlId::Shuffle, app::ui_contract::ActionId::ToggleShuffle, nullptr, false);
bind_value(app::ui_contract::ValueId::ShuffleState, shuffle_button);
make_icon_button(hidden_pool, LV_SYMBOL_PREV, 10, 10,
app::ui_contract::ControlId::Previous, app::ui_contract::ActionId::Previous, nullptr);
lv_obj_t* play_btn = make_icon_button(hidden_pool, LV_SYMBOL_PLAY, 10, 10,
app::ui_contract::ControlId::PlayPause, app::ui_contract::ActionId::TogglePlayPause, nullptr);
play_label = lv_obj_get_child(play_btn, 0);
make_icon_button(hidden_pool, LV_SYMBOL_NEXT, 10, 10,
app::ui_contract::ControlId::Next, app::ui_contract::ActionId::Next, nullptr);
repeat_button = make_icon_button(hidden_pool, LV_SYMBOL_LOOP, 10, 10,
app::ui_contract::ControlId::Repeat, app::ui_contract::ActionId::CycleRepeat, nullptr, false);
repeat_label = lv_obj_get_child(repeat_button, 0);
bind_value(app::ui_contract::ValueId::RepeatState, repeat_button);
make_icon_button(hidden_pool, LV_SYMBOL_VOLUME_MAX, 10, 10,
app::ui_contract::ControlId::OutputPicker, app::ui_contract::ActionId::OpenOutputPicker, nullptr);
}
void build_oled_boot_screen() {
boot_overlay = lv_obj_create(lv_layer_top());
lv_obj_remove_style_all(boot_overlay);
lv_obj_set_size(boot_overlay, 256, 64);
lv_obj_set_pos(boot_overlay, 0, 0);
lv_obj_set_style_bg_color(boot_overlay, lv_color_black(), 0);
lv_obj_set_style_bg_opa(boot_overlay, LV_OPA_COVER, 0);
lv_obj_set_scrollable(boot_overlay, false);
lv_obj_t* brand = lv_label_create(boot_overlay);
lv_obj_remove_style_all(brand);
lv_label_set_text(brand, "FusionBeat");
lv_obj_set_style_text_color(brand, lv_color_white(), 0);
lv_obj_set_style_text_font(brand, &fusionbeat_font_latin_24, 0);
lv_obj_align(brand, LV_ALIGN_TOP_MID, 0, 10);
boot_status_label = make_translated_label(
boot_overlay, app::TextId::WifiSearchingSaved, ColorRole::Muted);
lv_obj_set_size(boot_status_label, 248, 18);
lv_obj_align(boot_status_label, LV_ALIGN_BOTTOM_MID, 0, -8);
lv_obj_set_style_text_font(boot_status_label, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_align(boot_status_label, LV_TEXT_ALIGN_CENTER, 0);
}
void build_oled_screensaver() {
screensaver_overlay = lv_obj_create(lv_layer_top());
lv_obj_remove_style_all(screensaver_overlay);
lv_obj_set_size(screensaver_overlay, 256, 64);
lv_obj_set_pos(screensaver_overlay, 0, 0);
lv_obj_set_style_bg_color(screensaver_overlay, screensaver_background_color(), 0);
lv_obj_set_style_bg_opa(screensaver_overlay, LV_OPA_COVER, 0);
lv_obj_set_scrollable(screensaver_overlay, false);
screensaver_safe_area = lv_obj_create(screensaver_overlay);
lv_obj_remove_style_all(screensaver_safe_area);
lv_obj_set_pos(screensaver_safe_area, 4, 4);
lv_obj_set_size(screensaver_safe_area, 248, 56);
lv_obj_set_scrollable(screensaver_safe_area, false);
screensaver_clock_group = lv_obj_create(screensaver_safe_area);
lv_obj_remove_style_all(screensaver_clock_group);
lv_obj_set_size(screensaver_clock_group, 220, 44);
lv_obj_set_flex_flow(screensaver_clock_group, LV_FLEX_FLOW_ROW);
lv_obj_set_flex_align(screensaver_clock_group, LV_FLEX_ALIGN_CENTER,
LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER);
lv_obj_set_style_pad_column(screensaver_clock_group, 4, 0);
lv_obj_set_scrollable(screensaver_clock_group, false);
screensaver_clock = lv_label_create(screensaver_clock_group);
lv_obj_remove_style_all(screensaver_clock);
lv_label_set_text(screensaver_clock, "00:00");
lv_obj_set_style_text_color(screensaver_clock, screensaver_foreground_color(), 0);
lv_obj_set_style_text_font(screensaver_clock, &fusionbeat_font_latin_28, 0);
lv_obj_set_size(screensaver_clock, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
screensaver_period = lv_label_create(screensaver_clock_group);
lv_obj_remove_style_all(screensaver_period);
lv_label_set_text(screensaver_period, "PM");
lv_obj_set_style_text_color(screensaver_period, screensaver_foreground_color(), 0);
lv_obj_set_style_text_font(screensaver_period, &fusionbeat_font_latin_14, 0);
lv_obj_set_size(screensaver_period, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
lv_obj_set_hidden(screensaver_period, true);
lv_obj_center(screensaver_clock_group);
enforce_screensaver_palette();
lv_obj_set_hidden(screensaver_overlay, true);
}
void build_oled_playlist_screen() {
using app::ui_contract::PageId;
lv_obj_t* root = lv_obj_create(lv_screen_active());
lv_obj_set_size(root, 256, 64);
lv_obj_set_pos(root, 0, 0);
themed_background(root, ColorRole::Background);
lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
lv_obj_set_style_border_width(root, 0, 0);
lv_obj_set_style_pad_all(root, 1, 0);
lv_obj_set_scrollable(root, false);
lv_obj_set_hidden(root, true);
bind_page(PageId::Playlist, root);
lv_obj_move_to_index(root, 0);
lv_group_t* group = page_focus_groups[app::ui_contract::index(PageId::Playlist)];
lv_obj_t* header = lv_obj_create(root);
lv_obj_remove_style_all(header);
lv_obj_set_size(header, 254, 16);
lv_obj_set_pos(header, 0, 0);
lv_obj_set_scrollable(header, false);
lv_obj_t* back_btn = make_icon_button(
header, LV_SYMBOL_LEFT, 18, 16,
app::ui_contract::ControlId::Back,
app::ui_contract::ActionId::Back, group);
lv_obj_set_pos(back_btn, 0, 0);
style_header_button(back_btn);
playlist_all_tab = lv_button_create(header);
lv_obj_set_size(playlist_all_tab, 90, 15);
lv_obj_set_pos(playlist_all_tab, 20, 0);
themed_background(playlist_all_tab, ColorRole::Primary);
themed_background(playlist_all_tab, ColorRole::Active, LV_STATE_CHECKED);
lv_obj_set_style_radius(playlist_all_tab, 3, 0);
lv_obj_set_style_pad_all(playlist_all_tab, 0, 0);
skin_adapter.bindAction(playlist_all_tab, app::ui_contract::ActionId::OpenPlaylist);
playlist_all_tab_label = make_translated_label(playlist_all_tab, app::TextId::PlaylistTab, ColorRole::OnPrimary);
lv_obj_set_style_text_font(playlist_all_tab_label, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_letter_space(playlist_all_tab_label, 0, 0);
lv_obj_center(playlist_all_tab_label);
bind_control(app::ui_contract::ControlId::OpenPlaylist, playlist_all_tab);
add_focus(group, playlist_all_tab);
playlist_favorites_tab = lv_button_create(header);
lv_obj_set_size(playlist_favorites_tab, 90, 15);
lv_obj_set_pos(playlist_favorites_tab, 114, 0);
themed_background(playlist_favorites_tab, ColorRole::Primary);
themed_background(playlist_favorites_tab, ColorRole::Active, LV_STATE_CHECKED);
lv_obj_set_style_radius(playlist_favorites_tab, 3, 0);
lv_obj_set_style_pad_all(playlist_favorites_tab, 0, 0);
skin_adapter.bindAction(playlist_favorites_tab, app::ui_contract::ActionId::OpenFavorites);
playlist_favorites_tab_label = make_translated_label(playlist_favorites_tab, app::TextId::FavoritesTab, ColorRole::OnPrimary);
lv_obj_set_style_text_font(playlist_favorites_tab_label, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_letter_space(playlist_favorites_tab_label, 0, 0);
lv_obj_center(playlist_favorites_tab_label);
bind_control(app::ui_contract::ControlId::OpenFavorites, playlist_favorites_tab);
add_focus(group, playlist_favorites_tab);
lv_obj_t* page_clock = make_label(header, "--:--", ColorRole::Text);
lv_obj_set_size(page_clock, 46, 15);
lv_obj_set_pos(page_clock, 207, 1);
lv_obj_set_style_text_font(page_clock, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_letter_space(page_clock, 0, 0);
lv_obj_set_style_text_align(page_clock, LV_TEXT_ALIGN_RIGHT, 0);
bind_value(app::ui_contract::ValueId::Clock, page_clock);
playlist_status_label = make_translated_label(root, app::TextId::PlaylistLoading, ColorRole::Muted);
lv_obj_set_size(playlist_status_label, 252, 16);
lv_obj_set_pos(playlist_status_label, 1, 24);
lv_obj_set_style_text_font(playlist_status_label, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_align(playlist_status_label, LV_TEXT_ALIGN_CENTER, 0);
playlist_list = lv_obj_create(root);
lv_obj_set_size(playlist_list, 254, 46);
lv_obj_set_pos(playlist_list, 0, 17);
lv_obj_set_style_bg_opa(playlist_list, LV_OPA_TRANSP, 0);
lv_obj_set_style_border_width(playlist_list, 0, 0);
lv_obj_set_style_pad_all(playlist_list, 0, 0);
lv_obj_set_scroll_dir(playlist_list, LV_DIR_VER);
lv_obj_set_scrollbar_mode(playlist_list, LV_SCROLLBAR_MODE_ACTIVE);
lv_obj_add_event_cb(playlist_list, playlist_scroll_cb, LV_EVENT_SCROLL, nullptr);
lv_obj_add_event_cb(playlist_list, playlist_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
lv_obj_add_event_cb(playlist_list, playlist_click_cb, LV_EVENT_CLICKED, nullptr);
lv_obj_set_clickable(playlist_list, true);
lv_obj_set_scroll_on_focus(playlist_list, false);
playlist_scroll_spacer = lv_obj_create(playlist_list);
lv_obj_remove_style_all(playlist_scroll_spacer);
lv_obj_set_size(playlist_scroll_spacer, 254, 1);
lv_obj_set_clickable(playlist_scroll_spacer, false);
playlist_favorites_placeholder = make_translated_label(root, app::TextId::FavoritesSkeleton, ColorRole::Muted);
lv_obj_set_size(playlist_favorites_placeholder, 250, 32);
lv_obj_set_pos(playlist_favorites_placeholder, 2, 22);
lv_obj_set_style_text_font(playlist_favorites_placeholder, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_align(playlist_favorites_placeholder, LV_TEXT_ALIGN_CENTER, 0);
lv_obj_set_hidden(playlist_favorites_placeholder, true);
select_playlist_tab(false);
}
void build_oled_weather_screen() {
using app::ui_contract::PageId;
lv_obj_t* root = lv_obj_create(lv_layer_top());
lv_obj_set_size(root, 256, 64);
lv_obj_set_pos(root, 0, 0);
themed_background(root, ColorRole::Background);
lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
lv_obj_set_style_border_width(root, 0, 0);
lv_obj_set_style_pad_all(root, 2, 0);
lv_obj_set_scrollable(root, false);
lv_obj_set_hidden(root, true);
bind_page(PageId::Weather, root);
lv_group_t* group = page_focus_groups[app::ui_contract::index(PageId::Weather)];
weather_status_label = make_translated_label(root, app::TextId::WeatherConfigure, ColorRole::Muted);
lv_obj_set_size(weather_status_label, 250, 36);
lv_obj_set_pos(weather_status_label, 1, 16);
lv_obj_set_style_text_font(weather_status_label, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_align(weather_status_label, LV_TEXT_ALIGN_CENTER, 0);
bind_value(app::ui_contract::ValueId::WeatherStatus, weather_status_label);
weather_data_container = lv_obj_create(root);
lv_obj_remove_style_all(weather_data_container);
lv_obj_set_size(weather_data_container, 252, 60);
lv_obj_set_pos(weather_data_container, 0, 0);
lv_obj_set_scrollable(weather_data_container, false);
lv_obj_t* back_btn = make_icon_button(
weather_data_container, LV_SYMBOL_LEFT, 20, 16,
app::ui_contract::ControlId::Back,
app::ui_contract::ActionId::Back, group);
lv_obj_set_pos(back_btn, 0, 0);
style_header_button(back_btn);
weather_location_label = lv_label_create(weather_data_container);
lv_obj_remove_style_all(weather_location_label);
lv_label_set_text(weather_location_label, "--");
lv_obj_set_width(weather_location_label, 148);
lv_obj_set_height(weather_location_label, LV_SIZE_CONTENT);
lv_obj_set_pos(weather_location_label, 22, 0);
lv_obj_set_style_text_color(weather_location_label, lv_color_white(), 0);
lv_obj_set_style_text_font(weather_location_label, &fusionbeat_font_latin_14, 0);
lv_obj_set_style_anim(weather_location_label, &metadata_scroll_animation, 0);
lv_label_set_long_mode(weather_location_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
bind_value(app::ui_contract::ValueId::WeatherLocation, weather_location_label);

weather_updated_label = make_label(weather_data_container, "--", ColorRole::Muted);
lv_obj_set_size(weather_updated_label, 58, 15);
lv_obj_set_pos(weather_updated_label, 172, 1);
lv_obj_set_style_text_font(weather_updated_label, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_align(weather_updated_label, LV_TEXT_ALIGN_RIGHT, 0);
lv_obj_t* refresh = make_icon_button(
weather_data_container, LV_SYMBOL_REFRESH, 20, 16,
app::ui_contract::ControlId::RefreshWeather,
app::ui_contract::ActionId::RefreshWeather, group);
lv_obj_set_pos(refresh, 232, 0);
style_header_button(refresh);
weather_current_temperature_label = make_label(weather_data_container, "--.- C", ColorRole::Text);
lv_obj_set_size(weather_current_temperature_label, 72, 18);
lv_obj_set_pos(weather_current_temperature_label, 2, 19);
lv_obj_set_style_text_font(weather_current_temperature_label, &fusionbeat_font_latin_16, 0);
bind_value(app::ui_contract::ValueId::WeatherCurrentTemperature, weather_current_temperature_label);
weather_current_condition_label = make_translated_label(
weather_data_container, app::TextId::WeatherConditionUnknown, ColorRole::Text);
lv_obj_set_size(weather_current_condition_label, 174, 16);
lv_obj_set_pos(weather_current_condition_label, 76, 20);
lv_obj_set_style_text_font(weather_current_condition_label, &fusionbeat_font_latin_12, 0);
lv_label_set_long_mode(weather_current_condition_label, LV_LABEL_LONG_DOT);
bind_value(app::ui_contract::ValueId::WeatherCurrentCondition, weather_current_condition_label);
weather_current_date_label = make_label(weather_data_container, "--", ColorRole::Muted);
lv_obj_set_size(weather_current_date_label, 250, 15);
lv_obj_set_pos(weather_current_date_label, 2, 42);
lv_obj_set_style_text_font(weather_current_date_label, &fusionbeat_font_latin_12, 0);
lv_anim_init(&weather_date_scroll_animation);
lv_anim_set_delay(&weather_date_scroll_animation, kMetadataScrollPauseMs);
lv_anim_set_repeat_count(&weather_date_scroll_animation, LV_ANIM_REPEAT_INFINITE);
lv_anim_set_repeat_delay(&weather_date_scroll_animation, kMetadataScrollPauseMs);
lv_obj_set_style_anim(weather_current_date_label, &weather_date_scroll_animation, 0);
lv_label_set_long_mode(weather_current_date_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
bind_value(app::ui_contract::ValueId::WeatherCurrentDate, weather_current_date_label);
lv_obj_t* hidden_w = lv_obj_create(root);
lv_obj_remove_style_all(hidden_w);
lv_obj_set_size(hidden_w, 1, 1);
lv_obj_set_hidden(hidden_w, true);
weather_current_icon_label = lv_image_create(hidden_w);
bind_value(app::ui_contract::ValueId::WeatherCurrentIcon, weather_current_icon_label);
weather_current_feels_label = make_label(hidden_w, "--", ColorRole::Muted);
bind_value(app::ui_contract::ValueId::WeatherCurrentFeelsLike, weather_current_feels_label);
weather_current_humidity_label = make_label(hidden_w, "--", ColorRole::Muted);
bind_value(app::ui_contract::ValueId::WeatherCurrentHumidity, weather_current_humidity_label);
weather_current_wind_label = make_label(hidden_w, "--", ColorRole::Muted);
bind_value(app::ui_contract::ValueId::WeatherCurrentWind, weather_current_wind_label);
weather_current_pressure_label = make_label(hidden_w, "--", ColorRole::Muted);
bind_value(app::ui_contract::ValueId::WeatherCurrentPressure, weather_current_pressure_label);
for (size_t i = 0; i < 4; ++i) {
weather_forecast_date_labels[i] = make_label(hidden_w, "--", ColorRole::Accent);
bind_value(app::ui_contract::ValueId::WeatherForecastDate, weather_forecast_date_labels[i]);
weather_forecast_icon_labels[i] = lv_image_create(hidden_w);
bind_value(app::ui_contract::ValueId::WeatherForecastIcon, weather_forecast_icon_labels[i]);
weather_forecast_temperature_labels[i] = make_label(hidden_w, "--", ColorRole::Text);
bind_value(app::ui_contract::ValueId::WeatherForecastTemperature, weather_forecast_temperature_labels[i]);
weather_forecast_humidity_labels[i] = make_label(hidden_w, "--", ColorRole::Muted);
bind_value(app::ui_contract::ValueId::WeatherForecastHumidity, weather_forecast_humidity_labels[i]);
}
lv_obj_set_hidden(weather_data_container, true);
render_weather();
}
void build_oled_settings_screen() {
settings_overlay = lv_obj_create(lv_layer_top());
lv_obj_set_size(settings_overlay, 256, 64);
lv_obj_set_pos(settings_overlay, 0, 0);
themed_background(settings_overlay, ColorRole::Background);
lv_obj_set_style_bg_opa(settings_overlay, LV_OPA_COVER, 0);
lv_obj_set_style_border_width(settings_overlay, 0, 0);
lv_obj_set_style_pad_all(settings_overlay, 1, 0);
lv_obj_set_scrollable(settings_overlay, false);
lv_obj_set_hidden(settings_overlay, true);
bind_page(app::ui_contract::PageId::Settings, settings_overlay);
lv_obj_t* header = lv_obj_create(settings_overlay);
lv_obj_remove_style_all(header);
lv_obj_set_size(header, 254, 16);
lv_obj_set_pos(header, 0, 0);
lv_obj_set_scrollable(header, false);
lv_obj_t* back_btn = make_icon_button(
header, LV_SYMBOL_LEFT, 22, 16,
app::ui_contract::ControlId::Back,
app::ui_contract::ActionId::Back, settings_focus_group);
lv_obj_set_pos(back_btn, 0, 0);
style_header_button(back_btn);
lv_obj_t* heading = make_translated_label(header, app::TextId::SettingsHeader, ColorRole::Accent);
lv_obj_set_size(heading, 176, 16);
lv_obj_set_pos(heading, 24, 0);
lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, 0);
lv_obj_t* page_clock = make_label(header, "--:--", ColorRole::Text);
lv_obj_set_size(page_clock, 48, 16);
lv_obj_set_pos(page_clock, 204, 0);
lv_obj_set_style_text_font(page_clock, &fusionbeat_font_latin_12, 0);
lv_obj_set_style_text_align(page_clock, LV_TEXT_ALIGN_RIGHT, 0);
bind_value(app::ui_contract::ValueId::Clock, page_clock);
lv_obj_t* list = lv_obj_create(settings_overlay);
lv_obj_set_size(list, 254, 46);
lv_obj_set_pos(list, 0, 17);
themed_background(list, ColorRole::Surface);
lv_obj_set_style_border_width(list, 0, 0);
lv_obj_set_style_pad_all(list, 1, 0);
lv_obj_set_style_pad_row(list, 2, 0);
lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
lv_obj_set_scroll_dir(list, LV_DIR_VER);
struct OledMenuItem {
app::TextId title;
SettingsMenuId menu;
};
using app::TextId;
constexpr OledMenuItem items[] = {
{TextId::TileDisplay, SettingsMenuId::Display},
{TextId::AlarmSettingsLabel, SettingsMenuId::Alarm},
{TextId::TileEqualizer, SettingsMenuId::Equalizer},
{TextId::BluetoothSourceLabel, SettingsMenuId::Bluetooth},
{TextId::DlnaSettingsLabel, SettingsMenuId::Dlna},
{TextId::TileLedStrip, SettingsMenuId::LedStrip},
{TextId::LanguageLabel, SettingsMenuId::Language},
{TextId::NetworkSettingsLabel, SettingsMenuId::Network},
{TextId::ClockTimeZoneLabel, SettingsMenuId::Clock},
{TextId::WeatherSettingsLabel, SettingsMenuId::Weather},
{TextId::TileOther, SettingsMenuId::Future},
{TextId::DiagnosticsLabel, SettingsMenuId::Diagnostics},
};
    lv_obj_set_style_bg_color(list, lv_color_black(), 0);
    for (const auto& item : items) {
        lv_obj_t* btn = lv_button_create(list);
        lv_obj_set_size(btn, 246, 18);
        lv_obj_set_style_bg_color(btn, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(btn, lv_color_make(70, 70, 70), 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_radius(btn, 2, 0);
        lv_obj_set_style_pad_all(btn, 1, 0);
        lv_obj_t* lbl = make_translated_label(btn, item.title, ColorRole::Text);
        lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
        lv_obj_set_style_text_font(lbl, &fusionbeat_font_latin_12, 0);
        lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 4, 0);
        void* menu_id = reinterpret_cast<void*>(static_cast<uintptr_t>(item.menu));
        lv_obj_add_event_cb(btn, settings_tile_cb, LV_EVENT_CLICKED, menu_id);
        if (item.menu == SettingsMenuId::Equalizer) {
            bind_control(app::ui_contract::ControlId::OpenEqualizer, btn);
        }
        add_focus(settings_focus_group, btn);
        lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_FOCUS_KEY);
        lv_obj_set_style_text_color(lbl, lv_color_black(), LV_STATE_USER_1);
    }

settings_status_label = make_translated_label(settings_overlay, TextId::SettingsSaveFailed, ColorRole::Text);
lv_obj_set_hidden(settings_status_label, true);
}
void build_oled_source_picker() {
using app::ui_contract::ActionId;
using app::ui_contract::MediaSource;
using app::ui_contract::OverlayId;
lv_group_t* group = overlay_focus_groups[app::ui_contract::index(OverlayId::SourcePicker)];
lv_obj_t* root = lv_obj_create(lv_layer_top());
lv_obj_set_size(root, 256, 64);
lv_obj_set_pos(root, 0, 0);
themed_background(root, ColorRole::Background);
lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
lv_obj_set_style_border_width(root, 0, 0);
lv_obj_set_style_pad_all(root, 1, 0);
lv_obj_set_scrollable(root, false);
lv_obj_set_hidden(root, true);
bind_overlay(OverlayId::SourcePicker, root);
lv_obj_t* header = lv_obj_create(root);
lv_obj_remove_style_all(header);
lv_obj_set_size(header, 254, 16);
lv_obj_set_pos(header, 0, 0);
lv_obj_set_scrollable(header, false);
lv_obj_t* close = make_icon_button(header, LV_SYMBOL_CLOSE, 22, 16,
app::ui_contract::ControlId::Back, ActionId::CloseOverlay, group);
lv_obj_set_pos(close, 0, 0);
style_header_button(close);
lv_obj_t* heading = make_translated_label(header, app::TextId::SourcePickerHeader, ColorRole::Accent);
lv_obj_set_size(heading, 224, 16);
lv_obj_set_pos(heading, 26, 0);
lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
lv_obj_t* list = lv_obj_create(root);
lv_obj_set_size(list, 254, 46);
lv_obj_set_pos(list, 0, 17);
themed_background(list, ColorRole::Surface);
lv_obj_set_style_border_width(list, 0, 0);
lv_obj_set_style_pad_all(list, 1, 0);
lv_obj_set_style_pad_row(list, 2, 0);
lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
lv_obj_set_scroll_dir(list, LV_DIR_VER);
struct SrcOpt { MediaSource src; ActionId act; bool en; };
const SrcOpt opts[] = {
{MediaSource::Web, ActionId::SelectSourceWeb, true},
{MediaSource::Sd, ActionId::SelectSourceSd, ui_capabilities.sd},
{MediaSource::Dlna, ActionId::SelectSourceDlna, ui_capabilities.dlna},
{MediaSource::Bluetooth, ActionId::SelectSourceBluetooth, ui_capabilities.bluetooth},
};
lv_obj_set_style_bg_color(list, lv_color_black(), 0);
for (const auto& o : opts) {
lv_obj_t* btn = lv_button_create(list);
lv_obj_set_size(btn, 246, 18);
lv_obj_set_style_bg_color(btn, lv_color_black(), 0);
lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
lv_obj_set_style_border_color(btn, lv_color_make(70, 70, 70), 0);
lv_obj_set_style_border_width(btn, 1, 0);
lv_obj_set_style_radius(btn, 2, 0);
lv_obj_set_style_pad_all(btn, 1, 0);
skin_adapter.bindAction(btn, o.act);
lv_obj_t* lbl = make_translated_label(btn, source_text(o.src), ColorRole::Text);
lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
lv_obj_set_style_text_font(lbl, &fusionbeat_font_latin_12, 0);
lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 4, 0);
if (!o.en) {
lv_obj_add_state(btn, LV_STATE_DISABLED);
lv_obj_set_style_text_opa(lbl, LV_OPA_40, 0);
}
source_option_buttons[static_cast<size_t>(o.src)] = btn;
add_focus(group, btn);
lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_FOCUS_KEY);
lv_obj_set_style_text_color(lbl, lv_color_black(), LV_STATE_USER_1);
}



lv_obj_add_state(source_option_buttons[static_cast<size_t>(shown_media_source)], LV_STATE_CHECKED);
}
void build_oled_output_picker() {
using app::ui_contract::ActionId;
using app::ui_contract::AudioOutput;
using app::ui_contract::OverlayId;
lv_group_t* group = overlay_focus_groups[app::ui_contract::index(OverlayId::OutputPicker)];
lv_obj_t* root = lv_obj_create(lv_layer_top());
lv_obj_set_size(root, 256, 64);
lv_obj_set_pos(root, 0, 0);
themed_background(root, ColorRole::Background);
lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
lv_obj_set_style_border_width(root, 0, 0);
lv_obj_set_style_pad_all(root, 1, 0);
lv_obj_set_scrollable(root, false);
lv_obj_set_hidden(root, true);
bind_overlay(OverlayId::OutputPicker, root);
lv_obj_t* header = lv_obj_create(root);
lv_obj_remove_style_all(header);
lv_obj_set_size(header, 254, 16);
lv_obj_set_pos(header, 0, 0);
lv_obj_set_scrollable(header, false);
lv_obj_t* close = make_icon_button(header, LV_SYMBOL_CLOSE, 22, 16,
app::ui_contract::ControlId::Back, ActionId::CloseOverlay, group);
lv_obj_set_pos(close, 0, 0);
style_header_button(close);
lv_obj_t* heading = make_translated_label(header, app::TextId::OutputPickerHeader, ColorRole::Accent);
lv_obj_set_size(heading, 224, 16);
lv_obj_set_pos(heading, 26, 0);
lv_obj_set_style_text_font(heading, &fusionbeat_font_latin_12, 0);
lv_obj_t* list = lv_obj_create(root);
lv_obj_set_size(list, 254, 46);
lv_obj_set_pos(list, 0, 17);
themed_background(list, ColorRole::Surface);
lv_obj_set_style_border_width(list, 0, 0);
lv_obj_set_style_pad_all(list, 1, 0);
lv_obj_set_style_pad_row(list, 2, 0);
lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
lv_obj_set_scroll_dir(list, LV_DIR_VER);
struct OutOpt { AudioOutput out; app::TextId txt; ActionId act; };
const OutOpt opts[] = {
{AudioOutput::DacAndBluetooth, app::TextId::OutputDacAndBluetooth, ActionId::SelectOutputDacAndBluetooth},
{AudioOutput::DacOnly, app::TextId::OutputDacOnly, ActionId::SelectOutputDacOnly},
{AudioOutput::BluetoothOnly, app::TextId::OutputBluetoothOnly, ActionId::SelectOutputBluetoothOnly},
};
lv_obj_set_style_bg_color(list, lv_color_black(), 0);
for (const auto& o : opts) {
lv_obj_t* btn = lv_button_create(list);
lv_obj_set_size(btn, 246, 18);
lv_obj_set_style_bg_color(btn, lv_color_black(), 0);
lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
lv_obj_set_style_border_color(btn, lv_color_make(70, 70, 70), 0);
lv_obj_set_style_border_width(btn, 1, 0);
lv_obj_set_style_radius(btn, 2, 0);
lv_obj_set_style_pad_all(btn, 1, 0);
skin_adapter.bindAction(btn, o.act);
lv_obj_t* lbl = make_translated_label(btn, o.txt, ColorRole::Text);
lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
lv_obj_set_style_text_font(lbl, &fusionbeat_font_latin_12, 0);
lv_obj_align(lbl, LV_ALIGN_LEFT_MID, 4, 0);
if (!ui_capabilities.bluetooth && o.out != AudioOutput::DacOnly) {
lv_obj_add_state(btn, LV_STATE_DISABLED);
lv_obj_set_style_text_opa(lbl, LV_OPA_40, 0);
}
output_option_buttons[static_cast<size_t>(o.out)] = btn;
add_focus(group, btn);
lv_obj_set_style_bg_color(btn, lv_color_white(), LV_STATE_FOCUS_KEY);
lv_obj_set_style_text_color(lbl, lv_color_black(), LV_STATE_USER_1);
}



render_audio_output();
}
bool build_builtin_landscape_skin(ui::skin::BuildContext& context) {
if (context.width != board::kWidth || context.height != board::kHeight) {
ESP_LOGE(kTag, "SSD1322 OLED skin expects %ux%u, got %ux%u",
(unsigned)board::kWidth,
(unsigned)board::kHeight,
(unsigned)context.width,
(unsigned)context.height);
return false;
}
build_oled_boot_screen();
build_oled_screensaver();
lv_refr_now(context.display);
build_oled_player_screen();
build_oled_playlist_screen();
build_oled_weather_screen();
log_ui_memory("oled screens");
ui_build_yield();
build_oled_settings_screen();
log_ui_memory("oled settings screen");
ui_build_yield();
build_skeleton_pages();
log_ui_memory("content pages");
ui_build_yield();
build_oled_source_picker();
build_oled_output_picker();
build_skeleton_overlays();
log_ui_memory("overlays");
ui_build_yield();
build_wifi_screen();
log_ui_memory("Wi-Fi screens");
ui_build_yield();
return true;
}