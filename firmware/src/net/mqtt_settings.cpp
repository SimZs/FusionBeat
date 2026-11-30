#include "net/mqtt_settings.h"

#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "net/edge_storage.h"

namespace {
constexpr char kTag[] = "fusionbeat_mqtt_cfg";
constexpr char kSettingsFile[] = "/edgefs/data/mqtt.tsv";
constexpr char kTemporaryFile[] = "/edgefs/data/mqtt.tsv.tmp";

bool validText(const char* text, size_t capacity, bool allow_empty) {
    if (!text) return false;
    const size_t length = std::strlen(text);
    if ((!allow_empty && !length) || length >= capacity) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text);
         *p; ++p) {
        if (*p < 0x20 || *p == 0x7f || *p == '\t' || *p == '\r' ||
            *p == '\n') return false;
    }
    return true;
}

bool validTopic(const char* topic, size_t capacity) {
    if (!validText(topic, capacity, true)) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(topic);
         *p; ++p) {
        if (*p == '#' || *p == '+') return false;
    }
    return true;
}

void stripLineEnd(char* line) {
    if (!line) return;
    line[std::strcspn(line, "\r\n")] = '\0';
}
} // namespace

namespace net {

MqttSettings::~MqttSettings() {
    if (mutex_) vSemaphoreDelete(mutex_);
}

bool MqttSettings::valid(const MqttSettingsSnapshot& settings) {
    return settings.port > 0 &&
           validText(settings.host, sizeof(settings.host), !settings.enabled) &&
           validText(settings.username, sizeof(settings.username), true) &&
           validText(settings.password, sizeof(settings.password), true) &&
           validTopic(settings.root_topic, sizeof(settings.root_topic)) &&
           validText(settings.wifi_ssid, sizeof(settings.wifi_ssid), true);
}

MqttSettingsSnapshot MqttSettings::snapshot() const {
    MqttSettingsSnapshot result{};
    if (mutex_) xSemaphoreTake(mutex_, portMAX_DELAY);
    result = settings_;
    result.revision = revision_.load(std::memory_order_relaxed);
    if (mutex_) xSemaphoreGive(mutex_);
    return result;
}

bool MqttSettings::persist(const MqttSettingsSnapshot& settings) const {
    FILE* file = std::fopen(kTemporaryFile, "wb");
    if (!file) return false;
    bool okay = std::fprintf(
        file,
        "enabled\t%u\ndiscovery\t%u\nhost\t%s\nport\t%u\nusername\t%s\npassword\t%s\nroot_topic\t%s\nwifi_ssid\t%s\n",
        settings.enabled ? 1U : 0U,
        settings.discovery_enabled ? 1U : 0U,
        settings.host, static_cast<unsigned>(settings.port), settings.username,
        settings.password, settings.root_topic, settings.wifi_ssid) > 0;
    if (okay && std::fflush(file) != 0) okay = false;
    if (std::fclose(file) != 0) okay = false;
    if (!okay || std::rename(kTemporaryFile, kSettingsFile) != 0) {
        std::remove(kTemporaryFile);
        return false;
    }
    return true;
}

esp_err_t MqttSettings::begin() {
    if (!mutex_) mutex_ = xSemaphoreCreateMutexStatic(&mutex_storage_);
    if (!mutex_) return ESP_ERR_NO_MEM;
    const esp_err_t storage = mountEdgeStorage();
    if (storage != ESP_OK) return storage;

    MqttSettingsSnapshot loaded{};
    FILE* file = std::fopen(kSettingsFile, "rb");
    if (file) {
        char line[320]{};
        while (std::fgets(line, sizeof(line), file)) {
            stripLineEnd(line);
            char* separator = std::strchr(line, '\t');
            if (!separator) continue;
            *separator++ = '\0';
            if (std::strcmp(line, "enabled") == 0)
                loaded.enabled = std::strcmp(separator, "1") == 0;
            else if (std::strcmp(line, "discovery") == 0)
                loaded.discovery_enabled = std::strcmp(separator, "0") != 0;
            else if (std::strcmp(line, "host") == 0)
                std::snprintf(loaded.host, sizeof(loaded.host), "%s", separator);
            else if (std::strcmp(line, "port") == 0) {
                const unsigned long port = std::strtoul(separator, nullptr, 10);
                if (port > 0 && port <= UINT16_MAX)
                    loaded.port = static_cast<uint16_t>(port);
            } else if (std::strcmp(line, "username") == 0)
                std::snprintf(loaded.username, sizeof(loaded.username), "%s", separator);
            else if (std::strcmp(line, "password") == 0)
                std::snprintf(loaded.password, sizeof(loaded.password), "%s", separator);
            else if (std::strcmp(line, "root_topic") == 0)
                std::snprintf(loaded.root_topic, sizeof(loaded.root_topic), "%s", separator);
            else if (std::strcmp(line, "wifi_ssid") == 0)
                std::snprintf(loaded.wifi_ssid, sizeof(loaded.wifi_ssid), "%s", separator);
        }
        std::fclose(file);
    }
    if (!valid(loaded)) {
        ESP_LOGW(kTag, "invalid MQTT settings ignored");
        loaded = {};
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    settings_ = loaded;
    revision_.store(1, std::memory_order_release);
    xSemaphoreGive(mutex_);
    return ESP_OK;
}

bool MqttSettings::set(const MqttSettingsSnapshot& settings) {
    if (!valid(settings) || !persist(settings)) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    settings_ = settings;
    settings_.revision = 0;
    revision_.fetch_add(1, std::memory_order_release);
    xSemaphoreGive(mutex_);
    return true;
}

} // namespace net
