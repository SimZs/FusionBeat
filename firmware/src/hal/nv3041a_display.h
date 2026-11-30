#pragma once

#include "hal/display_hal.h"
#include "driver/spi_master.h"

namespace hal {

// Native ESP-IDF QSPI adapter for the 480x272 NV3041A panel. The controller
// uses a 0x02 register-write envelope and a 0x32/0x003c00 quad pixel stream;
// it is not compatible with the ordinary DC-pin SPI panel interface.
class Nv3041aDisplay final : public DisplayHal {
public:
    esp_err_t begin() override;
    esp_err_t flush(int x1, int y1, int x2_exclusive, int y2_exclusive,
                    const void* rgb565) override;
    esp_err_t queueFlush(int x1, int y1, int x2_exclusive,
                         int y2_exclusive, const void* rgb565);
    esp_err_t waitFlush();
    esp_err_t setPower(bool on) override;
    esp_err_t setBrightness(uint8_t percent) override;
    esp_err_t setRotation180(bool enabled);
    esp_err_t setInverted(bool enabled);
    int width() const override;
    int height() const override;

private:
    esp_err_t writeRegister(uint8_t command, const void* data = nullptr,
                            size_t size = 0);
    esp_err_t writePixels(const void* data, size_t size);
    esp_err_t setAddressWindow(int x1, int y1, int x2_exclusive,
                               int y2_exclusive);
    esp_err_t applyBacklight(uint8_t percent);

    spi_device_handle_t spi_ = nullptr;
    bool power_on_ = false;
    bool backlight_pwm_ready_ = false;
    bool rotation_180_ = false;
    bool inverted_ = false;
    uint8_t brightness_percent_ = 100;
};

} // namespace hal

