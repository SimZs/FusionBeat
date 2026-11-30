#include "net/mqtt_service.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app/event_bus.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"

namespace {
constexpr char kTag[] = "fusionbeat_mqtt";

const char* sourceCode(app::ui_contract::MediaSource source) {
    switch (source) {
    case app::ui_contract::MediaSource::Web: return "web";
    case app::ui_contract::MediaSource::Sd: return "sd";
    case app::ui_contract::MediaSource::Dlna: return "dlna";
    case app::ui_contract::MediaSource::Bluetooth: return "bluetooth";
    case app::ui_contract::MediaSource::Count: break;
    }
    return "web";
}

const char* outputCode(app::ui_contract::AudioOutput output) {
    switch (output) {
    case app::ui_contract::AudioOutput::DacAndBluetooth: return "both";
    case app::ui_contract::AudioOutput::DacOnly: return "dac";
    case app::ui_contract::AudioOutput::BluetoothOnly: return "bluetooth";
    case app::ui_contract::AudioOutput::Count: break;
    }
    return "both";
}

const char* playbackCode(app::Playback playback) {
    switch (playback) {
    case app::Playback::Playing: return "playing";
    case app::Playback::Paused: return "paused";
    case app::Playback::Stopped: return "stopped";
    }
    return "stopped";
}

size_t jsonEscape(char* output, size_t capacity, const char* value) {
    if (!output || !capacity) return 0;
    size_t used = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(
             value ? value : ""); *p && used + 2 < capacity; ++p) {
        if (*p == '"' || *p == '\\') {
            if (used + 2 >= capacity) break;
            output[used++] = '\\';
            output[used++] = static_cast<char>(*p);
        } else if (*p >= 0x20) {
            output[used++] = static_cast<char>(*p);
        }
    }
    output[used] = '\0';
    return used;
}

bool startsWith(const char* value, const char* prefix) {
    return value && prefix &&
           std::strncmp(value, prefix, std::strlen(prefix)) == 0;
}

bool parseBool(const char* value, bool& result) {
    if (!value) return false;
    if (!std::strcmp(value, "1") || !std::strcmp(value, "on") ||
        !std::strcmp(value, "true")) {
        result = true;
        return true;
    }
    if (!std::strcmp(value, "0") || !std::strcmp(value, "off") ||
        !std::strcmp(value, "false")) {
        result = false;
        return true;
    }
    return false;
}
} // namespace

namespace net {

MqttService::~MqttService() {
    stopping_.store(true, std::memory_order_release);
    app::remove_ui_event_observer(observeUiEvent, this);
    if (worker_running_.load(std::memory_order_acquire)) {
        for (unsigned attempt = 0;
             attempt < 20 && worker_running_.load(std::memory_order_acquire);
             ++attempt)
            vTaskDelay(pdMS_TO_TICKS(25));
    }
    stopClient(false);
}

bool MqttService::begin() {
    uint8_t mac[6]{};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) return false;
    taskENTER_CRITICAL(&runtime_mux_);
    std::snprintf(device_id_, sizeof(device_id_),
                  "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2],
                  mac[3], mac[4], mac[5]);
    std::snprintf(client_id_, sizeof(client_id_), "FusionBeat-%s", device_id_);
    taskEXIT_CRITICAL(&runtime_mux_);

    const DeviceSettingsSnapshot device = device_settings_.snapshot();
    state_.volume_percent = device.volume_percent;
    state_.output = device.audio_output;
    state_.clock_tts = device.clock_tts;
    state_.led_strip = device.led_strip;
    state_.alarm = alarms_.snapshot();
    // MQTT starts behind the stable Wi-Fi boot gate. Seed the projection here
    // so the very first discovery already advertises a usable WebUI address;
    // later telemetry events keep the same fields current.
    wifi_ap_record_t access_point{};
    if (esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
        state_.wifi_connected = true;
        state_.wifi_rssi_dbm = access_point.rssi;
        std::snprintf(state_.wifi_ssid, sizeof(state_.wifi_ssid), "%.*s", 32,
                      reinterpret_cast<const char*>(access_point.ssid));
    }
    esp_netif_t* station = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip{};
    if (station && esp_netif_get_ip_info(station, &ip) == ESP_OK && ip.ip.addr) {
        std::snprintf(state_.wifi_ip, sizeof(state_.wifi_ip), IPSTR,
                      IP2STR(&ip.ip));
    }
    if (!app::add_ui_event_observer(observeUiEvent, this)) {
        ESP_LOGE(kTag, "no UI observer slot available");
        return false;
    }

    // Keep the runtime snapshot useful even while MQTT is disabled, but do
    // not reserve a permanent task stack for a feature that is switched off.
    const MqttSettingsSnapshot settings = settings_.snapshot();
    active_settings_ = settings;
    enabled_.store(settings.enabled, std::memory_order_release);
    discovery_enabled_ = settings.discovery_enabled;
    makeTopics(settings);
    if (settings.enabled && !startWorker()) {
        app::remove_ui_event_observer(observeUiEvent, this);
        return false;
    }
    if (!settings.enabled) ESP_LOGI(kTag, "disabled; worker not allocated");
    return true;
}

