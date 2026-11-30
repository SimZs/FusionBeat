#pragma once

#include "hal/display_hal.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace hal {

// Common SPI display adapter for ST7796, ILI9341, ST7789 and ILI9488 panels.
// All controllers receive RGB565 frames from LVGL. The ILI9488 component
// expands those frames to the controller-required RGB666 wire format.
class SpiTftDisplay final : public DisplayHal {
public:
    esp_err_t begin() override;
    esp_err_t flush(int x1, int y1, int x2_exclusive, int y2_exclusive,
                    const void* rgb565) override;
    esp_err_t queueFlush(int x1, int y1, int x2_exclusive, int y2_exclusive,
                         const void* rgb565);
    esp_err_t waitFlush();
    esp_err_t setPower(bool on) override;
    esp_err_t setBrightness(uint8_t percent) override;
    esp_err_t setRotation180(bool enabled);
    esp_err_t setInverted(bool enabled);
    int width() const override;
    int height() const override;

private:
    static bool transfer_done(esp_lcd_panel_io_handle_t io,
                              esp_lcd_panel_io_event_data_t* event_data,
                              void* context);
    esp_lcd_panel_io_handle_t io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    spi_device_handle_t raw_spi_ = nullptr;
    uint8_t* raw_color_buffer_ = nullptr;
    size_t raw_color_buffer_size_ = 0;
    SemaphoreHandle_t transfer_complete_ = nullptr;
    bool power_on_ = false;
    bool backlight_pwm_ready_ = false;
    bool rotation_180_ = false;
    bool inverted_ = false;
    uint8_t brightness_percent_ = 100;

    esp_err_t applyBacklight(uint8_t percent);
    esp_err_t beginStrictSpiPanel();
    esp_err_t rawCommand(uint8_t command, const void* parameters = nullptr,
                         size_t parameter_size = 0);
    esp_err_t rawCommandLocked(uint8_t command, const void* parameters,
                               size_t parameter_size);
    esp_err_t rawTransmitLocked(bool data, const void* bytes, size_t size,
                                bool keep_chip_select = false);
    esp_err_t rawDrawBitmap(int x1, int y1, int x2_exclusive,
                            int y2_exclusive, const void* rgb565);
};

} // namespace hal
