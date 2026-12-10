#pragma once

#include "hal/input_hal.h"
#include "driver/i2c_master.h"

namespace hal {
class Axs15231bTouch final : public InputHal {
public:
    esp_err_t begin() override;
    TouchPoint poll() override;
    void setRotation180(bool enabled) { rotation_180_ = enabled; }

private:
    i2c_master_dev_handle_t device_ = nullptr;
    bool rotation_180_ = false;
};
} // namespace hal

