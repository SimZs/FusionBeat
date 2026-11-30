#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <ctime>

#include "app/alarm_store.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace app {

class AlarmService final {
public:
    explicit AlarmService(AlarmStore& store) : store_(store) {}
    bool begin();
    bool setProfile(uint8_t index, const AlarmConfig& config);
    bool snooze();
    bool dismiss(bool timed_out = false);
    void publishAll() const;
    bool active() const { return active_.load(std::memory_order_acquire); }
    std::time_t nextTriggerEpoch() const;

private:
    static void taskEntry(void* context);
    void run();
    bool trigger(uint8_t index, const AlarmConfig& config, bool snoozed);
    void publishState(bool active, bool snoozed, uint8_t index,
                      const AlarmConfig& config) const;

    AlarmStore& store_;
    mutable StaticSemaphore_t mutex_storage_{};
    mutable SemaphoreHandle_t mutex_ = nullptr;
    std::atomic<bool> active_{false};
    AlarmConfig active_config_{};
    uint8_t active_index_ = 0;
    bool snooze_pending_ = false;
    bool timeout_sent_ = false;
    std::time_t snooze_epoch_ = 0;
    std::time_t stop_epoch_ = 0;
    int64_t fade_started_us_ = 0;
    uint8_t last_ramp_volume_ = UINT8_MAX;
    std::array<uint64_t, kAlarmCount> last_fired_minute_{};
};

} // namespace app
