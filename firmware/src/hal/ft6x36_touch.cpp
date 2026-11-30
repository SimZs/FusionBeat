#include "hal/ft6x36_touch.h"

#include "hal/hardware_config.h"
#include "hal/shared_i2c.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <algorithm>

namespace {
constexpr char kTag[] = "touch";
}

namespace hal {

esp_err_t Ft6x36Touch::begin() {
#if !defined(FUSIONBEAT_TOUCH_FT6X36)
    return ESP_ERR_NOT_SUPPORTED;
#else
    const gpio_config_t reset_config = {
        .pin_bit_mask = 1ULL << board::kTouchReset,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&reset_config), kTag, "touch reset pin");
    gpio_set_level(static_cast<gpio_num_t>(board::kTouchReset), 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(static_cast<gpio_num_t>(board::kTouchReset), 1);
    vTaskDelay(pdMS_TO_TICKS(100));

    i2c_master_bus_handle_t bus = sharedI2c();
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, kTag, "shared I2C unavailable");
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, board::kTouchAddress, 100),
                        kTag, "FT6x36 not detected at 0x38");
    const i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = board::kTouchAddress,
        .scl_speed_hz = board::kTouchClockHz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &device_config, &device_),
                        kTag, "FT6x36 device");
    ESP_LOGI(kTag, "FT6x36 detected on GPIO%d/GPIO%d", board::kI2cSda, board::kI2cScl);
    return ESP_OK;
#endif
}

TouchPoint Ft6x36Touch::poll() {
#if !defined(FUSIONBEAT_TOUCH_FT6X36)
    return {};
#else
    if (!device_) return {};
    constexpr uint8_t first_register = 0x02; // TD_STATUS, then P1_XH/XL, P1_YH/YL
    uint8_t raw[5] = {};
    if (i2c_master_transmit_receive(device_, &first_register, 1, raw, sizeof(raw), 20) != ESP_OK)
        return {};
    if ((raw[0] & 0x0f) == 0) return {};
    const int native_x = ((raw[1] & 0x0f) << 8) | raw[2];
    const int native_y = ((raw[3] & 0x0f) << 8) | raw[4];
    int x = native_x;
    int y = native_y;
    if (board::kTouchSwapXy) std::swap(x, y);
    if (board::kTouchInvertX) x = board::kWidth - 1 - x;
    if (board::kTouchInvertY) y = board::kHeight - 1 - y;
    if (rotation_180_) {
        x = board::kWidth - 1 - x;
        y = board::kHeight - 1 - y;
    }
    if (x < 0 || x >= board::kWidth || y < 0 || y >= board::kHeight) return {};
    return {.pressed = true, .x = x, .y = y};
#endif
}

} // namespace hal
