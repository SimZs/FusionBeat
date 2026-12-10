#pragma once

#include "hal/display_hal.h"
#include "esp_lcd_panel_io.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace hal {

// Partial LVGL rectangles are assembled into full native scan frames in PSRAM.
class Axs15231bDisplay final : public DisplayHal {
public:
    esp_err_t begin() override;
    esp_err_t flush(int x1, int y1, int x2_exclusive, int y2_exclusive,
                    const void* rgb565) override;
    esp_err_t queueFlush(int x1, int y1, int x2_exclusive,
                         int y2_exclusive, const void* rgb565, bool last = true);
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
    static void teEdge(void* context);
    esp_err_t sendFrame();
    uint16_t* frame_ = nullptr;
    SemaphoreHandle_t te_edge_ = nullptr;
    bool first_frame_ = true;
    unsigned logged_frames_ = 0;
    SemaphoreHandle_t bus_lock_ = nullptr;
    esp_err_t applyBacklight(uint8_t percent);

    esp_lcd_panel_io_handle_t io_ = nullptr;
    uint16_t* stripe_ = nullptr;
    bool power_on_ = false;
    bool backlight_pwm_ready_ = false;
    bool rotation_180_ = false;
    bool inverted_ = false;
    uint8_t brightness_percent_ = 100;
};

} // namespace hal

