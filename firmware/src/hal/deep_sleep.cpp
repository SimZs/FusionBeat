#include "hal/deep_sleep.h"

#include <algorithm>
#include <cstdint>
#include <ctime>

#include "esp_log.h"
#include "esp_sleep.h"
#include "hal/hardware_config.h"
#if defined(FUSIONBEAT_PMU_AXP2101)
#include "hal/axp2101_pmu.h"
#endif

namespace {
constexpr char kTag[] = "fusionbeat_sleep";
// Wake early enough for the boot screen, Wi-Fi association and player restore
// to finish before the alarm minute.  AlarmService remains the single owner of
// actually firing the alarm after boot.
constexpr std::time_t kAlarmBootMarginSeconds = 60;

const char* wakeCauseName(esp_sleep_wakeup_cause_t cause) {
    switch (cause) {
    case ESP_SLEEP_WAKEUP_EXT0: return "EXT0 GPIO";
    case ESP_SLEEP_WAKEUP_EXT1: return "GPIO";
    case ESP_SLEEP_WAKEUP_TIMER: return "alarm timer";
    case ESP_SLEEP_WAKEUP_TOUCHPAD: return "touch pad";
    case ESP_SLEEP_WAKEUP_ULP: return "ULP";
    case ESP_SLEEP_WAKEUP_GPIO: return "GPIO light-sleep";
    case ESP_SLEEP_WAKEUP_UART: return "UART";
    case ESP_SLEEP_WAKEUP_WIFI: return "Wi-Fi";
    case ESP_SLEEP_WAKEUP_BT: return "Bluetooth";
    case ESP_SLEEP_WAKEUP_UNDEFINED: return "cold boot/reset";
    default: return "other";
    }
}
} // namespace

namespace hal {

void logDeepSleepWakeCause() {
    const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
    ESP_LOGI(kTag, "wake cause: %s (%d)", wakeCauseName(cause),
             static_cast<int>(cause));
}

bool enterDeepSleep(std::time_t next_alarm_epoch) {
    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_ALL);
    bool wake_configured = false;

#if FUSIONBEAT_HAS_DEEP_SLEEP_WAKE
    uint64_t mask = 0;
    const auto add_gpio = [&mask](int pin) {
        if (pin < 0) return;
        const gpio_num_t gpio = static_cast<gpio_num_t>(pin);
        if (!esp_sleep_is_valid_wakeup_gpio(gpio)) {
            ESP_LOGE(kTag, "GPIO%d is not a deep-sleep wake GPIO", pin);
            return;
        }
        mask |= UINT64_C(1) << static_cast<unsigned>(pin);
    };
	#if defined(FUSIONBEAT_POWER_BUTTON_GPIO)
	    if constexpr (board::kPowerButtonActiveLow) {
	        add_gpio(board::kPowerButtonGpio);
	    } else {
	        ESP_LOGE(kTag,
	                 "active-HIGH power button cannot share the active-LOW wake group");
	    }
	#endif
	#if defined(FUSIONBEAT_WAKE_BUTTON_GPIO)
	    if constexpr (board::kWakeButtonActiveLow) {
	        add_gpio(board::kWakeButtonGpio);
	    } else {
	        ESP_LOGE(kTag,
	                 "active-HIGH wake button cannot share the active-LOW wake group");
	    }
	#endif
	#if defined(FUSIONBEAT_ENCODER_EC11)
        if (esp_sleep_is_valid_wakeup_gpio(static_cast<gpio_num_t>(board::kEncoderButton)))
            add_gpio(board::kEncoderButton);
    #endif
    #if defined(FUSIONBEAT_ENCODER2_EC11)
        if (esp_sleep_is_valid_wakeup_gpio(static_cast<gpio_num_t>(FUSIONBEAT_ENCODER2_BUTTON_GPIO)))
            add_gpio(FUSIONBEAT_ENCODER2_BUTTON_GPIO);
	#endif
	#if FUSIONBEAT_HAS_IR
	    if constexpr (board::kIrActiveLow) {
	        add_gpio(board::kIrGpio);
	    } else {
	        ESP_LOGW(kTag,
	                 "active-HIGH IR input omitted from the active-LOW wake group");
	    }
	#endif
    if (mask) {
	        const esp_err_t status = esp_sleep_enable_ext1_wakeup_io(
	            mask, ESP_EXT1_WAKEUP_ANY_LOW);
        if (status == ESP_OK) {
            wake_configured = true;
	            ESP_LOGI(kTag, "GPIO wake enabled: mask=0x%llx level=LOW",
	                     static_cast<unsigned long long>(mask));
        } else {
            ESP_LOGE(kTag, "GPIO wake configuration failed: %s",
                     esp_err_to_name(status));
        }
    }
#endif

    const std::time_t now = std::time(nullptr);
    if (next_alarm_epoch > now) {
        const std::time_t wake_epoch = std::max(
            now + 1, next_alarm_epoch - kAlarmBootMarginSeconds);
        const uint64_t delay_us = static_cast<uint64_t>(wake_epoch - now) *
                                  UINT64_C(1000000);
        const esp_err_t status = esp_sleep_enable_timer_wakeup(delay_us);
        if (status == ESP_OK) {
            wake_configured = true;
            ESP_LOGI(kTag,
                     "alarm wake enabled in %lld s (trigger=%lld, boot margin=%lld s)",
                     static_cast<long long>(wake_epoch - now),
                     static_cast<long long>(next_alarm_epoch),
                     static_cast<long long>(kAlarmBootMarginSeconds));
        } else {
            ESP_LOGE(kTag, "alarm wake configuration failed: %s",
                     esp_err_to_name(status));
        }
    }

    if (!wake_configured) {
        ESP_LOGE(kTag, "deep sleep refused: no valid wake source");
        return false;
    }

#if defined(FUSIONBEAT_PMU_AXP2101)
    hal::axp2101StopWatchdog();
#endif
    ESP_LOGI(kTag, "entering deep sleep");
    esp_deep_sleep_start();
}

} // namespace hal
