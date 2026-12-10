uint8_t vu_meter_style = 0;

void load_vu_meter_style() {
    nvs_handle_t h = 0;
    if (nvs_open("fb_ui", NVS_READONLY, &h) == ESP_OK) {
        uint8_t val = 0;
        if (nvs_get_u8(h, "vu_style", &val) == ESP_OK && val < 3) vu_meter_style = val;
        nvs_close(h);
    }
}

void cycle_vu_meter_style() {
    vu_meter_style = static_cast<uint8_t>((vu_meter_style + 1) % 3);
    nvs_handle_t h = 0;
    if (nvs_open("fb_ui", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "vu_style", vu_meter_style);
        nvs_commit(h);
        nvs_close(h);
    }
    if (vu_meter_panel) lv_obj_invalidate(vu_meter_panel);
}
