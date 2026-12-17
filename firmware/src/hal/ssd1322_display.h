#pragma once

#include "hal/display_hal.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <cstdint>

namespace hal {

class Ssd1322Display final : public DisplayHal {
public:
    esp_err_t begin() override;
    esp_err_t flush(int x1, int y1, int x2_exclusive, int y2_exclusive,
                    const void* rgb565) override;
    esp_err_t queueFlush(int x1, int y1, int x2_exclusive, int y2_exclusive,
                         const void* rgb565, bool last_part = true);
    esp_err_t waitFlush();
    esp_err_t setPower(bool on) override;
    esp_err_t setBrightness(uint8_t percent) override;
    esp_err_t setRotation180(bool enabled);
    esp_err_t setInverted(bool enabled);
    int width() const override;
    int height() const override;

private:
    spi_device_handle_t spi_ = nullptr;
    uint8_t* gray4_fb_ = nullptr;
    uint8_t* tx_buf_ = nullptr;
    bool power_on_ = false;
    bool rotation_180_ = false;
    bool inverted_ = false;
    uint8_t brightness_percent_ = 100;

    esp_err_t sendCommand(uint8_t cmd, const uint8_t* data = nullptr, size_t len = 0);
    esp_err_t pushFrame();
    esp_err_t applyContrast(uint8_t percent);
};

} // namespace hal
