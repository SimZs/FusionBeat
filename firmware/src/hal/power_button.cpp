#include "hal/power_button.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hal/hardware_config.h"
#if defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554)
#include "hal/tca9554_expander.h"
#endif

namespace {
constexpr char kTag[] = "power_button";
#if FUSIONBEAT_HAS_POWER_BUTTON
bool readPressed(bool& pressed) {
#if defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554)
    bool high = false;
    if (hal::tca9554ReadPin(board::kPowerButtonExpanderPin, high) != ESP_OK) {
        return false;
    }
    pressed = board::kPowerButtonActiveLow ? !high : high;
    return true;
#else
    pressed = gpio_get_level(
        static_cast<gpio_num_t>(board::kPowerButtonGpio)) ==
        (board::kPowerButtonActiveLow ? 0 : 1);
    return true;
#endif
}
#endif
}

namespace hal {

#if FUSIONBEAT_HAS_POWER_BUTTON
esp_err_t PowerButton::begin() {
#if defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554)
    if (!tca9554Ready()) return ESP_ERR_INVALID_STATE;
    bool pressed = false;
    if (!readPressed(pressed)) return ESP_ERR_INVALID_RESPONSE;
    raw_pressed_ = pressed;
    stable_pressed_ = pressed;
    armed_ = !stable_pressed_;
    raw_changed_us_ = esp_timer_get_time();
    initialized_ = true;
    ESP_LOGI(kTag, "ready: TCA9554 EXIO%d active=%s%s",
             board::kPowerButtonExpanderPin,
             board::kPowerButtonActiveLow ? "LOW" : "HIGH",
             armed_ ? "" : " (waiting for release)");
    return ESP_OK;
#else
    const gpio_config_t config = {
        .pin_bit_mask = UINT64_C(1) << board::kPowerButtonGpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = board::kPowerButtonActiveLow
            ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = board::kPowerButtonActiveLow
            ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_err_t status = gpio_config(&config);
    if (status != ESP_OK) return status;

    raw_pressed_ = gpio_get_level(
        static_cast<gpio_num_t>(board::kPowerButtonGpio)) ==
        (board::kPowerButtonActiveLow ? 0 : 1);
    stable_pressed_ = raw_pressed_;
    // Deep-sleep wake leaves the key held for a short time. Require a stable
    // release before accepting the first running-state press.
    armed_ = !stable_pressed_;
    raw_changed_us_ = esp_timer_get_time();
    initialized_ = true;
    ESP_LOGI(kTag, "ready: GPIO%d active=%s%s", board::kPowerButtonGpio,
             board::kPowerButtonActiveLow ? "LOW" : "HIGH",
             armed_ ? "" : " (waiting for release)");
    return ESP_OK;
#endif
}

bool PowerButton::pollPressed() {
    if (!initialized_) return false;
    bool raw_pressed = false;
    if (!readPressed(raw_pressed)) return false;
    const int64_t now = esp_timer_get_time();
    if (raw_pressed != raw_pressed_) {
        raw_pressed_ = raw_pressed;
        raw_changed_us_ = now;
        return false;
    }
    if (stable_pressed_ == raw_pressed ||
        now - raw_changed_us_ <
            static_cast<int64_t>(board::kPowerButtonDebounceMs) * 1000) {
        return false;
    }

    stable_pressed_ = raw_pressed;
    if (!stable_pressed_) {
        armed_ = true;
        return false;
    }
    if (!armed_) return false;
    armed_ = false;
    ESP_LOGI(kTag, "pressed");
    return true;
}
#else
esp_err_t PowerButton::begin() { return ESP_ERR_NOT_SUPPORTED; }
bool PowerButton::pollPressed() { return false; }
#endif

} // namespace hal
