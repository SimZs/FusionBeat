#pragma once

#include <cstddef>
#include <cstdint>

#include "hal/input_hal.h"
#include "driver/spi_master.h"

namespace hal {

struct RawTouchPoint {
    bool pressed = false;
    uint16_t x = 0;
    uint16_t y = 0;
};

struct TouchCalibrationPoint {
    uint16_t raw_x = 0;
    uint16_t raw_y = 0;
    int16_t screen_x = 0;
    int16_t screen_y = 0;
};

enum class TouchCalibrationPhase : uint8_t {
    Default,
    Running,
    Calibrated,
    Failed,
};

struct TouchCalibrationStatus {
    bool available = false;
    bool stored = false;
    bool active = false;
    TouchCalibrationPhase phase = TouchCalibrationPhase::Default;
    uint8_t step = 0;
    uint8_t total = 5;
    uint16_t maximum_error_tenths = 0;
};

// Native ESP-IDF XPT2046 adapter. The controller is attached as an
// independent SPI device, so the ESP-IDF bus arbiter serializes it with the
// display and SDSPI devices that use the same host.
class Xpt2046Touch final : public InputHal {
public:
    esp_err_t prepareChipSelect();
    esp_err_t begin() override;
    TouchPoint poll() override;
    RawTouchPoint pollRaw();
    void setRotation180(bool enabled) { rotation_180_ = enabled; }

    esp_err_t calibrate(const TouchCalibrationPoint* points, size_t count,
                        uint16_t* maximum_error_tenths = nullptr);
    esp_err_t resetCalibration();
    bool hasCalibration() const { return calibration_valid_; }

    static TouchCalibrationStatus calibrationStatus();
    static void reportCalibrationProgress(TouchCalibrationPhase phase,
                                          uint8_t step, uint8_t total,
                                          uint16_t maximum_error_tenths = 0);

private:
    esp_err_t loadCalibration();
    esp_err_t readAdc(uint8_t command, uint16_t& value);
    bool readRawPoint(int& raw_x, int& raw_y);
    TouchPoint releaseOrHoldLast();

    spi_device_handle_t device_ = nullptr;
    TouchPoint last_point_{};
    bool rotation_180_ = false;
    uint8_t missed_samples_ = 0;
    bool calibration_valid_ = false;
    float calibration_[6]{};
};

} // namespace hal
