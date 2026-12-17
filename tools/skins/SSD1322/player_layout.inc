void build_player_screen() {
    lv_obj_t* screen = lv_screen_active();
    bind_page(app::ui_contract::PageId::Player, screen);
    themed_background(screen, ColorRole::Background);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_set_layout(screen, LV_LAYOUT_NONE);
    lv_obj_set_scrollable(screen, false);

    player_sheet = lv_obj_create(screen);
    lv_obj_set_size(player_sheet, board::kWidth, board::kHeight);
    lv_obj_set_pos(player_sheet, 0, 0);
    themed_background(player_sheet, ColorRole::Background);
    lv_obj_set_style_bg_opa(player_sheet, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(player_sheet, 0, 0);
    lv_obj_set_style_radius(player_sheet, 0, 0);
    lv_obj_set_style_shadow_width(player_sheet, 0, 0);
    lv_obj_set_style_pad_all(player_sheet,
                             (kCompactLandscape || kSmallLandscape) ? 2 : 8, 0);
    lv_obj_set_style_pad_row(player_sheet, kSmallLandscape ? 1 : 2, 0);
    lv_obj_set_style_pad_ver(player_sheet, kSmallLandscape ? 1 : (kCompactLandscape ? 2 : 5), 0);
    lv_obj_set_flex_flow(player_sheet, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(player_sheet, false);

    lv_obj_t* header = lv_obj_create(player_sheet);
    constexpr int header_height = kSmallLandscape ? 30 : (kCompactLandscape ? 34 : 38);
    lv_obj_set_size(header, lv_pct(100), header_height);
    themed_background(header, ColorRole::Surface);
    lv_obj_set_style_border_width(header, 0, 0);
    lv_obj_set_style_radius(header, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(header,
                             (kCompactLandscape || kSmallLandscape) ? 0 : 2, 0);
    lv_obj_set_scrollable(header, false);

    settings_button = make_icon_button(
        header, LV_SYMBOL_SETTINGS, kSmallLandscape ? 32 : 40,
        kSmallLandscape ? 28 : 34,
        app::ui_contract::ControlId::OpenSettings,
        app::ui_contract::ActionId::OpenSettings, player_focus_group);
    lv_obj_align(settings_button, LV_ALIGN_LEFT_MID, 0, 0);
    style_header_button(settings_button);
    constexpr int gear_reach = 24;
    lv_obj_set_ext_click_area(settings_button, gear_reach);
    lv_obj_set_style_text_font(lv_obj_get_child(settings_button, 0),
                               &lv_font_montserrat_18, 0);

    battery_button = lv_button_create(header);
    lv_obj_set_size(battery_button, 96,
                    kSmallLandscape ? 24 : 28);
    lv_obj_align(battery_button,
                 kSmallLandscape ? LV_ALIGN_LEFT_MID : LV_ALIGN_CENTER,
                 kSmallLandscape ? 34 : 0, 0);
    themed_background(battery_button, ColorRole::Primary);
    lv_obj_set_style_radius(battery_button, 7, 0);
    lv_obj_set_style_border_width(battery_button, 0, 0);
    lv_obj_set_style_shadow_width(battery_button, 0, 0);
    lv_obj_set_style_pad_all(battery_button, 2, 0);
    lv_obj_set_style_pad_column(battery_button, 3, 0);
    lv_obj_set_flex_flow(battery_button, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(battery_button, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    skin_adapter.bindAction(
        battery_button, app::ui_contract::ActionId::OpenBatteryDetails);
    battery_source_label = make_label(battery_button, ui::icon::radio, ColorRole::Accent);
    lv_obj_set_style_text_font(battery_source_label, &fusionbeat_battery_source_18, 0);
    battery_icon_label = make_label(battery_button, LV_SYMBOL_BATTERY_EMPTY,
                                    ColorRole::OnPrimary);
    lv_obj_set_style_text_font(battery_icon_label, &lv_font_montserrat_14, 0);
    battery_percent_label = make_label(battery_button, "--%", ColorRole::OnPrimary);
    lv_obj_set_style_opa(battery_icon_label, LV_OPA_40, 0);
    lv_obj_set_style_opa(battery_percent_label, LV_OPA_40, 0);
    style_header_button(battery_button);
    bind_control(app::ui_contract::ControlId::HeaderBattery, battery_button);
    bind_value(app::ui_contract::ValueId::BatteryIcon, battery_icon_label);
    bind_value(app::ui_contract::ValueId::BatteryPercent, battery_percent_label);
    add_focus(player_focus_group, battery_button);
    render_header_battery(true);

    lv_obj_t* wifi_button = make_icon_button(
        header, "", kSmallLandscape ? 32 : 40,
        kSmallLandscape ? 28 : 34,
        app::ui_contract::ControlId::HeaderWifi,
        app::ui_contract::ActionId::OpenWifiDetails, player_focus_group);
    lv_obj_align(wifi_button, LV_ALIGN_RIGHT_MID, 0, 0);
    style_header_button(wifi_button);
    lv_obj_set_ext_click_area(wifi_button, 2);
    wifi_signal_icon = lv_obj_get_child(wifi_button, 0);
    lv_obj_set_size(wifi_signal_icon, 26, 18);
    lv_obj_add_event_cb(wifi_signal_icon, draw_wifi_signal, LV_EVENT_DRAW_MAIN_END, nullptr);
    bind_value(app::ui_contract::ValueId::WifiIcon, wifi_signal_icon);
    lv_obj_t* bluetooth_button = make_icon_button(
        header, LV_SYMBOL_BLUETOOTH, kSmallLandscape ? 32 : 40,
        kSmallLandscape ? 28 : 34,
        app::ui_contract::ControlId::HeaderBluetooth,
        app::ui_contract::ActionId::OpenBluetoothDetails, player_focus_group);
    lv_obj_align(bluetooth_button, LV_ALIGN_RIGHT_MID,
                 kSmallLandscape ? -33 : -44, 0);
    style_header_button(bluetooth_button);
    lv_obj_set_ext_click_area(bluetooth_button, 2);
    bluetooth_icon_label = lv_obj_get_child(bluetooth_button, 0);
    lv_obj_set_style_text_font(bluetooth_icon_label, &lv_font_montserrat_18, 0);
    lv_obj_set_style_opa(bluetooth_icon_label, LV_OPA_40, 0);
    bind_value(app::ui_contract::ValueId::BluetoothIcon, bluetooth_icon_label);

    // The clock is also the clean, radio-like entry point to weather, date and
    // nameday details. Eight visible characters fit both HH:MM and "12:59 PM".
    lv_obj_t* clock_button = make_icon_button(
        header, "--:--", kSmallLandscape ? 62 : 76,
        kSmallLandscape ? 28 : 34,
        app::ui_contract::ControlId::OpenWeather,
        app::ui_contract::ActionId::OpenWeather, player_focus_group);
    lv_obj_align(clock_button, LV_ALIGN_RIGHT_MID,
                 kSmallLandscape ? -66 : -88, 0);
    lv_obj_set_ext_click_area(clock_button, 2);
    style_header_button(clock_button);
    clock_label = lv_obj_get_child(clock_button, 0);
    lv_obj_set_size(clock_label, kSmallLandscape ? 58 : 72, 22);
    lv_obj_center(clock_label);
    lv_obj_set_style_text_font(clock_label, &fusionbeat_font_latin_14, 0);
    lv_obj_set_style_text_align(clock_label, LV_TEXT_ALIGN_CENTER, 0);
    bind_value(app::ui_contract::ValueId::Clock, clock_label);

    lv_obj_t* card = lv_obj_create(player_sheet);
    lv_obj_set_width(card, lv_pct(100));
    lv_obj_set_flex_grow(card, 1);
    themed_background(card, ColorRole::Surface);
    lv_obj_set_style_border_width(card, 0, 0);
    lv_obj_set_style_radius(card, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(card, kSmallLandscape ? 2 :
                             (kCompactLandscape ? 4 : 8), 0);
    lv_obj_set_style_pad_ver(card, kSmallLandscape ? 0 : (kCompactLandscape ? 4 : 3), 0);
    lv_obj_set_style_pad_column(card, kSmallLandscape ? 5 :
                                (kCompactLandscape ? 7 : 10), 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_ROW);
    lv_obj_set_scrollable(card, false);

    lv_obj_t* visual_column = lv_obj_create(card);
    lv_obj_set_size(visual_column, kMainArtworkSize, lv_pct(100));
    lv_obj_set_style_bg_opa(visual_column, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(visual_column, 0, 0);
    lv_obj_set_style_pad_all(visual_column, 0, 0);
    lv_obj_set_style_pad_row(visual_column, kSmallLandscape ? 2 :
                             (kCompactLandscape ? 3 : 6), 0);
    lv_obj_set_flex_flow(visual_column, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(visual_column, false);
    if constexpr (kSmallLandscape) {
        // On 320x240 the artwork and waveform cost almost a quarter of the
        // useful width.  The full artwork remains one tap away in its detail
        // view, while the player gives the station and track text priority.
        lv_obj_set_hidden(visual_column, true);
    }

    // Album art is always square.  The remaining space in the left column is
    // reserved for a cheap amplitude-history line, never an FFT/VU widget.
    lv_obj_t* artwork = lv_obj_create(visual_column);
    lv_obj_set_size(artwork, kMainArtworkSize, kMainArtworkSize);
    themed_background(artwork, ColorRole::Background);
    lv_obj_set_style_border_width(artwork, 0, 0);
    lv_obj_set_style_radius(artwork, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(artwork, 0, 0);
    lv_obj_set_scrollable(artwork, false);
    if constexpr (!kSmallLandscape) {
        lv_obj_set_clickable(artwork, true);
        skin_adapter.bindAction(artwork, app::ui_contract::ActionId::OpenArtworkDetail);
        add_focus(player_focus_group, artwork);
    }
    bind_control(app::ui_contract::ControlId::Artwork, artwork);
    bind_value(app::ui_contract::ValueId::Artwork, artwork);

    lv_obj_t* disc = lv_obj_create(artwork);
    lv_obj_set_size(disc, kSmallLandscape ? 64 : 116,
                    kSmallLandscape ? 64 : 116);
    lv_obj_center(disc);
    themed_background(disc, ColorRole::Primary);
    lv_obj_set_style_border_width(disc, 0, 0);
    lv_obj_set_style_radius(disc, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(disc, 0, 0);
    lv_obj_set_scrollable(disc, false);
    lv_obj_set_clickable(disc, false);

    lv_obj_t* disc_ring = lv_obj_create(disc);
    lv_obj_set_size(disc_ring, kSmallLandscape ? 30 : 52,
                    kSmallLandscape ? 30 : 52);
    lv_obj_center(disc_ring);
    themed_background(disc_ring, ColorRole::Background);
    lv_obj_set_style_border_width(disc_ring, 0, 0);
    lv_obj_set_style_radius(disc_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(disc_ring, 0, 0);
    lv_obj_set_scrollable(disc_ring, false);
    lv_obj_set_clickable(disc_ring, false);

    lv_obj_t* disc_center = lv_obj_create(disc_ring);
    lv_obj_set_size(disc_center, kSmallLandscape ? 10 : 20,
                    kSmallLandscape ? 10 : 20);
    lv_obj_center(disc_center);
    themed_background(disc_center, ColorRole::Accent);
    lv_obj_set_style_border_width(disc_center, 0, 0);
    lv_obj_set_style_radius(disc_center, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_scrollable(disc_center, false);
    lv_obj_set_clickable(disc_center, false);
    artwork_placeholder = disc;

    artwork_image = lv_image_create(artwork);
    lv_obj_center(artwork_image);
    lv_obj_set_hidden(artwork_image, true);
    lv_obj_set_clickable(artwork_image, false);

    lv_obj_t* waveform_panel = lv_obj_create(visual_column);
    lv_obj_set_width(waveform_panel, kMainArtworkSize);
    lv_obj_set_flex_grow(waveform_panel, 1);
    themed_background(waveform_panel, ColorRole::Background);
    lv_obj_set_style_border_width(waveform_panel, 0, 0);
    lv_obj_set_style_radius(waveform_panel, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(waveform_panel, 0, 0);
    lv_obj_set_scrollable(waveform_panel, false);
    std::fill(std::begin(waveform_amplitudes), std::end(waveform_amplitudes), 1);
    waveform_line = lv_obj_create(waveform_panel);
    lv_obj_remove_style_all(waveform_line);
    lv_obj_set_size(waveform_line, kSmallLandscape ? 72 : 128,
                    kSmallLandscape ? 24 : (kCompactLandscape ? 32 : 48));
    lv_obj_center(waveform_line);
    // With 25 bars across 128 px this leaves roughly a 2 px gap, so the
    // waveform strokes are visually stronger than the space between them.
    lv_obj_set_style_line_width(waveform_line, 3, 0);
    lv_obj_set_style_line_opa(waveform_line, LV_OPA_COVER, 0);
    themed_line(waveform_line, ColorRole::Accent);
    lv_obj_add_event_cb(waveform_line, waveform_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
    lv_obj_set_clickable(waveform_line, false);
    lv_obj_set_hidden(waveform_line, true);
    bind_value(app::ui_contract::ValueId::PlaybackActivity, waveform_line);
    // Some firmware versions drive the stereo meter from the waveform update.
    // Hide its parent so playback events can still update both channel levels.
    if constexpr (!board::kHasTouch) lv_obj_set_hidden(waveform_panel, true);

    lv_obj_t* details = lv_obj_create(card);
    lv_obj_set_height(details, lv_pct(100));
    lv_obj_set_flex_grow(details, 1);
    lv_obj_set_style_bg_opa(details, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(details, 0, 0);
    lv_obj_set_style_pad_all(details, 0, 0);
    lv_obj_set_style_pad_row(details, kSmallLandscape ? 1 :
                             (kCompactLandscape ? 1 : 2), 0);
    lv_obj_set_flex_flow(details, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scrollable(details, false);

    lv_obj_t* source_row = lv_obj_create(details);
    lv_obj_set_size(source_row, lv_pct(100), kSmallLandscape ? 17 :
                    (kCompactLandscape ? 16 : 18));
    lv_obj_set_style_bg_opa(source_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(source_row, 0, 0);
    lv_obj_set_style_pad_all(source_row, 0, 0);
    lv_obj_set_flex_flow(source_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(source_row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_t* source_name = make_translated_label(
        source_row, app::TextId::RadioSource, kPlayerInfoRole);
    lv_obj_set_style_text_font(source_name, &fusionbeat_font_latin_12, 0);
    bind_value(app::ui_contract::ValueId::SourceName, source_name);
    lv_obj_t* output_name = make_translated_label(
        source_row, output_text(shown_audio_output), kPlayerInfoRole);
    lv_obj_set_style_text_font(output_name, &fusionbeat_font_latin_12, 0);
    bind_value(app::ui_contract::ValueId::OutputName, output_name);
    if constexpr (kSmallLandscape && board::kHasTouch) {
        // The output remains available from its dedicated bottom control and
        // information popup. Hiding this duplicate keeps the compact status
        // row from colliding with the source and station counter.
        lv_obj_set_hidden(output_name, true);
    }
    station_label = make_label(source_row, "0 / 0", kPlayerInfoRole);
    lv_obj_set_style_text_font(station_label, &fusionbeat_font_latin_12, 0);

    lv_obj_t* title_row = lv_obj_create(details);
    lv_obj_set_size(title_row, lv_pct(100), kSmallLandscape ? 22 :
                    (kCompactLandscape ? 26 : 30));
    lv_obj_set_style_bg_opa(title_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(title_row, 0, 0);
    lv_obj_set_style_pad_all(title_row, 0, 0);
    lv_obj_set_style_pad_column(title_row, 5, 0);
    lv_obj_set_flex_flow(title_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(title_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(title_row, false);
    lv_obj_set_clickable(title_row, false);

    // A shared template keeps all potentially long metadata calm: wait five
    // seconds, make one complete circular pass, then wait again.
    lv_anim_init(&metadata_scroll_animation);
    lv_anim_set_delay(&metadata_scroll_animation, kMetadataScrollPauseMs);
    lv_anim_set_repeat_count(&metadata_scroll_animation, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_repeat_delay(&metadata_scroll_animation, kMetadataScrollPauseMs);

    title_label = make_translated_label(title_row, app::TextId::NoPlaylist,
                                        ColorRole::Accent);
    lv_obj_set_height(title_label, kSmallLandscape ? 22 :
                      (kCompactLandscape ? 22 : 24));
    lv_obj_set_flex_grow(title_label, 1);
    lv_obj_set_style_text_font(title_label, &fusionbeat_font_latin_16, 0);
    lv_obj_set_style_text_letter_space(title_label, 1, 0);
    themed_text_weight(title_label, ColorRole::Accent);
    lv_obj_set_style_anim(title_label, &metadata_scroll_animation, 0);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    bind_value(app::ui_contract::ValueId::StationName, title_label);

    favorite_button = make_icon_button(
        title_row, ui::icon::star_outline, kSmallLandscape ? 28 : 34,
        kSmallLandscape ? 20 : (kCompactLandscape ? 24 : 28),
        app::ui_contract::ControlId::AddFavorite,
        app::ui_contract::ActionId::ToggleFavorite, player_focus_group);
    lv_obj_set_style_pad_all(favorite_button, 0, 0);
    style_header_button(favorite_button);
    lv_obj_set_style_bg_opa(favorite_button, LV_OPA_TRANSP, LV_STATE_CHECKED);
    favorite_icon_label = lv_obj_get_child(favorite_button, 0);
    lv_obj_set_style_text_font(favorite_icon_label, &fusionbeat_stars_18, 0);
    bind_value(app::ui_contract::ValueId::FavoriteState, favorite_button);

    // Keep the favorites-list shortcut directly below the add/remove button.
    // Both buttons use semantic bindings, so an imported skin can reposition
    // them without changing playlist behavior.
    lv_obj_t* artist_row = lv_obj_create(details);
    lv_obj_set_size(artist_row, lv_pct(100), kSmallLandscape ? 19 :
                    (kCompactLandscape ? 21 : 24));
    lv_obj_set_style_bg_opa(artist_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(artist_row, 0, 0);
    lv_obj_set_style_pad_all(artist_row, 0, 0);
    lv_obj_set_style_pad_column(artist_row, 5, 0);
    lv_obj_set_flex_flow(artist_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(artist_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(artist_row, false);
    lv_obj_set_clickable(artist_row, false);

    metadata_label = make_translated_label(artist_row, app::TextId::NoTrackInfo,
                                            ColorRole::Muted);
    lv_obj_set_height(metadata_label, kSmallLandscape ? 19 :
                      (kCompactLandscape ? 20 : 24));
    lv_obj_set_flex_grow(metadata_label, 1);
    lv_obj_set_style_text_font(metadata_label, &fusionbeat_font_latin_14, 0);
    lv_obj_set_style_anim(metadata_label, &metadata_scroll_animation, 0);
    lv_label_set_long_mode(metadata_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    bind_value(app::ui_contract::ValueId::Artist, metadata_label);

    lv_obj_t* favorites_list_button = make_icon_button(
        artist_row, LV_SYMBOL_LIST, kSmallLandscape ? 28 : 34,
        kSmallLandscape ? 18 : 22,
        app::ui_contract::ControlId::OpenFavorites,
        app::ui_contract::ActionId::OpenFavorites, player_focus_group);
    style_header_button(favorites_list_button);
    render_favorite();

    track_title_label = make_label(details, "", kTrackTitleRole);
    lv_obj_set_size(track_title_label, lv_pct(100),
                    kSmallLandscape ? 22 : (kCompactLandscape ? 22 : 24));
    lv_obj_set_style_text_font(track_title_label, &fusionbeat_font_latin_16, 0);
    themed_text_weight(track_title_label, kTrackTitleRole);
    lv_obj_set_style_anim(track_title_label, &metadata_scroll_animation, 0);
    lv_label_set_long_mode(track_title_label, LV_LABEL_LONG_SCROLL_CIRCULAR);
    if constexpr (kSmallLandscape) {
        for (auto* label : {title_label, metadata_label, track_title_label}) {
            lv_obj_set_clickable(label, true);
            skin_adapter.bindAction(label, app::ui_contract::ActionId::OpenArtworkDetail);
        }
    }
    bind_value(app::ui_contract::ValueId::Title, track_title_label);

    state_label = make_translated_label(details, app::TextId::Stopped, ColorRole::Positive);
    lv_obj_set_size(state_label, lv_pct(100), kSmallLandscape ? 17 :
                    (kCompactLandscape ? 16 : 18));
    lv_obj_set_style_text_font(state_label, &fusionbeat_font_latin_12, 0);
    lv_label_set_long_mode(state_label, LV_LABEL_LONG_DOT);
    bind_value(app::ui_contract::ValueId::PlaybackState, state_label);

    lv_obj_t* level_parent = details;
    if constexpr (!board::kHasTouch) {
        lv_obj_set_flex_grow(card, 0);
        lv_obj_set_height(card, LV_SIZE_CONTENT);
        lv_obj_set_height(visual_column, LV_SIZE_CONTENT);
        lv_obj_set_height(details, LV_SIZE_CONTENT);

        level_parent = lv_obj_create(player_sheet);
        lv_obj_remove_style_all(level_parent);
        lv_obj_set_width(level_parent, lv_pct(100));
        lv_obj_set_flex_grow(level_parent, 1);
        lv_obj_set_style_pad_hor(level_parent, lv_obj_get_style_pad_left(card, LV_PART_MAIN), 0);
        lv_obj_set_flex_flow(level_parent, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(level_parent, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_scrollable(level_parent, false);
    }
    lv_obj_t* volume_row = lv_obj_create(level_parent);
    constexpr int volumeRowHeight = kSmallLandscape ? 20 : (kCompactLandscape ? 22 : 26);
    constexpr int audioInfoHeight = kSmallLandscape ? 17 : (kCompactLandscape ? 16 : 18);
    constexpr int trackEndInset = 12;
    lv_obj_set_size(volume_row, lv_pct(100), kSmallLandscape ? 20 :
                    (kCompactLandscape ? 22 : 26));
    lv_obj_set_style_min_height(volume_row, volumeRowHeight, 0);
    lv_obj_set_style_max_height(volume_row, volumeRowHeight + 12, 0);
    lv_obj_set_flex_grow(volume_row, 3);
    lv_obj_set_style_bg_opa(volume_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(volume_row, 0, 0);
    lv_obj_set_style_pad_all(volume_row, 0, 0);
    lv_obj_set_style_pad_right(volume_row, trackEndInset, 0);
    lv_obj_set_style_pad_column(volume_row, trackEndInset, 0);
    lv_obj_set_flex_flow(volume_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(volume_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    mute_button = make_icon_button(
        volume_row, LV_SYMBOL_VOLUME_MID, kSmallLandscape ? 26 : 30,
        kSmallLandscape ? 20 : 22,
        app::ui_contract::ControlId::Mute,
        app::ui_contract::ActionId::ToggleMute, player_focus_group, true);
    themed_background(mute_button, ColorRole::Active, LV_STATE_CHECKED);
    mute_label = lv_obj_get_child(mute_button, 0);
    volume_slider = lv_slider_create(volume_row);
    lv_obj_set_height(volume_slider, 10);
    lv_obj_set_style_pad_all(volume_slider, 5, LV_PART_KNOB);
    lv_obj_set_flex_grow(volume_slider, 1);
    lv_slider_set_range(volume_slider, 0, 100);
    lv_slider_set_value(volume_slider, shown_volume_percent, LV_ANIM_OFF);
    lv_obj_set_ext_click_area(volume_slider, 6);
    lv_obj_add_event_cb(volume_slider, volume_slider_cb, LV_EVENT_VALUE_CHANGED, nullptr);
    add_focus(player_focus_group, volume_slider);
    bind_control(app::ui_contract::ControlId::Volume, volume_slider);
    bind_value(app::ui_contract::ValueId::VolumeLevel, volume_slider);

    telemetry_row = lv_obj_create(level_parent);
    lv_obj_set_size(telemetry_row, lv_pct(100),
                    kSmallLandscape ? 17 : (kCompactLandscape ? 16 : 18));
    lv_obj_set_style_bg_opa(telemetry_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(telemetry_row, 0, 0);
    lv_obj_set_style_pad_all(telemetry_row, 0, 0);
    lv_obj_set_style_pad_right(telemetry_row, trackEndInset, 0);
    lv_obj_set_style_pad_column(telemetry_row, 6, 0);
    lv_obj_set_flex_flow(telemetry_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(telemetry_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    buffer_label = make_label(telemetry_row, "", kPlayerInfoRole);
    lv_obj_set_width(buffer_label, kSmallLandscape ? 72 : 92);
    lv_obj_set_style_text_font(buffer_label, &fusionbeat_font_latin_12, 0);
    buffer_bar = lv_bar_create(telemetry_row);
    lv_obj_set_height(buffer_bar, 6);
    lv_obj_set_flex_grow(buffer_bar, 1);
    lv_bar_set_range(buffer_bar, 0, 100);
    lv_bar_set_value(buffer_bar, 0, LV_ANIM_OFF);
    themed_background(buffer_bar, ColorRole::Background, LV_PART_MAIN);
    themed_background(buffer_bar, ColorRole::Accent, LV_PART_INDICATOR);
    lv_obj_set_style_border_width(buffer_bar, 0, LV_PART_MAIN);
    bind_value(app::ui_contract::ValueId::BufferLevel, buffer_bar);

    // Occupies the same single row as Web buffer telemetry. Only one of the
    // two rows participates in flex layout for the active source.
    progress_row = lv_obj_create(level_parent);
    lv_obj_set_size(progress_row, lv_pct(100), kSmallLandscape ? 17 :
                    (kCompactLandscape ? 16 : 18));
    lv_obj_set_style_bg_opa(progress_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(progress_row, 0, 0);
    lv_obj_set_style_pad_all(progress_row, 0, 0);
    lv_obj_set_style_pad_column(progress_row, 6, 0);
    lv_obj_set_flex_flow(progress_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(progress_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    progress_slider = lv_slider_create(progress_row);
    lv_obj_set_height(progress_slider, 9);
    lv_obj_set_flex_grow(progress_slider, 1);
    lv_slider_set_range(progress_slider, 0, 1000);
    lv_slider_set_value(progress_slider, 0, LV_ANIM_OFF);
    lv_obj_set_ext_click_area(progress_slider, 7);
    lv_obj_add_event_cb(progress_slider, progress_slider_cb, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(progress_slider, progress_slider_cb, LV_EVENT_RELEASED, nullptr);
    themed_background(progress_slider, ColorRole::Background, LV_PART_MAIN);
    themed_background(progress_slider, ColorRole::Accent, LV_PART_INDICATOR);
    lv_obj_set_style_border_width(progress_slider, 0, LV_PART_MAIN);
    add_focus(player_focus_group, progress_slider);
    bind_control(app::ui_contract::ControlId::Timeline, progress_slider);
    bind_value(app::ui_contract::ValueId::PlaybackPosition, progress_slider);
    progress_label = make_label(progress_row, "0:00 / 0:00", ColorRole::Muted);
    lv_obj_set_width(progress_label, 94);
    lv_obj_set_style_text_font(progress_label, &fusionbeat_font_latin_12, 0);
    lv_obj_set_style_text_align(progress_label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_hidden(progress_row, true);

    lv_obj_t* audio_info_row = lv_obj_create(details);
    lv_obj_set_size(audio_info_row, lv_pct(100),
                    kSmallLandscape ? 17 : (kCompactLandscape ? 16 : 18));
    lv_obj_set_style_min_height(audio_info_row, audioInfoHeight, 0);
    lv_obj_set_style_max_height(audio_info_row, audioInfoHeight + 8, 0);
    lv_obj_set_flex_grow(audio_info_row, 2);
    lv_obj_set_style_bg_opa(audio_info_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(audio_info_row, 0, 0);
    lv_obj_set_style_pad_all(audio_info_row, 0, 0);
    lv_obj_set_flex_flow(audio_info_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(audio_info_row, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(audio_info_row, false);
    audio_info_label = make_label(audio_info_row, "--", kPlayerInfoRole);
    lv_obj_set_height(audio_info_label, kSmallLandscape ? 17 :
                      (kCompactLandscape ? 16 : 18));
    lv_obj_set_flex_grow(audio_info_label, 1);
    lv_obj_set_style_text_font(audio_info_label, &fusionbeat_font_latin_12, 0);
    lv_label_set_long_mode(audio_info_label, LV_LABEL_LONG_DOT);
    bind_value(app::ui_contract::ValueId::AudioInfo, audio_info_label);

    if constexpr (!board::kHasTouch) {
        constexpr int infoSpacing = 4;
        lv_obj_set_style_margin_top(state_label, infoSpacing, 0);
        lv_obj_set_style_margin_top(audio_info_row, infoSpacing, 0);
        // The 136 px artwork already reserves this space on the 480x272 layout.
        // On other layouts the taller details move the top of the levels area.
        if constexpr (!kCompactLandscape) {
            lv_obj_set_style_pad_bottom(level_parent, 2 * infoSpacing, 0);
        }
        lv_obj_set_flex_grow(audio_info_row, 0);
        for (auto* row : {volume_row, telemetry_row, progress_row}) {
            lv_obj_set_width(row, 0);
            lv_obj_set_flex_grow(row, 1);
        }
    }

    lv_obj_t* controls = lv_obj_create(player_sheet);
    lv_obj_set_size(controls, lv_pct(100), kSmallLandscape ? 34 :
                    (kCompactLandscape ? 42 : 44));
    themed_background(controls, ColorRole::Surface);
    lv_obj_set_style_border_width(controls, 0, 0);
    lv_obj_set_style_radius(controls, ui::theme::corner_radius, 0);
    lv_obj_set_style_pad_all(controls, kSmallLandscape ? 1 :
                             (kCompactLandscape ? 2 : 3), 0);
    lv_obj_set_style_pad_column(controls, kSmallLandscape ? 4 : 5, 0);
    lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(controls, false);

    if constexpr (!board::kHasTouch) {
        vu_meter_panel = controls;
        load_vu_meter_style();
        lv_obj_add_event_cb(controls, vu_meter_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
        lv_obj_set_clickable(controls, true);
        lv_obj_add_event_cb(controls, [](lv_event_t*) { cycle_vu_meter_style(); },
                            LV_EVENT_CLICKED, nullptr);
        add_focus(player_focus_group, controls);
        for (auto* label : {source_name, output_name}) {
            lv_obj_set_clickable(label, true);
            bind_control(label == source_name ? app::ui_contract::ControlId::SourcePicker :
                         app::ui_contract::ControlId::OutputPicker, label);
            skin_adapter.bindAction(label, label == source_name ?
                app::ui_contract::ActionId::OpenSourcePicker : app::ui_contract::ActionId::OpenOutputPicker);
            add_focus(player_focus_group, label);
        }
    } else {
        make_icon_button(controls, LV_SYMBOL_AUDIO, kSmallLandscape ? 34 : 48,
                         kSmallLandscape ? 28 : 36,
                         app::ui_contract::ControlId::SourcePicker,
                         app::ui_contract::ActionId::OpenSourcePicker, player_focus_group);
        shuffle_button = make_icon_button(
            controls, LV_SYMBOL_SHUFFLE, kSmallLandscape ? 34 : 44,
            kSmallLandscape ? 28 : 36,
            app::ui_contract::ControlId::Shuffle,
            app::ui_contract::ActionId::ToggleShuffle, player_focus_group, false);
        themed_background(shuffle_button, ColorRole::Active, LV_STATE_CHECKED);
        bind_value(app::ui_contract::ValueId::ShuffleState, shuffle_button);
        make_icon_button(controls, LV_SYMBOL_PREV, kSmallLandscape ? 38 : 50,
                         kSmallLandscape ? 28 : 36,
                         app::ui_contract::ControlId::Previous,
                         app::ui_contract::ActionId::Previous, player_focus_group);
        lv_obj_t* play_button = make_icon_button(
            controls, LV_SYMBOL_PLAY, kSmallLandscape ? 48 : 72,
            kSmallLandscape ? 30 : 38,
            app::ui_contract::ControlId::PlayPause,
            app::ui_contract::ActionId::TogglePlayPause, player_focus_group);
        play_label = lv_obj_get_child(play_button, 0);
        make_icon_button(controls, LV_SYMBOL_NEXT, kSmallLandscape ? 38 : 50,
                         kSmallLandscape ? 28 : 36,
                         app::ui_contract::ControlId::Next,
                         app::ui_contract::ActionId::Next, player_focus_group);
        repeat_button = make_icon_button(
            controls, LV_SYMBOL_LOOP, kSmallLandscape ? 34 : 44,
            kSmallLandscape ? 28 : 36,
            app::ui_contract::ControlId::Repeat,
            app::ui_contract::ActionId::CycleRepeat, player_focus_group, false);
        themed_background(repeat_button, ColorRole::Active, LV_STATE_CHECKED);
        repeat_label = lv_obj_get_child(repeat_button, 0);
        bind_value(app::ui_contract::ValueId::RepeatState, repeat_button);
        make_icon_button(controls, LV_SYMBOL_VOLUME_MAX, kSmallLandscape ? 34 : 48,
                         kSmallLandscape ? 28 : 36,
                         app::ui_contract::ControlId::OutputPicker,
                         app::ui_contract::ActionId::OpenOutputPicker, player_focus_group);

    }

    lv_obj_t* swipe_hint = lv_obj_create(player_sheet);
    lv_obj_set_size(swipe_hint, lv_pct(100), kSmallLandscape ? 2 :
                    (kCompactLandscape ? 3 : 5));
    lv_obj_set_style_bg_opa(swipe_hint, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(swipe_hint, 0, 0);
    lv_obj_set_style_pad_all(swipe_hint, 0, 0);
    lv_obj_set_flex_flow(swipe_hint, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(swipe_hint, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_scrollable(swipe_hint, false);
    lv_obj_t* swipe_handle = lv_obj_create(swipe_hint);
    lv_obj_set_size(swipe_handle, kSmallLandscape ? 38 : 46,
                    kSmallLandscape ? 2 : (kCompactLandscape ? 3 : 4));
    themed_background(swipe_handle, ColorRole::Muted);
    lv_obj_set_style_border_width(swipe_handle, 0, 0);
    lv_obj_set_style_radius(swipe_handle, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_opa(swipe_handle, LV_OPA_60, 0);
    lv_obj_set_clickable(swipe_handle, false);

    // The header clips child hit targets. Give the strip immediately below
    // the gear priority over the artwork without moving either visible item.
    lv_obj_t* gear_extension = lv_obj_create(player_sheet);
    lv_obj_remove_style_all(gear_extension);
    lv_obj_set_floating(gear_extension, true);
    lv_obj_set_scrollable(gear_extension, false);
    lv_obj_set_size(gear_extension, (kSmallLandscape ? 32 : 40) + gear_reach, gear_reach);
    lv_obj_set_pos(gear_extension, 0, header_height);
    skin_adapter.bindAction(gear_extension, app::ui_contract::ActionId::OpenSettings);
#if defined(FUSIONBEAT_TOUCH_AXS15231B)
    // The title and artist rows clip ordinary extended button hit areas.
    // Put the two touch zones on the sheet itself and divide them at the
    // midpoint so a tap can never select both favourites actions.
    lv_obj_update_layout(player_sheet);
    lv_area_t star, list, sheet;
    lv_obj_get_coords(favorite_button, &star);
    lv_obj_get_coords(favorites_list_button, &list);
    lv_obj_get_content_coords(player_sheet, &sheet);
    const int split = (star.y2 + list.y1 + 1) / 2;
    auto add_touch_zone = [&](lv_obj_t* button, const lv_area_t& icon, int top, int bottom) {
        lv_obj_t* zone = lv_obj_create(player_sheet);
        lv_obj_remove_style_all(zone);
        lv_obj_set_floating(zone, true);
        lv_obj_set_scrollable(zone, false);
        lv_obj_remove_flag(zone, LV_OBJ_FLAG_CLICK_FOCUSABLE);
        const int left = icon.x1 - 8;
        lv_obj_set_pos(zone, left - sheet.x1, top - sheet.y1);
        lv_obj_set_size(zone, board::kWidth - left, bottom - top);
        lv_obj_add_event_cb(zone, [](lv_event_t* event) {
            auto* target = static_cast<lv_obj_t*>(lv_event_get_user_data(event));
            if (lv_obj_is_visible(target) && !lv_obj_has_state(target, LV_STATE_DISABLED))
                lv_obj_send_event(target, LV_EVENT_CLICKED, nullptr);
        }, LV_EVENT_CLICKED, button);
        ESP_LOGI(kTag, "favorite touch x=%d..%d y=%d..%d", left, board::kWidth - 1, top, bottom - 1);
    };
    add_touch_zone(favorite_button, star, star.y1 - 6, split);
    add_touch_zone(favorites_list_button, list, split, list.y2 + 17);
#endif
}
