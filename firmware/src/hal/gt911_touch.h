#pragma once

#include "hal/input_hal.h"
#include "driver/i2c_master.h"

namespace hal {

class Gt911Touch final : public InputHal {
public:
    esp_err_t begin() override;
    TouchPoint poll() override;
    void setRotation180(bool enabled) { rotation_180_ = enabled; }

private:
    esp_err_t readRegister(uint16_t address, void* data, size_t size);
    esp_err_t writeRegister(uint16_t address, const void* data, size_t size);

    i2c_master_dev_handle_t device_ = nullptr;
    bool rotation_180_ = false;
};

} // namespace hal

