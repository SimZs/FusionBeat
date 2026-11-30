#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "app/alarm_store.h"
#include "app/model.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mqtt_client.h"
#include "net/device_settings.h"
#include "net/mqtt_settings.h"

namespace net {

struct MqttRuntimeSnapshot {
    bool enabled = false;
    bool connected = false;
    bool network_matched = false;
    int last_error = 0;
    char root_topic[96]{};
    char device_id[13]{};
    char current_wifi_ssid[33]{};
};

// Native ESP-IDF MQTT bridge. UI events are folded into a fixed-size state
// projection; publishing and reconnect work run only in the MQTT worker.
class MqttService final {
public:
    MqttService(MqttSettings& settings, const DeviceSettings& device_settings,
                const app::AlarmStore& alarms)
        : settings_(settings), device_settings_(device_settings), alarms_(alarms) {}
    ~MqttService();
    MqttService(const MqttService&) = delete;
    MqttService& operator=(const MqttService&) = delete;

    bool begin();
    // Called after the persisted settings were changed by the WebUI.  The
    // bridge worker is created lazily so disabled MQTT consumes no task stack.
    void settingsChanged();
    MqttRuntimeSnapshot snapshot() const;

private:
    struct State {
        uint32_t generation = 0;
        app::Playback playback = app::Playback::Stopped;
        app::ui_contract::MediaSource source = app::ui_contract::MediaSource::Web;
        app::ui_contract::AudioOutput output =
            app::ui_contract::AudioOutput::DacAndBluetooth;
        app::ui_contract::RepeatMode repeat = app::ui_contract::RepeatMode::Off;
        app::ClockTtsSettings clock_tts{};
        app::LedStripSettings led_strip{};
        std::array<app::AlarmConfig, app::kAlarmCount> alarm{};
        uint16_t station_number = 0;
        uint16_t station_total = 0;
        uint32_t position_ms = 0;
        uint32_t duration_ms = 0;
        uint8_t volume_percent = 100;
        uint8_t led_brightness = 60;
        int16_t wifi_rssi_dbm = 0;
        int16_t bluetooth_rssi_dbm = 0;
        uint8_t bluetooth_battery_percent = 0;
        uint8_t active_alarm_index = 0;
        bool standby = false;
        bool muted = false;
        bool shuffle = false;
        bool favorite = false;
        bool wifi_connected = false;
        bool bluetooth_connected = false;
        bool bluetooth_battery_available = false;
        bool bluetooth_rssi_available = false;
        bool clock_tts_active = false;
        bool alarm_active = false;
        bool alarm_snoozed = false;
        char station_name[96]{};
        char artist[96]{};
        char title[96]{};
        char codec[20]{};
        char wifi_ssid[33]{};
        char wifi_ip[16]{};
        char bluetooth_name[64]{};
        char bluetooth_address[13]{};
    };

    static void taskEntry(void* context);
    bool startWorker();
    void run();
    static void observeUiEvent(const app::UiEvent& event, void* context);
    void foldUiEvent(const app::UiEvent& event);
    static void mqttEvent(void* handler_args, esp_event_base_t base,
                          int32_t event_id, void* event_data);
    void handleMqttEvent(esp_mqtt_event_handle_t event);
    void reconfigure(const MqttSettingsSnapshot& settings);
    void stopClient(bool clear_discovery);
    void publishAll();
    void publishState();
    void publishAlarms();
    void publishDiscovery();
    void handleCommand(const char* payload, size_t length);
    State stateSnapshot() const;
    void makeTopics(const MqttSettingsSnapshot& settings);
    bool networkMatches(const MqttSettingsSnapshot& settings,
                        char* current_ssid, size_t capacity) const;

    MqttSettings& settings_;
    const DeviceSettings& device_settings_;
    const app::AlarmStore& alarms_;
    mutable portMUX_TYPE state_mux_ = portMUX_INITIALIZER_UNLOCKED;
    mutable portMUX_TYPE runtime_mux_ = portMUX_INITIALIZER_UNLOCKED;
    State state_{};
    std::atomic<bool> connected_{false};
    std::atomic<bool> dirty_{true};
    std::atomic<bool> alarms_dirty_{true};
    std::atomic<bool> publish_all_{true};
    std::atomic<int> last_error_{0};
    std::atomic<bool> stopping_{false};
    std::atomic<bool> worker_running_{false};
    TaskHandle_t task_ = nullptr;
    esp_mqtt_client_handle_t client_ = nullptr;
    uint32_t settings_revision_ = 0;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> network_matched_{false};
    bool discovery_enabled_ = true;
    char device_id_[13]{};
    char client_id_[40]{};
    char root_topic_[96]{};
    char command_topic_[120]{};
    char state_topic_[120]{};
    char alarm_topic_[120]{};
    char availability_topic_[120]{};
    char discovery_topic_[128]{};
    char previous_discovery_topic_[128]{};
    MqttSettingsSnapshot active_settings_{};
};

} // namespace net
