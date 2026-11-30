#include "hal/gt911_touch.h"

#include <algorithm>
#include <cstring>

#include "hal/hardware_config.h"
#include "hal/shared_i2c.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "gt911";
constexpr uint16_t kProductIdRegister = 0x8140;
constexpr uint16_t kStatusRegister = 0x814e;
constexpr uint16_t kFirstPointRegister = 0x8150;
}

namespace hal {

esp_err_t Gt911Touch::readRegister(uint16_t address, void* data, size_t size) {
    if (!device_ || !data || size == 0) return ESP_ERR_INVALID_ARG;
    const uint8_t command[] = {
        static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
    };
    return i2c_master_transmit_receive(device_, command, sizeof(command),
                                       static_cast<uint8_t*>(data), size, 20);
}

esp_err_t Gt911Touch::writeRegister(uint16_t address, const void* data,
                                    size_t size) {
    if (!device_ || !data || size == 0 || size > 8) return ESP_ERR_INVALID_ARG;
    uint8_t buffer[10] = {
        static_cast<uint8_t>(address >> 8), static_cast<uint8_t>(address),
    };
    std::memcpy(buffer + 2, data, size);
    return i2c_master_transmit(device_, buffer, size + 2, 20);
}

esp_err_t Gt911Touch::begin() {
#if !defined(FUSIONBEAT_TOUCH_GT911)
    return ESP_ERR_NOT_SUPPORTED;
#else
    gpio_config_t outputs{};
    outputs.pin_bit_mask = (1ULL << board::kTouchReset) |
                           (1ULL << board::kTouchInterrupt);
    outputs.mode = GPIO_MODE_OUTPUT;
    outputs.pull_up_en = GPIO_PULLUP_DISABLE;
    outputs.pull_down_en = GPIO_PULLDOWN_DISABLE;
    outputs.intr_type = GPIO_INTR_DISABLE;
    ESP_RETURN_ON_ERROR(gpio_config(&outputs), kTag, "configure reset/INT");

    // GT911 samples INT while reset is released: low selects address 0x5d.
    gpio_set_level(static_cast<gpio_num_t>(board::kTouchReset), 0);
    gpio_set_level(static_cast<gpio_num_t>(board::kTouchInterrupt), 0);
    vTaskDelay(pdMS_TO_TICKS(12));
    gpio_set_level(static_cast<gpio_num_t>(board::kTouchReset), 1);
    vTaskDelay(pdMS_TO_TICKS(55));

    gpio_config_t interrupt_input{};
    interrupt_input.pin_bit_mask = 1ULL << board::kTouchInterrupt;
    interrupt_input.mode = GPIO_MODE_INPUT;
    interrupt_input.pull_up_en = GPIO_PULLUP_ENABLE;
    interrupt_input.pull_down_en = GPIO_PULLDOWN_DISABLE;
    interrupt_input.intr_type = GPIO_INTR_DISABLE;
    ESP_RETURN_ON_ERROR(gpio_config(&interrupt_input), kTag,
                        "release interrupt pin");
    vTaskDelay(pdMS_TO_TICKS(50));

    i2c_master_bus_handle_t bus = sharedI2c();
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, kTag,
                        "shared I2C unavailable");
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, board::kTouchAddress, 150),
                        kTag, "GT911 not detected");
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = board::kTouchAddress,
        .scl_speed_hz = board::kTouchClockHz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &device_),
                        kTag, "attach GT911");

    char product[5] = {};
    ESP_RETURN_ON_ERROR(readRegister(kProductIdRegister, product, 4), kTag,
                        "read product ID");
    ESP_LOGI(kTag, "GT911 product=%.4s address=0x%02x GPIO%d/GPIO%d",
             product, board::kTouchAddress, board::kI2cSda, board::kI2cScl);
    return ESP_OK;
#endif
}

TouchPoint Gt911Touch::poll() {
#if !defined(FUSIONBEAT_TOUCH_GT911)
    return {};
#else
    if (!device_) return {};
    uint8_t status = 0;
    if (readRegister(kStatusRegister, &status, 1) != ESP_OK) return {};
    if ((status & 0x80U) == 0) return {};

    const uint8_t count = status & 0x0fU;
    uint8_t raw[8] = {};
    const esp_err_t result = count > 0 && count <= 5
        ? readRegister(kFirstPointRegister, raw, sizeof(raw)) : ESP_OK;
    const uint8_t clear = 0;
    (void)writeRegister(kStatusRegister, &clear, 1);
    if (result != ESP_OK || count == 0 || count > 5) return {};

    // GT911 point 1 starts at 0x8150: X low/high, Y low/high,
    // weight low/high, reserved, track ID.  Unlike a few compatible
    // controllers, the track ID is not the first byte of the point record.
    int x = static_cast<int>(raw[0] | (raw[1] << 8));
    int y = static_cast<int>(raw[2] | (raw[3] << 8));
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

