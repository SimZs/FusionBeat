#include "app/event_bus.h"
#include "app/alarm_service.h"
#include "app/alarm_store.h"
#include "app/bluetooth_stop.h"
#include "app/clock_service.h"
#include "app/clock_tts_service.h"
#include "app/favorites_store.h"
#include "app/loudness_profile_store.h"
#include "app/namedays.h"
#include "app/playback_state.h"
#include "audio/audio_output.h"
#include "audio/bluetooth_output_trim.h"
#include "audio/bluetooth_player.h"
#include "audio/radio_stream.h"
#include "audio/sd_player.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include <new>
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "hal/battery_monitor.h"
#include "hal/deep_sleep.h"
#include "hal/display_profile.h"
#include "hal/hardware_config.h"
#include "hal/led_strip.h"
#include "hal/shared_i2c.h"
#include "hal/tca9554_expander.h"
#if defined(FUSIONBEAT_PMU_AXP2101)
#include "hal/axp2101_pmu.h"
#endif
#include "input/remote_control.h"
#include "media/playlist_name_index.h"
#include "media/favorite_index.h"
#include "media/album_artwork.h"
#include "media/playback_queue.h"
#include "media/sd_card.h"
#include "media/station_artwork.h"
#include "net/device_settings.h"
#include "net/dlna_service.h"
#include "net/station_catalog.h"
#include "net/playlist_web.h"
#include "net/mqtt_settings.h"
#include "net/mqtt_service.h"
#include "net/saved_wifi.h"
#include "net/weather_service.h"
#include "ui/ui_task.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>

namespace {
constexpr char kTag[] = "fusionbeat";
constexpr int64_t kSdPresenceProbeIntervalUs = 1000000;
constexpr int64_t kSdReconnectIntervalUs = 3000000;
constexpr int64_t kPlaybackCheckpointIntervalUs = 30000000;
constexpr uint32_t kResumeSafetyRewindMs = 3000;
constexpr int64_t kPowerNoticeMinimumUs = 2000000;

void waitForPowerNotice(int64_t started_us) {
    const int64_t remaining_us =
        kPowerNoticeMinimumUs - (esp_timer_get_time() - started_us);
    if (remaining_us <= 0) return;
    vTaskDelay(pdMS_TO_TICKS(static_cast<uint32_t>(
        (remaining_us + 999) / 1000)));
}

bool transitionOutput(audio::AudioOutput& output, audio::OutputMode mode, const char* reason) {
    const uint32_t epoch = output.setMode(mode);
    if (output.waitForEpoch(epoch, pdMS_TO_TICKS(750))) return true;
    ESP_LOGE(kTag, "audio transition timed out: %s, epoch=%lu mode=%u",
             reason, static_cast<unsigned long>(epoch), static_cast<unsigned>(mode));
    return false;
}

void postSelection(const app::State& state,
                   media::StationArtworkService& artwork) {
    app::UiEvent event{};
    event.kind = app::UiEventKind::SourceChanged;
    event.generation = state.generation;
    event.playback = state.playback;
    event.station_number = state.station_number;
    event.station_total = state.station_total;
    event.media_source = state.source;
    if (state.station_number ||
        state.source == app::ui_contract::MediaSource::Bluetooth ||
        state.source == app::ui_contract::MediaSource::Dlna)
        std::snprintf(event.text, sizeof(event.text), "%s", state.title);
    else event.text_id = app::TextId::NoPlaylist;
    app::post_ui(event);
    artwork.request(state.source == app::ui_contract::MediaSource::Web &&
                            state.station_number
                        ? state.title : nullptr,
                    state.generation);
}

void postMediaSource(app::ui_contract::MediaSource source, uint32_t generation) {
    app::UiEvent event{};
    event.kind = app::UiEventKind::MediaSourceChanged;
    event.generation = generation;
    event.media_source = source;
    app::post_ui(event);
}

void postQueueMode(app::ui_contract::MediaSource source, bool shuffle,
                   app::ui_contract::RepeatMode repeat, uint32_t generation) {
    app::UiEvent event{};
    event.kind = app::UiEventKind::QueueModeChanged;
    event.generation = generation;
    event.media_source = source;
    event.shuffle = shuffle;
    event.repeat_mode = repeat;
    app::post_ui(event);
}

void postAudioOutput(app::ui_contract::AudioOutput output,
                     uint32_t generation) {
    app::UiEvent event{};
    event.kind = app::UiEventKind::AudioOutputChanged;
    event.generation = generation;
    event.audio_output = output;
    app::post_ui(event);
}

audio::BluetoothOutputRoute bluetoothRoute(
    app::ui_contract::AudioOutput output) {
    switch (output) {
    case app::ui_contract::AudioOutput::DacOnly:
        return audio::BluetoothOutputRoute::DacOnly;
    case app::ui_contract::AudioOutput::BluetoothOnly:
        return audio::BluetoothOutputRoute::BluetoothOnly;
    case app::ui_contract::AudioOutput::DacAndBluetooth:
    case app::ui_contract::AudioOutput::Count:
        return audio::BluetoothOutputRoute::DacAndBluetooth;
    }
    return audio::BluetoothOutputRoute::DacAndBluetooth;
}

void postStatus(app::TextId id, uint32_t generation, const char* detail = nullptr) {
    app::UiEvent event{};
    event.kind = app::UiEventKind::StatusChanged;
    event.generation = generation;
    event.text_id = id;
    if (detail) std::snprintf(event.text, sizeof(event.text), "%s", detail);
    app::post_ui(event);
}

void postPowerNotice(app::TextId id, uint32_t generation) {
    app::UiEvent event{};
    event.kind = app::UiEventKind::PowerNoticeChanged;
    event.generation = generation;
    event.text_id = id;
    app::post_ui(event);
}

app::TextId bluetoothStatusText(const audio::BluetoothSnapshot& snapshot) {
    if (!snapshot.available) return app::TextId::BluetoothUnavailable;
    if (snapshot.role_transitioning ||
        (snapshot.requested_role != audio::BluetoothModuleRole::Unknown &&
         snapshot.module_role != snapshot.requested_role)) {
        return app::TextId::BluetoothRoleSwitching;
    }
    if (snapshot.scanning) return app::TextId::BluetoothScanning;
    if (snapshot.module_role == audio::BluetoothModuleRole::Sink) {
        if (snapshot.state == audio::BluetoothPlaybackState::Playing) {
            return app::TextId::BluetoothPlaying;
        }
        const bool connected = snapshot.connected_address[0] ||
            snapshot.state == audio::BluetoothPlaybackState::Connected ||
            snapshot.state == audio::BluetoothPlaybackState::Paused;
        return connected ? app::TextId::BluetoothSinkReady
                         : app::TextId::BluetoothSinkWaiting;
    }
    if (snapshot.module_role == audio::BluetoothModuleRole::Source) {
        const bool connected = snapshot.connected_address[0] ||
            snapshot.state == audio::BluetoothPlaybackState::Connected ||
            snapshot.state == audio::BluetoothPlaybackState::Playing ||
            snapshot.state == audio::BluetoothPlaybackState::Paused;
        return connected ? app::TextId::BluetoothConnected
                         : app::TextId::BluetoothSourceReady;
    }
    return app::TextId::BluetoothRoleSwitching;
}

void postBluetoothState(const audio::BluetoothSnapshot& snapshot,
                        uint32_t generation) {
    app::UiEvent event{};
    event.kind = app::UiEventKind::BluetoothChanged;
    event.generation = generation;
    event.bluetooth_available = snapshot.available;
    event.bluetooth_connected =
        snapshot.connected_address[0] ||
        snapshot.state == audio::BluetoothPlaybackState::Connected ||
        snapshot.state == audio::BluetoothPlaybackState::Playing ||
        snapshot.state == audio::BluetoothPlaybackState::Paused;
    event.bluetooth_source_relay_active = snapshot.source_relay_active;
    event.playback = snapshot.state == audio::BluetoothPlaybackState::Playing
        ? app::Playback::Playing
        : event.bluetooth_connected ? app::Playback::Paused : app::Playback::Stopped;
    event.sample_rate_hz = snapshot.sample_rate_hz;
    event.bits_per_sample = snapshot.bits_per_sample;
    std::snprintf(event.text, sizeof(event.text), "%s", snapshot.codec);
    app::post_ui(event);
}

bool postBluetoothSettings(const audio::BluetoothSnapshot& snapshot,
                           uint32_t generation) {
    app::UiEvent settings{};
    settings.kind = app::UiEventKind::BluetoothSettingsChanged;
    settings.generation = generation;
    settings.bluetooth_settings_ready = snapshot.settings_ready;
    settings.bluetooth_settings_busy = snapshot.settings_busy;
    settings.bluetooth_settings_last_ok = snapshot.settings_last_ok;
    settings.bluetooth_discoverable = snapshot.module_discoverable > 0;
    settings.bluetooth_role_transitioning = snapshot.role_transitioning;
    settings.bluetooth_scanning = snapshot.scanning;
    settings.bluetooth_rssi_available = snapshot.remote_rssi_available;
    settings.bluetooth_battery_available = snapshot.remote_battery_available;
    settings.bluetooth_rssi_dbm = snapshot.remote_rssi_dbm;
    settings.bluetooth_battery_percent = snapshot.remote_battery_percent;
    settings.bluetooth_role =
        snapshot.module_role == audio::BluetoothModuleRole::Sink
            ? app::BluetoothRole::Sink
        : snapshot.module_role == audio::BluetoothModuleRole::Source
            ? app::BluetoothRole::Source
            : app::BluetoothRole::Unknown;
    settings.item_count = snapshot.paired_device_count;
    settings.scan_count = snapshot.scan_device_count;
    std::snprintf(settings.text, sizeof(settings.text), "%s", snapshot.module_name);
    std::snprintf(settings.secondary_text, sizeof(settings.secondary_text), "%s",
                  snapshot.source);
    std::snprintf(settings.address, sizeof(settings.address), "%s",
                  snapshot.connected_address);
    bool delivered = app::post_ui(settings);

    const uint8_t count = std::min<uint8_t>(
        snapshot.paired_device_count,
        static_cast<uint8_t>(audio::kBluetoothPairedDeviceLimit));
    for (uint8_t index = 0; index < count; ++index) {
        const audio::BluetoothPairedDevice& device = snapshot.paired_devices[index];
        app::UiEvent item{};
        item.kind = app::UiEventKind::BluetoothPairedDeviceChanged;
        item.generation = generation;
        item.item_index = index;
        item.item_count = count;
        item.bluetooth_device_connected = snapshot.connected_address[0] &&
            std::strcmp(snapshot.connected_address, device.address) == 0;
        std::snprintf(item.text, sizeof(item.text), "%s", device.name);
        std::snprintf(item.address, sizeof(item.address), "%s", device.address);
        delivered = app::post_ui(item) && delivered;
    }
    const uint8_t scan_count = std::min<uint8_t>(
        snapshot.scan_device_count,
        static_cast<uint8_t>(audio::kBluetoothScanDeviceLimit));
    for (uint8_t index = 0; index < scan_count; ++index) {
        const audio::BluetoothScanDevice& device = snapshot.scan_devices[index];
        app::UiEvent item{};
        item.kind = app::UiEventKind::BluetoothScanDeviceChanged;
        item.generation = generation;
        item.item_index = index;
        item.scan_count = scan_count;
        item.wifi_rssi_dbm = device.rssi_dbm;
        std::snprintf(item.text, sizeof(item.text), "%s", device.name);
        std::snprintf(item.address, sizeof(item.address), "%s", device.address);
        delivered = app::post_ui(item) && delivered;
    }
    return delivered;
}
}

