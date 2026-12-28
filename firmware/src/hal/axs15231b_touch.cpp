#include "hal/axs15231b_touch.h"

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

esp_err_t Axs15231bTouch::begin() {
#if !defined(FUSIONBEAT_TOUCH_AXS15231B)
    return ESP_ERR_NOT_SUPPORTED;
#else
    if constexpr (board::kTouchInterrupt >= 0) {
        gpio_config_t irq{};
        irq.pin_bit_mask = 1ULL << board::kTouchInterrupt;
        irq.mode = GPIO_MODE_INPUT;
        irq.pull_up_en = GPIO_PULLUP_ENABLE;
        ESP_RETURN_ON_ERROR(gpio_config(&irq), kTag, "touch interrupt pin");
    }
    i2c_master_bus_handle_t bus = sharedI2c();
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, kTag, "shared I2C unavailable");
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, board::kTouchAddress, 100),
                        kTag, "AXS15231B not detected at 0x3B");
    const i2c_device_config_t device_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = board::kTouchAddress,
        .scl_speed_hz = board::kTouchClockHz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &device_config, &device_),
                        kTag, "AXS15231B device");
    ESP_LOGI(kTag, "AXS15231B detected on GPIO%d/GPIO%d (repeated_start=%d pkt=%d)",
             board::kI2cSda, board::kI2cScl,
             board::kTouchRepeatedStart ? 1 : 0, board::kTouchPacketSize);
    return ESP_OK;
#endif
}

TouchPoint Axs15231bTouch::poll() {
#if !defined(FUSIONBEAT_TOUCH_AXS15231B)
    return {};
#else
    if (!device_) return {};
#if defined(FUSIONBEAT_TOUCH_REPEATED_START) && FUSIONBEAT_TOUCH_REPEATED_START
    // Waveshare 3.5B requires a repeated-start 14-byte (2-point) read.
    constexpr uint8_t command[] = {0xb5, 0xab, 0xa5, 0x5a, 0, 0, 0, 0x0e, 0, 0, 0};
    static_assert(board::kTouchPacketSize == 14);
    uint8_t raw[14]{};
    if (i2c_master_transmit_receive(device_, command, sizeof(command),
                                    raw, sizeof(raw), 20) != ESP_OK) return {};
    if (raw[0] == 0xff || raw[1] == 0 || raw[1] > 2) return {};
    // Event bits live in raw[2][7:6]: 0=down, 1=up/release, 2=contact.
    if constexpr (board::kTouchFilterReleaseEvent) {
        const uint8_t event = (raw[2] >> 6) & 0x03;
        if (event == 1) return {};
    }
#else
    constexpr uint8_t command[] = {0xb5, 0xab, 0xa5, 0x5a, 0, 0, 0, 8, 0, 0, 0};
    static_assert(board::kTouchPacketSize == 8);
    uint8_t raw[8]{};
    // The tested controller requires a STOP between the command and read.
    if (i2c_master_transmit(device_, command, sizeof(command), 20) != ESP_OK ||
        i2c_master_receive(device_, raw, sizeof(raw), 20) != ESP_OK) return {};
    // The eight-byte packet requests one contact; the BSP uses its point count.
    if (raw[1] != 1) return {};
#endif
    const int native_x = ((raw[2] & 15) << 8) | raw[3];
    const int native_y = ((raw[4] & 15) << 8) | raw[5];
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
