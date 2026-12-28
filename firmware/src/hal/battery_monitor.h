#pragma once

#include <cstdint>

#include "esp_err.h"
#include "hal/hardware_config.h"

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO)
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_oneshot.h"
#endif

namespace hal {

struct BatteryReading {
    bool available = false;
    uint16_t voltage_mv = 0;
    uint8_t percent = 0;
    bool charging = false;
    bool vbus_present = false;
};

// Main-task-owned, low-rate monitor. ADC conversions never run in the LVGL
// task, so a slow/noisy battery input cannot disturb display rendering.
class BatteryMonitor final {
public:
    esp_err_t begin();
    void sampleIfDue(int64_t now_us);
    BatteryReading reading() const { return reading_; }

private:
#if FUSIONBEAT_HAS_BATTERY
    bool sample();
#if defined(FUSIONBEAT_BATTERY_ADC_GPIO)
    adc_oneshot_unit_handle_t unit_ = nullptr;
    adc_cali_handle_t calibration_ = nullptr;
    adc_channel_t channel_ = ADC_CHANNEL_0;
#endif
    int64_t next_sample_us_ = 0;
    bool initialized_ = false;
#endif
    BatteryReading reading_{};
};

} // namespace hal
