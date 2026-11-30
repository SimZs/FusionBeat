#pragma once

#include <atomic>
#include <cstdint>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace net {

struct MqttSettingsSnapshot {
    bool enabled = false;
    bool discovery_enabled = true;
    uint16_t port = 1883;
    char host[128]{};
    char username[64]{};
    char password[128]{};
    // Empty means the device-derived default: fusionbeat/<chip-id>/
    char root_topic[96]{};
    // MQTT is intentionally suspended unless the connected Wi-Fi has this
    // exact SSID. This keeps a home-only broker completely dormant elsewhere.
    char wifi_ssid[33]{};
    uint32_t revision = 0;
};

class MqttSettings final {
public:
    ~MqttSettings();
    MqttSettings(const MqttSettings&) = delete;
    MqttSettings& operator=(const MqttSettings&) = delete;
    MqttSettings() = default;

    esp_err_t begin();
    MqttSettingsSnapshot snapshot() const;
    bool set(const MqttSettingsSnapshot& settings);

private:
    bool persist(const MqttSettingsSnapshot& settings) const;
    static bool valid(const MqttSettingsSnapshot& settings);

    mutable StaticSemaphore_t mutex_storage_{};
    mutable SemaphoreHandle_t mutex_ = nullptr;
    MqttSettingsSnapshot settings_{};
    std::atomic<uint32_t> revision_{0};
};

} // namespace net
