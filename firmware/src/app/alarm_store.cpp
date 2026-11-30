#include "app/alarm_store.h"

#include <cstring>

#include "esp_log.h"
#include "nvs_flash.h"

namespace {
constexpr char kTag[] = "fusionbeat_alarm_store";
constexpr char kNamespace[] = "fb_alarms";
constexpr char kStateKey[] = "profiles";
constexpr uint32_t kMagic = 0x4642414c; // FBAL
constexpr uint16_t kSchema = 1;

struct __attribute__((packed)) StoredAlarm {
    uint8_t enabled = 0;
    uint8_t hour = 7;
    uint8_t minute = 0;
    uint8_t days_mask = 0x7f;
    uint8_t media_mode = 0;
    uint8_t volume_percent = 35;
    uint8_t snooze_minutes = 10;
    uint8_t reserved = 0;
    uint16_t station_index = UINT16_MAX;
    uint16_t fade_seconds = 60;
    uint16_t duration_minutes = 60;
};

struct __attribute__((packed)) StoredAlarms {
    uint32_t magic = kMagic;
    uint16_t schema = kSchema;
    uint16_t size = sizeof(StoredAlarms);
    StoredAlarm profiles[app::kAlarmCount]{};
};

app::AlarmConfig decode(const StoredAlarm& stored) {
    app::AlarmConfig result{};
    result.enabled = stored.enabled != 0;
    result.hour = stored.hour;
    result.minute = stored.minute;
    result.days_mask = stored.days_mask;
    result.media_mode = static_cast<app::AlarmMediaMode>(stored.media_mode);
    result.station_index = stored.station_index;
    result.volume_percent = stored.volume_percent;
    result.fade_seconds = stored.fade_seconds;
    result.snooze_minutes = stored.snooze_minutes;
    result.duration_minutes = stored.duration_minutes;
    return result;
}

StoredAlarm encode(const app::AlarmConfig& config) {
    StoredAlarm stored{};
    stored.enabled = config.enabled ? 1 : 0;
    stored.hour = config.hour;
    stored.minute = config.minute;
    stored.days_mask = config.days_mask;
    stored.media_mode = static_cast<uint8_t>(config.media_mode);
    stored.station_index = config.station_index;
    stored.volume_percent = config.volume_percent;
    stored.fade_seconds = config.fade_seconds;
    stored.snooze_minutes = config.snooze_minutes;
    stored.duration_minutes = config.duration_minutes;
    return stored;
}
} // namespace

namespace app {

bool validAlarmConfig(const AlarmConfig& config) {
    return config.hour < 24 && config.minute < 60 &&
           (config.days_mask & 0x7f) != 0 &&
           (config.days_mask & 0x80) == 0 &&
           config.media_mode < AlarmMediaMode::Count &&
           config.volume_percent <= 100 &&
           config.fade_seconds <= 30U * 60U &&
           config.snooze_minutes >= 1 && config.snooze_minutes <= 60 &&
           config.duration_minutes >= 1 && config.duration_minutes <= 240;
}

AlarmStore::~AlarmStore() {
    if (handle_) nvs_close(handle_);
    if (mutex_) vSemaphoreDelete(mutex_);
}

esp_err_t AlarmStore::begin() {
    if (handle_) return ESP_OK;
    if (!mutex_) mutex_ = xSemaphoreCreateMutexStatic(&mutex_storage_);
    if (!mutex_) return ESP_ERR_NO_MEM;
    const esp_err_t init = nvs_flash_init();
    if (init != ESP_OK) return init;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle_);
    if (result != ESP_OK) return result;

    StoredAlarms stored{};
    size_t size = sizeof(stored);
    result = nvs_get_blob(handle_, kStateKey, &stored, &size);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(kTag, "no saved alarms; four disabled profiles active");
        return ESP_OK;
    }
    if (result != ESP_OK) return result;
    if (size != sizeof(stored) || stored.magic != kMagic ||
        stored.schema != kSchema || stored.size != sizeof(stored)) {
        ESP_LOGW(kTag, "saved alarms are incompatible; defaults active");
        return ESP_OK;
    }
    for (size_t index = 0; index < kAlarmCount; ++index) {
        const AlarmConfig decoded = decode(stored.profiles[index]);
        if (!validAlarmConfig(decoded)) {
            ESP_LOGW(kTag, "alarm %u is invalid; defaults active",
                     static_cast<unsigned>(index + 1));
            alarms_ = {};
            return ESP_OK;
        }
        alarms_[index] = decoded;
    }
    ESP_LOGI(kTag, "loaded %u alarm profiles", static_cast<unsigned>(kAlarmCount));
    return ESP_OK;
}

AlarmStore::Snapshot AlarmStore::snapshot() const {
    Snapshot result{};
    if (!mutex_) return result;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    result = alarms_;
    xSemaphoreGive(mutex_);
    return result;
}

bool AlarmStore::persistUnlocked(const Snapshot& alarms) const {
    if (!handle_) return false;
    StoredAlarms stored{};
    for (size_t index = 0; index < kAlarmCount; ++index) {
        stored.profiles[index] = encode(alarms[index]);
    }
    esp_err_t result = nvs_set_blob(handle_, kStateKey, &stored, sizeof(stored));
    if (result == ESP_OK) result = nvs_commit(handle_);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "alarm save failed: %s", esp_err_to_name(result));
        return false;
    }
    return true;
}

bool AlarmStore::set(size_t index, const AlarmConfig& config) {
    if (!mutex_ || index >= kAlarmCount || !validAlarmConfig(config)) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    Snapshot updated = alarms_;
    updated[index] = config;
    const bool saved = persistUnlocked(updated);
    if (saved) alarms_ = updated;
    xSemaphoreGive(mutex_);
    if (saved) {
        ESP_LOGI(kTag,
                 "saved alarm %u: enabled=%u %02u:%02u days=%02x mode=%u station=%u volume=%u fade=%us snooze=%um duration=%um",
                 static_cast<unsigned>(index + 1), config.enabled ? 1U : 0U,
                 config.hour, config.minute, config.days_mask,
                 static_cast<unsigned>(config.media_mode),
                 config.station_index == kAlarmCurrentStation
                     ? 0U : static_cast<unsigned>(config.station_index + 1),
                 config.volume_percent, config.fade_seconds,
                 config.snooze_minutes, config.duration_minutes);
    }
    return saved;
}

} // namespace app