bool MqttService::startWorker() {
    bool expected = false;
    if (!worker_running_.compare_exchange_strong(
            expected, true, std::memory_order_acq_rel)) return true;
    if (xTaskCreatePinnedToCoreWithCaps(
            taskEntry, "mqtt_bridge", 6144, this, 3, &task_, 0,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        task_ = nullptr;
        worker_running_.store(false, std::memory_order_release);
        last_error_.store(ESP_ERR_NO_MEM, std::memory_order_release);
        ESP_LOGE(kTag, "worker allocation failed: internal=%u largest=%u psram=%u",
                 static_cast<unsigned>(heap_caps_get_free_size(
                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                 static_cast<unsigned>(heap_caps_get_largest_free_block(
                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                 static_cast<unsigned>(heap_caps_get_free_size(
                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        return false;
    }
    ESP_LOGI(kTag, "worker stack allocated in PSRAM; internal=%u largest=%u",
             static_cast<unsigned>(heap_caps_get_free_size(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
    return true;
}

void MqttService::settingsChanged() {
    const MqttSettingsSnapshot settings = settings_.snapshot();
    enabled_.store(settings.enabled, std::memory_order_release);
    if (settings.enabled) {
        startWorker();
    } else if (!worker_running_.load(std::memory_order_acquire)) {
        // There is no worker to fold this revision yet.  Keep the WebUI
        // runtime projection current without allocating one.
        settings_revision_ = settings.revision;
        active_settings_ = settings;
        discovery_enabled_ = settings.discovery_enabled;
        makeTopics(settings);
        connected_.store(false, std::memory_order_release);
        network_matched_.store(false, std::memory_order_release);
        ESP_LOGI(kTag, "disabled; worker remains unallocated");
    }
}

MqttRuntimeSnapshot MqttService::snapshot() const {
    MqttRuntimeSnapshot result{};
    result.enabled = enabled_.load(std::memory_order_acquire);
    result.connected = connected_.load(std::memory_order_acquire);
    result.network_matched = network_matched_.load(std::memory_order_acquire);
    result.last_error = last_error_.load(std::memory_order_acquire);
    wifi_ap_record_t access_point{};
    if (esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
        std::snprintf(result.current_wifi_ssid,
                      sizeof(result.current_wifi_ssid), "%.*s", 32,
                      reinterpret_cast<const char*>(access_point.ssid));
    }
    taskENTER_CRITICAL(&runtime_mux_);
    std::snprintf(result.root_topic, sizeof(result.root_topic), "%s", root_topic_);
    std::snprintf(result.device_id, sizeof(result.device_id), "%s", device_id_);
    taskEXIT_CRITICAL(&runtime_mux_);
    return result;
}

void MqttService::taskEntry(void* context) {
    static_cast<MqttService*>(context)->run();
}

void MqttService::run() {
    int64_t next_publish_us = 0;
    int64_t mqtt_stack_diagnostic_us = 0;
    uint32_t diagnostic_revision = 0;
    while (!stopping_.load(std::memory_order_acquire)) {
        const MqttSettingsSnapshot settings = settings_.snapshot();
        char current_ssid[33]{};
        const bool network_matched = networkMatches(
            settings, current_ssid, sizeof(current_ssid));
        if (settings.revision != settings_revision_ ||
            network_matched != network_matched_.load(std::memory_order_acquire)) {
            reconfigure(settings);
        }
        const int64_t now = esp_timer_get_time();
        if (settings_revision_ != diagnostic_revision) {
            diagnostic_revision = settings_revision_;
            mqtt_stack_diagnostic_us = settings.enabled
                ? now + 15 * 1000000LL : 0;
        }
        if (connected_.load(std::memory_order_acquire) &&
            (publish_all_.exchange(false, std::memory_order_acq_rel) ||
             now >= next_publish_us)) {
            publishAll();
            next_publish_us = now + 5000000;
        } else if (connected_.load(std::memory_order_acquire) &&
                   dirty_.exchange(false, std::memory_order_acq_rel)) {
            publishState();
        }
        if (connected_.load(std::memory_order_acquire) &&
            alarms_dirty_.exchange(false, std::memory_order_acq_rel)) {
            publishAlarms();
        }
        if (mqtt_stack_diagnostic_us && now >= mqtt_stack_diagnostic_us) {
            TaskHandle_t mqtt_task = xTaskGetHandle("mqtt_task");
            ESP_LOGI(kTag,
                     "task diagnostics: mqtt_stack_hwm=%u bridge_stack_hwm=%u internal=%u largest=%u",
                     static_cast<unsigned>(mqtt_task
                         ? uxTaskGetStackHighWaterMark(mqtt_task) : 0),
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                     static_cast<unsigned>(heap_caps_get_free_size(
                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                     static_cast<unsigned>(heap_caps_get_largest_free_block(
                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
            mqtt_stack_diagnostic_us = 0;
        }
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    stopClient(false);
    task_ = nullptr;
    worker_running_.store(false, std::memory_order_release);
    vTaskDeleteWithCaps(nullptr);
}

void MqttService::observeUiEvent(const app::UiEvent& event, void* context) {
    if (context) static_cast<MqttService*>(context)->foldUiEvent(event);
}

void MqttService::foldUiEvent(const app::UiEvent& event) {
    bool alarm_change = false;
    taskENTER_CRITICAL(&state_mux_);
    switch (event.kind) {
    case app::UiEventKind::SourceChanged:
        state_.generation = event.generation;
        state_.source = event.media_source;
        state_.playback = event.playback;
        state_.station_number = event.station_number;
        state_.station_total = event.station_total;
        std::snprintf(state_.station_name, sizeof(state_.station_name), "%s",
                      event.text[0] == '.' ? event.text + 1 : event.text);
        state_.artist[0] = '\0';
        state_.title[0] = '\0';
        state_.position_ms = 0;
        state_.duration_ms = 0;
        break;
    case app::UiEventKind::MediaSourceChanged: state_.source = event.media_source; break;
    case app::UiEventKind::PlaybackChanged: state_.playback = event.playback; break;
    case app::UiEventKind::PlaybackProgress:
        if (!event.generation || event.generation == state_.generation) {
            state_.position_ms = event.position_ms;
            state_.duration_ms = event.duration_ms;
        }
        break;
    case app::UiEventKind::StationNameChanged:
        if ((!event.generation || event.generation == state_.generation) && event.text[0])
            std::snprintf(state_.station_name, sizeof(state_.station_name), "%s", event.text);
        break;
    case app::UiEventKind::MetadataChanged:
        if (!event.generation || event.generation == state_.generation) {
            state_.artist[0] = '\0';
            state_.title[0] = '\0';
            if (event.text_id == app::TextId::None) {
                if (event.metadata_structured) {
                    std::snprintf(state_.artist, sizeof(state_.artist), "%s", event.text);
                    std::snprintf(state_.title, sizeof(state_.title), "%s", event.secondary_text);
                } else {
                    const char* separator = std::strstr(event.text, " - ");
                    if (separator) {
                        const size_t length = std::min<size_t>(separator - event.text,
                                                               sizeof(state_.artist) - 1);
                        std::memcpy(state_.artist, event.text, length);
                        state_.artist[length] = '\0';
                        std::snprintf(state_.title, sizeof(state_.title), "%s", separator + 3);
                    } else {
                        std::snprintf(state_.title, sizeof(state_.title), "%s", event.text);
                    }
                }
            }
        }
        break;
    case app::UiEventKind::AudioFormatChanged:
        std::snprintf(state_.codec, sizeof(state_.codec), "%s", event.text);
        break;
    case app::UiEventKind::TelemetryChanged:
        state_.wifi_connected = event.wifi_connected;
        state_.wifi_rssi_dbm = event.wifi_rssi_dbm;
        std::snprintf(state_.wifi_ssid, sizeof(state_.wifi_ssid), "%s", event.text);
        std::snprintf(state_.wifi_ip, sizeof(state_.wifi_ip), "%s", event.secondary_text);
        break;
    case app::UiEventKind::VolumeChanged:
        state_.volume_percent = event.volume_percent;
        state_.muted = event.muted;
        break;
    case app::UiEventKind::QueueModeChanged:
        if (event.media_source == state_.source) {
            state_.shuffle = event.shuffle;
            state_.repeat = event.repeat_mode;
        }
        break;
    case app::UiEventKind::FavoritesChanged: state_.favorite = event.favorite; break;
    case app::UiEventKind::AudioOutputChanged: state_.output = event.audio_output; break;
    case app::UiEventKind::StandbyChanged: state_.standby = event.standby; break;
    case app::UiEventKind::BluetoothChanged:
        state_.bluetooth_connected = event.bluetooth_connected;
        break;
    case app::UiEventKind::BluetoothSettingsChanged:
        state_.bluetooth_connected = event.bluetooth_connected || event.address[0];
        state_.bluetooth_rssi_available = event.bluetooth_rssi_available;
        state_.bluetooth_rssi_dbm = event.bluetooth_rssi_dbm;
        state_.bluetooth_battery_available = event.bluetooth_battery_available;
        state_.bluetooth_battery_percent = event.bluetooth_battery_percent;
        std::snprintf(state_.bluetooth_name, sizeof(state_.bluetooth_name), "%s",
                      event.secondary_text[0] ? event.secondary_text : event.text);
        std::snprintf(state_.bluetooth_address, sizeof(state_.bluetooth_address), "%s",
                      event.address);
        break;
    case app::UiEventKind::ClockTtsSettingsChanged: state_.clock_tts = event.clock_tts; break;
    case app::UiEventKind::ClockTtsStateChanged: state_.clock_tts_active = event.clock_tts_active; break;
    case app::UiEventKind::LedStripSettingsChanged: state_.led_strip = event.led_strip; break;
    case app::UiEventKind::AlarmConfigChanged:
        if (event.alarm_index < state_.alarm.size()) {
            state_.alarm[event.alarm_index] = event.alarm;
            alarm_change = true;
        }
        break;
    case app::UiEventKind::AlarmStateChanged:
        state_.alarm_active = event.alarm_active;
        state_.alarm_snoozed = event.alarm_snoozed;
        state_.active_alarm_index = event.alarm_index;
        alarm_change = true;
        break;
    default: break;
    }
    taskEXIT_CRITICAL(&state_mux_);
    dirty_.store(true, std::memory_order_release);
    if (alarm_change) alarms_dirty_.store(true, std::memory_order_release);
}

MqttService::State MqttService::stateSnapshot() const {
    taskENTER_CRITICAL(&state_mux_);
    const State result = state_;
    taskEXIT_CRITICAL(&state_mux_);
    return result;
}

void MqttService::mqttEvent(void* handler_args, esp_event_base_t,
                            int32_t, void* event_data) {
    auto* self = static_cast<MqttService*>(handler_args);
    if (self && event_data)
        self->handleMqttEvent(static_cast<esp_mqtt_event_handle_t>(event_data));
}

void MqttService::handleMqttEvent(esp_mqtt_event_handle_t event) {
    switch (static_cast<esp_mqtt_event_id_t>(event->event_id)) {
    case MQTT_EVENT_CONNECTED:
        connected_.store(true, std::memory_order_release);
        last_error_.store(0, std::memory_order_release);
        esp_mqtt_client_subscribe(client_, command_topic_, 1);
        esp_mqtt_client_publish(client_, availability_topic_, "online", 0, 1, 1);
        publish_all_.store(true, std::memory_order_release);
        ESP_LOGI(kTag, "connected; root=%s", root_topic_);
        break;
    case MQTT_EVENT_DISCONNECTED:
        connected_.store(false, std::memory_order_release);
        ESP_LOGW(kTag, "disconnected");
        break;
    case MQTT_EVENT_DATA:
        if (event->current_data_offset == 0 &&
            event->data_len == event->total_data_len && event->data_len > 0 &&
            event->data_len < 512 &&
            event->topic_len == static_cast<int>(std::strlen(command_topic_)) &&
            std::memcmp(event->topic, command_topic_, event->topic_len) == 0) {
            handleCommand(event->data, static_cast<size_t>(event->data_len));
        }
        break;
    case MQTT_EVENT_ERROR:
        connected_.store(false, std::memory_order_release);
        last_error_.store(event->error_handle
                              ? event->error_handle->esp_tls_last_esp_err
                              : ESP_FAIL,
                          std::memory_order_release);
        ESP_LOGW(kTag, "transport error");
        break;
    default: break;
    }
}

void MqttService::makeTopics(const MqttSettingsSnapshot& settings) {
    taskENTER_CRITICAL(&runtime_mux_);
    if (settings.root_topic[0]) {
        std::snprintf(root_topic_, sizeof(root_topic_), "%s", settings.root_topic);
    } else {
        std::snprintf(root_topic_, sizeof(root_topic_), "fusionbeat/%s/", device_id_);
    }
    size_t length = std::strlen(root_topic_);
    if (length && root_topic_[length - 1] != '/' && length + 1 < sizeof(root_topic_)) {
        root_topic_[length++] = '/';
        root_topic_[length] = '\0';
    }
    std::snprintf(command_topic_, sizeof(command_topic_), "%scommand", root_topic_);
    std::snprintf(state_topic_, sizeof(state_topic_), "%sstate", root_topic_);
    std::snprintf(alarm_topic_, sizeof(alarm_topic_), "%salarms", root_topic_);
    std::snprintf(availability_topic_, sizeof(availability_topic_), "%savailability", root_topic_);
    std::snprintf(discovery_topic_, sizeof(discovery_topic_),
                  "fusionbeat/discovery/%s/config", device_id_);
    taskEXIT_CRITICAL(&runtime_mux_);
}

bool MqttService::networkMatches(const MqttSettingsSnapshot& settings,
                                 char* current_ssid, size_t capacity) const {
    if (current_ssid && capacity) current_ssid[0] = '\0';
    if (!settings.wifi_ssid[0]) return false;
    wifi_ap_record_t access_point{};
    if (esp_wifi_sta_get_ap_info(&access_point) != ESP_OK) return false;
    char connected[33]{};
    std::snprintf(connected, sizeof(connected), "%.*s", 32,
                  reinterpret_cast<const char*>(access_point.ssid));
    if (current_ssid && capacity)
        std::snprintf(current_ssid, capacity, "%s", connected);
    return std::strcmp(settings.wifi_ssid, connected) == 0;
}

void MqttService::reconfigure(const MqttSettingsSnapshot& settings) {
    settings_revision_ = settings.revision;
    stopClient(!settings.discovery_enabled);
    active_settings_ = settings;
    enabled_.store(settings.enabled, std::memory_order_release);
    discovery_enabled_ = settings.discovery_enabled;
    makeTopics(settings);
    char current_ssid[33]{};
    const bool network_matched = networkMatches(
        settings, current_ssid, sizeof(current_ssid));
    network_matched_.store(network_matched, std::memory_order_release);
    if (!settings.enabled || !settings.host[0]) {
        ESP_LOGI(kTag, "disabled");
        return;
    }
    if (!settings.wifi_ssid[0]) {
        ESP_LOGI(kTag, "suspended: no Wi-Fi network assigned");
        return;
    }
    if (!network_matched) {
        ESP_LOGI(kTag, "suspended on SSID %s; assigned SSID is %s",
                 current_ssid[0] ? current_ssid : "<disconnected>",
                 settings.wifi_ssid);
        return;
    }

    esp_mqtt_client_config_t config{};
    config.broker.address.hostname = active_settings_.host;
    config.broker.address.port = active_settings_.port;
    config.broker.address.transport = MQTT_TRANSPORT_OVER_TCP;
    config.credentials.client_id = client_id_;
    config.credentials.username = active_settings_.username[0]
                                      ? active_settings_.username : nullptr;
    config.credentials.authentication.password = active_settings_.password[0]
                                      ? active_settings_.password : nullptr;
    config.session.last_will.topic = availability_topic_;
    config.session.last_will.msg = "offline";
    config.session.last_will.qos = 1;
    config.session.last_will.retain = 1;
    config.session.keepalive = 30;
    // A Home Assistant broker is often reachable only on the home network.
    // Keep MQTT harmless on other SSIDs: a missing broker must not create a
    // new socket/TLS attempt every few seconds beside radio and WebUI traffic.
    config.network.reconnect_timeout_ms = 60000;
    config.network.timeout_ms = 8000;
    // Commands and JSON projection run in our PSRAM-backed bridge.  The IDF
    // MQTT task only performs plain TCP protocol I/O, for which 4 KiB leaves a
    // measured safety margin while preserving internal RAM for HTTPS META.
    config.task.stack_size = 4096;
    config.task.priority = 3;
    config.buffer.size = 2048;
    config.buffer.out_size = 2048;
    config.outbox.limit = 8192;
    client_ = esp_mqtt_client_init(&config);
    if (!client_) {
        last_error_.store(ESP_ERR_NO_MEM, std::memory_order_release);
        return;
    }
    esp_mqtt_client_register_event(client_, MQTT_EVENT_ANY, mqttEvent, this);
    const esp_err_t started = esp_mqtt_client_start(client_);
    if (started != ESP_OK) {
        last_error_.store(started, std::memory_order_release);
        esp_mqtt_client_destroy(client_);
        client_ = nullptr;
        ESP_LOGE(kTag, "start failed: %s", esp_err_to_name(started));
        return;
    }
    ESP_LOGI(kTag,
             "connecting to %s:%u; internal=%u largest=%u",
             active_settings_.host, static_cast<unsigned>(active_settings_.port),
             static_cast<unsigned>(heap_caps_get_free_size(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_largest_free_block(
                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
}

void MqttService::stopClient(bool clear_discovery) {
    if (!client_) return;
    if (connected_.load(std::memory_order_acquire)) {
        esp_mqtt_client_publish(client_, availability_topic_, "offline", 0, 1, 1);
        if (clear_discovery && previous_discovery_topic_[0])
            esp_mqtt_client_publish(client_, previous_discovery_topic_, "", 0, 1, 1);
    }
    esp_mqtt_client_stop(client_);
    esp_mqtt_client_destroy(client_);
    client_ = nullptr;
    connected_.store(false, std::memory_order_release);
}

void MqttService::publishAll() {
    if (!client_ || !connected_.load(std::memory_order_acquire)) return;
    publishState();
    publishAlarms();
    publishDiscovery();
    dirty_.store(false, std::memory_order_release);
    alarms_dirty_.store(false, std::memory_order_release);
}

void MqttService::publishState() {
    if (!client_ || !connected_.load(std::memory_order_acquire)) return;
    const State s = stateSnapshot();
    char station[192]{}, artist[192]{}, title[192]{}, ssid[72]{}, bt_name[128]{};
    jsonEscape(station, sizeof(station), s.station_name);
    jsonEscape(artist, sizeof(artist), s.artist);
    jsonEscape(title, sizeof(title), s.title);
    jsonEscape(ssid, sizeof(ssid), s.wifi_ssid);
    jsonEscape(bt_name, sizeof(bt_name), s.bluetooth_name);
    char payload[1792]{};
    const int length = std::snprintf(
        payload, sizeof(payload),
        "{\"playback\":\"%s\",\"standby\":%s,\"source\":\"%s\","
        "\"output\":\"%s\",\"volume\":%u,\"muted\":%s,"
        "\"station\":%u,\"stationTotal\":%u,\"stationName\":\"%s\","
        "\"artist\":\"%s\",\"title\":\"%s\",\"positionMs\":%lu,"
        "\"durationMs\":%lu,\"shuffle\":%s,\"repeat\":%u,\"favorite\":%s,"
        "\"wifi\":{\"connected\":%s,\"ssid\":\"%s\",\"ip\":\"%s\",\"rssi\":%d},"
        "\"bluetooth\":{\"connected\":%s,\"name\":\"%s\",\"address\":\"%s\","
        "\"rssi\":%d,\"rssiAvailable\":%s,\"battery\":%u,\"batteryAvailable\":%s},"
        "\"clockTts\":{\"enabled\":%s,\"active\":%s,\"interval\":%u,"
        "\"quietEnabled\":%s,\"quietFrom\":%u,\"quietTo\":%u},"
        "\"led\":{\"enabled\":%s,\"screensaver\":%s,\"effect\":%u,\"brightness\":%u},"
        "\"alarm\":{\"active\":%s,\"snoozed\":%s,\"index\":%u}}",
        playbackCode(s.playback), s.standby ? "true" : "false", sourceCode(s.source),
        outputCode(s.output), static_cast<unsigned>(s.volume_percent),
        s.muted ? "true" : "false", static_cast<unsigned>(s.station_number),
        static_cast<unsigned>(s.station_total), station, artist, title,
        static_cast<unsigned long>(s.position_ms),
        static_cast<unsigned long>(s.duration_ms), s.shuffle ? "true" : "false",
        static_cast<unsigned>(s.repeat), s.favorite ? "true" : "false",
        s.wifi_connected ? "true" : "false", ssid, s.wifi_ip, s.wifi_rssi_dbm,
        s.bluetooth_connected ? "true" : "false", bt_name, s.bluetooth_address,
        s.bluetooth_rssi_dbm, s.bluetooth_rssi_available ? "true" : "false",
        static_cast<unsigned>(s.bluetooth_battery_percent),
        s.bluetooth_battery_available ? "true" : "false",
        s.clock_tts.enabled ? "true" : "false",
        s.clock_tts_active ? "true" : "false",
        static_cast<unsigned>(s.clock_tts.interval_minutes),
        s.clock_tts.quiet_hours_enabled ? "true" : "false",
        static_cast<unsigned>(s.clock_tts.quiet_from_minutes),
        static_cast<unsigned>(s.clock_tts.quiet_to_minutes),
        s.led_strip.enabled ? "true" : "false",
        s.led_strip.screensaver_enabled ? "true" : "false",
        static_cast<unsigned>(s.led_strip.effect),
        static_cast<unsigned>(s.led_strip.brightness_percent),
        s.alarm_active ? "true" : "false", s.alarm_snoozed ? "true" : "false",
        static_cast<unsigned>(s.active_alarm_index));
    if (length > 0 && static_cast<size_t>(length) < sizeof(payload))
        esp_mqtt_client_publish(client_, state_topic_, payload, length, 1, 1);
}

void MqttService::publishAlarms() {
    if (!client_ || !connected_.load(std::memory_order_acquire)) return;
    const State s = stateSnapshot();
    char payload[1400]{};
    size_t used = std::snprintf(payload, sizeof(payload), "{\"alarms\":[");
    for (size_t i = 0; i < s.alarm.size() && used < sizeof(payload); ++i) {
        const app::AlarmConfig& a = s.alarm[i];
        const int written = std::snprintf(
            payload + used, sizeof(payload) - used,
            "%s{\"index\":%u,\"enabled\":%s,\"hour\":%u,\"minute\":%u,"
            "\"days\":%u,\"mediaMode\":%u,\"station\":%u,\"volume\":%u,"
            "\"fadeSeconds\":%u,\"snoozeMinutes\":%u,\"durationMinutes\":%u}",
            i ? "," : "", static_cast<unsigned>(i), a.enabled ? "true" : "false",
            static_cast<unsigned>(a.hour), static_cast<unsigned>(a.minute),
            static_cast<unsigned>(a.days_mask), static_cast<unsigned>(a.media_mode),
            static_cast<unsigned>(a.station_index), static_cast<unsigned>(a.volume_percent),
            static_cast<unsigned>(a.fade_seconds), static_cast<unsigned>(a.snooze_minutes),
            static_cast<unsigned>(a.duration_minutes));
        if (written <= 0 || static_cast<size_t>(written) >= sizeof(payload) - used) return;
        used += static_cast<size_t>(written);
    }
    if (used + 3 >= sizeof(payload)) return;
    payload[used++] = ']';
    payload[used++] = '}';
    payload[used] = '\0';
    esp_mqtt_client_publish(client_, alarm_topic_, payload, static_cast<int>(used), 1, 1);
}

void MqttService::publishDiscovery() {
    if (!client_ || !connected_.load(std::memory_order_acquire) ||
        !discovery_enabled_) return;
    const State s = stateSnapshot();
    const esp_app_desc_t* description = esp_app_get_description();
    char payload[760]{};
    const int length = std::snprintf(
        payload, sizeof(payload),
        "{\"id\":\"%s\",\"name\":\"FusionBeat\",\"root_topic\":\"%s\","
        "\"command_topic\":\"%s\",\"state_topic\":\"%s\","
        "\"alarm_topic\":\"%s\",\"availability_topic\":\"%s\","
        "\"sw_version\":\"%s\",\"manufacturer\":\"FusionBeat\","
        "\"model\":\"ESP32-S3 Media Player\",\"web_url\":\"http://%s/\","
        "\"capabilities\":[\"player\",\"playlist\",\"bluetooth\","
        "\"clock_tts\",\"ledstrip\",\"alarm\"]}",
        device_id_, root_topic_, command_topic_, state_topic_, alarm_topic_,
        availability_topic_, description ? description->version : "unknown",
        s.wifi_ip[0] ? s.wifi_ip : "fusionbeat.local");
    if (length > 0 && static_cast<size_t>(length) < sizeof(payload)) {
        esp_mqtt_client_publish(client_, discovery_topic_, payload, length, 1, 1);
        std::snprintf(previous_discovery_topic_, sizeof(previous_discovery_topic_), "%s",
                      discovery_topic_);
    }
}

void MqttService::handleCommand(const char* payload, size_t length) {
    if (!payload || !length || length >= 512) return;
    char command_text[512]{};
    std::memcpy(command_text, payload, length);
    command_text[length] = '\0';
    while (length && std::isspace(static_cast<unsigned char>(command_text[length - 1])))
        command_text[--length] = '\0';
    char* command = command_text;
    while (*command && std::isspace(static_cast<unsigned char>(*command))) ++command;
    State current = stateSnapshot();
    app::Command output{};
    bool ready = true;

    if (!std::strcmp(command, "previous")) output.kind = app::CommandKind::PreviousStation;
    else if (!std::strcmp(command, "next")) output.kind = app::CommandKind::NextStation;
    else if (!std::strcmp(command, "favorite=toggle")) output.kind = app::CommandKind::ToggleFavorite;
    else if (!std::strcmp(command, "shuffle=toggle")) output.kind = app::CommandKind::ToggleShuffle;
    else if (!std::strcmp(command, "repeat=cycle")) output.kind = app::CommandKind::CycleRepeat;
    else if (!std::strcmp(command, "mute=toggle")) output.kind = app::CommandKind::ToggleMute;
    else if (!std::strcmp(command, "alarm_snooze")) output.kind = app::CommandKind::SnoozeAlarm;
    else if (!std::strcmp(command, "alarm_dismiss")) output.kind = app::CommandKind::DismissAlarm;
    else if (startsWith(command, "power=")) {
        const char* value = command + 6;
        if (!std::strcmp(value, "toggle") ||
            (!std::strcmp(value, "on") && current.standby) ||
            (!std::strcmp(value, "off") && !current.standby))
            output.kind = app::CommandKind::ToggleStandby;
        else ready = false;
    } else if (startsWith(command, "playback=")) {
        const char* value = command + 9;
        const bool wants_play = !std::strcmp(value, "play");
        const bool wants_stop = !std::strcmp(value, "pause") || !std::strcmp(value, "stop");
        if (!std::strcmp(value, "toggle") ||
            (wants_play && current.playback != app::Playback::Playing) ||
            (wants_stop && current.playback == app::Playback::Playing))
            output.kind = app::CommandKind::ToggleRadio;
        else ready = false;
    } else if (startsWith(command, "volume=")) {
        const long volume = std::strtol(command + 7, nullptr, 10);
        if (volume < 0 || volume > 100) ready = false;
        else {
            output.kind = app::CommandKind::SetVolume;
            output.volume_percent = static_cast<uint8_t>(volume);
        }
    } else if (startsWith(command, "station=")) {
        const long station = std::strtol(command + 8, nullptr, 10);
        if (station < 1 || station > UINT16_MAX) ready = false;
        else {
            output.kind = app::CommandKind::PlayStation;
            output.station_index = static_cast<uint16_t>(station - 1);
            output.media_source = current.source;
        }
    } else if (startsWith(command, "source=")) {
        output.kind = app::CommandKind::SetSource;
        const char* value = command + 7;
        if (!std::strcmp(value, "web")) output.media_source = app::ui_contract::MediaSource::Web;
        else if (!std::strcmp(value, "sd")) output.media_source = app::ui_contract::MediaSource::Sd;
        else if (!std::strcmp(value, "dlna")) output.media_source = app::ui_contract::MediaSource::Dlna;
        else if (!std::strcmp(value, "bluetooth")) output.media_source = app::ui_contract::MediaSource::Bluetooth;
        else ready = false;
    } else if (startsWith(command, "output=")) {
        output.kind = app::CommandKind::SetAudioOutput;
        const char* value = command + 7;
        if (!std::strcmp(value, "both")) output.audio_output = app::ui_contract::AudioOutput::DacAndBluetooth;
        else if (!std::strcmp(value, "dac")) output.audio_output = app::ui_contract::AudioOutput::DacOnly;
        else if (!std::strcmp(value, "bluetooth")) output.audio_output = app::ui_contract::AudioOutput::BluetoothOnly;
        else ready = false;
    } else if (startsWith(command, "tts=")) {
        bool value = false;
        if (!parseBool(command + 4, value)) ready = false;
        else {
            output.kind = app::CommandKind::SetClockTtsSettings;
            output.clock_tts = current.clock_tts;
            output.clock_tts.enabled = value;
        }
    } else if (startsWith(command, "tts_interval=")) {
        const long interval = std::strtol(command + 13, nullptr, 10);
        if (interval != 15 && interval != 30 && interval != 60) ready = false;
        else {
            output.kind = app::CommandKind::SetClockTtsSettings;
            output.clock_tts = current.clock_tts;
            output.clock_tts.interval_minutes = static_cast<uint16_t>(interval);
        }
    } else if (startsWith(command, "led_enabled=")) {
        bool value = false;
        if (!parseBool(command + 12, value)) ready = false;
        else {
            output.kind = app::CommandKind::SetLedStripSettings;
            output.led_strip = current.led_strip;
            output.led_strip.enabled = value;
        }
    } else if (startsWith(command, "led_screensaver=")) {
        bool value = false;
        if (!parseBool(command + 16, value)) ready = false;
        else {
            output.kind = app::CommandKind::SetLedStripSettings;
            output.led_strip = current.led_strip;
            output.led_strip.screensaver_enabled = value;
        }
    } else if (startsWith(command, "led_brightness=")) {
        const long value = std::strtol(command + 15, nullptr, 10);
        if (value < 0 || value > 100) ready = false;
        else {
            output.kind = app::CommandKind::SetLedStripSettings;
            output.led_strip = current.led_strip;
            output.led_strip.brightness_percent = static_cast<uint8_t>(value);
        }
    } else if (startsWith(command, "led_effect=")) {
        const long value = std::strtol(command + 11, nullptr, 10);
        if (value < 0 || value >= static_cast<long>(app::LedStripEffect::Count)) ready = false;
        else {
            output.kind = app::CommandKind::SetLedStripSettings;
            output.led_strip = current.led_strip;
            output.led_strip.effect = static_cast<app::LedStripEffect>(value);
        }
    } else if (startsWith(command, "alarm_trigger=")) {
        const long index = std::strtol(command + 14, nullptr, 10);
        if (index < 0 || index >= static_cast<long>(app::kAlarmCount)) ready = false;
        else {
            output.kind = app::CommandKind::TriggerAlarm;
            output.alarm_index = static_cast<uint8_t>(index);
            output.alarm = current.alarm[index];
        }
    } else if (startsWith(command, "alarm=")) {
        char* fields[11]{};
        fields[0] = command + 6;
        for (size_t i = 1; i < std::size(fields); ++i) {
            fields[i] = std::strchr(fields[i - 1], ',');
            if (!fields[i]) { ready = false; break; }
            *fields[i]++ = '\0';
        }
        if (ready) {
            const long index = std::strtol(fields[0], nullptr, 10);
            if (index < 0 || index >= static_cast<long>(app::kAlarmCount)) ready = false;
            else {
                output.kind = app::CommandKind::SetAlarm;
                output.alarm_index = static_cast<uint8_t>(index);
                output.alarm.enabled = std::strtol(fields[1], nullptr, 10) != 0;
                output.alarm.hour = static_cast<uint8_t>(std::strtoul(fields[2], nullptr, 10));
                output.alarm.minute = static_cast<uint8_t>(std::strtoul(fields[3], nullptr, 10));
                output.alarm.days_mask = static_cast<uint8_t>(std::strtoul(fields[4], nullptr, 10));
                output.alarm.media_mode = static_cast<app::AlarmMediaMode>(std::strtoul(fields[5], nullptr, 10));
                output.alarm.station_index = static_cast<uint16_t>(std::strtoul(fields[6], nullptr, 10));
                output.alarm.volume_percent = static_cast<uint8_t>(std::strtoul(fields[7], nullptr, 10));
                output.alarm.fade_seconds = static_cast<uint16_t>(std::strtoul(fields[8], nullptr, 10));
                output.alarm.snooze_minutes = static_cast<uint8_t>(std::strtoul(fields[9], nullptr, 10));
                output.alarm.duration_minutes = static_cast<uint16_t>(std::strtoul(fields[10], nullptr, 10));
                ready = app::validAlarmConfig(output.alarm);
            }
        }
    } else {
        ready = false;
    }
    if (ready && !app::post_command(output))
        ESP_LOGW(kTag, "command queue full");
}

} // namespace net
