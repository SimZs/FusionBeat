#include "app/alarm_service.h"

#include <algorithm>
#include <cstring>

#include "app/event_bus.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "fusionbeat_alarm";
constexpr std::time_t kValidEpoch = 1609459200; // 2021-01-01 UTC
constexpr int kTaskCore = 0;
constexpr int kTaskPriority = 2;
constexpr int kTaskStackBytes = 4096;

uint8_t weekdayBit(const std::tm& local) {
    // tm_wday: Sunday=0; alarm mask: Monday=bit0 ... Sunday=bit6.
    return static_cast<uint8_t>(1U << ((local.tm_wday + 6) % 7));
}

uint64_t localMinuteKey(const std::tm& local) {
    return static_cast<uint64_t>(local.tm_year + 1900) * 100000000ULL +
           static_cast<uint64_t>(local.tm_yday) * 10000ULL +
           static_cast<uint64_t>(local.tm_hour) * 100ULL +
           static_cast<uint64_t>(local.tm_min);
}
} // namespace

namespace app {

bool AlarmService::begin() {
    if (!mutex_) mutex_ = xSemaphoreCreateMutexStatic(&mutex_storage_);
    if (!mutex_) return false;
    publishAll();
    // Alarm scheduling is latency-insensitive and does not touch DMA. Keep its
    // sleeping worker stack in PSRAM so high-bitrate audio retains the scarce
    // internal heap for TLS, I2S and codec allocations.
    return xTaskCreatePinnedToCoreWithCaps(
               taskEntry, "alarm_service", kTaskStackBytes, this,
               kTaskPriority, nullptr, kTaskCore,
               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

void AlarmService::taskEntry(void* context) {
    static_cast<AlarmService*>(context)->run();
}

void AlarmService::publishAll() const {
    const AlarmStore::Snapshot alarms = store_.snapshot();
    for (size_t index = 0; index < alarms.size(); ++index) {
        UiEvent event{};
        event.kind = UiEventKind::AlarmConfigChanged;
        event.alarm_index = static_cast<uint8_t>(index);
        event.item_count = static_cast<uint8_t>(alarms.size());
        event.alarm = alarms[index];
        post_ui(event);
    }
}

bool AlarmService::setProfile(uint8_t index, const AlarmConfig& config) {
    if (index >= kAlarmCount || !store_.set(index, config)) return false;
    if (mutex_) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        if (index == active_index_ && !config.enabled) {
            snooze_pending_ = false;
            snooze_epoch_ = 0;
        }
        xSemaphoreGive(mutex_);
    }
    UiEvent event{};
    event.kind = UiEventKind::AlarmConfigChanged;
    event.alarm_index = index;
    event.item_count = kAlarmCount;
    event.alarm = config;
    event.text_id = TextId::AlarmSaved;
    post_ui(event);
    return true;
}

void AlarmService::publishState(bool active, bool snoozed, uint8_t index,
                                const AlarmConfig& config) const {
    UiEvent event{};
    event.kind = UiEventKind::AlarmStateChanged;
    event.alarm_active = active;
    event.alarm_snoozed = snoozed;
    event.alarm_index = index;
    event.alarm = config;
    post_ui(event);
}

bool AlarmService::trigger(uint8_t index, const AlarmConfig& config,
                           bool snoozed) {
    Command command{};
    command.kind = CommandKind::TriggerAlarm;
    command.alarm_index = index;
    command.alarm = config;
    if (!post_command(command)) {
        ESP_LOGE(kTag, "alarm command queue full");
        return false;
    }

    const std::time_t now = std::time(nullptr);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    active_config_ = config;
    active_index_ = index;
    active_.store(true, std::memory_order_release);
    snooze_pending_ = false;
    snooze_epoch_ = 0;
    timeout_sent_ = false;
    stop_epoch_ = now + static_cast<std::time_t>(config.duration_minutes) * 60;
    fade_started_us_ = esp_timer_get_time();
    last_ramp_volume_ = UINT8_MAX;
    xSemaphoreGive(mutex_);
    publishState(true, snoozed, index, config);
    ESP_LOGI(kTag, "alarm %u triggered%s at %02u:%02u",
             static_cast<unsigned>(index + 1), snoozed ? " after snooze" : "",
             config.hour, config.minute);
    return true;
}

bool AlarmService::snooze() {
    if (!mutex_ || !active()) return false;
    AlarmConfig config{};
    uint8_t index = 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    config = active_config_;
    index = active_index_;
    active_.store(false, std::memory_order_release);
    snooze_pending_ = true;
    snooze_epoch_ = std::time(nullptr) +
                    static_cast<std::time_t>(config.snooze_minutes) * 60;
    stop_epoch_ = 0;
    xSemaphoreGive(mutex_);
    publishState(false, true, index, config);
    ESP_LOGI(kTag, "alarm %u snoozed for %u minutes",
             static_cast<unsigned>(index + 1), config.snooze_minutes);
    return true;
}

bool AlarmService::dismiss(bool timed_out) {
    if (!mutex_) return false;
    AlarmConfig config{};
    uint8_t index = 0;
    bool had_alarm = false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    had_alarm = active_.load(std::memory_order_acquire) || snooze_pending_;
    config = active_config_;
    index = active_index_;
    active_.store(false, std::memory_order_release);
    snooze_pending_ = false;
    snooze_epoch_ = 0;
    stop_epoch_ = 0;
    timeout_sent_ = false;
    xSemaphoreGive(mutex_);
    if (had_alarm) publishState(false, false, index, config);
    ESP_LOGI(kTag, "alarm %u %s", static_cast<unsigned>(index + 1),
             timed_out ? "auto-stopped" : "dismissed");
    return had_alarm;
}

std::time_t AlarmService::nextTriggerEpoch() const {
    if (!mutex_) return 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const std::time_t snooze = snooze_pending_ ? snooze_epoch_ : 0;
    xSemaphoreGive(mutex_);
    if (snooze) return snooze;

    const std::time_t now = std::time(nullptr);
    if (now < kValidEpoch) return 0;
    const AlarmStore::Snapshot alarms = store_.snapshot();
    for (int minute = 1; minute <= 8 * 24 * 60; ++minute) {
        const std::time_t candidate = now + minute * 60;
        std::tm local{};
        if (!localtime_r(&candidate, &local)) continue;
        for (const AlarmConfig& alarm : alarms) {
            if (alarm.enabled && alarm.hour == local.tm_hour &&
                alarm.minute == local.tm_min &&
                (alarm.days_mask & weekdayBit(local))) return candidate;
        }
    }
    return 0;
}

void AlarmService::run() {
    while (true) {
        const std::time_t now = std::time(nullptr);
        if (now >= kValidEpoch) {
            bool active = false;
            bool snooze_due = false;
            bool timeout_due = false;
            AlarmConfig active_config{};
            uint8_t active_index = 0;
            int64_t fade_started = 0;
            uint8_t last_ramp = UINT8_MAX;
            xSemaphoreTake(mutex_, portMAX_DELAY);
            active = active_.load(std::memory_order_acquire);
            active_config = active_config_;
            active_index = active_index_;
            fade_started = fade_started_us_;
            last_ramp = last_ramp_volume_;
            snooze_due = snooze_pending_ && now >= snooze_epoch_;
            timeout_due = active && !timeout_sent_ && now >= stop_epoch_;
            if (timeout_due) timeout_sent_ = true;
            xSemaphoreGive(mutex_);

            if (snooze_due) {
                trigger(active_index, active_config, true);
            } else if (!active) {
                const AlarmStore::Snapshot alarms = store_.snapshot();
                std::tm local{};
                if (localtime_r(&now, &local)) {
                    const uint64_t key = localMinuteKey(local);
                    const uint8_t day = weekdayBit(local);
                    for (size_t index = 0; index < alarms.size(); ++index) {
                        const AlarmConfig& alarm = alarms[index];
                        if (!alarm.enabled || !(alarm.days_mask & day) ||
                            alarm.hour != local.tm_hour ||
                            alarm.minute != local.tm_min ||
                            last_fired_minute_[index] == key) continue;
                        last_fired_minute_[index] = key;
                        if (trigger(static_cast<uint8_t>(index), alarm, false)) break;
                    }
                }
            } else {
                uint8_t requested = active_config.volume_percent;
                if (active_config.fade_seconds) {
                    const int64_t elapsed = std::max<int64_t>(
                        0, esp_timer_get_time() - fade_started);
                    const uint32_t elapsed_seconds = static_cast<uint32_t>(elapsed / 1000000);
                    const uint8_t start = std::min<uint8_t>(5, active_config.volume_percent);
                    if (elapsed_seconds < active_config.fade_seconds) {
                        requested = static_cast<uint8_t>(
                            start + (static_cast<uint32_t>(active_config.volume_percent - start) *
                                     elapsed_seconds) / active_config.fade_seconds);
                    }
                }
                if (requested != last_ramp) {
                    Command command{};
                    command.kind = CommandKind::RampAlarmVolume;
                    command.volume_percent = requested;
                    if (post_command(command)) {
                        xSemaphoreTake(mutex_, portMAX_DELAY);
                        last_ramp_volume_ = requested;
                        xSemaphoreGive(mutex_);
                    }
                }
                if (timeout_due) {
                    Command command{};
                    command.kind = CommandKind::AlarmTimedOut;
                    command.alarm_index = active_index;
                    post_command(command);
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}

} // namespace app