extern "C" void app_main() {
    // ESP-IDF and the hardware drivers have already completed their early
    // initialization.  From this point general-purpose application/library
    // allocations above 128 bytes may live in PSRAM.  DMA and latency-critical
    // users request MALLOC_CAP_INTERNAL explicitly; the lower runtime cutoff
    // prevents Vorbis/FLAC work blocks from consuming the HTTPS reserve needed
    // for album artwork while audio is playing.
    heap_caps_malloc_extmem_enable(128);
    ESP_LOGI(kTag, "FusionBeat: LVGL UI + playlist radio bring-up");
    ESP_LOGI(kTag, "reset reason=%d (watchdog/panic details are retained in serial log)",
             static_cast<int>(esp_reset_reason()));
    hal::logDeepSleepWakeCause();
    ESP_LOGI(kTag, "hardware: display=%d touch=%d encoder=%d ir=%d rtc=%d audio=%d sd=%d bt=%d battery=%d",
             board::kHasDisplay, board::kHasTouch, board::kHasEncoder,
             board::kHasIr, board::kHasRtc, board::kHasAudioOutput, board::kHasSd,
              board::kHasBluetooth, board::kHasBattery);
    ESP_ERROR_CHECK(app::init_queues() ? ESP_OK : ESP_ERR_NO_MEM);
    // Keep the lifetime of the language tables, but leave internal RAM for
    // BT audio and HTTPS. Only normal tasks access these translation pointers.
    static app::LocalizationRegistry& languages = *([] {
        void* storage = heap_caps_malloc_prefer(sizeof(app::LocalizationRegistry), 2,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        ESP_ERROR_CHECK(storage ? ESP_OK : ESP_ERR_NO_MEM);
        return new (storage) app::LocalizationRegistry();
    }());
    const esp_err_t languages_status = languages.begin();
    if (languages_status != ESP_OK) {
        ESP_LOGW(kTag, "custom languages unavailable, using built-ins: %s",
                 esp_err_to_name(languages_status));
    }
    static app::NamedayRegistry namedays;
    const esp_err_t namedays_status = namedays.begin();
    if (namedays_status != ESP_OK) {
        ESP_LOGW(kTag, "name-day calendar unavailable: %s",
                 esp_err_to_name(namedays_status));
    }
    // This object grows as persistent runtime settings are added. Keep it out
    // of app_main's fixed 8 KiB stack; deep ESP-IDF driver initialization (I2C
    // interrupt allocation in particular) still needs its own headroom.
    static net::DeviceSettings settings(languages);
    const esp_err_t settings_status = settings.begin();
    if (settings_status != ESP_OK) {
        ESP_LOGW(kTag, "settings unavailable, using defaults: %s",
                 esp_err_to_name(settings_status));
    }
    int observed_bt_trim = settings.snapshot().bt_trim_db;
    audio::bluetoothOutputTrimDb.store(observed_bt_trim);
    int64_t bt_trim_save_due_us = 0;
    static net::MqttSettings mqtt_settings;
    const esp_err_t mqtt_settings_status = mqtt_settings.begin();
    if (mqtt_settings_status != ESP_OK) {
        ESP_LOGW(kTag, "MQTT settings unavailable: %s",
                 esp_err_to_name(mqtt_settings_status));
    }
    hal::setDisplayInverted(settings.snapshot().display_inverted);
    if (settings.snapshot().namedays_enabled &&
        !namedays.snapshot().available) {
        settings.setNamedaysEnabled(false);
    }
    // The LED service starts before the Wi-Fi boot gate, so its native RMT
    // animation remains responsive while networking is being established.
    static audio::AudioOutput output;
#if FUSIONBEAT_HAS_BLUETOOTH
    // Construct the adapter before the WebUI so its settings API is already
    // addressable during the Wi-Fi boot gate. Hardware I/O still starts only
    // after AudioOutput below.
    static audio::BluetoothPlayer bluetooth(output);
#endif
    static hal::LedStrip led_strip(output);
    const esp_err_t led_status = led_strip.begin(settings.snapshot().led_strip);
    if (led_status != ESP_OK && led_status != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(kTag, "LED strip unavailable: %s", esp_err_to_name(led_status));
    }
#if FUSIONBEAT_HAS_I2C
    const esp_err_t i2c_status = hal::beginSharedI2c();
    if (i2c_status != ESP_OK)
        ESP_LOGW(kTag, "shared I2C unavailable: %s", esp_err_to_name(i2c_status));
#endif
#if defined(FUSIONBEAT_PMU_AXP2101)
    // Configure AXP2101 rails and DCDC1 forced PWM before peripherals start.
    const esp_err_t pmu_status = hal::beginAxp2101();
    if (pmu_status != ESP_OK)
        ESP_LOGW(kTag, "AXP2101 PMU unavailable: %s", esp_err_to_name(pmu_status));
#endif
#if defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554)
    // Pulse LCD_RST (EXIO1) and keep PA_CTRL (EXIO7) low before display/audio init.
    const esp_err_t expander_status = hal::beginTca9554();
    if (expander_status != ESP_OK)
        ESP_LOGW(kTag, "TCA9554 expander unavailable: %s",
                 esp_err_to_name(expander_status));
#endif
    static net::SavedWifi wifi;
    static hal::BatteryMonitor battery;
    const esp_err_t battery_status = battery.begin();
    if (battery_status != ESP_OK) {
        ESP_LOGW(kTag, "battery monitor unavailable: %s",
                 esp_err_to_name(battery_status));
    }
    static media::PlaylistNameIndex web_playlist_names;
    static media::FavoriteIndex favorite_index;
    static app::FavoritesStore favorites;
    const esp_err_t favorites_status = favorites.begin();
    if (favorites_status != ESP_OK) {
        ESP_LOGW(kTag, "favorites unavailable: %s",
                 esp_err_to_name(favorites_status));
    }
    static app::LoudnessProfileStore loudness_profiles;
    const esp_err_t loudness_profiles_status = loudness_profiles.begin();
    if (loudness_profiles_status != ESP_OK) {
        ESP_LOGW(kTag, "learned loudness profiles unavailable: %s",
                 esp_err_to_name(loudness_profiles_status));
    }
    static app::AlarmStore alarm_store;
    const esp_err_t alarm_store_status = alarm_store.begin();
    if (alarm_store_status != ESP_OK) {
        ESP_LOGW(kTag, "alarm profiles unavailable: %s",
                 esp_err_to_name(alarm_store_status));
    }
    static net::MqttService mqtt(mqtt_settings, settings, alarm_store);
#if FUSIONBEAT_HAS_SD
    static media::SdCard sd_card;
    const media::PlaylistNameIndex* sd_playlist_names = &sd_card.nameIndex();
#else
    const media::PlaylistNameIndex* sd_playlist_names = nullptr;
#endif
    static media::StationArtworkService artwork;
    if (!artwork.begin()) {
        ESP_LOGE(kTag, "station artwork worker could not start");
    }
    static net::DlnaService dlna(wifi);
    static net::DlnaSnapshot dlna_snapshot_scratch;
    const bool dlna_started = dlna.begin();
    if (!dlna_started) ESP_LOGE(kTag, "DLNA service task could not start");
    ESP_ERROR_CHECK(ui::start(wifi, languages, namedays, settings.snapshot(),
                              web_playlist_names, sd_playlist_names, favorite_index,
                              artwork, dlna)
                        ? ESP_OK : ESP_ERR_NO_MEM);

    static net::StationCatalog catalog;
    bool playlist_ready = catalog.load();
    static media::AlbumArtworkService album_artwork(artwork, output, wifi);
    if (!album_artwork.begin()) {
        ESP_LOGE(kTag, "album artwork worker could not start");
    }
    if (playlist_ready && catalog.favoriteSchema()) {
        static std::array<uint64_t, app::FavoritesStore::kMaximumFavorites>
            csv_favorite_identities{};
        size_t csv_favorite_count = 0;
        bool csv_favorites_valid = true;
        for (size_t index = 0; index < catalog.count(); ++index) {
            const net::Station* station = catalog.at(index);
            if (!station || !station->favorite) continue;
            if (csv_favorite_count >= csv_favorite_identities.size()) {
                csv_favorites_valid = false;
                break;
            }
            csv_favorite_identities[csv_favorite_count++] =
                app::playbackIdentity(station->url);
        }
        if (!csv_favorites_valid ||
            !favorites.syncWebPlaylist(catalog.playlistRevision(),
                                       csv_favorite_identities.data(),
                                       csv_favorite_count)) {
            ESP_LOGW(kTag, "FusionBeat CSV favorites could not be synchronized");
        }
    }
    if (playlist_ready && catalog.gainSchema() && loudness_profiles.ready()) {
        auto* csv_profiles = static_cast<app::LoudnessProfile*>(heap_caps_calloc(
            app::LoudnessProfileStore::kMaximumProfiles,
            sizeof(app::LoudnessProfile), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        size_t csv_profile_count = 0;
        bool csv_profiles_valid = csv_profiles != nullptr;
        for (size_t index = 0; csv_profiles_valid && index < catalog.count(); ++index) {
            const net::Station* station = catalog.at(index);
            if (!station || !station->learned_gain_valid) continue;
            if (csv_profile_count >= app::LoudnessProfileStore::kMaximumProfiles) {
                csv_profiles_valid = false;
                break;
            }
            csv_profiles[csv_profile_count++] = {
                app::ui_contract::MediaSource::Web,
                app::playbackIdentity(station->url), station->learned_gain_tenths_db};
        }
        if (!csv_profiles_valid ||
            !loudness_profiles.syncWebPlaylist(
                catalog.playlistRevision(), csv_profiles, csv_profile_count)) {
            ESP_LOGW(kTag, "FusionBeat CSV loudness profiles could not be synchronized");
        }
        heap_caps_free(csv_profiles);
    }
    if (playlist_ready) {
        media::PlaylistNameIndex::Builder names_builder{};
        bool names_ready = web_playlist_names.beginBuild(names_builder);
        for (size_t index = 0; names_ready && index < catalog.count(); ++index) {
            const net::Station* station = catalog.at(index);
            names_ready = station && web_playlist_names.append(
                names_builder, station->name[0] == '.'
                                   ? station->name + 1 : station->name);
        }
        if (names_ready) names_ready = web_playlist_names.commit(names_builder);
        if (!names_ready) {
            web_playlist_names.discard(names_builder);
            ESP_LOGE(kTag, "not enough PSRAM for Web playlist name index");
            playlist_ready = false;
        }
    }
    const esp_err_t wifi_status = wifi.begin();
    // Provisioning must remain reachable while the boot gate is waiting. The
    // Web UI and IR service do not start any decoder or audio producer.
    static input::RemoteControl remote;
    if (!remote.begin()) ESP_LOGE(kTag, "IR remote service task could not start");
    static net::PlaylistWeb playlist_web(catalog, web_playlist_names, album_artwork, wifi, battery,
                                         settings, languages, namedays, remote,
                                         favorites, loudness_profiles,
                                         alarm_store, dlna, mqtt_settings, &mqtt,
                                         sd_playlist_names,
#if FUSIONBEAT_HAS_BLUETOOTH
                                         &bluetooth
#else
                                         nullptr
#endif
                                         );
    const bool web_ready = !wifi.reducedMode() && playlist_web.begin();

    auto change_language = [](app::LanguageIndex index, uint32_t generation) {
        app::UiEvent event{};
        event.generation = generation;
        if (settings.setLanguage(index)) {
            event.kind = app::UiEventKind::LanguageChanged;
            event.language_index = index;
        } else {
            event.kind = app::UiEventKind::StatusChanged;
            event.text_id = app::TextId::SettingsSaveFailed;
        }
        app::post_ui(event);
    };
    app::LanguageIndex boot_language{};
    std::atomic<bool> boot_wifi_wanted{true};
    if (wifi_status == ESP_OK) {
        ESP_LOGI(kTag, "boot gate: waiting for a stable Wi-Fi connection or reduced mode");
        while (!wifi.reducedMode() && !wifi.connect(boot_wifi_wanted)) {
            if (app::take_boot_language(boot_language)) change_language(boot_language, 0);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        wifi.completeBoot();
        ESP_LOGI(kTag, "boot gate: starting audio in %s mode",
                 wifi.reducedMode() ? "reduced" : "online");
    }
    // Atomically hand over to normal command processing, including reduced mode.
    if (app::take_boot_language(boot_language, true)) change_language(boot_language, 0);
    led_strip.setNetworkReady(true);
    const bool reduced_mode = wifi.reducedMode();
    const bool dlna_ready = dlna_started && !reduced_mode;
    if (reduced_mode && web_ready) playlist_web.stop();
    if (!reduced_mode && !mqtt.begin()) ESP_LOGE(kTag, "MQTT/Home Assistant service could not start");
    if (dlna_ready) dlna.loadCache();

    static net::WeatherService weather(settings);
    const bool weather_ready = !reduced_mode && weather.begin();
    if (!reduced_mode && !weather_ready) ESP_LOGE(kTag, "weather service task could not start");

    uint8_t volume_percent = settings.volumePercent();
    bool audio_muted = false;
    app::EqualizerSettings equalizer_settings = settings.snapshot().equalizer;
    if (equalizer_settings.preset != app::EqualizerPreset::Playlist)
        app::setEqualizerPresetBands(equalizer_settings,
                                     equalizer_settings.preset);
    output.setVolumePercent(volume_percent);
    output.setMuted(audio_muted);
    output.setEqualizer(equalizer_settings);
    const esp_err_t audio_status = output.begin();
    const bool audio_ready = audio_status == ESP_OK;
#if FUSIONBEAT_HAS_BLUETOOTH
    bluetooth.prepareOutputRoute(bluetoothRoute(settings.audioOutput()));
    // Snapshot contains three 96-byte metadata fields. Keep one controller
    // scratch record outside app_main's already tight FreeRTOS stack frame.
    static audio::BluetoothSnapshot bluetooth_snapshot_scratch;
    const esp_err_t bluetooth_status = bluetooth.begin();
    const bool bluetooth_ready = audio_ready && bluetooth_status == ESP_OK;
    if (bluetooth_ready) output.setPcmMirror(&bluetooth);
    if (bluetooth_status != ESP_OK) {
        ESP_LOGE(kTag, "Bluetooth service unavailable: %s",
                 esp_err_to_name(bluetooth_status));
    }
#else
    const bool bluetooth_ready = false;
#endif
    static app::PlaybackStateStore playback_store;
    const esp_err_t playback_store_status = playback_store.begin();
    if (playback_store_status != ESP_OK) {
        ESP_LOGW(kTag, "playback resume store unavailable: %s",
                 esp_err_to_name(playback_store_status));
    }
    app::PlaybackResumeState resume_state = playback_store.state();
    if (reduced_mode) playback_store.preserveNetworkResume();
    if (!reduced_mode && resume_state.source == app::ui_contract::MediaSource::Dlna) {
        const bool saved_dlna_for_current_wifi = dlna_ready &&
            dlna.copySnapshot(dlna_snapshot_scratch) &&
            dlna_snapshot_scratch.selected_server <
                dlna_snapshot_scratch.server_count;
        if (!saved_dlna_for_current_wifi) {
            ESP_LOGW(kTag,
                     "no saved DLNA server for the current Wi-Fi; using Web source");
            resume_state.source = app::ui_contract::MediaSource::Web;
            playback_store.save(resume_state);
        } else if (!dlna.requestRestore()) {
            ESP_LOGW(kTag, "DLNA cache restore request was not accepted");
        }
    }
    static app::ClockService clock(settings, languages, wifi);
    if (!clock.begin()) ESP_LOGE(kTag, "clock service task could not start");
    static app::AlarmService alarms(alarm_store);
    if (!alarms.begin()) ESP_LOGE(kTag, "alarm service task could not start");
    static audio::RadioStream radio(output, catalog, wifi, loudness_profiles);
    // DLNA reuses RadioStream's proven HTTP/TLS/decoder pipeline.  Only the
    // queue navigator and compact track descriptors are source-specific.
    static media::PlaybackQueue dlna_queue;
    static net::dlna::PlaybackTrack dlna_track_scratch;
    static app::UiEvent dlna_ui_event_scratch;
    static char dlna_context_title[96] = "DLNA";
    app::ui_contract::RepeatMode dlna_repeat =
        resume_state.dlna_repeat;
    album_artwork.setRadioStream(&radio);
    const bool radio_task_ready = !reduced_mode && audio_ready && wifi_status == ESP_OK && radio.begin();
    bool radio_ready = audio_ready && playlist_ready && radio_task_ready && wifi_status == ESP_OK;
    static app::ClockTtsService clock_tts(settings, wifi, output, radio);
    const bool clock_tts_ready = !reduced_mode && audio_ready && wifi_status == ESP_OK &&
                                 clock_tts.begin();
    if (!reduced_mode && !clock_tts_ready) {
        ESP_LOGE(kTag, "clock TTS service task could not start");
    }
#if FUSIONBEAT_HAS_SD
    // Track contains a 256-byte name and a 768-byte path. Keeping the single
    // main-task scratch record in static storage leaves enough stack headroom
    // for nested Wi-Fi/VFS calls and all SD command paths.
    static media::SdCard::Track sd_track_scratch;
    static audio::SdPlayer sd_player(output, sd_card);
    static media::PlaybackQueue sd_queue;
    app::ui_contract::RepeatMode sd_repeat = resume_state.sd_repeat;
    const bool sd_task_ready = audio_ready && sd_player.begin();
    if (!sd_task_ready) ESP_LOGE(kTag, "SD playback task could not start");
#endif
    bool web_address_logged = false;
    bool tone_active = false;
    bool standby_active = false;
    bool resume_playback_after_standby = false;
    bool station_manager_active = false;
    bool resume_playback_after_station_manager = false;
    int64_t station_manager_deadline_us = 0;
    bool firmware_update_active = false;
    bool firmware_update_ready = false;
    bool resume_playback_after_firmware_update = false;
    bool language_install_active = false;
    bool language_install_ready = false;
    bool resume_playback_after_language_install = false;

    auto resolveWebStation = [&]() -> size_t {
        if (!catalog.count()) return 0;
        const size_t candidate = std::min<size_t>(resume_state.web_index,
                                                  catalog.count() - 1);
        const net::Station* station = catalog.at(candidate);
        if (!resume_state.web_identity ||
            (station && app::playbackIdentity(station->url) ==
                            resume_state.web_identity)) return candidate;
        for (size_t index = 0; index < catalog.count(); ++index) {
            station = catalog.at(index);
            if (station && app::playbackIdentity(station->url) ==
                               resume_state.web_identity) return index;
        }
        return candidate;
    };
#if FUSIONBEAT_HAS_SD
    auto resolveSdTrack = [&](bool& identity_matched) -> size_t {
        identity_matched = false;
        if (!sd_card.trackCount()) return 0;
        const size_t candidate = std::min<size_t>(resume_state.sd_index,
                                                  sd_card.trackCount() - 1);
        if (sd_card.trackAt(candidate, sd_track_scratch) &&
            (!resume_state.sd_identity ||
             app::playbackIdentity(sd_track_scratch.path) == resume_state.sd_identity)) {
            identity_matched = true;
            return candidate;
        }
        if (resume_state.sd_identity) {
            for (size_t index = 0; index < sd_card.trackCount(); ++index) {
                if (sd_card.trackAt(index, sd_track_scratch) &&
                    app::playbackIdentity(sd_track_scratch.path) ==
                        resume_state.sd_identity) {
                    identity_matched = true;
                    return index;
                }
            }
        }
        return candidate;
    };
#endif

    app::State state;
    state.station_total = static_cast<uint16_t>(catalog.count());
    const size_t restored_web_index = resolveWebStation();
    if (const net::Station* restored = catalog.at(restored_web_index)) {
        std::snprintf(state.title, sizeof(state.title), "%s", restored->name);
        state.station_number = static_cast<uint16_t>(restored_web_index + 1);
        resume_state.web_index = static_cast<uint16_t>(restored_web_index);
        resume_state.web_identity = app::playbackIdentity(restored->url);
        if (radio_task_ready) radio.selectStation(restored_web_index, state.generation);
    }
    uint16_t web_station_number = state.station_number;
    char web_title[sizeof(state.title)]{};
    std::snprintf(web_title, sizeof(web_title), "%s", state.title);
    if (resume_state.source == app::ui_contract::MediaSource::Bluetooth &&
        !bluetooth_ready) {
        resume_state.source = app::ui_contract::MediaSource::Web;
    }

#if FUSIONBEAT_HAS_SD
    if (reduced_mode && app::ui_contract::requiresNetwork(resume_state.source)) {
        resume_state.source = app::ui_contract::MediaSource::Sd;
        resume_state.playback_active = false;
    }
    bool sd_restore_ok = false;
    if (resume_state.source == app::ui_contract::MediaSource::Sd && sd_task_ready &&
        sd_card.mount() == ESP_OK && sd_card.scan() == ESP_OK &&
        sd_card.trackCount() > 0) {
        bool identity_matched = false;
        const size_t restored_sd_index = resolveSdTrack(identity_matched);
        if (!identity_matched) resume_state.sd_position_ms = 0;
        if (!sd_queue.setShuffle(resume_state.sd_shuffle) ||
            !sd_queue.configure(sd_card.trackCount(), restored_sd_index)) {
            resume_state.sd_shuffle = false;
            sd_queue.setShuffle(false);
            sd_queue.configure(sd_card.trackCount(), restored_sd_index);
        }
        if (sd_card.trackAt(restored_sd_index, sd_track_scratch) &&
            sd_player.selectTrack(restored_sd_index, state.generation,
                                  resume_state.sd_position_ms)) {
            state.source = app::ui_contract::MediaSource::Sd;
            state.station_total = static_cast<uint16_t>(sd_card.trackCount());
            state.station_number = static_cast<uint16_t>(restored_sd_index + 1);
            std::snprintf(state.title, sizeof(state.title), "%s", sd_track_scratch.name);
            resume_state.sd_index = static_cast<uint16_t>(restored_sd_index);
            resume_state.sd_identity = app::playbackIdentity(sd_track_scratch.path);
            sd_restore_ok = true;
            ESP_LOGI(kTag, "restored SD selection %u/%u at %lu ms",
                     state.station_number, state.station_total,
                     static_cast<unsigned long>(resume_state.sd_position_ms));
        }
    }
    if (resume_state.source == app::ui_contract::MediaSource::Sd && !sd_restore_ok) {
        if (reduced_mode) {
            if (bluetooth_ready) resume_state.source = app::ui_contract::MediaSource::Bluetooth;
            resume_state.playback_active = false;
            state.station_total = state.station_number = 0;
            std::snprintf(state.title, sizeof(state.title), "SD");
        } else {
            ESP_LOGW(kTag, "saved SD selection could not be restored; using Web source");
            resume_state.source = app::ui_contract::MediaSource::Web;
        }
        sd_card.unmount();
    }
#else
    if (resume_state.source == app::ui_contract::MediaSource::Sd)
        resume_state.source = app::ui_contract::MediaSource::Web;
    if (reduced_mode && app::ui_contract::requiresNetwork(resume_state.source)) {
        resume_state.source = app::ui_contract::MediaSource::Bluetooth;
        resume_state.playback_active = false;
    }
#endif
    state.source = resume_state.source;
    if (state.source == app::ui_contract::MediaSource::Bluetooth) {
        state.station_number = 0;
        state.station_total = 0;
        std::snprintf(state.title, sizeof(state.title), "Bluetooth");
    } else if (state.source == app::ui_contract::MediaSource::Dlna) {
        state.station_number = 0;
        state.station_total = 0;
        std::snprintf(state.title, sizeof(state.title), "DLNA");
        if (dlna.copySnapshot(dlna_snapshot_scratch) &&
            dlna_snapshot_scratch.selected_server <
                dlna_snapshot_scratch.server_count) {
            std::snprintf(state.title, sizeof(state.title), "%s",
                          dlna_snapshot_scratch.servers[
                              dlna_snapshot_scratch.selected_server].name);
            state.station_total = static_cast<uint16_t>(std::min<uint32_t>(
                dlna_snapshot_scratch.total_matches, UINT16_MAX));
        }
    }
#if FUSIONBEAT_HAS_BLUETOOTH
    if (bluetooth_ready) {
        bluetooth.requestRole(
            state.source == app::ui_contract::MediaSource::Bluetooth
                ? audio::BluetoothModuleRole::Sink
                : audio::BluetoothModuleRole::Source);
    }
#endif

    static std::array<media::FavoriteReference,
                      app::FavoritesStore::kMaximumFavorites>
        favorite_references{};
    auto currentFavorite = [&]() {
        return state.station_number && favorite_index.contains(
            state.source, static_cast<uint16_t>(state.station_number - 1));
    };
    auto postFavoriteState = [&]() {
        app::UiEvent event{};
        event.kind = app::UiEventKind::FavoritesChanged;
        event.generation = state.generation;
        event.favorite = currentFavorite();
        app::post_ui(event);
    };
    auto rebuildFavoriteIndex = [&]() {
        size_t count = 0;
        for (size_t index = 0;
             index < catalog.count() && count < favorite_references.size(); ++index) {
            const net::Station* station = catalog.at(index);
            if (station && favorites.contains(
                    app::ui_contract::MediaSource::Web,
                    app::playbackIdentity(station->url))) {
                favorite_references[count++] = {
                    app::ui_contract::MediaSource::Web,
                    static_cast<uint16_t>(index)};
            }
        }
#if FUSIONBEAT_HAS_SD
        if (sd_card.mounted()) {
            for (size_t index = 0;
                 index < sd_card.trackCount() && count < favorite_references.size();
                 ++index) {
                if (sd_card.trackAt(index, sd_track_scratch) &&
                    favorites.contains(app::ui_contract::MediaSource::Sd,
                                       app::playbackIdentity(sd_track_scratch.path))) {
                    favorite_references[count++] = {
                        app::ui_contract::MediaSource::Sd,
                        static_cast<uint16_t>(index)};
                }
            }
        }
#endif
        if (!favorite_index.replace(favorite_references.data(), count)) {
            ESP_LOGE(kTag, "favorite UI index rebuild failed");
            return false;
        }
        ESP_LOGI(kTag, "favorite UI index: %u resolved item(s)",
                 static_cast<unsigned>(count));
        return true;
    };
    rebuildFavoriteIndex();
    playback_store.save(resume_state);
    playlist_web.updatePlaylistState(static_cast<uint16_t>(catalog.count()),
                                     radio_ready);
    playlist_web.updatePlayerState(state.station_number, false, radio_ready);
    postSelection(state, artwork);
    postMediaSource(state.source, state.generation);
    postQueueMode(state.source,
#if FUSIONBEAT_HAS_SD
                  state.source == app::ui_contract::MediaSource::Sd && sd_queue.shuffle(),
                  state.source == app::ui_contract::MediaSource::Sd
                      ? sd_repeat : app::ui_contract::RepeatMode::Off,
#else
                  false, app::ui_contract::RepeatMode::Off,
#endif
                  state.generation);
    postAudioOutput(settings.audioOutput(), state.generation);
    postFavoriteState();
    app::UiEvent status{};
    status.kind = app::UiEventKind::StatusChanged;
    status.generation = state.generation;
    if (reduced_mode && audio_ready) {
        status.text_id = app::TextId::ReducedMode;
    } else if (radio_ready) {
        status.text_id = app::TextId::DacReady;
    } else if (wifi_status != ESP_OK) {
        status.text_id = app::TextId::WifiInitFailedFormat;
        std::snprintf(status.text, sizeof(status.text), "%s", esp_err_to_name(wifi_status));
    } else if (!playlist_ready) {
        status.text_id = app::TextId::PlaylistUnavailable;
    } else if (audio_ready) {
        status.text_id = app::TextId::RadioTaskInitFailed;
    } else {
        status.text_id = app::TextId::DacInitFailedFormat;
        std::snprintf(status.text, sizeof(status.text), "%s", esp_err_to_name(audio_status));
    }
    app::post_ui(status);
    app::UiEvent initial_volume{};
    initial_volume.kind = app::UiEventKind::VolumeChanged;
    initial_volume.generation = state.generation;
    initial_volume.volume_percent = volume_percent;
    initial_volume.muted = audio_muted;
    app::post_ui(initial_volume);
    playlist_web.updateVolumeState(volume_percent, audio_muted);

#if FUSIONBEAT_HAS_BLUETOOTH
    app::BluetoothStop bluetooth_stop;
    uint32_t bluetooth_revision = UINT32_MAX;
    uint32_t bluetooth_metadata_revision = UINT32_MAX;
    uint32_t bluetooth_settings_revision = UINT32_MAX;
    bool bluetooth_initial_settings_refresh_requested = false;
    bluetooth.copySnapshot(bluetooth_snapshot_scratch);
    const audio::BluetoothSnapshot& initial_bluetooth =
        bluetooth_snapshot_scratch;
    bool bluetooth_restore_ready = false;
    postBluetoothState(initial_bluetooth, state.generation);
    postBluetoothSettings(initial_bluetooth, state.generation);
    if (state.source == app::ui_contract::MediaSource::Bluetooth && bluetooth_ready) {
        output.setPlayingStatus(app::TextId::BluetoothPlaying);
        output.setStreamRate(initial_bluetooth.sample_rate_hz
                                 ? initial_bluetooth.sample_rate_hz
                                 : board::kBtI2sSampleRate);
        const bool output_ready = transitionOutput(
            output, audio::OutputMode::Bluetooth, "restore Bluetooth source");
        if (!output_ready || !bluetooth.start(output.epoch())) {
            transitionOutput(output, audio::OutputMode::Off,
                             "Bluetooth restore failed");
            postStatus(app::TextId::BluetoothInitFailed, state.generation);
        } else {
            bluetooth_restore_ready = true;
            bluetooth.copySnapshot(bluetooth_snapshot_scratch);
            postStatus(bluetoothStatusText(bluetooth_snapshot_scratch),
                       state.generation);
        }
    }
#else
    app::UiEvent initial_bluetooth{};
    initial_bluetooth.kind = app::UiEventKind::BluetoothChanged;
    initial_bluetooth.bluetooth_available = false;
    app::post_ui(initial_bluetooth);
#endif

    // SmartStart is deliberately always enabled. Restore playback only after
    // the boot gate, source selection and audio workers are all ready, so a
    // saved "playing" state can never race Wi-Fi or decoder initialization.
    bool playback_restore_pending = false;
    int64_t playback_restore_deadline_us = 0;
    if (resume_state.playback_active) {
        bool restored = false;
        if (state.source == app::ui_contract::MediaSource::Web && radio_ready) {
            output.setPlayingStatus(app::TextId::RadioPlaying);
            restored = transitionOutput(output, audio::OutputMode::Radio,
                                        "SmartStart Web restore");
            if (restored) radio.setEnabled(true);
        }
#if FUSIONBEAT_HAS_SD
        else if (state.source == app::ui_contract::MediaSource::Sd &&
                 sd_task_ready && sd_card.trackCount() > 0) {
            output.setPlayingStatus(app::TextId::SdPlaying);
            restored = transitionOutput(output, audio::OutputMode::Radio,
                                        "SmartStart SD restore");
            if (restored) sd_player.setEnabled(true);
        }
#endif
#if FUSIONBEAT_HAS_BLUETOOTH
        else if (state.source == app::ui_contract::MediaSource::Bluetooth &&
                 bluetooth_ready && bluetooth_restore_ready) {
            // AVRCP confirmation is asynchronous. Keep the saved intent alive
            // for a short grace period instead of overwriting it with the
            // module's initial Paused snapshot.
            bluetooth.play();
            restored = true;
            playback_restore_pending = true;
            playback_restore_deadline_us = esp_timer_get_time() + 5000000;
        }
#endif
        else if (state.source == app::ui_contract::MediaSource::Dlna &&
                 dlna_ready) {
            // The compact queue recipe is rebuilt asynchronously from the
            // selected MediaServer. Preserve the saved play intent until that
            // worker reports QueueReady instead of immediately persisting the
            // temporary boot-time Paused state.
            playback_restore_pending = true;
            playback_restore_deadline_us = esp_timer_get_time() + 30000000;
        }
        if (state.source != app::ui_contract::MediaSource::Bluetooth) {
            state.playback = restored ? app::Playback::Playing
                                      : app::Playback::Paused;
#if FUSIONBEAT_HAS_BLUETOOTH
        } else if (initial_bluetooth.state ==
                   audio::BluetoothPlaybackState::Playing) {
            state.playback = app::Playback::Playing;
            playback_restore_pending = false;
#endif
        } else {
            state.playback = app::Playback::Paused;
        }

        app::UiEvent playback_event{};
        playback_event.kind = app::UiEventKind::PlaybackChanged;
        playback_event.generation = state.generation;
        playback_event.playback = state.playback;
        app::post_ui(playback_event);
        playlist_web.updatePlayerState(
            state.station_number, state.playback == app::Playback::Playing,
            radio_ready);
        if (state.playback == app::Playback::Playing) {
            app::TextId restore_status = app::TextId::ConnectingRadio;
            if (state.source == app::ui_contract::MediaSource::Sd) {
                restore_status = app::TextId::SdStarting;
            }
#if FUSIONBEAT_HAS_BLUETOOTH
            else if (state.source ==
                     app::ui_contract::MediaSource::Bluetooth) {
                restore_status = bluetoothStatusText(
                    bluetooth_snapshot_scratch);
            }
#endif
            postStatus(restore_status, state.generation);
        }
        ESP_LOGI(kTag, "SmartStart restore: source=%u requested=1 active=%u pending=%u",
                 static_cast<unsigned>(state.source),
                 static_cast<unsigned>(state.playback == app::Playback::Playing),
                 static_cast<unsigned>(playback_restore_pending));
    }

    int64_t next_telemetry_us = 0;
    int64_t next_playback_checkpoint_us =
        esp_timer_get_time() + kPlaybackCheckpointIntervalUs;
    int64_t volume_save_due_us = 0;
    bool volume_save_pending = false;
    int64_t equalizer_save_due_us = 0;
    bool equalizer_save_pending = false;
    size_t dlna_failed_tracks = 0;
    auto rememberDlnaPosition = [&](uint32_t position_ms) {
        resume_state.dlna_position_ms = position_ms;
    };
#if FUSIONBEAT_HAS_SD
    size_t sd_failed_tracks = 0;
    int64_t next_sd_media_check_us = sd_card.mounted()
        ? esp_timer_get_time() + kSdPresenceProbeIntervalUs : 0;

    auto rememberSdPosition = [&](uint32_t position_ms) {
        // This path is also used while the decoder is reading. Do not touch
        // FAT/SPI here; identity and index are captured at safe selection
        // boundaries by rememberSdSelection().
        resume_state.sd_position_ms = position_ms > kResumeSafetyRewindMs
            ? position_ms - kResumeSafetyRewindMs : 0;
    };

    auto rememberSdSelection = [&](size_t index, uint32_t position_ms = 0) {
        if (!sd_card.trackAt(index, sd_track_scratch)) return;
        resume_state.sd_index = static_cast<uint16_t>(index);
        resume_state.sd_identity = app::playbackIdentity(sd_track_scratch.path);
        resume_state.sd_position_ms = position_ms;
    };

    auto handleSdRemoval = [&](esp_err_t cause) {
        const uint32_t lost_position = sd_player.positionMs();
        resume_state.sd_position_ms = lost_position > kResumeSafetyRewindMs
            ? lost_position - kResumeSafetyRewindMs : 0;
        playback_store.save(resume_state);
        sd_player.setEnabled(false);
        if ((state.playback == app::Playback::Playing || tone_active) && audio_ready) {
            transitionOutput(output, audio::OutputMode::Off, "SD card removed");
        }
        if (!sd_player.waitIdle(pdMS_TO_TICKS(1500))) {
            ESP_LOGW(kTag, "SD player did not stop after removal; unmount deferred");
            return false;
        }

        const bool tone_was_active = tone_active;
        tone_active = false;
        resume_playback_after_standby = false;
        sd_card.unmount();
        sd_queue.configure(0);
        sd_failed_tracks = 0;
        ++state.generation;
        state.playback = app::Playback::Paused;
        state.station_number = 0;
        state.station_total = 0;
        state.title[0] = '\0';
        rebuildFavoriteIndex();
        postSelection(state, artwork);
        postFavoriteState();

        app::UiEvent event{};
        event.generation = state.generation;
        event.kind = app::UiEventKind::PlaybackChanged;
        event.playback = state.playback;
        app::post_ui(event);
        if (tone_was_active) {
            event.kind = app::UiEventKind::ToneChanged;
            event.playback = app::Playback::Stopped;
            app::post_ui(event);
        }
        event.kind = app::UiEventKind::MetadataChanged;
        event.text_id = app::TextId::NoTrackInfo;
        app::post_ui(event);
        postStatus(app::TextId::SdCardRemoved, state.generation);
        next_sd_media_check_us = esp_timer_get_time() + kSdReconnectIntervalUs;
        ESP_LOGW(kTag, "SD card removed or unavailable: %s",
                 esp_err_to_name(cause));
        return true;
    };

    auto rebuildReinsertedSd = [&]() {
        postStatus(app::TextId::SdCardScanning, state.generation);
        const esp_err_t scan_result = sd_card.scan();
        if (scan_result != ESP_OK) {
            ESP_LOGW(kTag, "SD card reinsert scan failed: %s",
                     esp_err_to_name(scan_result));
            sd_card.unmount();
            next_sd_media_check_us = esp_timer_get_time() + kSdReconnectIntervalUs;
            return false;
        }

        sd_failed_tracks = 0;
        ++state.generation;
        state.playback = app::Playback::Paused;
        state.station_total = static_cast<uint16_t>(sd_card.trackCount());
        bool identity_matched = false;
        const size_t restored_index = state.station_total
            ? resolveSdTrack(identity_matched) : 0;
        if (!identity_matched) resume_state.sd_position_ms = 0;
        state.station_number = state.station_total
            ? static_cast<uint16_t>(restored_index + 1) : 0;
        if (!sd_queue.setShuffle(resume_state.sd_shuffle) ||
            !sd_queue.configure(sd_card.trackCount(), restored_index)) {
            sd_queue.setShuffle(false);
            resume_state.sd_shuffle = false;
            sd_queue.configure(sd_card.trackCount(), restored_index);
        }
        if (state.station_number) {
            if (!sd_card.trackAt(restored_index, sd_track_scratch) ||
                !sd_player.selectTrack(restored_index, state.generation,
                                       resume_state.sd_position_ms)) {
                ESP_LOGE(kTag, "SD card reinsert catalog could not restore track");
                sd_card.unmount();
                state.station_number = 0;
                state.station_total = 0;
                state.title[0] = '\0';
                next_sd_media_check_us = esp_timer_get_time() + kSdReconnectIntervalUs;
                return false;
            }
            std::snprintf(state.title, sizeof(state.title), "%s", sd_track_scratch.name);
            rememberSdSelection(restored_index, resume_state.sd_position_ms);
            playback_store.save(resume_state);
        } else {
            state.title[0] = '\0';
        }
        rebuildFavoriteIndex();
        postSelection(state, artwork);
        postFavoriteState();
        postQueueMode(state.source, sd_queue.shuffle(), sd_repeat,
                      state.generation);
        app::UiEvent event{};
        event.kind = app::UiEventKind::PlaybackChanged;
        event.generation = state.generation;
        event.playback = state.playback;
        app::post_ui(event);
        if (state.station_total) {
            char count[16];
            std::snprintf(count, sizeof(count), "%u", state.station_total);
            postStatus(app::TextId::SdCardReinsertedFormat, state.generation, count);
        } else {
            postStatus(app::TextId::SdCardEmpty, state.generation);
        }
        next_sd_media_check_us = esp_timer_get_time() + kSdPresenceProbeIntervalUs;
        ESP_LOGI(kTag, "SD card reinserted and indexed: %u tracks",
                 state.station_total);
        return true;
    };
#endif

    auto startDlnaTrack = [&](size_t index, bool start,
                              const char* transition_reason,
                              uint32_t start_position_ms = 0) {
        if (!dlna_ready || index >= dlna.queueCount() ||
            !dlna.copyQueueTrack(index, dlna_track_scratch)) {
            ESP_LOGW(kTag, "DLNA track selection is no longer available: %u",
                     static_cast<unsigned>(index + 1));
            return false;
        }

        // The same worker also plays Web radio.  Wait for its previous HTTP
        // transaction to release all decoder state before publishing the next
        // finite DLNA resource.
        radio.setEnabled(false);
        if (!radio.waitIdle(pdMS_TO_TICKS(2500))) {
            ESP_LOGW(kTag, "DLNA decoder did not stop before track switch");
            return false;
        }

        bool output_ready = true;
        if (start) {
            output.setPlayingStatus(app::TextId::DlnaPlaying);
            output_ready = transitionOutput(output, audio::OutputMode::Radio,
                                            transition_reason);
        }
        const uint32_t next_generation = state.generation + 1;
        if (dlna_track_scratch.duration_ms &&
            start_position_ms >= dlna_track_scratch.duration_ms) {
            start_position_ms = 0;
        }
        if (!radio.selectDlnaTrack(dlna_track_scratch, index,
                                   next_generation, start_position_ms)) {
            return false;
        }

        state.generation = next_generation;
        state.station_number = static_cast<uint16_t>(index + 1);
        state.station_total = static_cast<uint16_t>(dlna.queueCount());
        std::snprintf(state.title, sizeof(state.title), "%s",
                      dlna_context_title[0] ? dlna_context_title : "DLNA");
        state.playback = start && output_ready
            ? app::Playback::Playing : app::Playback::Paused;
        resume_state.dlna_index = static_cast<uint16_t>(std::min<size_t>(
            index, UINT16_MAX));
        resume_state.dlna_position_ms = start_position_ms;
        playback_store.save(resume_state);
        postSelection(state, artwork);

        app::UiEvent& metadata = dlna_ui_event_scratch;
        metadata = {};
        metadata.kind = app::UiEventKind::MetadataChanged;
        metadata.generation = state.generation;
        metadata.metadata_structured = true;
        std::snprintf(metadata.text, sizeof(metadata.text), "%s",
                      dlna_track_scratch.artist);
        std::snprintf(metadata.secondary_text,
                      sizeof(metadata.secondary_text), "%s",
                      dlna_track_scratch.title);
        app::post_ui(metadata);

        app::UiEvent& progress = dlna_ui_event_scratch;
        progress = {};
        progress.kind = app::UiEventKind::PlaybackProgress;
        progress.generation = state.generation;
        progress.position_ms = start_position_ms;
        progress.duration_ms = dlna_track_scratch.duration_ms;
        app::post_ui(progress);

        app::UiEvent& playback = dlna_ui_event_scratch;
        playback = {};
        playback.kind = app::UiEventKind::PlaybackChanged;
        playback.generation = state.generation;
        playback.playback = state.playback;
        app::post_ui(playback);
        // DLNA queue construction and boot-time reconstruction both finish
        // asynchronously and their command handlers intentionally return
        // early.  Publish the resulting state here as well so the WebUI does
        // not keep the boot-time `playing=false` value while audio is already
        // running.
        playlist_web.updatePlayerState(
            state.station_number,
            state.playback == app::Playback::Playing,
            radio_ready);
        if (state.playback == app::Playback::Playing) radio.setEnabled(true);
        postStatus(output_ready ? (start ? app::TextId::DlnaPlaying
                                         : app::TextId::DlnaReady)
                                : app::TextId::AudioTransitionFailed,
                   state.generation);
        ESP_LOGI(kTag, "DLNA track %u/%u: %s",
                 state.station_number, state.station_total,
                 dlna_track_scratch.resource_url);
        return output_ready;
    };

    auto pauseDlnaForNetworkOperation = [&](const char* reason) {
        if (state.source != app::ui_contract::MediaSource::Dlna ||
            state.playback != app::Playback::Playing) return true;
        rememberDlnaPosition(radio.dlnaPositionMs());
        playback_store.save(resume_state);
        radio.setEnabled(false);
        if (!radio.waitIdle(pdMS_TO_TICKS(2500))) return false;
        transitionOutput(output, audio::OutputMode::Off, reason);
        state.playback = app::Playback::Paused;
        app::UiEvent& event = dlna_ui_event_scratch;
        event = {};
        event.kind = app::UiEventKind::PlaybackChanged;
        event.generation = state.generation;
        event.playback = state.playback;
        app::post_ui(event);
        playlist_web.updatePlayerState(state.station_number, false, radio_ready);
        return true;
    };

    app::ui_contract::MediaSource equalizer_applied_source =
        app::ui_contract::MediaSource::Count;
    uint16_t equalizer_applied_station = UINT16_MAX;
    uint64_t equalizer_applied_playlist_revision = 0;
    static net::Station equalizer_station_scratch;
    auto applyPlaylistEqualizer = [&]() {
        const char* genre = "";
        if (state.source == app::ui_contract::MediaSource::Web &&
            state.station_number > 0 &&
            catalog.copyAt(state.station_number - 1,
                           equalizer_station_scratch)) {
            genre = equalizer_station_scratch.genre;
        }
        equalizer_settings = app::resolvePlaylistEqualizer(
            equalizer_settings, genre);
        output.setEqualizer(equalizer_settings);
        equalizer_applied_source = state.source;
        equalizer_applied_station = state.station_number;
        equalizer_applied_playlist_revision =
            state.source == app::ui_contract::MediaSource::Web
                ? catalog.playlistRevision() : 0;
        app::UiEvent event{};
        event.kind = app::UiEventKind::EqualizerChanged;
        event.generation = state.generation;
        event.equalizer = equalizer_settings;
        app::post_ui(event);
        ESP_LOGI(kTag, "playlist equalizer genre=%s bands=%d,%d,%d,%d,%d",
                 genre[0] ? genre : "neutral",
                 equalizer_settings.bands_db[0],
                 equalizer_settings.bands_db[1],
                 equalizer_settings.bands_db[2],
                 equalizer_settings.bands_db[3],
                 equalizer_settings.bands_db[4]);
    };

    while (true) {
        const int64_t now = esp_timer_get_time();
        if (equalizer_settings.preset == app::EqualizerPreset::Playlist) {
            const uint64_t playlist_revision =
                state.source == app::ui_contract::MediaSource::Web
                    ? catalog.playlistRevision() : 0;
            if (equalizer_applied_source != state.source ||
                equalizer_applied_station != state.station_number ||
                equalizer_applied_playlist_revision != playlist_revision) {
                applyPlaylistEqualizer();
            }
        }
        if (station_manager_active && now >= station_manager_deadline_us) {
            app::Command expired{};
            expired.kind = app::CommandKind::StationManagerSession;
            expired.enabled = false;
            if (!app::post_command(expired)) {
                station_manager_deadline_us = now + 1000000LL;
            }
        }
        if (firmware_update_active && !firmware_update_ready &&
            state.playback != app::Playback::Playing) {
            firmware_update_ready = true;
            playlist_web.updateFirmwareUpdateState(true, true);
            ESP_LOGI(kTag, "firmware update audio path is quiescent");
        }
        if (language_install_active && !language_install_ready &&
            state.playback != app::Playback::Playing) {
            language_install_ready = true;
            playlist_web.updateLanguageInstallState(true, true);
            ESP_LOGI(kTag, "language install audio path is quiescent");
        }
        led_strip.setPlaybackActive(state.playback == app::Playback::Playing &&
                                    !standby_active);
#if FUSIONBEAT_HAS_BLUETOOTH
        bluetooth.copySnapshot(bluetooth_snapshot_scratch);
        const audio::BluetoothSnapshot& bluetooth_snapshot =
            bluetooth_snapshot_scratch;
        const bool bt_source = bluetooth_snapshot.module_role == audio::BluetoothModuleRole::Source &&
            !bluetooth_snapshot.role_transitioning &&
            state.source != app::ui_contract::MediaSource::Bluetooth;
        const bool speaker_connected = bt_source &&
            (bluetooth_snapshot.connected_address[0] ||
             bluetooth_snapshot.state == audio::BluetoothPlaybackState::Connected ||
             bluetooth_snapshot.state == audio::BluetoothPlaybackState::Paused ||
             bluetooth_snapshot.state == audio::BluetoothPlaybackState::Playing);
        const auto bt_route = settings.audioOutput();
        const auto bt_now = esp_timer_get_time();
        bluetooth_stop.update(bt_now, bt_route, state.source, state.generation,
                              state.playback == app::Playback::Playing, speaker_connected,
                              !bt_source || standby_active);
        audio::BluetoothRemoteCommand remote_command{};
        while (bluetooth.popRemoteCommand(remote_command)) {
            if (bluetooth_snapshot.module_role !=
                    audio::BluetoothModuleRole::Source ||
                state.source == app::ui_contract::MediaSource::Bluetooth) {
                ESP_LOGW(kTag,
                         "ignored delayed Bluetooth Source remote command=%u",
                         static_cast<unsigned>(remote_command));
                continue;
            }
            app::Command command{};
            bool dispatch = true;
            switch (remote_command) {
            case audio::BluetoothRemoteCommand::Play:
                bluetooth_stop.cancel();
                dispatch = state.playback != app::Playback::Playing;
                command.kind = app::CommandKind::ToggleRadio;
                break;
            case audio::BluetoothRemoteCommand::Pause:
            case audio::BluetoothRemoteCommand::Stop:
                dispatch = state.playback == app::Playback::Playing &&
                           bt_route == app::ui_contract::AudioOutput::BluetoothOnly;
                if (state.playback == app::Playback::Playing && speaker_connected &&
                    bt_route == app::ui_contract::AudioOutput::DacAndBluetooth) {
                    bluetooth_stop.pause(bt_now);
                }
                command.kind = app::CommandKind::ToggleRadio;
                break;
            case audio::BluetoothRemoteCommand::Next:
                command.kind = app::CommandKind::NextStation;
                break;
            case audio::BluetoothRemoteCommand::Previous:
                command.kind = app::CommandKind::PreviousStation;
                break;
            case audio::BluetoothRemoteCommand::VolumeUp:
                command.kind = app::CommandKind::AdjustVolume;
                command.volume_delta = 5;
                break;
            case audio::BluetoothRemoteCommand::VolumeDown:
                command.kind = app::CommandKind::AdjustVolume;
                command.volume_delta = -5;
                break;
            default:
                dispatch = false;
                break;
            }
            if (dispatch && app::post_command(command)) {
                ESP_LOGI(kTag,
                         "Bluetooth Source remote command dispatched: %u",
                         static_cast<unsigned>(remote_command));
            } else if (dispatch) {
                ESP_LOGW(kTag,
                         "Bluetooth Source remote command queue full: %u",
                         static_cast<unsigned>(remote_command));
            }
        }
        if (!bluetooth_snapshot.settings_ready) {
            bluetooth_initial_settings_refresh_requested = false;
        } else if (!bluetooth_initial_settings_refresh_requested &&
                   !bluetooth_snapshot.settings_busy &&
                   bluetooth.requestSettingsRefresh()) {
            bluetooth_initial_settings_refresh_requested = true;
        }
        if (bluetooth_snapshot.settings_revision != bluetooth_settings_revision) {
            if (postBluetoothSettings(bluetooth_snapshot, state.generation)) {
                bluetooth_settings_revision = bluetooth_snapshot.settings_revision;
            }
        }
        if (bluetooth_snapshot.revision != bluetooth_revision) {
            bluetooth_revision = bluetooth_snapshot.revision;
            postBluetoothState(bluetooth_snapshot, state.generation);
            if (state.source == app::ui_contract::MediaSource::Bluetooth) {
                postStatus(bluetoothStatusText(bluetooth_snapshot),
                           state.generation);
                const app::Playback bluetooth_playback =
                    bluetooth_snapshot.state == audio::BluetoothPlaybackState::Playing
                        ? app::Playback::Playing : app::Playback::Paused;
                if (state.playback != bluetooth_playback) {
                    state.playback = bluetooth_playback;
                    app::UiEvent playback_event{};
                    playback_event.kind = app::UiEventKind::PlaybackChanged;
                    playback_event.generation = state.generation;
                    playback_event.playback = state.playback;
                    app::post_ui(playback_event);
                    playlist_web.updatePlayerState(
                        state.station_number,
                        state.playback == app::Playback::Playing, radio_ready);
                }

                if (bluetooth_snapshot.metadata_revision !=
                    bluetooth_metadata_revision) {
                    bluetooth_metadata_revision =
                        bluetooth_snapshot.metadata_revision;
                    std::snprintf(state.title, sizeof(state.title), "%s",
                                  bluetooth_snapshot.source[0]
                                      ? bluetooth_snapshot.source : "Bluetooth");
                    postSelection(state, artwork);
                    app::UiEvent metadata{};
                    metadata.kind = app::UiEventKind::MetadataChanged;
                    metadata.generation = state.generation;
                    metadata.metadata_structured = true;
                    if (bluetooth_snapshot.title[0] ||
                        bluetooth_snapshot.artist[0]) {
                        std::snprintf(metadata.text, sizeof(metadata.text), "%s",
                                      bluetooth_snapshot.artist);
                        std::snprintf(metadata.secondary_text,
                                      sizeof(metadata.secondary_text), "%s",
                                      bluetooth_snapshot.title);
                    } else {
                        metadata.text_id = app::TextId::NoTrackInfo;
                    }
                    app::post_ui(metadata);
                }

                app::UiEvent progress{};
                progress.kind = app::UiEventKind::PlaybackProgress;
                progress.generation = state.generation;
                progress.position_ms = bluetooth_snapshot.position_ms;
                progress.duration_ms = bluetooth_snapshot.duration_ms;
                app::post_ui(progress);

                if (bluetooth_snapshot.sample_rate_hz) {
                    app::UiEvent format{};
                    format.kind = app::UiEventKind::AudioFormatChanged;
                    format.generation = state.generation;
                    format.sample_rate_hz = bluetooth_snapshot.sample_rate_hz;
                    format.bits_per_sample = bluetooth_snapshot.bits_per_sample;
                    format.channels = 2;
                    std::snprintf(format.text, sizeof(format.text), "%s",
                                  bluetooth_snapshot.codec[0]
                                      ? bluetooth_snapshot.codec : "Bluetooth");
                    app::post_ui(format);
                }
            }
        }
#endif
        if (playback_restore_pending &&
            state.playback == app::Playback::Playing) {
            playback_restore_pending = false;
        } else if (playback_restore_pending &&
                   now >= playback_restore_deadline_us) {
            playback_restore_pending = false;
            ESP_LOGW(kTag, "SmartStart asynchronous restore timed out (source=%u)",
                     static_cast<unsigned>(state.source));
        }

        // Capture every stable player transition, including touch, encoder,
        // IR, WebUI and Bluetooth AVRCP changes. Soft standby is intentionally
        // excluded: its Paused state is temporary and wake must restore the
        // pre-standby intent.
        if (!standby_active && !station_manager_active &&
            !firmware_update_active && !language_install_active &&
            !playback_restore_pending) {
            const bool playback_active =
                state.playback == app::Playback::Playing;
            if (resume_state.playback_active != playback_active) {
                resume_state.playback_active = playback_active;
                playback_store.save(resume_state);
            }
        }
        if (!reduced_mode && web_ready) {
            if (!radio.wifiConnected()) web_address_logged = false;
            else if (!web_address_logged) web_address_logged = playlist_web.logAddress();
        }
        if (now >= next_telemetry_us) {
            battery.sampleIfDue(now);
            const hal::BatteryReading battery_reading = battery.reading();
            app::UiEvent telemetry{};
            telemetry.kind = app::UiEventKind::TelemetryChanged;
            telemetry.pcm_percent = output.pcmFillPercent();
            telemetry.battery_available = battery_reading.available;
            telemetry.battery_percent = battery_reading.percent;
            telemetry.battery_voltage_mv = battery_reading.voltage_mv;
            telemetry.battery_charging = battery_reading.charging;
            telemetry.battery_vbus_present = battery_reading.vbus_present;
            wifi_ap_record_t access_point{};
            telemetry.wifi_connected = !reduced_mode && esp_wifi_sta_get_ap_info(&access_point) == ESP_OK;
            if (telemetry.wifi_connected) {
                telemetry.wifi_rssi_dbm = access_point.rssi;
                const size_t ssid_length = strnlen(
                    reinterpret_cast<const char*>(access_point.ssid),
                    sizeof(access_point.ssid));
                const size_t ssid_copy = std::min(
                    ssid_length, sizeof(telemetry.text) - 1);
                std::memcpy(telemetry.text, access_point.ssid, ssid_copy);
                telemetry.text[ssid_copy] = '\0';

                esp_netif_ip_info_t ip{};
                esp_netif_t* station =
                    esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
                if (station && esp_netif_get_ip_info(station, &ip) == ESP_OK &&
                    ip.ip.addr != 0) {
                    std::snprintf(telemetry.secondary_text,
                                  sizeof(telemetry.secondary_text),
                                  IPSTR, IP2STR(&ip.ip));
                }
            }
            app::post_ui(telemetry);
            next_telemetry_us = now + 1000000;
        }
        const int bt_trim = audio::bluetoothOutputTrimDb.load();
        if (bt_trim != observed_bt_trim) {
            observed_bt_trim = bt_trim;
            bt_trim_save_due_us = now + 1000000;
        }
        if (bt_trim_save_due_us && now >= bt_trim_save_due_us) {
            if (settings.setBtTrim(observed_bt_trim)) bt_trim_save_due_us = 0;
            else {
                postStatus(app::TextId::SettingsSaveFailed, state.generation);
                bt_trim_save_due_us = now + 10000000;
            }
        }
        if (volume_save_pending && now >= volume_save_due_us) {
            volume_save_pending = false;
            if (!settings.setVolume(volume_percent)) {
                app::UiEvent event{};
                event.kind = app::UiEventKind::StatusChanged;
                event.generation = state.generation;
                event.text_id = app::TextId::SettingsSaveFailed;
                app::post_ui(event);
            }
        }
        if (equalizer_save_pending && now >= equalizer_save_due_us) {
            equalizer_save_pending = false;
            if (!settings.setEqualizerSettings(equalizer_settings)) {
                postStatus(app::TextId::SettingsSaveFailed, state.generation);
            }
        }
        if (now >= next_playback_checkpoint_us) {
            next_playback_checkpoint_us = now + kPlaybackCheckpointIntervalUs;
#if FUSIONBEAT_HAS_SD
            if (state.source == app::ui_contract::MediaSource::Sd &&
                state.playback == app::Playback::Playing) {
                rememberSdPosition(sd_player.positionMs());
                playback_store.save(resume_state);
            }
#endif
            if (state.source == app::ui_contract::MediaSource::Dlna &&
                state.playback == app::Playback::Playing) {
                rememberDlnaPosition(radio.dlnaPositionMs());
                playback_store.save(resume_state);
            }
        }
#if FUSIONBEAT_HAS_SD
        if (state.source == app::ui_contract::MediaSource::Sd &&
            now >= next_sd_media_check_us) {
            if (sd_card.mounted()) {
                next_sd_media_check_us = now + kSdPresenceProbeIntervalUs;
                // CMD13 and file reads must never overlap on the same card.
                // Paused players are parked before this path becomes eligible.
                if (sd_player.mediaAccessIdle()) {
                    const esp_err_t media_status = sd_card.probe();
                    if (media_status != ESP_OK) handleSdRemoval(media_status);
                }
            } else {
                next_sd_media_check_us = now + kSdReconnectIntervalUs;
                if (sd_card.tryMount() == ESP_OK) rebuildReinsertedSd();
            }
        }
#endif
        app::Command command{};
#if FUSIONBEAT_HAS_BLUETOOTH
        // Consume here rather than queuing a delayed toggle that could restart playback.
        if ((bt_route != app::ui_contract::AudioOutput::BluetoothOnly || !bluetooth_snapshot.settings_busy) &&
            bluetooth_stop.take(bt_now) && state.playback == app::Playback::Playing) {
            ESP_LOGI(kTag, "Bluetooth output stop: %s", speaker_connected ? "remote pause" : "disconnected");
            command.kind = app::CommandKind::ToggleRadio;
        } else
#endif
        if (!app::receive_command(command, pdMS_TO_TICKS(250))) continue;
        if (command.kind == app::CommandKind::StationManagerSession) {
            if (command.enabled) {
                // A lease prevents a crashed or disconnected desktop tool from
                // leaving the player paused behind a permanent modal screen.
                station_manager_deadline_us =
                    esp_timer_get_time() + 5 * 60 * 1000000LL;
                if (!station_manager_active) {
                    station_manager_active = true;
                    resume_playback_after_station_manager =
                        state.playback == app::Playback::Playing;
                    playlist_web.updateStationManagerState(true);
                    app::UiEvent event{};
                    event.kind =
                        app::UiEventKind::StationManagerSessionChanged;
                    event.generation = state.generation;
                    event.station_manager_active = true;
                    app::post_ui(event);
                    if (resume_playback_after_station_manager) {
                        if (!app::post_command(
                                {app::CommandKind::ToggleRadio})) {
                            ESP_LOGW(kTag,
                                     "Station Manager could not queue playback pause");
                        }
                    }
                    ESP_LOGI(kTag, "Station Manager session started; resume=%u",
                             static_cast<unsigned>(
                                 resume_playback_after_station_manager));
                }
            } else {
                if (station_manager_active) {
                    station_manager_active = false;
                    station_manager_deadline_us = 0;
                    playlist_web.updateStationManagerState(false);
                    app::UiEvent event{};
                    event.kind =
                        app::UiEventKind::StationManagerSessionChanged;
                    event.generation = state.generation;
                    event.station_manager_active = false;
                    app::post_ui(event);
                    const bool resume =
                        resume_playback_after_station_manager &&
                        !standby_active &&
                        state.playback != app::Playback::Playing;
                    resume_playback_after_station_manager = false;
                    if (resume && !app::post_command(
                                      {app::CommandKind::ToggleRadio})) {
                        ESP_LOGW(kTag,
                                 "Station Manager could not queue playback resume");
                    }
                    ESP_LOGI(kTag, "Station Manager session ended; resume=%u",
                             static_cast<unsigned>(resume));
                } else {
                    playlist_web.updateStationManagerState(false);
                }
            }
            continue;
        }
        if (command.kind == app::CommandKind::FirmwareUpdateSession) {
            if (command.enabled) {
                if (!firmware_update_active) {
                    firmware_update_active = true;
                    firmware_update_ready = false;
                    led_strip.setMaintenanceActive(true);
                    resume_playback_after_firmware_update =
                        state.playback == app::Playback::Playing;
                    playlist_web.updateFirmwareUpdateState(true, false);
                    app::UiEvent event{};
                    event.kind = app::UiEventKind::FirmwareUpdateSessionChanged;
                    event.generation = state.generation;
                    event.firmware_update_active = true;
                    app::post_ui(event);
                    if (resume_playback_after_firmware_update) {
                        if (!app::post_command(
                                {app::CommandKind::ToggleRadio})) {
                            firmware_update_active = false;
                            resume_playback_after_firmware_update = false;
                            led_strip.setMaintenanceActive(false);
                            playlist_web.updateFirmwareUpdateState(false, false);
                            event.firmware_update_active = false;
                            app::post_ui(event);
                            ESP_LOGE(kTag,
                                     "firmware update could not queue playback stop");
                        }
                    } else {
                        firmware_update_ready = true;
                        playlist_web.updateFirmwareUpdateState(true, true);
                    }
                    ESP_LOGI(kTag, "firmware update session started; resume=%u",
                             static_cast<unsigned>(
                                 resume_playback_after_firmware_update));
                }
            } else if (firmware_update_active) {
                firmware_update_active = false;
                firmware_update_ready = false;
                led_strip.setMaintenanceActive(false);
                playlist_web.updateFirmwareUpdateState(false, false);
                app::UiEvent event{};
                event.kind = app::UiEventKind::FirmwareUpdateSessionChanged;
                event.generation = state.generation;
                event.firmware_update_active = false;
                app::post_ui(event);
                const bool resume = resume_playback_after_firmware_update &&
                                    !standby_active &&
                                    state.playback != app::Playback::Playing;
                resume_playback_after_firmware_update = false;
                if (resume && !app::post_command(
                                  {app::CommandKind::ToggleRadio})) {
                    ESP_LOGW(kTag,
                             "firmware update could not queue playback resume");
                }
                ESP_LOGI(kTag, "firmware update session ended; resume=%u",
                         static_cast<unsigned>(resume));
            } else {
                playlist_web.updateFirmwareUpdateState(false, false);
            }
            continue;
        }
        if (command.kind == app::CommandKind::LanguageInstallSession) {
            if (command.enabled) {
                if (!language_install_active) {
                    language_install_active = true;
                    language_install_ready = false;
                    resume_playback_after_language_install =
                        state.playback == app::Playback::Playing;
                    playlist_web.updateLanguageInstallState(true, false);
                    app::UiEvent event{};
                    event.kind =
                        app::UiEventKind::LanguageInstallSessionChanged;
                    event.generation = state.generation;
                    event.language_install_active = true;
                    app::post_ui(event);
                    if (resume_playback_after_language_install) {
                        if (!app::post_command(
                                {app::CommandKind::ToggleRadio})) {
                            language_install_active = false;
                            resume_playback_after_language_install = false;
                            playlist_web.updateLanguageInstallState(false,
                                                                    false);
                            event.language_install_active = false;
                            app::post_ui(event);
                            ESP_LOGE(kTag,
                                     "language install could not queue playback stop");
                        }
                    } else {
                        language_install_ready = true;
                        playlist_web.updateLanguageInstallState(true, true);
                    }
                    ESP_LOGI(kTag, "language install session started; resume=%u",
                             static_cast<unsigned>(
                                 resume_playback_after_language_install));
                }
            } else if (language_install_active) {
                language_install_active = false;
                language_install_ready = false;
                playlist_web.updateLanguageInstallState(false, false);
                app::UiEvent event{};
                event.kind = app::UiEventKind::LanguageInstallSessionChanged;
                event.generation = state.generation;
                event.language_install_active = false;
                app::post_ui(event);
                const bool resume = resume_playback_after_language_install &&
                                    !standby_active &&
                                    state.playback != app::Playback::Playing;
                resume_playback_after_language_install = false;
                if (resume && !app::post_command(
                                  {app::CommandKind::ToggleRadio})) {
                    ESP_LOGW(kTag,
                             "language install could not queue playback resume");
                }
                ESP_LOGI(kTag, "language install session ended; resume=%u",
                         static_cast<unsigned>(resume));
            } else {
                playlist_web.updateLanguageInstallState(false, false);
            }
            continue;
        }
        if (command.kind == app::CommandKind::SetAlarm) {
            if (!alarms.setProfile(command.alarm_index, command.alarm)) {
                app::UiEvent event{};
                event.kind = app::UiEventKind::AlarmConfigChanged;
                event.alarm_index = command.alarm_index;
                event.text_id = app::TextId::AlarmSaveFailed;
                const app::AlarmStore::Snapshot snapshot = alarm_store.snapshot();
                if (command.alarm_index < snapshot.size()) {
                    event.alarm = snapshot[command.alarm_index];
                }
                app::post_ui(event);
            }
            continue;
        }
        if (command.kind == app::CommandKind::TriggerAlarm) {
            if (reduced_mode && command.alarm.media_mode == app::AlarmMediaMode::WebStation) continue;
            if (standby_active) {
                standby_active = false;
                clock_tts.setSuspended(false);
                resume_playback_after_standby = false;
                app::UiEvent event{};
                event.kind = app::UiEventKind::StandbyChanged;
                event.generation = state.generation;
                event.standby = false;
                app::post_ui(event);
            }
            app::Command volume{};
            volume.kind = app::CommandKind::RampAlarmVolume;
            volume.volume_percent = command.alarm.fade_seconds
                ? std::min<uint8_t>(5, command.alarm.volume_percent)
                : command.alarm.volume_percent;
            app::post_command(volume);

            if (command.alarm.media_mode == app::AlarmMediaMode::WebStation) {
                if (state.source != app::ui_contract::MediaSource::Web) {
                    app::Command source{};
                    source.kind = app::CommandKind::SetSource;
                    source.media_source = app::ui_contract::MediaSource::Web;
                    app::post_command(source);
                }
                if (catalog.count()) {
                    app::Command play{};
                    play.kind = app::CommandKind::PlayStation;
                    play.media_source = app::ui_contract::MediaSource::Web;
                    const size_t requested =
                        command.alarm.station_index == app::kAlarmCurrentStation
                            ? resume_state.web_index
                            : command.alarm.station_index;
                    play.station_index = static_cast<uint16_t>(
                        std::min<size_t>(requested, catalog.count() - 1));
                    app::post_command(play);
                }
            } else if (state.playback != app::Playback::Playing) {
                app::post_command({app::CommandKind::ToggleRadio});
            }
            ESP_LOGI(kTag, "alarm %u playback requested: mode=%u station=%u",
                     static_cast<unsigned>(command.alarm_index + 1),
                     static_cast<unsigned>(command.alarm.media_mode),
                     command.alarm.station_index == app::kAlarmCurrentStation
                         ? 0U : static_cast<unsigned>(command.alarm.station_index + 1));
            continue;
        }
        if (command.kind == app::CommandKind::SnoozeAlarm ||
            command.kind == app::CommandKind::DismissAlarm ||
            command.kind == app::CommandKind::AlarmTimedOut) {
            const bool snooze = command.kind == app::CommandKind::SnoozeAlarm;
            const bool ended = snooze ? alarms.snooze()
                                      : alarms.dismiss(
                                            command.kind == app::CommandKind::AlarmTimedOut);
            if (ended && state.playback == app::Playback::Playing) {
                app::post_command({app::CommandKind::ToggleRadio});
            }
            continue;
        }
        const bool restart_requested = command.kind == app::CommandKind::Restart;
        if (restart_requested && (firmware_update_active || language_install_active)) {
            ESP_LOGW(kTag, "restart ignored during installation");
            continue;
        }
        if (restart_requested || command.kind == app::CommandKind::PowerButtonPressed) {
            if (!restart_requested && (standby_active ||
                settings.snapshot().power_button_action ==
                    app::PowerButtonAction::Standby)) {
                // A power press always wakes an already sleeping soft-standby
                // session. Otherwise it follows the persisted preference.
                command.kind = app::CommandKind::ToggleStandby;
            } else {
                const bool was_playing =
                    state.playback == app::Playback::Playing;
                const int64_t power_notice_started_us = esp_timer_get_time();
                if (!restart_requested) postPowerNotice(app::TextId::PoweringOff, state.generation);
                clock_tts.setSuspended(true);

                // Preserve the exact source intent before stopping workers.
                // SmartStart will restore this state after the deep-sleep reset.
                resume_state.source = state.source;
                resume_state.playback_active = was_playing;
                if (state.source == app::ui_contract::MediaSource::Dlna) {
                    rememberDlnaPosition(radio.dlnaPositionMs());
                }
#if FUSIONBEAT_HAS_SD
                if (state.source == app::ui_contract::MediaSource::Sd) {
                    sd_player.setPaused(true);
                    if (!sd_player.waitParked(pdMS_TO_TICKS(1000))) {
                        ESP_LOGW(kTag,
                                 "SD player did not park before deep sleep");
                    }
                    rememberSdPosition(sd_player.positionMs());
                }
#endif
                if (!playback_store.save(resume_state)) {
                    ESP_LOGW(kTag,
                             "playback state could not be saved before deep sleep");
                }

                if (state.source == app::ui_contract::MediaSource::Web ||
                    state.source == app::ui_contract::MediaSource::Dlna) {
                    radio.setEnabled(false);
                    if (!radio.waitIdle(pdMS_TO_TICKS(3000))) {
                        ESP_LOGW(kTag,
                                 "radio worker did not stop before deep sleep");
                    }
                }
#if FUSIONBEAT_HAS_SD
                if (state.source == app::ui_contract::MediaSource::Sd) {
                    sd_player.setEnabled(false);
                }
#endif
#if FUSIONBEAT_HAS_BLUETOOTH
                if (state.source ==
                    app::ui_contract::MediaSource::Bluetooth) {
                    if (was_playing) bluetooth.pause();
                    bluetooth.stop();
                }
#endif
                if (audio_ready) {
                    transitionOutput(output, audio::OutputMode::Off,
                                     "deep sleep");
                }
                state.playback = was_playing ? app::Playback::Paused
                                             : state.playback;
                tone_active = false;
                led_strip.setPlaybackActive(false);

                if (restart_requested) {
                    if (volume_save_pending && !settings.setVolume(volume_percent))
                        ESP_LOGW(kTag, "volume save failed before restart");
                    if (equalizer_save_pending && !settings.setEqualizerSettings(equalizer_settings))
                        ESP_LOGW(kTag, "EQ save failed before restart");
                    ESP_LOGI(kTag, "About: restart requested");
                    // Let the HTTP server finish sending the queued-command response.
                    vTaskDelay(pdMS_TO_TICKS(300));
                    esp_restart();
                }

                // Keep the translated modal visible for a predictable minimum
                // even when all audio workers stop immediately.
                waitForPowerNotice(power_notice_started_us);
                app::UiEvent sleep_event{};
                sleep_event.kind = app::UiEventKind::StandbyChanged;
                sleep_event.generation = state.generation;
                sleep_event.standby = true;
                app::post_ui(sleep_event);
                app::LedStripSettings sleeping_led =
                    settings.snapshot().led_strip;
                sleeping_led.enabled = false;
                led_strip.applySettings(sleeping_led);
                vTaskDelay(pdMS_TO_TICKS(150));

                const std::time_t next_alarm = alarms.nextTriggerEpoch();
                ESP_LOGI(kTag,
                         "power OFF: source=%u resume=%u next_alarm=%lld",
                         static_cast<unsigned>(state.source),
                         static_cast<unsigned>(was_playing),
                         static_cast<long long>(next_alarm));
                if (!hal::enterDeepSleep(next_alarm)) {
                    // A custom hardware profile without a valid wake source
                    // must never leave the unit in an unreachable state.
                    ESP_LOGE(kTag,
                             "deep sleep unavailable; restarting safely");
                    esp_restart();
                }
                continue;
            }
        }
        if (command.kind == app::CommandKind::ToggleStandby) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (!standby_active) {
                const int64_t power_notice_started_us = esp_timer_get_time();
                postPowerNotice(app::TextId::EnteringStandby,
                                state.generation);
                resume_playback_after_standby =
                    state.playback == app::Playback::Playing;
                if (state.source == app::ui_contract::MediaSource::Web) {
                    radio.setEnabled(false);
                } else if (state.source ==
                               app::ui_contract::MediaSource::Dlna) {
                    rememberDlnaPosition(radio.dlnaPositionMs());
                    playback_store.save(resume_state);
                    radio.setEnabled(false);
                    radio.waitIdle(pdMS_TO_TICKS(2500));
                }
#if FUSIONBEAT_HAS_SD
                else if (state.source == app::ui_contract::MediaSource::Sd &&
                         resume_playback_after_standby) {
                    sd_player.setPaused(true);
                    if (!sd_player.waitParked(pdMS_TO_TICKS(750))) {
                        ESP_LOGW(kTag, "SD player did not park before standby");
                    }
                    rememberSdPosition(sd_player.positionMs());
                    playback_store.save(resume_state);
                }
#endif
#if FUSIONBEAT_HAS_BLUETOOTH
                if (state.source == app::ui_contract::MediaSource::Bluetooth) {
                    if (resume_playback_after_standby) bluetooth.pause();
                    bluetooth.stop();
                }
#endif
                if ((resume_playback_after_standby || tone_active ||
                     state.source == app::ui_contract::MediaSource::Bluetooth) &&
                    audio_ready) {
                    transitionOutput(output, audio::OutputMode::Off, "soft standby");
                }
                if (resume_playback_after_standby) state.playback = app::Playback::Paused;
                tone_active = false;
                standby_active = true;
                clock_tts.setSuspended(true);

                waitForPowerNotice(power_notice_started_us);
                event.kind = app::UiEventKind::StandbyChanged;
                event.standby = true;
                app::post_ui(event);
                event.kind = app::UiEventKind::PlaybackChanged;
                event.playback = state.playback;
                app::post_ui(event);
                event.kind = app::UiEventKind::ToneChanged;
                event.playback = app::Playback::Stopped;
                app::post_ui(event);
                event.kind = app::UiEventKind::MetadataChanged;
                event.text_id = app::TextId::NoTrackInfo;
                app::post_ui(event);
                ESP_LOGI(kTag, "soft standby ON (resume playback=%d)",
                         resume_playback_after_standby);
            } else {
                standby_active = false;
                clock_tts.setSuspended(false);
                event.kind = app::UiEventKind::StandbyChanged;
                event.standby = false;
                app::post_ui(event);

                bool source_ready = state.source == app::ui_contract::MediaSource::Web &&
                                    radio_ready;
                source_ready = source_ready ||
                    (state.source == app::ui_contract::MediaSource::Dlna &&
                     dlna_queue.count() > 0);
#if FUSIONBEAT_HAS_SD
                source_ready = source_ready ||
                    (state.source == app::ui_contract::MediaSource::Sd &&
                     sd_task_ready && sd_card.trackCount() > 0);
#endif
#if FUSIONBEAT_HAS_BLUETOOTH
                source_ready = source_ready ||
                    (state.source == app::ui_contract::MediaSource::Bluetooth &&
                     bluetooth_ready);
#endif
                if (resume_playback_after_standby && source_ready) {
                    output.setPlayingStatus(
                        state.source == app::ui_contract::MediaSource::Sd
                            ? app::TextId::SdPlaying
                        : state.source == app::ui_contract::MediaSource::Bluetooth
                            ? app::TextId::BluetoothPlaying
                            : app::TextId::RadioPlaying);
                    bool transitioned = state.source ==
                                                app::ui_contract::MediaSource::Dlna
                        ? startDlnaTrack(dlna_queue.current(), true,
                                         "soft standby DLNA wake",
                                         resume_state.dlna_position_ms)
                        : transitionOutput(
                              output,
                              state.source ==
                                      app::ui_contract::MediaSource::Bluetooth
                                  ? audio::OutputMode::Bluetooth
                                  : audio::OutputMode::Radio,
                              "soft standby wake");
                    if (transitioned) {
                        if (state.source == app::ui_contract::MediaSource::Web) {
                            radio.setEnabled(true);
                        }
#if FUSIONBEAT_HAS_SD
                        else if (state.source == app::ui_contract::MediaSource::Sd) {
                            sd_player.setPaused(false);
                        }
#endif
#if FUSIONBEAT_HAS_BLUETOOTH
                        if (state.source == app::ui_contract::MediaSource::Bluetooth) {
                            transitioned = bluetooth.start(output.epoch());
                            if (transitioned) bluetooth.play();
                        }
#endif
                    }
                    state.playback = transitioned
                        ? app::Playback::Playing : app::Playback::Paused;
                    event.kind = app::UiEventKind::PlaybackChanged;
                    event.playback = state.playback;
                    app::post_ui(event);
                    if (!transitioned) {
                        event.kind = app::UiEventKind::StatusChanged;
                        event.text_id = app::TextId::AudioTransitionFailed;
                        app::post_ui(event);
                    }
                }
                ESP_LOGI(kTag, "soft standby OFF (playback=%s)",
                         state.playback == app::Playback::Playing ? "ON" : "OFF");
                resume_playback_after_standby = false;
            }
            playlist_web.updatePlayerState(
                state.station_number, state.playback == app::Playback::Playing,
                radio_ready);
            continue;
        }
        if (command.kind == app::CommandKind::ReloadStationLogos) {
            artwork.reloadAndRequest(
                state.source == app::ui_contract::MediaSource::Web &&
                        state.station_number
                    ? state.title : nullptr,
                state.generation);
            continue;
        }
        if (command.kind == app::CommandKind::ReloadWebPlaylist) {
            const bool restart_web_audio =
                state.source == app::ui_contract::MediaSource::Web &&
                state.playback == app::Playback::Playing;
            const uint64_t selected_identity = resume_state.web_identity;
            const size_t fallback_index = resume_state.web_index;

            radio.setEnabled(false);
            if (restart_web_audio && audio_ready) {
                transitionOutput(output, audio::OutputMode::Off,
                                 "playlist hot reload");
            }
            if (!radio.waitIdle(pdMS_TO_TICKS(5000))) {
                ESP_LOGE(kTag, "playlist hot reload cancelled: radio worker did not stop");
                if (restart_web_audio &&
                    transitionOutput(output, audio::OutputMode::Radio,
                                     "playlist reload rollback")) {
                    radio.setEnabled(true);
                }
                postStatus(app::TextId::PlaylistReloadFailed, state.generation);
                continue;
            }

            net::StationCatalog staged_catalog;
            media::PlaylistNameIndex::Builder staged_names{};
            bool staged_ready = staged_catalog.load() &&
                                web_playlist_names.beginBuild(staged_names);
            for (size_t index = 0;
                 staged_ready && index < staged_catalog.count(); ++index) {
                const net::Station* station = staged_catalog.at(index);
                staged_ready = station && web_playlist_names.append(
                    staged_names, station->name[0] == '.'
                                      ? station->name + 1 : station->name);
            }
            if (!staged_ready || !catalog.replaceWith(staged_catalog) ||
                !web_playlist_names.commit(staged_names)) {
                web_playlist_names.discard(staged_names);
                ESP_LOGE(kTag, "playlist hot reload failed; previous catalog retained");
                if (restart_web_audio &&
                    transitionOutput(output, audio::OutputMode::Radio,
                                     "playlist reload rollback")) {
                    radio.setEnabled(true);
                }
                postStatus(app::TextId::PlaylistReloadFailed, state.generation);
                continue;
            }

            size_t selected = std::min(fallback_index, catalog.count() - 1);
            if (selected_identity) {
                for (size_t index = 0; index < catalog.count(); ++index) {
                    const net::Station* station = catalog.at(index);
                    if (station && app::playbackIdentity(station->url) ==
                                       selected_identity) {
                        selected = index;
                        break;
                    }
                }
            }
            const net::Station* station = catalog.at(selected);
            ++state.generation;
            resume_state.web_index = static_cast<uint16_t>(selected);
            resume_state.web_identity = station
                ? app::playbackIdentity(station->url) : 0;
            web_station_number = station
                ? static_cast<uint16_t>(selected + 1) : 0;
            std::snprintf(web_title, sizeof(web_title), "%s",
                          station ? station->name : "");
            if (station) radio.selectStation(selected, state.generation);
            playback_store.save(resume_state);
            rebuildFavoriteIndex();

            radio_ready = audio_ready && radio_task_ready &&
                          wifi_status == ESP_OK && catalog.count() > 0;
            playlist_web.updatePlaylistState(
                static_cast<uint16_t>(catalog.count()), radio_ready);
            if (state.source == app::ui_contract::MediaSource::Web) {
                state.station_total = static_cast<uint16_t>(catalog.count());
                state.station_number = web_station_number;
                std::snprintf(state.title, sizeof(state.title), "%s", web_title);
                postSelection(state, artwork);
                postFavoriteState();
                app::UiEvent metadata{};
                metadata.kind = app::UiEventKind::MetadataChanged;
                metadata.generation = state.generation;
                metadata.text_id = app::TextId::NoTrackInfo;
                app::post_ui(metadata);
            }

            bool resumed = !restart_web_audio;
            if (restart_web_audio && radio_ready) {
                resumed = transitionOutput(output, audio::OutputMode::Radio,
                                           "playlist reload complete");
                if (resumed) radio.setEnabled(true);
                else state.playback = app::Playback::Paused;
            }
            playlist_web.updatePlayerState(
                state.station_number,
                state.playback == app::Playback::Playing && resumed,
                radio_ready);
            postStatus(resumed ? app::TextId::PlaylistReloaded
                               : app::TextId::AudioTransitionFailed,
                       state.generation);
            ESP_LOGI(kTag,
                     "playlist hot reload complete: stations=%u selected=%u resumed=%u",
                     static_cast<unsigned>(catalog.count()),
                     static_cast<unsigned>(web_station_number),
                     static_cast<unsigned>(resumed));
            continue;
        }
        if (command.kind == app::CommandKind::SetArtworkDetail) {
            album_artwork.setDetailVisible(command.enabled);
            continue;
        }
        const bool settings_command =
            command.kind == app::CommandKind::SetLanguage ||
            command.kind == app::CommandKind::SetTheme ||
            command.kind == app::CommandKind::SetAutomaticTheme ||
            command.kind == app::CommandKind::SetAutomaticBrightness ||
            command.kind == app::CommandKind::SetNamedaysEnabled ||
            command.kind == app::CommandKind::SetClockTtsSettings ||
            command.kind == app::CommandKind::SetDisplaySettings ||
            command.kind == app::CommandKind::SetCurrentDisplayBrightness ||
            command.kind == app::CommandKind::SetDisplayRotation ||
            command.kind == app::CommandKind::SetDisplayInversion ||
             command.kind == app::CommandKind::StartTouchCalibration ||
             command.kind == app::CommandKind::ResetTouchCalibration ||
            command.kind == app::CommandKind::SetPowerButtonAction ||
            command.kind == app::CommandKind::SetEqualizer ||
            command.kind == app::CommandKind::SetLedStripSettings ||
            command.kind == app::CommandKind::SetScreensaverActive ||
            command.kind == app::CommandKind::SetClockSettings ||
            command.kind == app::CommandKind::SetWeatherUnits ||
            command.kind == app::CommandKind::SetWeatherLocation;
        if (standby_active && !settings_command) {
            ESP_LOGI(kTag, "command %u ignored in soft standby",
                     static_cast<unsigned>(command.kind));
            continue;
        }
        if (command.kind == app::CommandKind::SetVolume ||
            command.kind == app::CommandKind::RampAlarmVolume ||
            command.kind == app::CommandKind::AdjustVolume ||
            command.kind == app::CommandKind::ToggleMute) {
            const uint8_t previous_volume = volume_percent;
            if (command.kind == app::CommandKind::ToggleMute) {
                audio_muted = !audio_muted;
            } else {
                const int requested = (command.kind == app::CommandKind::SetVolume ||
                                       command.kind == app::CommandKind::RampAlarmVolume)
                    ? command.volume_percent
                    : static_cast<int>(volume_percent) + command.volume_delta;
                volume_percent = static_cast<uint8_t>(std::clamp(requested, 0, 100));
                audio_muted = false;
            }
            output.setVolumePercent(volume_percent);
            output.setMuted(audio_muted);
            led_strip.notifyVolume(audio_muted ? 0 : volume_percent);
            app::UiEvent event{};
            event.kind = app::UiEventKind::VolumeChanged;
            event.generation = state.generation;
            event.volume_percent = volume_percent;
            event.muted = audio_muted;
            app::post_ui(event);
            playlist_web.updateVolumeState(volume_percent, audio_muted);
            if (volume_percent != previous_volume &&
                command.kind != app::CommandKind::RampAlarmVolume) {
                volume_save_pending = true;
                volume_save_due_us = esp_timer_get_time() + 1000000;
            }
            if (command.kind == app::CommandKind::ToggleMute) {
                ESP_LOGI(kTag, "master mute %s", audio_muted ? "ON" : "OFF");
            }
            continue;
        }
        if (command.kind == app::CommandKind::ToggleFavorite) {
            if (!state.station_number ||
                (state.source != app::ui_contract::MediaSource::Web &&
                 state.source != app::ui_contract::MediaSource::Sd)) {
                postStatus(app::TextId::NotAvailableYet, state.generation);
                continue;
            }
            const uint16_t selected = state.station_number - 1;
            const uint64_t identity =
                state.source == app::ui_contract::MediaSource::Web
                    ? resume_state.web_identity
                    : resume_state.sd_identity;
            bool favorite_now = currentFavorite();
            if (!identity ||
                !favorites.toggle(state.source, identity, favorite_now) ||
                !favorite_index.set(state.source, selected, favorite_now)) {
                postStatus(app::TextId::FavoriteSaveFailed, state.generation);
                continue;
            }
            postFavoriteState();
            postStatus(favorite_now ? app::TextId::FavoriteAdded
                                    : app::TextId::FavoriteRemoved,
                       state.generation);
            ESP_LOGI(kTag, "favorite %s: source=%u index=%u",
                     favorite_now ? "ON" : "OFF",
                     static_cast<unsigned>(state.source),
                     static_cast<unsigned>(selected + 1));
            continue;
        }
        if (command.kind == app::CommandKind::DlnaBuildQueue) {
            const bool playback_released =
                state.source != app::ui_contract::MediaSource::Dlna ||
                pauseDlnaForNetworkOperation("DLNA queue rebuild");
            const bool requested = dlna_ready && playback_released &&
                dlna.requestBuildQueue(command.dlna_object_id,
                                       command.dlna_selected_object_id,
                                       command.dlna_context_title);
            if (!requested) {
                postStatus(app::TextId::DlnaPlaybackFailed, state.generation);
            } else {
                std::snprintf(dlna_context_title, sizeof(dlna_context_title),
                              "%s", command.dlna_context_title[0]
                                  ? command.dlna_context_title : "DLNA");
                postStatus(app::TextId::DlnaQueueBuilding, state.generation);
            }
            continue;
        }
        if (command.kind == app::CommandKind::DlnaQueueReady) {
            if (command.playback_revision != dlna.queueRevision()) continue;
            const size_t count = dlna.queueCount();
            const size_t selected = command.enabled
                ? std::min<size_t>(resume_state.dlna_index,
                                   count ? count - 1 : 0)
                : dlna.queueSelected();
            const bool requested_shuffle = command.enabled
                ? resume_state.dlna_shuffle : false;
            dlna_queue.setShuffle(requested_shuffle);
            if (!count || selected >= count ||
                !dlna_queue.configure(count, selected)) {
                postStatus(app::TextId::DlnaPlaybackFailed, state.generation);
                continue;
            }
            if (!requested_shuffle && dlna_queue.shuffle()) {
                dlna_queue.setShuffle(false);
                dlna_queue.configure(count, selected);
            }
            dlna_repeat = command.enabled
                ? resume_state.dlna_repeat
                : app::ui_contract::RepeatMode::Off;
            dlna_failed_tracks = 0;
            std::snprintf(dlna_context_title, sizeof(dlna_context_title), "%s",
                          command.dlna_context_title[0]
                              ? command.dlna_context_title : "DLNA");
            resume_state.dlna_index = static_cast<uint16_t>(selected);
            resume_state.dlna_shuffle = dlna_queue.shuffle();
            resume_state.dlna_repeat = dlna_repeat;
            playback_store.save(resume_state);
            if (state.source != app::ui_contract::MediaSource::Dlna) continue;
            postQueueMode(state.source, dlna_queue.shuffle(), dlna_repeat,
                          state.generation);
            const bool should_start = command.enabled
                ? resume_state.playback_active : true;
            const uint32_t restore_position = command.enabled
                ? resume_state.dlna_position_ms : 0;
            if (!startDlnaTrack(selected, should_start,
                                command.enabled
                                    ? "DLNA saved queue restore"
                                    : "DLNA selection",
                                restore_position)) {
                state.playback = app::Playback::Paused;
                transitionOutput(output, audio::OutputMode::Off,
                                 "DLNA selection failed");
                postStatus(app::TextId::DlnaPlaybackFailed, state.generation);
            }
            playback_restore_pending = false;
            continue;
        }
        if (command.kind == app::CommandKind::DlnaQueueFailed) {
            if (state.source == app::ui_contract::MediaSource::Dlna) {
                playback_restore_pending = false;
                state.playback = app::Playback::Paused;
                transitionOutput(output, audio::OutputMode::Off,
                                 "DLNA queue build failed");
                app::UiEvent event{};
                event.kind = app::UiEventKind::PlaybackChanged;
                event.generation = state.generation;
                event.playback = state.playback;
                app::post_ui(event);
                postStatus(app::TextId::DlnaPlaybackFailed,
                           state.generation);
            }
            continue;
        }
        if (command.kind == app::CommandKind::SetSource) {
            using app::ui_contract::MediaSource;
            const MediaSource target = command.media_source;
            if (reduced_mode && app::ui_contract::requiresNetwork(target)) {
                postStatus(app::TextId::ReducedMode, state.generation);
                continue;
            }
            if (target == state.source) continue;

            if (target == MediaSource::Dlna) {
                if (!dlna_ready || !dlna.copySnapshot(dlna_snapshot_scratch) ||
                    dlna_snapshot_scratch.selected_server >=
                        dlna_snapshot_scratch.server_count) {
                    postStatus(app::TextId::DlnaSelectServer, state.generation);
                    continue;
                }
                const MediaSource previous_source = state.source;
                const bool was_playing =
                    state.playback == app::Playback::Playing;
                if (previous_source == MediaSource::Web) {
                    web_station_number = state.station_number;
                    std::snprintf(web_title, sizeof(web_title), "%s",
                                  state.title);
                    if (web_station_number &&
                        catalog.at(web_station_number - 1)) {
                        resume_state.web_index = web_station_number - 1;
                        resume_state.web_identity = app::playbackIdentity(
                            catalog.at(web_station_number - 1)->url);
                    }
                }
#if FUSIONBEAT_HAS_SD
                if (previous_source == MediaSource::Sd) {
                    rememberSdPosition(sd_player.positionMs());
                    playback_store.save(resume_state);
                    sd_player.setEnabled(false);
                    if (!sd_player.waitIdle(pdMS_TO_TICKS(750))) {
                        postStatus(app::TextId::SdPlaybackFailed,
                                   state.generation);
                        continue;
                    }
                    sd_card.unmount();
                    sd_queue.configure(0);
                    next_sd_media_check_us = 0;
                }
#endif
#if FUSIONBEAT_HAS_BLUETOOTH
                if (previous_source == MediaSource::Bluetooth) {
                    bluetooth.stop();
                    bluetooth.requestRole(audio::BluetoothModuleRole::Source);
                }
#endif
                radio.setEnabled(false);
                if (output.mode() != audio::OutputMode::Off && audio_ready) {
                    transitionOutput(output, audio::OutputMode::Off,
                                     "source -> DLNA browser");
                }
                tone_active = false;
                dlna_failed_tracks = 0;
                state.source = MediaSource::Dlna;
                resume_state.source = MediaSource::Dlna;
                state.playback = app::Playback::Paused;
                ++state.generation;
                if (!dlna.requestRestore()) postStatus(app::TextId::DlnaError, state.generation);
                const size_t saved_count = dlna.queueCount();
                size_t saved_index = 0;
                if (saved_count) {
                    saved_index = std::min<size_t>(
                        dlna_queue.count() ? dlna_queue.current()
                                           : resume_state.dlna_index,
                        saved_count - 1);
                    if (!dlna_queue.count()) {
                        dlna_queue.setShuffle(resume_state.dlna_shuffle);
                        dlna_queue.configure(saved_count, saved_index);
                    }
                    dlna_repeat = resume_state.dlna_repeat;
                    state.station_number = static_cast<uint16_t>(saved_index + 1);
                    state.station_total = static_cast<uint16_t>(
                        std::min<size_t>(saved_count, UINT16_MAX));
                    std::snprintf(dlna_context_title,
                                  sizeof(dlna_context_title), "%s",
                                  dlna_snapshot_scratch.queue_context_title[0]
                                      ? dlna_snapshot_scratch.queue_context_title
                                      : "DLNA");
                    std::snprintf(state.title, sizeof(state.title), "%s",
                                  dlna_context_title);
                } else {
                    dlna_queue.configure(0);
                    dlna_repeat = app::ui_contract::RepeatMode::Off;
                    state.station_number = 0;
                    state.station_total = static_cast<uint16_t>(
                        std::min<uint32_t>(dlna_snapshot_scratch.total_matches,
                                           UINT16_MAX));
                    std::snprintf(state.title, sizeof(state.title), "%s",
                                  dlna_snapshot_scratch.servers[
                                      dlna_snapshot_scratch.selected_server].name);
                }
                playback_store.save(resume_state);
                postMediaSource(state.source, state.generation);
                postFavoriteState();
                postQueueMode(state.source, dlna_queue.shuffle(), dlna_repeat,
                              state.generation);
                if (was_playing && saved_count) {
                    if (!startDlnaTrack(saved_index, true,
                                        "source -> DLNA resume",
                                        resume_state.dlna_position_ms)) {
                        postSelection(state, artwork);
                        app::UiEvent playback_event{};
                        playback_event.kind =
                            app::UiEventKind::PlaybackChanged;
                        playback_event.generation = state.generation;
                        playback_event.playback = state.playback;
                        app::post_ui(playback_event);
                        postStatus(app::TextId::DlnaPlaybackFailed,
                                   state.generation);
                    }
                } else {
                    postSelection(state, artwork);
                    app::UiEvent playback_event{};
                    playback_event.kind = app::UiEventKind::PlaybackChanged;
                    playback_event.generation = state.generation;
                    playback_event.playback = state.playback;
                    app::post_ui(playback_event);
                    postStatus(app::TextId::DlnaReady, state.generation);
                }
                ESP_LOGI(kTag, "source switched: %u -> DLNA (%s)",
                         static_cast<unsigned>(previous_source), state.title);
                continue;
            }

            if (target == MediaSource::Bluetooth) {
#if FUSIONBEAT_HAS_BLUETOOTH
                if (!bluetooth_ready) {
                    postStatus(app::TextId::BluetoothInitFailed, state.generation);
                    continue;
                }
                if (state.source == MediaSource::Web) {
                    web_station_number = state.station_number;
                    std::snprintf(web_title, sizeof(web_title), "%s", state.title);
                    if (web_station_number && catalog.at(web_station_number - 1)) {
                        resume_state.web_index = web_station_number - 1;
                        resume_state.web_identity = app::playbackIdentity(
                            catalog.at(web_station_number - 1)->url);
                    }
                    radio.setEnabled(false);
                }
                if (state.source == MediaSource::Dlna) {
                    rememberDlnaPosition(radio.dlnaPositionMs());
                    playback_store.save(resume_state);
                    radio.setEnabled(false);
                    radio.waitIdle(pdMS_TO_TICKS(2500));
                }
#if FUSIONBEAT_HAS_SD
                if (state.source == MediaSource::Sd) {
                    rememberSdPosition(sd_player.positionMs());
                    playback_store.save(resume_state);
                    sd_player.setEnabled(false);
                    if (!sd_player.waitIdle(pdMS_TO_TICKS(750))) {
                        postStatus(app::TextId::SdPlaybackFailed, state.generation);
                        continue;
                    }
                    sd_card.unmount();
                    sd_queue.configure(0);
                    next_sd_media_check_us = 0;
                }
#endif
                if (output.mode() != audio::OutputMode::Off) {
                    transitionOutput(output, audio::OutputMode::Off,
                                     "source -> Bluetooth");
                }
                tone_active = false;
                bluetooth.copySnapshot(bluetooth_snapshot_scratch);
                const audio::BluetoothSnapshot& snapshot =
                    bluetooth_snapshot_scratch;
                output.setStreamRate(snapshot.sample_rate_hz
                                         ? snapshot.sample_rate_hz
                                         : board::kBtI2sSampleRate);
                output.setPlayingStatus(app::TextId::BluetoothPlaying);
                const bool started = transitionOutput(
                    output, audio::OutputMode::Bluetooth, "Bluetooth source start") &&
                    bluetooth.start(output.epoch());
                if (!started) {
                    transitionOutput(output, audio::OutputMode::Off,
                                     "Bluetooth source start failed");
                    // SD has already been unmounted. Its hotplug path will
                    // repopulate the list if Bluetooth startup fails offline.
                    state.source = reduced_mode ? MediaSource::Sd : MediaSource::Web;
                    resume_state.source = state.source;
                    output.setPlayingStatus(reduced_mode ? app::TextId::SdPlaying
                                                         : app::TextId::RadioPlaying);
                    state.playback = app::Playback::Paused;
                    ++state.generation;
                    state.station_total = reduced_mode ? 0 : static_cast<uint16_t>(catalog.count());
                    state.station_number = reduced_mode ? 0 : web_station_number;
                    std::snprintf(state.title, sizeof(state.title), "%s", reduced_mode ? "SD" : web_title);
                    if (state.station_number) {
                        radio.selectStation(state.station_number - 1, state.generation);
                    }
                    playback_store.save(resume_state);
                    postSelection(state, artwork);
                    postMediaSource(state.source, state.generation);
                    postStatus(app::TextId::BluetoothInitFailed, state.generation);
                    continue;
                }

                state.source = MediaSource::Bluetooth;
                resume_state.source = MediaSource::Bluetooth;
                state.playback = snapshot.state ==
                                         audio::BluetoothPlaybackState::Playing
                    ? app::Playback::Playing : app::Playback::Paused;
                ++state.generation;
                state.station_number = 0;
                state.station_total = 0;
                std::snprintf(state.title, sizeof(state.title), "%s",
                              snapshot.source[0] ? snapshot.source : "Bluetooth");
                playback_store.save(resume_state);
                bluetooth_revision = UINT32_MAX;
                bluetooth_metadata_revision = UINT32_MAX;
                postSelection(state, artwork);
                postMediaSource(state.source, state.generation);
                postFavoriteState();
                postQueueMode(state.source, false,
                              app::ui_contract::RepeatMode::Off,
                              state.generation);
                app::UiEvent playback_event{};
                playback_event.kind = app::UiEventKind::PlaybackChanged;
                playback_event.generation = state.generation;
                playback_event.playback = state.playback;
                app::post_ui(playback_event);
                bluetooth.copySnapshot(bluetooth_snapshot_scratch);
                postStatus(bluetoothStatusText(bluetooth_snapshot_scratch),
                           state.generation);
                ESP_LOGI(kTag, "source switched: Bluetooth");
#else
                postStatus(app::TextId::BluetoothUnavailable, state.generation);
#endif
                continue;
            }

            if (target == MediaSource::Sd) {
#if FUSIONBEAT_HAS_SD
                postStatus(app::TextId::SdCardScanning, state.generation);
                const esp_err_t mount_result = sd_card.mount();
                if (mount_result != ESP_OK) {
                    postStatus(app::TextId::SdCardMissing, state.generation);
                    continue;
                }

                // Mount first so a missing card never interrupts a playing web
                // stream. Once present, stop the old producer before the scan.
                const MediaSource previous_source = state.source;
                const bool was_playing = state.playback == app::Playback::Playing;
                if (previous_source == MediaSource::Dlna) {
                    rememberDlnaPosition(radio.dlnaPositionMs());
                    playback_store.save(resume_state);
                }
                radio.setEnabled(false);
#if FUSIONBEAT_HAS_BLUETOOTH
                if (previous_source == MediaSource::Bluetooth) bluetooth.stop();
#endif
                if (output.mode() != audio::OutputMode::Off && audio_ready) {
                    transitionOutput(output, audio::OutputMode::Off, "source -> SD");
                }
                tone_active = false;
                state.playback = app::Playback::Paused;
                app::UiEvent playback_event{};
                playback_event.kind = app::UiEventKind::PlaybackChanged;
                playback_event.generation = state.generation;
                playback_event.playback = state.playback;
                app::post_ui(playback_event);

                const esp_err_t scan_result = sd_card.scan();
                if (scan_result != ESP_OK) {
                    sd_card.unmount();
                    postStatus(app::TextId::SdCardMissing, state.generation);
                    if (previous_source == MediaSource::Web && was_playing &&
                        radio_ready &&
                        transitionOutput(output, audio::OutputMode::Radio,
                                         "resume Web after SD scan failure")) {
                        radio.setEnabled(true);
                        state.playback = app::Playback::Playing;
                        playback_event.playback = state.playback;
                        app::post_ui(playback_event);
                    }
#if FUSIONBEAT_HAS_BLUETOOTH
                    if (previous_source == MediaSource::Bluetooth &&
                        transitionOutput(output, audio::OutputMode::Bluetooth,
                                         "resume Bluetooth after SD scan failure")) {
                        bluetooth.start(output.epoch());
                    }
#endif
                    continue;
                }

#if FUSIONBEAT_HAS_BLUETOOTH
                if (previous_source == MediaSource::Bluetooth) {
                    bluetooth.requestRole(audio::BluetoothModuleRole::Source);
                }
#endif

                if (previous_source == MediaSource::Web) {
                    web_station_number = state.station_number;
                    std::snprintf(web_title, sizeof(web_title), "%s", state.title);
                    if (web_station_number && catalog.at(web_station_number - 1)) {
                        resume_state.web_index = web_station_number - 1;
                        resume_state.web_identity = app::playbackIdentity(
                            catalog.at(web_station_number - 1)->url);
                    }
                }
                state.source = MediaSource::Sd;
                resume_state.source = MediaSource::Sd;
#if FUSIONBEAT_HAS_SD
                sd_failed_tracks = 0;
                next_sd_media_check_us =
                    esp_timer_get_time() + kSdPresenceProbeIntervalUs;
#endif
                ++state.generation;
                state.station_total = static_cast<uint16_t>(sd_card.trackCount());
                bool identity_matched = false;
                const size_t restored_index = state.station_total
                    ? resolveSdTrack(identity_matched) : 0;
                if (!identity_matched) resume_state.sd_position_ms = 0;
                state.station_number = state.station_total
                    ? static_cast<uint16_t>(restored_index + 1) : 0;
                if (!sd_queue.setShuffle(resume_state.sd_shuffle) ||
                    !sd_queue.configure(sd_card.trackCount(), restored_index)) {
                    sd_queue.setShuffle(false);
                    resume_state.sd_shuffle = false;
                    sd_queue.configure(sd_card.trackCount(), restored_index);
                    postStatus(app::TextId::NotEnoughPsram, state.generation);
                }
                bool track_selected = false;
                if (state.station_number &&
                    sd_card.trackAt(restored_index, sd_track_scratch)) {
                    std::snprintf(state.title, sizeof(state.title), "%s", sd_track_scratch.name);
                    track_selected = sd_player.selectTrack(
                        restored_index, state.generation,
                        resume_state.sd_position_ms);
                    if (track_selected) {
                        rememberSdSelection(restored_index,
                                            resume_state.sd_position_ms);
                    }
                } else {
                    state.title[0] = '\0';
                }
                bool resumed = false;
                if (was_playing && track_selected && audio_ready) {
                    output.setPlayingStatus(app::TextId::SdPlaying);
                    resumed = transitionOutput(output, audio::OutputMode::Radio,
                                               "source -> SD resume");
                    if (resumed) sd_player.setEnabled(true);
                }
                state.playback = resumed ? app::Playback::Playing
                                         : app::Playback::Paused;
                playback_store.save(resume_state);
                rebuildFavoriteIndex();
                postSelection(state, artwork);
                postMediaSource(state.source, state.generation);
                postFavoriteState();
                postQueueMode(state.source, sd_queue.shuffle(), sd_repeat,
                              state.generation);
                playback_event.generation = state.generation;
                playback_event.playback = state.playback;
                app::post_ui(playback_event);
                if (resumed) {
                    postStatus(app::TextId::SdStarting, state.generation);
                } else if (was_playing && track_selected) {
                    postStatus(app::TextId::AudioTransitionFailed,
                               state.generation);
                } else if (state.station_total) {
                    char count[16];
                    std::snprintf(count, sizeof(count), "%u", state.station_total);
                    postStatus(app::TextId::SdCardReadyFormat, state.generation, count);
                } else {
                    postStatus(app::TextId::SdCardEmpty, state.generation);
                }
                ESP_LOGI(kTag, "source switched: %u -> SD (%u tracks)",
                         static_cast<unsigned>(previous_source),
                         state.station_total);
#else
                postStatus(app::TextId::SdCardMissing, state.generation);
#endif
                continue;
            }

            if (target == MediaSource::Web) {
                const bool was_playing =
                    state.playback == app::Playback::Playing;
                if (state.source == MediaSource::Dlna) {
                    rememberDlnaPosition(radio.dlnaPositionMs());
                    playback_store.save(resume_state);
                }
#if FUSIONBEAT_HAS_SD
                if (state.source == MediaSource::Sd) {
                    rememberSdPosition(sd_player.positionMs());
                    playback_store.save(resume_state);
                    sd_player.setEnabled(false);
                    if (!sd_player.waitIdle(pdMS_TO_TICKS(750))) {
                        ESP_LOGW(kTag, "SD player did not stop before unmount");
                        postStatus(app::TextId::SdPlaybackFailed, state.generation);
                        continue;
                    }
                    sd_card.unmount();
                    sd_queue.configure(0);
                }
#endif
#if FUSIONBEAT_HAS_BLUETOOTH
                if (state.source == MediaSource::Bluetooth) {
                    bluetooth.stop();
                    bluetooth.requestRole(audio::BluetoothModuleRole::Source);
                }
#endif
                radio.setEnabled(false);
                // AudioOutput publishes this text when the next PCM stream is
                // primed. Reset it at the source boundary so a preceding DLNA
                // or SD session can never leak its status into Web playback.
                output.setPlayingStatus(app::TextId::RadioPlaying);
                if (output.mode() != audio::OutputMode::Off && audio_ready) {
                    transitionOutput(output, audio::OutputMode::Off, "source -> Web");
                }
                tone_active = false;
                state.playback = app::Playback::Paused;
                state.source = MediaSource::Web;
                resume_state.source = MediaSource::Web;
#if FUSIONBEAT_HAS_SD
                next_sd_media_check_us = 0;
#endif
                ++state.generation;
                state.station_total = static_cast<uint16_t>(catalog.count());
                state.station_number = web_station_number;
                std::snprintf(state.title, sizeof(state.title), "%s", web_title);
                bool station_selected = false;
                if (state.station_number) {
                    station_selected = radio.selectStation(
                        state.station_number - 1, state.generation);
                }
                bool resumed = false;
                if (was_playing && station_selected && radio_ready && audio_ready) {
                    resumed = transitionOutput(output, audio::OutputMode::Radio,
                                               "source -> Web resume");
                    if (resumed) radio.setEnabled(true);
                }
                state.playback = resumed ? app::Playback::Playing
                                         : app::Playback::Paused;
                playback_store.save(resume_state);
                rebuildFavoriteIndex();
                postSelection(state, artwork);
                postMediaSource(state.source, state.generation);
                postFavoriteState();
                postQueueMode(state.source, false, app::ui_contract::RepeatMode::Off,
                              state.generation);
                app::UiEvent playback_event{};
                playback_event.kind = app::UiEventKind::PlaybackChanged;
                playback_event.generation = state.generation;
                playback_event.playback = state.playback;
                app::post_ui(playback_event);
                if (resumed) {
                    postStatus(app::TextId::ConnectingRadio, state.generation);
                } else if (was_playing && station_selected) {
                    postStatus(app::TextId::AudioTransitionFailed,
                               state.generation);
                }
                ESP_LOGI(kTag, "source switched: -> Web");
                continue;
            }
        }
        if (command.kind == app::CommandKind::ToggleRadio) {
            if (state.source == app::ui_contract::MediaSource::Dlna) {
                if (!audio_ready || !dlna_queue.count()) {
                    postStatus(app::TextId::DlnaReady, state.generation);
                    continue;
                }
                if (state.playback == app::Playback::Playing) {
                    rememberDlnaPosition(radio.dlnaPositionMs());
                    playback_store.save(resume_state);
                    radio.setEnabled(false);
                    radio.waitIdle(pdMS_TO_TICKS(2500));
                    transitionOutput(output, audio::OutputMode::Off,
                                     "DLNA pause");
                    state.playback = app::Playback::Paused;
                    app::UiEvent event{};
                    event.kind = app::UiEventKind::PlaybackChanged;
                    event.generation = state.generation;
                    event.playback = state.playback;
                    app::post_ui(event);
                    postStatus(app::TextId::RadioStopped, state.generation);
                } else if (!startDlnaTrack(
                               dlna_queue.current(), true, "DLNA resume",
                               resume_state.dlna_position_ms)) {
                    postStatus(app::TextId::DlnaPlaybackFailed,
                               state.generation);
                }
                continue;
            }
            if (state.source == app::ui_contract::MediaSource::Bluetooth) {
#if FUSIONBEAT_HAS_BLUETOOTH
                if (!bluetooth_ready) {
                    postStatus(app::TextId::BluetoothInitFailed, state.generation);
                    continue;
                }
                if (!bluetooth.bridgeActive()) {
                    bluetooth.copySnapshot(bluetooth_snapshot_scratch);
                    const audio::BluetoothSnapshot& snapshot =
                        bluetooth_snapshot_scratch;
                    output.setStreamRate(snapshot.sample_rate_hz
                                             ? snapshot.sample_rate_hz
                                             : board::kBtI2sSampleRate);
                    output.setPlayingStatus(app::TextId::BluetoothPlaying);
                    if (!transitionOutput(output, audio::OutputMode::Bluetooth,
                                          "Bluetooth playback control") ||
                        !bluetooth.start(output.epoch())) {
                        postStatus(app::TextId::AudioTransitionFailed,
                                   state.generation);
                        continue;
                    }
                }
                bluetooth.toggle();
                bluetooth.copySnapshot(bluetooth_snapshot_scratch);
                postStatus(bluetoothStatusText(bluetooth_snapshot_scratch),
                           state.generation);
#else
                postStatus(app::TextId::BluetoothUnavailable, state.generation);
#endif
                continue;
            }
            if (state.source != app::ui_contract::MediaSource::Web &&
                state.source != app::ui_contract::MediaSource::Sd) {
                postStatus(app::TextId::NotAvailableYet, state.generation);
                continue;
            }
            if (!audio_ready) {
                ESP_LOGW(kTag, "playback request ignored: DAC init failed: %s",
                         esp_err_to_name(audio_status));
                continue;
            }
            if (state.source == app::ui_contract::MediaSource::Web && !radio_ready) continue;
#if FUSIONBEAT_HAS_SD
            if (state.source == app::ui_contract::MediaSource::Sd &&
                (!sd_task_ready || !sd_card.mounted() || sd_card.trackCount() == 0)) {
                postStatus(!sd_card.mounted() ? app::TextId::SdCardRemoved
                           : sd_card.trackCount() == 0 ? app::TextId::SdCardEmpty
                                                      : app::TextId::SdPlaybackFailed,
                           state.generation);
                continue;
            }
#else
            if (state.source == app::ui_contract::MediaSource::Sd) continue;
#endif
            const bool start = state.playback != app::Playback::Playing;
            if (state.source == app::ui_contract::MediaSource::Web) {
                radio.setEnabled(false); // Cancel the old producer before touching its PCM epoch.
            }
#if FUSIONBEAT_HAS_SD
            else if (!start) {
                sd_player.setPaused(true);
                if (!sd_player.waitParked(pdMS_TO_TICKS(750))) {
                    ESP_LOGW(kTag, "SD player did not park before pause");
                }
                rememberSdPosition(sd_player.positionMs());
                playback_store.save(resume_state);
            }
#endif
            output.setPlayingStatus(
                state.source == app::ui_contract::MediaSource::Sd
                    ? app::TextId::SdPlaying : app::TextId::RadioPlaying);
            const bool transitioned = transitionOutput(
                output, start ? audio::OutputMode::Radio : audio::OutputMode::Off,
                start ? "playback start" : "playback pause");
            if (start && transitioned) {
                if (state.source == app::ui_contract::MediaSource::Web) {
                    radio.setEnabled(true);
                }
#if FUSIONBEAT_HAS_SD
                else if (sd_player.active()) {
                    // A paused decoder retains its exact file/codec position.
                    sd_player.setPaused(false);
                } else {
                    sd_failed_tracks = 0;
                    const size_t selected = state.station_number
                        ? state.station_number - 1 : 0;
                    if (sd_player.selectTrack(selected, state.generation,
                                              resume_state.sd_position_ms)) {
                        sd_player.setEnabled(true);
                    }
                }
#endif
            }
            state.playback = start && transitioned
                ? app::Playback::Playing : app::Playback::Paused;
            tone_active = false;
            app::UiEvent event{};
            event.kind = app::UiEventKind::PlaybackChanged;
            event.generation = state.generation;
            event.playback = state.playback;
            app::post_ui(event);
            event.kind = app::UiEventKind::ToneChanged;
            event.playback = app::Playback::Stopped;
            app::post_ui(event);
            if (!start) {
                event.kind = app::UiEventKind::MetadataChanged;
                event.text_id = app::TextId::NoTrackInfo;
                app::post_ui(event);
            }
            postStatus(state.playback == app::Playback::Playing
                           ? (state.source == app::ui_contract::MediaSource::Sd
                                  ? app::TextId::SdStarting
                                  : app::TextId::ConnectingRadio)
                           : (state.source == app::ui_contract::MediaSource::Sd
                                  ? app::TextId::SdPaused
                                  : app::TextId::RadioStopped),
                       state.generation);
            ESP_LOGI(kTag, "playback %s",
                     state.playback == app::Playback::Playing ? "ON" : "OFF");
        } else if (command.kind == app::CommandKind::SeekPlayback) {
            if (state.source == app::ui_contract::MediaSource::Dlna) {
                if (!state.station_number || !dlna.queueCount() ||
                    !dlna.copyQueueTrack(dlna_queue.current(),
                                         dlna_track_scratch) ||
                    !dlna_track_scratch.duration_ms) {
                    postStatus(app::TextId::NotAvailableYet,
                               state.generation);
                    continue;
                }
                const uint32_t target = std::min(
                    command.position_ms, dlna_track_scratch.duration_ms);
                const bool keep_playing =
                    state.playback == app::Playback::Playing;
                if (!startDlnaTrack(dlna_queue.current(), keep_playing,
                                    "DLNA seek", target)) {
                    postStatus(app::TextId::DlnaPlaybackFailed,
                               state.generation);
                    continue;
                }
                rememberDlnaPosition(target);
                playback_store.save(resume_state);
                ESP_LOGI(kTag, "DLNA seek requested: %lu / %lu ms",
                         static_cast<unsigned long>(target),
                         static_cast<unsigned long>(
                             dlna_track_scratch.duration_ms));
                continue;
            }
            if (state.source != app::ui_contract::MediaSource::Sd) {
                postStatus(app::TextId::NotAvailableYet, state.generation);
                continue;
            }
#if FUSIONBEAT_HAS_SD
            if (!state.station_number || !sd_card.mounted()) continue;
            const uint32_t duration = sd_player.durationMs();
            if (!duration) continue;
            const uint32_t target = std::min(command.position_ms, duration);
            const bool keep_playing = state.playback == app::Playback::Playing;
            sd_player.setEnabled(false);
            if (!sd_player.waitIdle(pdMS_TO_TICKS(1500))) {
                ESP_LOGW(kTag, "SD player did not stop for seek");
                continue;
            }
            bool output_ready = true;
            if (keep_playing) {
                output.setPlayingStatus(app::TextId::SdPlaying);
                output_ready = transitionOutput(output, audio::OutputMode::Radio,
                                                "SD seek");
            }
            ++state.generation;
            postSelection(state, artwork);
            const size_t selected = state.station_number - 1;
            if (!sd_player.selectTrack(selected, state.generation, target)) continue;
            rememberSdPosition(target);
            playback_store.save(resume_state);
            if (keep_playing && output_ready) sd_player.setEnabled(true);
            state.playback = keep_playing && output_ready
                ? app::Playback::Playing : app::Playback::Paused;
            app::UiEvent event{};
            event.kind = app::UiEventKind::PlaybackChanged;
            event.generation = state.generation;
            event.playback = state.playback;
            app::post_ui(event);
            event = {};
            event.kind = app::UiEventKind::PlaybackProgress;
            event.generation = state.generation;
            event.position_ms = target;
            event.duration_ms = duration;
            app::post_ui(event);
            postStatus(state.playback == app::Playback::Playing
                           ? app::TextId::SdStarting : app::TextId::SdPaused,
                       state.generation);
            ESP_LOGI(kTag, "SD seek requested: %lu / %lu ms",
                     static_cast<unsigned long>(target),
                     static_cast<unsigned long>(duration));
#endif
        } else if (command.kind == app::CommandKind::ToggleTone) {
            if (state.source == app::ui_contract::MediaSource::Bluetooth) {
                postStatus(app::TextId::NotAvailableYet, state.generation);
                continue;
            }
            if (!audio_ready) continue;
            const bool start_tone = !tone_active;
            radio.setEnabled(false);
#if FUSIONBEAT_HAS_SD
            if (state.source == app::ui_contract::MediaSource::Sd &&
                state.playback == app::Playback::Playing) {
                sd_player.setPaused(true);
                if (!sd_player.waitParked(pdMS_TO_TICKS(750))) {
                    ESP_LOGW(kTag, "SD player did not park before test tone");
                }
                rememberSdPosition(sd_player.positionMs());
                playback_store.save(resume_state);
            }
#endif
            state.playback = app::Playback::Paused;
            const bool transitioned = transitionOutput(
                output, start_tone ? audio::OutputMode::Tone : audio::OutputMode::Off,
                start_tone ? "test tone start" : "test tone stop");
            tone_active = start_tone && transitioned;
            app::UiEvent event{};
            event.kind = app::UiEventKind::PlaybackChanged;
            event.generation = state.generation;
            event.playback = state.playback;
            app::post_ui(event);
            event.kind = app::UiEventKind::ToneChanged;
            event.playback = tone_active ? app::Playback::Playing : app::Playback::Stopped;
            app::post_ui(event);
            event.kind = app::UiEventKind::MetadataChanged;
            event.text_id = app::TextId::NoTrackInfo;
            app::post_ui(event);
            ESP_LOGI(kTag, "I2S DAC test tone %s", tone_active ? "ON" : "OFF");
        } else if (command.kind == app::CommandKind::ToggleShuffle ||
                   command.kind == app::CommandKind::CycleRepeat) {
            if (state.source == app::ui_contract::MediaSource::Dlna) {
                if (!dlna_queue.count()) {
                    postStatus(app::TextId::DlnaReady, state.generation);
                    continue;
                }
                if (command.kind == app::CommandKind::ToggleShuffle) {
                    if (!dlna_queue.setShuffle(!dlna_queue.shuffle())) {
                        postStatus(app::TextId::NotEnoughPsram,
                                   state.generation);
                        continue;
                    }
                    postStatus(dlna_queue.shuffle()
                                   ? app::TextId::ShuffleEnabled
                                   : app::TextId::ShuffleDisabled,
                               state.generation);
                    resume_state.dlna_shuffle = dlna_queue.shuffle();
                } else {
                    dlna_repeat = dlna_repeat ==
                                          app::ui_contract::RepeatMode::Off
                        ? app::ui_contract::RepeatMode::All
                        : dlna_repeat == app::ui_contract::RepeatMode::All
                            ? app::ui_contract::RepeatMode::One
                            : app::ui_contract::RepeatMode::Off;
                    postStatus(dlna_repeat == app::ui_contract::RepeatMode::Off
                                   ? app::TextId::RepeatOff
                               : dlna_repeat == app::ui_contract::RepeatMode::All
                                   ? app::TextId::RepeatAll
                                   : app::TextId::RepeatOne,
                               state.generation);
                    resume_state.dlna_repeat = dlna_repeat;
                }
                playback_store.save(resume_state);
                postQueueMode(state.source, dlna_queue.shuffle(), dlna_repeat,
                              state.generation);
                continue;
            }
            if (state.source != app::ui_contract::MediaSource::Sd) {
                postStatus(app::TextId::NotAvailableYet, state.generation);
                continue;
            }
#if FUSIONBEAT_HAS_SD
            if (command.kind == app::CommandKind::ToggleShuffle) {
                if (!sd_queue.setShuffle(!sd_queue.shuffle())) {
                    postStatus(app::TextId::NotEnoughPsram, state.generation);
                    continue;
                }
                resume_state.sd_shuffle = sd_queue.shuffle();
                postStatus(sd_queue.shuffle() ? app::TextId::ShuffleEnabled
                                              : app::TextId::ShuffleDisabled,
                           state.generation);
                ESP_LOGI(kTag, "SD shuffle %s", sd_queue.shuffle() ? "ON" : "OFF");
            } else {
                sd_repeat = sd_repeat == app::ui_contract::RepeatMode::Off
                    ? app::ui_contract::RepeatMode::All
                    : sd_repeat == app::ui_contract::RepeatMode::All
                        ? app::ui_contract::RepeatMode::One
                        : app::ui_contract::RepeatMode::Off;
                postStatus(sd_repeat == app::ui_contract::RepeatMode::Off
                               ? app::TextId::RepeatOff
                           : sd_repeat == app::ui_contract::RepeatMode::All
                               ? app::TextId::RepeatAll
                               : app::TextId::RepeatOne,
                           state.generation);
                ESP_LOGI(kTag, "SD repeat mode=%u", static_cast<unsigned>(sd_repeat));
                resume_state.sd_repeat = sd_repeat;
            }
            playback_store.save(resume_state);
            postQueueMode(state.source, sd_queue.shuffle(), sd_repeat,
                          state.generation);
#endif
        } else if (command.kind == app::CommandKind::PreviousStation ||
                   command.kind == app::CommandKind::NextStation ||
                   command.kind == app::CommandKind::PlayStation) {
            if (state.source == app::ui_contract::MediaSource::Bluetooth) {
#if FUSIONBEAT_HAS_BLUETOOTH
                if (command.kind == app::CommandKind::PreviousStation) {
                    bluetooth.previous();
                } else if (command.kind == app::CommandKind::NextStation) {
                    bluetooth.next();
                }
#endif
                continue;
            }
            if (state.source == app::ui_contract::MediaSource::Dlna) {
                if (!dlna_queue.count()) continue;
                if (command.kind == app::CommandKind::PlayStation &&
                    command.media_source !=
                        app::ui_contract::MediaSource::Dlna) continue;
                size_t next = dlna_queue.current();
                bool navigated = false;
                if (command.kind == app::CommandKind::PlayStation) {
                    next = command.station_index;
                    navigated = dlna_queue.select(next);
                } else if (command.kind == app::CommandKind::NextStation) {
                    navigated = dlna_queue.next(dlna_repeat, false, next);
                } else {
                    navigated = dlna_queue.previous(dlna_repeat, next);
                }
                if (!navigated) continue;
                const bool keep_playing =
                    state.playback == app::Playback::Playing ||
                    command.kind == app::CommandKind::PlayStation;
                dlna_failed_tracks = 0;
                if (!startDlnaTrack(next, keep_playing,
                                    "DLNA track switch")) {
                    postStatus(app::TextId::DlnaPlaybackFailed,
                               state.generation);
                }
                continue;
            }
            if (state.source == app::ui_contract::MediaSource::Sd) {
#if FUSIONBEAT_HAS_SD
                if (!sd_task_ready || sd_card.trackCount() == 0) continue;
                if (command.kind == app::CommandKind::PlayStation &&
                    command.media_source != app::ui_contract::MediaSource::Sd) {
                    // The current WebUI playlist still addresses web stations.
                    // A future SD playlist page will tag its direct selections.
                    continue;
                }
                const size_t current = state.station_number ? state.station_number - 1 : 0;
                size_t next = current;
                if (command.kind == app::CommandKind::PlayStation) {
                    next = command.station_index;
                } else {
                    const bool navigated = command.kind == app::CommandKind::NextStation
                        ? sd_queue.next(sd_repeat, false, next)
                        : sd_queue.previous(sd_repeat, next);
                    if (!navigated) continue;
                }
                if (next >= sd_card.trackCount()) continue;
                if (!sd_card.trackAt(next, sd_track_scratch)) {
                    sd_queue.select(current);
                    continue;
                }
                if (command.kind == app::CommandKind::PlayStation &&
                    !sd_queue.select(next)) continue;
                const bool keep_playing = state.playback == app::Playback::Playing ||
                                          command.kind == app::CommandKind::PlayStation;
                sd_player.setEnabled(false);
                if (!sd_player.waitIdle(pdMS_TO_TICKS(750))) {
                    ESP_LOGW(kTag, "SD player did not stop for track switch");
                    continue;
                }
                bool output_ready = true;
                if (keep_playing) {
                    output.setPlayingStatus(app::TextId::SdPlaying);
                    output_ready = transitionOutput(output, audio::OutputMode::Radio,
                                                    "SD track switch");
                }
                ++state.generation;
                state.station_number = static_cast<uint16_t>(next + 1);
                std::snprintf(state.title, sizeof(state.title), "%s", sd_track_scratch.name);
                rememberSdSelection(next);
                playback_store.save(resume_state);
                postSelection(state, artwork);
                if (!sd_player.selectTrack(next, state.generation)) continue;
                sd_failed_tracks = 0;
                if (keep_playing && output_ready) sd_player.setEnabled(true);
                state.playback = keep_playing && output_ready
                    ? app::Playback::Playing : app::Playback::Paused;
                app::UiEvent event{};
                event.kind = app::UiEventKind::PlaybackChanged;
                event.generation = state.generation;
                event.playback = state.playback;
                app::post_ui(event);
                if (tone_active) {
                    tone_active = false;
                    event.kind = app::UiEventKind::ToneChanged;
                    event.playback = app::Playback::Stopped;
                    app::post_ui(event);
                }
                postStatus(!output_ready ? app::TextId::AudioTransitionFailed
                           : state.playback == app::Playback::Playing
                               ? app::TextId::SdStarting : app::TextId::SdPaused,
                           state.generation);
                ESP_LOGI(kTag, "SD track %u/%u: %s", state.station_number,
                          state.station_total, sd_track_scratch.path);
#endif
                continue;
            }
            if (state.source != app::ui_contract::MediaSource::Web) continue;
            if (!radio_ready || catalog.count() == 0) continue;
            const bool play_selected = command.kind == app::CommandKind::PlayStation;
            const size_t current = state.station_number - 1;
            const size_t next = play_selected ? command.station_index
                : command.kind == app::CommandKind::NextStation
                    ? (current + 1) % catalog.count()
                    : (current + catalog.count() - 1) % catalog.count();
            if (next >= catalog.count()) continue;
            const uint32_t next_generation = state.generation + 1;
            const bool start_after_select = play_selected ||
                                            state.playback == app::Playback::Playing;
            bool output_ready = true;
            if (start_after_select) {
                // A same-mode request is a deliberate Radio -> Radio transaction.
                // The output task fades and drains the old epoch before this
                // controller publishes the next station to the radio worker.
                radio.setEnabled(false);
                output.setPlayingStatus(app::TextId::RadioPlaying);
                output_ready = transitionOutput(output, audio::OutputMode::Radio,
                                                "station switch");
            }
            if (!radio.selectStation(next, next_generation)) continue;
            const net::Station* station = catalog.at(next);
            state.generation = next_generation;
            state.station_number = static_cast<uint16_t>(next + 1);
            std::snprintf(state.title, sizeof(state.title), "%s", station->name);
            web_station_number = state.station_number;
            std::snprintf(web_title, sizeof(web_title), "%s", state.title);
            resume_state.web_index = static_cast<uint16_t>(next);
            resume_state.web_identity = app::playbackIdentity(station->url);
            playback_store.save(resume_state);
            app::UiEvent event{};
            event.kind = app::UiEventKind::SourceChanged;
            event.generation = state.generation;
            event.station_number = state.station_number;
            event.station_total = state.station_total;
            event.media_source = state.source;
            std::snprintf(event.text, sizeof(event.text), "%s", state.title);
            app::post_ui(event);
            artwork.request(state.title, state.generation);
            ESP_LOGI(kTag, "station %u/%u: %s", state.station_number,
                     state.station_total, state.title);
            if (start_after_select) {
                if (tone_active) {
                    tone_active = false;
                    event.kind = app::UiEventKind::ToneChanged;
                    event.playback = app::Playback::Stopped;
                    app::post_ui(event);
                }
                if (output_ready) radio.setEnabled(true);
                state.playback = output_ready
                    ? app::Playback::Playing : app::Playback::Paused;
                event.kind = app::UiEventKind::PlaybackChanged;
                event.playback = state.playback;
                app::post_ui(event);
                if (!output_ready) {
                    event.kind = app::UiEventKind::StatusChanged;
                    event.text_id = app::TextId::AudioTransitionFailed;
                    app::post_ui(event);
                }
            } else if (!tone_active) {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::StationSelected;
                app::post_ui(event);
            }
        } else if (command.kind == app::CommandKind::RadioFailed &&
                   state.source == app::ui_contract::MediaSource::Web &&
                   state.playback == app::Playback::Playing &&
                   command.playback_revision == radio.revision()) {
            state.playback = app::Playback::Paused;
            transitionOutput(output, audio::OutputMode::Off, "radio failure");
            app::UiEvent event{};
            event.kind = app::UiEventKind::PlaybackChanged;
            event.generation = state.generation;
            event.playback = state.playback;
            app::post_ui(event);
            event.kind = app::UiEventKind::StatusChanged;
            event.text_id = command.radio_failure.reason;
            if (command.radio_failure.http_status) {
                std::snprintf(event.text, sizeof(event.text), "%u",
                              static_cast<unsigned>(command.radio_failure.http_status));
            }
            app::post_ui(event);
            event.kind = app::UiEventKind::MetadataChanged;
            event.text_id = app::TextId::NoTrackInfo;
            event.text[0] = '\0';
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::DlnaTrackEnded &&
                   state.source == app::ui_contract::MediaSource::Dlna &&
                   state.playback == app::Playback::Playing &&
                   command.playback_revision == radio.revision()) {
            dlna_failed_tracks = 0;
            size_t next = dlna_queue.current();
            if (dlna_queue.next(dlna_repeat, true, next) &&
                startDlnaTrack(next, true, "DLNA automatic next")) {
                continue;
            }
            state.playback = app::Playback::Paused;
            transitionOutput(output, audio::OutputMode::Off,
                             "DLNA playlist complete");
            app::UiEvent event{};
            event.kind = app::UiEventKind::PlaybackChanged;
            event.generation = state.generation;
            event.playback = state.playback;
            app::post_ui(event);
            postStatus(app::TextId::DlnaPlaylistFinished,
                       state.generation);
        } else if (command.kind == app::CommandKind::DlnaPlaybackFailed &&
                   state.source == app::ui_contract::MediaSource::Dlna &&
                   command.playback_revision == radio.revision()) {
            ++dlna_failed_tracks;
            bool skipped = false;
            if (dlna_queue.count() > 1 &&
                dlna_failed_tracks < dlna_queue.count()) {
                size_t next = dlna_queue.current();
                if (dlna_queue.next(app::ui_contract::RepeatMode::All,
                                    false, next)) {
                    skipped = startDlnaTrack(next, true,
                                             "DLNA skip failed track");
                }
            }
            if (skipped) continue;
            state.playback = app::Playback::Paused;
            transitionOutput(output, audio::OutputMode::Off,
                             "DLNA playback failure");
            app::UiEvent event{};
            event.kind = app::UiEventKind::PlaybackChanged;
            event.generation = state.generation;
            event.playback = state.playback;
            app::post_ui(event);
            postStatus(app::TextId::DlnaPlaybackFailed, state.generation);
        } else if (command.kind == app::CommandKind::SdTrackEnded &&
                   state.source == app::ui_contract::MediaSource::Sd &&
                   state.playback == app::Playback::Playing
#if FUSIONBEAT_HAS_SD
                   && command.playback_revision == sd_player.revision()
#endif
        ) {
#if FUSIONBEAT_HAS_SD
            sd_failed_tracks = 0;
            bool advanced = false;
            bool queue_finished = false;
            if (sd_card.trackCount() > 0) {
                size_t next = state.station_number ? state.station_number - 1 : 0;
                if (!sd_queue.next(sd_repeat, true, next)) {
                    queue_finished = true;
                } else {
                    output.setPlayingStatus(app::TextId::SdPlaying);
                    if (sd_card.trackAt(next, sd_track_scratch) &&
                        transitionOutput(output, audio::OutputMode::Radio,
                                         "SD automatic next")) {
                        ++state.generation;
                        state.station_number = static_cast<uint16_t>(next + 1);
                        std::snprintf(state.title, sizeof(state.title), "%s",
                                      sd_track_scratch.name);
                        rememberSdSelection(next);
                        playback_store.save(resume_state);
                        postSelection(state, artwork);
                        if (sd_player.selectTrack(next, state.generation)) {
                            sd_player.setEnabled(true);
                            postStatus(app::TextId::SdStarting, state.generation);
                            advanced = true;
                            ESP_LOGI(kTag, "SD automatic next %u/%u: %s",
                                      state.station_number, state.station_total,
                                      sd_track_scratch.path);
                        }
                    }
                }
            }
            if (!advanced) {
                if (queue_finished && state.station_number) {
                    rememberSdSelection(state.station_number - 1);
                    playback_store.save(resume_state);
                }
                state.playback = app::Playback::Paused;
                transitionOutput(output, audio::OutputMode::Off,
                                 queue_finished ? "SD playlist complete"
                                                : "SD automatic next failed");
                app::UiEvent event{};
                event.kind = app::UiEventKind::PlaybackChanged;
                event.generation = state.generation;
                event.playback = state.playback;
                app::post_ui(event);
                postStatus(queue_finished ? app::TextId::SdPlaylistFinished
                                          : app::TextId::SdPlaybackFailed,
                           state.generation);
            }
#endif
        } else if (command.kind == app::CommandKind::SdPlaybackFailed &&
                   state.source == app::ui_contract::MediaSource::Sd
#if FUSIONBEAT_HAS_SD
                   && command.playback_revision == sd_player.revision()
#endif
        ) {
#if FUSIONBEAT_HAS_SD
            const esp_err_t media_status = sd_card.probe();
            if (media_status != ESP_OK) {
                handleSdRemoval(media_status);
                continue;
            }
            ++sd_failed_tracks;
            bool skipped = false;
            if (sd_card.trackCount() > 0 &&
                sd_failed_tracks < sd_card.trackCount()) {
                size_t next = state.station_number ? state.station_number - 1 : 0;
                output.setPlayingStatus(app::TextId::SdPlaying);
                if (sd_queue.next(app::ui_contract::RepeatMode::All, false, next) &&
                    sd_card.trackAt(next, sd_track_scratch) &&
                    transitionOutput(output, audio::OutputMode::Radio,
                                     "SD skip failed track")) {
                    ++state.generation;
                    state.station_number = static_cast<uint16_t>(next + 1);
                    std::snprintf(state.title, sizeof(state.title), "%s",
                                  sd_track_scratch.name);
                    rememberSdSelection(next);
                    playback_store.save(resume_state);
                    postSelection(state, artwork);
                    if (sd_player.selectTrack(next, state.generation)) {
                        sd_player.setEnabled(true);
                        postStatus(app::TextId::SdSkippingFile, state.generation);
                        skipped = true;
                        ESP_LOGW(kTag, "SD skipped failed track; trying %u/%u: %s",
                                  state.station_number, state.station_total,
                                  sd_track_scratch.path);
                    }
                }
            }
            if (skipped) continue;
#endif
            state.playback = app::Playback::Paused;
            transitionOutput(output, audio::OutputMode::Off, "SD playback failure");
            app::UiEvent event{};
            event.kind = app::UiEventKind::PlaybackChanged;
            event.generation = state.generation;
            event.playback = state.playback;
            app::post_ui(event);
            postStatus(app::TextId::SdPlaybackFailed, state.generation);
        } else if (command.kind == app::CommandKind::WifiReconfigure ||
                   command.kind == app::CommandKind::ScanWifi) {
            // A network scan or switch must not compete with a live radio stream.
            if ((state.source == app::ui_contract::MediaSource::Web &&
                 state.playback == app::Playback::Playing) || tone_active) {
                radio.setEnabled(false);
                transitionOutput(output, audio::OutputMode::Off, "Wi-Fi reconfigure");
                state.playback = app::Playback::Paused;
                tone_active = false;
                app::UiEvent event{};
                event.kind = app::UiEventKind::PlaybackChanged;
                event.generation = state.generation;
                event.playback = state.playback;
                app::post_ui(event);
                event.kind = app::UiEventKind::ToneChanged;
                event.playback = app::Playback::Stopped;
                app::post_ui(event);
            }
            if (command.kind == app::CommandKind::WifiReconfigure) {
                // Allow the HTTP 202 response to leave before the old IP disappears.
                vTaskDelay(pdMS_TO_TICKS(300));
                wifi.disconnectForPending();
            } else {
                // Let the radio task close its stream before starting the scan.
                vTaskDelay(pdMS_TO_TICKS(300));
                wifi.scanIfDue(true);
            }
        } else if (command.kind == app::CommandKind::WifiForgetSaved) {
            const net::WifiForgetResult result = wifi.forget(command.wifi_ssid);
            postStatus(result == net::WifiForgetResult::Ok
                           ? app::TextId::WifiForgottenReboot
                       : result == net::WifiForgetResult::Busy
                           ? app::TextId::WifiForgetBusy
                           : app::TextId::WifiForgetFailed,
                       state.generation);
        } else if (command.kind == app::CommandKind::DlnaDiscover) {
            if (!dlna_ready || !dlna.requestDiscovery())
                postStatus(app::TextId::DlnaError, state.generation);
        } else if (command.kind == app::CommandKind::DlnaSelectServer) {
            if (!dlna_ready ||
                !dlna.requestSelectServer(command.dlna_server_index))
                postStatus(app::TextId::DlnaError, state.generation);
        } else if (command.kind == app::CommandKind::DlnaBrowse) {
            // Some consumer NAS implementations serialize ContentDirectory
            // requests with media delivery from the same client.  Stop the
            // finite HTTP transport before a new SOAP browse so navigation
            // can never starve the DAC or turn into an apparent random skip.
            if (!dlna_ready ||
                !pauseDlnaForNetworkOperation("DLNA browse") ||
                !dlna.requestBrowse(command.dlna_object_id,
                                    command.dlna_starting_index))
                postStatus(app::TextId::DlnaError, state.generation);
        } else if (command.kind == app::CommandKind::DlnaPersistCache) {
            if (!dlna_ready || !dlna.persistCache())
                ESP_LOGW(kTag, "DLNA server cache could not be persisted");
        } else if (command.kind == app::CommandKind::SetWeatherUnits) {
            if (!weather_ready || !weather.requestUnits(command.weather_units)) {
                postStatus(app::TextId::SettingsSaveFailed, state.generation);
            }
        } else if (command.kind == app::CommandKind::SetWeatherLocation) {
            if (!weather_ready ||
                !weather.requestLocation(command.weather_location,
                                         command.weather_country_code)) {
                postStatus(app::TextId::SettingsSaveFailed, state.generation);
            }
        } else if (command.kind == app::CommandKind::RefreshWeather) {
            if (!weather_ready || !weather.requestRefresh(command.enabled)) {
                postStatus(app::TextId::WeatherError, state.generation);
            }
        } else if (command.kind == app::CommandKind::BluetoothRefreshSettings ||
                   command.kind == app::CommandKind::BluetoothScanDevices ||
                   command.kind == app::CommandKind::BluetoothConnectDevice ||
                   command.kind == app::CommandKind::BluetoothDisconnectDevice ||
                   command.kind == app::CommandKind::BluetoothSetAlias ||
                   command.kind == app::CommandKind::BluetoothSetDiscoverable ||
                   command.kind == app::CommandKind::BluetoothForgetDevice) {
#if FUSIONBEAT_HAS_BLUETOOTH
            bool accepted = false;
            if (bluetooth_ready) {
                if (command.kind == app::CommandKind::BluetoothRefreshSettings) {
                    accepted = bluetooth.requestSettingsRefresh();
                } else if (command.kind == app::CommandKind::BluetoothScanDevices) {
                    accepted = bluetooth.startSourceScan();
                } else if (command.kind == app::CommandKind::BluetoothConnectDevice) {
                    accepted = bluetooth.connectSourceDevice(
                        command.bluetooth_address);
                    if (accepted && settings.audioOutput() ==
                                        app::ui_contract::AudioOutput::DacOnly) {
                        // The accepted connect already wakes the radio and targets the
                        // selected address. Publish the new route without queuing a
                        // second BTEN/last-speaker reconnect ahead of that command.
                        constexpr auto route = app::ui_contract::AudioOutput::DacAndBluetooth;
                        bluetooth.prepareOutputRoute(bluetoothRoute(route));
                        if (settings.setAudioOutput(route)) {
                            postAudioOutput(route, state.generation);
                        } else {
                            bluetooth.prepareOutputRoute(audio::BluetoothOutputRoute::DacOnly);
                            postStatus(app::TextId::SettingsSaveFailed, state.generation);
                        }
                    }
                } else if (command.kind == app::CommandKind::BluetoothDisconnectDevice) {
                    accepted = bluetooth.disconnectSourceDevice();
                } else if (command.kind == app::CommandKind::BluetoothSetAlias) {
                    accepted = bluetooth.setAlias(command.bluetooth_alias);
                } else if (command.kind ==
                           app::CommandKind::BluetoothSetDiscoverable) {
                    accepted = bluetooth.setDiscoverable(command.enabled);
                } else {
                    accepted = bluetooth.forgetPairedDevice(
                        command.bluetooth_address);
                }
            }
            if (!accepted) {
                postStatus(app::TextId::BluetoothSettingsBusy,
                           state.generation);
            }
#else
            postStatus(app::TextId::BluetoothUnavailable, state.generation);
#endif
        } else if (command.kind == app::CommandKind::SetAudioOutput) {
            if (settings.setAudioOutput(command.audio_output)) {
#if FUSIONBEAT_HAS_BLUETOOTH
                bluetooth.setOutputRoute(bluetoothRoute(command.audio_output));
#endif
                postAudioOutput(command.audio_output, state.generation);
            } else {
                postStatus(app::TextId::SettingsSaveFailed, state.generation);
            }
        } else if (command.kind == app::CommandKind::SetLanguage) {
            change_language(command.language_index, state.generation);
        } else if (command.kind == app::CommandKind::SetTheme) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (settings.setTheme(command.theme)) {
                event.kind = app::UiEventKind::ThemeChanged;
                event.theme = command.theme;
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::SetAutomaticTheme) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (settings.setAutomaticTheme(command.enabled)) {
                event.kind = app::UiEventKind::ThemeAutomationChanged;
                event.automatic_theme = command.enabled;
                if (command.enabled && weather_ready) {
                    weather.requestRefresh(true);
                }
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::SetAutomaticBrightness) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (settings.setAutomaticBrightness(command.enabled)) {
                event.kind = app::UiEventKind::BrightnessAutomationChanged;
                event.automatic_brightness = command.enabled;
                if (command.enabled && weather_ready) {
                    weather.requestRefresh(true);
                }
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::SetNamedaysEnabled) {
            app::UiEvent event{};
            event.generation = state.generation;
            const app::NamedayInfo info = namedays.snapshot();
            if ((!command.enabled || info.available) &&
                settings.setNamedaysEnabled(command.enabled)) {
                event.kind = app::UiEventKind::NamedaysChanged;
                event.namedays_available = info.available;
                event.namedays_enabled = command.enabled;
                std::snprintf(event.text, sizeof(event.text), "%s", info.name);
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::SetClockTtsSettings) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (settings.setClockTtsSettings(command.clock_tts)) {
                event.kind = app::UiEventKind::ClockTtsSettingsChanged;
                event.clock_tts = command.clock_tts;
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::TestClockTts) {
            if (clock_tts_ready) clock_tts.requestTest();
            else postStatus(app::TextId::SettingsSaveFailed,
                            state.generation);
        } else if (command.kind == app::CommandKind::SetEqualizer) {
            if (app::validEqualizerSettings(command.equalizer)) {
                equalizer_settings = command.equalizer;
                if (equalizer_settings.preset ==
                        app::EqualizerPreset::Playlist) {
                    equalizer_applied_source =
                        app::ui_contract::MediaSource::Count;
                    applyPlaylistEqualizer();
                } else {
                    app::setEqualizerPresetBands(equalizer_settings,
                                                 equalizer_settings.preset);
                    output.setEqualizer(equalizer_settings);
                    app::UiEvent event{};
                    event.kind = app::UiEventKind::EqualizerChanged;
                    event.generation = state.generation;
                    event.equalizer = equalizer_settings;
                    app::post_ui(event);
                }
                equalizer_save_pending = true;
                equalizer_save_due_us = esp_timer_get_time() + 1000000;
            } else {
                postStatus(app::TextId::SettingsSaveFailed,
                           state.generation);
            }
        } else if (command.kind == app::CommandKind::SetDisplaySettings) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (settings.setDisplaySettings(
                    command.display_brightness_percent,
                    command.display_dim_percent,
                    command.display_dim_timeout_seconds,
                    command.screensaver_timeout_seconds,
                    command.screensaver_idle_only, command.screensaver_move,
                    command.screensaver_font)) {
                event.kind = app::UiEventKind::DisplaySettingsChanged;
                event.display_brightness_percent =
                    command.display_brightness_percent;
                event.display_dim_percent = command.display_dim_percent;
                event.display_dim_timeout_seconds =
                    command.display_dim_timeout_seconds;
                event.screensaver_timeout_seconds =
                    command.screensaver_timeout_seconds;
                event.screensaver_idle_only = command.screensaver_idle_only;
                event.screensaver_move = command.screensaver_move;
                event.screensaver_font = command.screensaver_font;
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        } else if (command.kind ==
                   app::CommandKind::SetCurrentDisplayBrightness) {
            app::UiEvent event{};
            event.kind = app::UiEventKind::CurrentDisplayBrightnessChanged;
            event.generation = state.generation;
            event.display_brightness_percent =
                command.display_brightness_percent;
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::SetDisplayRotation) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (settings.setDisplayRotation180(command.enabled)) {
                event.kind = app::UiEventKind::DisplayRotationChanged;
                event.display_rotation_180 = command.enabled;
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::SetDisplayInversion) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (settings.setDisplayInverted(command.enabled)) {
                hal::setDisplayInverted(command.enabled);
                event.kind = app::UiEventKind::DisplayInversionChanged;
                event.display_inverted = command.enabled;
                // Every decoded image cache contains pixels prepared for one
                // controller polarity. Rebuild the visible artwork and make
                // subsequent cache entries use the new runtime profile.
                artwork.reloadAndRequest(
                    state.source == app::ui_contract::MediaSource::Web &&
                            state.station_number
                        ? state.title : nullptr,
                    state.generation);
                album_artwork.refreshColorProfile();
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::StartTouchCalibration ||
                   command.kind == app::CommandKind::ResetTouchCalibration) {
            app::UiEvent event{};
            event.generation = state.generation;
#if defined(FUSIONBEAT_TOUCH_XPT2046)
            event.kind = command.kind == app::CommandKind::StartTouchCalibration
                ? app::UiEventKind::TouchCalibrationStart
                : app::UiEventKind::TouchCalibrationReset;
#else
            event.kind = app::UiEventKind::StatusChanged;
            event.text_id = app::TextId::SettingsSaveFailed;
#endif
            app::post_ui(event);
        } else if (command.kind == app::CommandKind::SetPowerButtonAction) {
            if (!settings.setPowerButtonAction(command.power_button_action)) {
                postStatus(app::TextId::SettingsSaveFailed,
                           state.generation);
            }
        } else if (command.kind == app::CommandKind::SetLedStripSettings) {
            if (settings.setLedStripSettings(command.led_strip)) {
                led_strip.applySettings(command.led_strip);
                app::UiEvent event{};
                event.kind = app::UiEventKind::LedStripSettingsChanged;
                event.generation = state.generation;
                event.led_strip = command.led_strip;
                app::post_ui(event);
            } else {
                postStatus(app::TextId::SettingsSaveFailed, state.generation);
            }
        } else if (command.kind == app::CommandKind::SetScreensaverActive) {
            led_strip.setScreensaverActive(command.enabled);
        } else if (command.kind == app::CommandKind::SetClockSettings) {
            app::UiEvent event{};
            event.generation = state.generation;
            if (settings.setClockSettings(command.ntp_server, command.time_zone,
                                          command.clock_format)) {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsInstant;
            } else {
                event.kind = app::UiEventKind::StatusChanged;
                event.text_id = app::TextId::SettingsSaveFailed;
            }
            app::post_ui(event);
        }
        playlist_web.updatePlayerState(state.station_number,
                                       state.playback == app::Playback::Playing, radio_ready);
    }
}
