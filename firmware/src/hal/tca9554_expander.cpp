#include "hal/tca9554_expander.h"

#include "hal/hardware_config.h"
#include "hal/shared_i2c.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "tca9554";
#if defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554)
constexpr uint8_t kRegInput = 0x00;
constexpr uint8_t kRegOutput = 0x01;
constexpr uint8_t kRegConfig = 0x03;

i2c_master_dev_handle_t g_device = nullptr;
SemaphoreHandle_t g_lock = nullptr;
uint8_t g_output_state = 0xFF;
uint8_t g_config_state = 0xFF;

esp_err_t writeRegLocked(uint8_t reg, uint8_t value) {
    const uint8_t data[2] = {reg, value};
    return i2c_master_transmit(g_device, data, sizeof(data), 50);
}

esp_err_t readRegLocked(uint8_t reg, uint8_t& value) {
    return i2c_master_transmit_receive(g_device, &reg, 1, &value, 1, 50);
}

esp_err_t setPinModeOutputLocked(uint8_t pin, bool initial_level) {
    if (pin > 7) return ESP_ERR_INVALID_ARG;
    const uint8_t mask = static_cast<uint8_t>(1U << pin);
    // Write output latch before switching direction to output to avoid glitches.
    const uint8_t next_output = initial_level
        ? static_cast<uint8_t>(g_output_state | mask)
        : static_cast<uint8_t>(g_output_state & ~mask);
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegOutput, next_output), kTag, "write output");
    g_output_state = next_output;
    const uint8_t next_config = static_cast<uint8_t>(g_config_state & ~mask);
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegConfig, next_config), kTag, "write config");
    g_config_state = next_config;
    return ESP_OK;
}

esp_err_t setPinModeInputLocked(uint8_t pin) {
    if (pin > 7) return ESP_ERR_INVALID_ARG;
    const uint8_t mask = static_cast<uint8_t>(1U << pin);
    const uint8_t next_config = static_cast<uint8_t>(g_config_state | mask);
    if (next_config == g_config_state) return ESP_OK;
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegConfig, next_config), kTag, "write config");
    g_config_state = next_config;
    return ESP_OK;
}
#endif
} // namespace

namespace hal {

esp_err_t beginTca9554() {
#if !defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554)
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (g_device) return ESP_OK;
    i2c_master_bus_handle_t bus = sharedI2c();
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, kTag, "shared I2C unavailable");
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, board::kTca9554Address, 100),
                        kTag, "TCA9554 not detected at 0x%02X", board::kTca9554Address);
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = board::kTca9554Address,
        .scl_speed_hz = board::kTca9554ClockHz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &g_device),
                        kTag, "add TCA9554 device");
    if (!g_lock) g_lock = xSemaphoreCreateMutex();
    if (!g_lock) return ESP_ERR_NO_MEM;

    xSemaphoreTake(g_lock, portMAX_DELAY);
    uint8_t out_reg = 0xFF;
    uint8_t cfg_reg = 0xFF;
    if (readRegLocked(kRegOutput, out_reg) == ESP_OK) g_output_state = out_reg;
    if (readRegLocked(kRegConfig, cfg_reg) == ESP_OK) g_config_state = cfg_reg;

    esp_err_t err = ESP_OK;
#if defined(FUSIONBEAT_PA_CTRL_EXPANDER_PIN)
    // Keep speaker amplifier disabled during boot until AudioOutput enables it.
    err = setPinModeOutputLocked(board::kPaCtrlExpanderPin, false);
#endif
#if defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554)
    if (err == ESP_OK) {
        err = setPinModeInputLocked(board::kPowerButtonExpanderPin);
    }
#endif
#if defined(FUSIONBEAT_LCD_RESET_EXPANDER_PIN)
    if (err == ESP_OK) {
        err = setPinModeOutputLocked(board::kLcdResetExpanderPin, false);
    }
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(100));
        const uint8_t mask = static_cast<uint8_t>(1U << board::kLcdResetExpanderPin);
        const uint8_t next_output = static_cast<uint8_t>(g_output_state | mask);
        err = writeRegLocked(kRegOutput, next_output);
        if (err == ESP_OK) g_output_state = next_output;
        vTaskDelay(pdMS_TO_TICKS(200));
    }
#endif
    xSemaphoreGive(g_lock);

    if (err == ESP_OK) {
        ESP_LOGI(kTag, "TCA9554 ready at 0x%02X (LCD_RST=EXIO%d, PA_CTRL=EXIO%d)",
                 board::kTca9554Address,
                 board::kLcdResetExpanderPin,
                 board::kPaCtrlExpanderPin);
    }
    return err;
#endif
}

bool tca9554Ready() {
#if !defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554)
    return false;
#else
    return g_device != nullptr && g_lock != nullptr;
#endif
}

esp_err_t tca9554SetPin(uint8_t pin, bool high) {
#if !defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554)
    (void)pin;
    (void)high;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!g_device || !g_lock) return ESP_ERR_INVALID_STATE;
    if (pin > 7) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(g_lock, portMAX_DELAY);
    const uint8_t mask = static_cast<uint8_t>(1U << pin);
    const uint8_t next_output = high
        ? static_cast<uint8_t>(g_output_state | mask)
        : static_cast<uint8_t>(g_output_state & ~mask);
    esp_err_t err = ESP_OK;
    if (next_output != g_output_state) {
        err = writeRegLocked(kRegOutput, next_output);
        if (err == ESP_OK) g_output_state = next_output;
    }
    xSemaphoreGive(g_lock);
    return err;
#endif
}

esp_err_t tca9554ReadPin(uint8_t pin, bool& high) {
    high = false;
#if !defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554)
    (void)pin;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!g_device || !g_lock) return ESP_ERR_INVALID_STATE;
    if (pin > 7) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(20)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    uint8_t input_reg = 0;
    const esp_err_t err = readRegLocked(kRegInput, input_reg);
    xSemaphoreGive(g_lock);
    if (err == ESP_OK) {
        high = (input_reg & (1U << pin)) != 0;
    }
    return err;
#endif
}

} // namespace hal
