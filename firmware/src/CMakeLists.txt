set(skin_dir "${CMAKE_CURRENT_LIST_DIR}/ui/classic")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/ui/installed_skin/skin.json")
    set(skin_dir "${CMAKE_CURRENT_LIST_DIR}/ui/installed_skin")
endif()
set(skin_includes "${skin_dir}")
if(IS_DIRECTORY "${skin_dir}/src")
    list(APPEND skin_includes "${skin_dir}/src")
endif()
file(GLOB_RECURSE skin_sources "${skin_dir}/src/*.c" "${skin_dir}/src/*.cpp")
idf_component_register(
    SRCS
        "main.cpp"
        "app/event_bus.cpp"
        "app/localization.cpp"
        "app/namedays.cpp"
        "app/clock_service.cpp"
        "app/clock_tts_service.cpp"
        "app/alarm_store.cpp"
        "app/alarm_service.cpp"
        "app/playback_state.cpp"
        "app/favorites_store.cpp"
        "app/loudness_profile_store.cpp"
        "input/remote_control.cpp"
        "media/playlist_name_index.cpp"
        "media/favorite_index.cpp"
        "media/playback_queue.cpp"
        "media/sd_card.cpp"
        "media/station_artwork.cpp"
        "media/album_artwork.cpp"
        "audio/audio_output.cpp"
        "audio/bluetooth_player.cpp"
        "audio/decoder_registry.cpp"
        "audio/loudness_meter.cpp"
        "audio/local_metadata.cpp"
        "audio/local_track_info.cpp"
        "audio/radio_stream.cpp"
        "audio/sd_player.cpp"
        "net/saved_wifi.cpp"
        "net/captive_dns.cpp"
        "net/device_settings.cpp"
        "net/mqtt_settings.cpp"
        "net/mqtt_service.cpp"
        "net/edge_storage.cpp"
        "net/default_media.cpp"
        "net/station_catalog.cpp"
        "net/radio_server_addresses.cpp"
        "net/station_metadata.cpp"
        "net/dlna_protocol.cpp"
        "net/dlna_service.cpp"
        "net/weather_service.cpp"
        "net/playlist_format.cpp"
        "net/playlist_web.cpp"
        "hal/display_profile.cpp"
        "hal/spi_tft_display.cpp"
        "hal/ssd1322_display.cpp"
        "hal/axs15231b_display.cpp"
        "hal/axs15231b_touch.cpp"
        "hal/nv3041a_display.cpp"
        "hal/ft6x36_touch.cpp"
        "hal/gt911_touch.cpp"
        "hal/xpt2046_touch.cpp"
        "hal/rotary_encoder.cpp"
        "hal/mcp23017_encoder.cpp"
        "hal/tca9554_expander.cpp"
        "hal/axp2101_pmu.cpp"
        "hal/es8311_codec.cpp"
        "hal/power_button.cpp"
        "hal/shared_spi_lock.cpp"
        "hal/shared_i2c.cpp"
        "hal/ds3231_rtc.cpp"
        "hal/battery_monitor.cpp"
        "hal/ir_receiver.cpp"
        "hal/led_strip.cpp"
        "hal/deep_sleep.cpp"
        "ui/lvgl_psram_allocator.cpp"
        "ui/source_fallbacks.cpp"
        "ui/weather_icons.cpp"
        "ui/ui_task.cpp"
        "ui/skin_contract.cpp"
        "ui/skin_adapter.cpp"
        "ui/skin_definition.cpp"
        "ui/font_latin_12.c"
        "ui/font_latin_14.c"
        "ui/font_latin_16.c"
        ${skin_sources}
        "ui/font_clock_96.c"
        "ui/font_clock_styles.c"
        "ui/fusionbeat_stars_18.c"
        "ui/fusionbeat_battery_source_18.c"
        "ui/fusionbeat_settings_32.c"
    INCLUDE_DIRS "." ${skin_includes}
    PRIV_INCLUDE_DIRS "${CMAKE_SOURCE_DIR}/managed_components/lvgl__lvgl/src/libs/tjpgd"
    REQUIRES esp_lcd esp_driver_spi esp_driver_sdspi esp_driver_sdmmc sdmmc fatfs esp_driver_i2c esp_driver_i2s esp_driver_uart esp_driver_gpio esp_driver_rmt esp_driver_tsens esp_adc esp_timer esp_system esp_app_format freertos esp_wifi esp_netif esp_event esp_http_client esp_http_server heap json mbedtls mqtt nvs_flash
)

# PlatformIO's board_build.embed_files generates the assembly source; this
# ESP-IDF rule also attaches that generated object to the application component.
target_add_binary_data(${COMPONENT_LIB} "ui/assets/favicon.png" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/boot_logo_400x250.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "net/default_media.fbd" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/source_fallbacks/source_web.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/source_fallbacks/source_sd.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/source_fallbacks/source_dlna.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/source_fallbacks/source_bluetooth.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_01d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_01n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_02d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_02n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_03d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_03n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_04d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_04n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_09d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_09n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_10d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_10n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_11d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_11n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_13d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_13n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_50d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_50n.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_97d.rgb565a8" BINARY)
target_add_binary_data(${COMPONENT_LIB} "ui/assets/weather/weather_97n.rgb565a8" BINARY)

