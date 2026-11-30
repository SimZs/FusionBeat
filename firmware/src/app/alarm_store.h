#pragma once

#include <array>
#include <cstddef>

#include "app/model.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

namespace app {

bool validAlarmConfig(const AlarmConfig& config);

class AlarmStore final {
public:
    using Snapshot = std::array<AlarmConfig, kAlarmCount>;

    AlarmStore() = default;
    ~AlarmStore();
    AlarmStore(const AlarmStore&) = delete;
    AlarmStore& operator=(const AlarmStore&) = delete;

    esp_err_t begin();
    Snapshot snapshot() const;
    bool set(size_t index, const AlarmConfig& config);
    bool ready() const { return handle_ != 0; }

private:
    bool persistUnlocked(const Snapshot& alarms) const;

    nvs_handle_t handle_ = 0;
    mutable StaticSemaphore_t mutex_storage_{};
    mutable SemaphoreHandle_t mutex_ = nullptr;
    Snapshot alarms_{};
};

} // namespace app
