#include "hal/battery_monitor.h"

#include <algorithm>
#include <array>
#include <cstdlib>

#if FUSIONBEAT_HAS_BATTERY
#if defined(FUSIONBEAT_BATTERY_ADC_GPIO)
#include "esp_adc/adc_cali_scheme.h"
#elif defined(FUSIONBEAT_BATTERY_AXP2101)
#include "hal/axp2101_pmu.h"
#endif
#include "esp_log.h"
#include "esp_timer.h"
#endif

namespace {
#if FUSIONBEAT_HAS_BATTERY
constexpr char kTag[] = "fusionbeat_battery";
constexpr int64_t kSampleIntervalUs = 2000000;

struct ChargePoint {
    uint16_t millivolts;
    uint8_t percent;
};

constexpr ChargePoint kChargeCurve[] = {
    {3200, 0},  {3400, 5},  {3550, 10}, {3650, 20},
    {3720, 30}, {3770, 40}, {3820, 50}, {3870, 60},
    {3930, 70}, {4000, 85}, {4100, 95}, {4200, 100},
};

uint8_t chargePercent(uint16_t millivolts) {
    if (millivolts <= kChargeCurve[0].millivolts) return 0;
    for (size_t index = 1; index < std::size(kChargeCurve); ++index) {
        if (millivolts <= kChargeCurve[index].millivolts) {
            const ChargePoint& low = kChargeCurve[index - 1];
            const ChargePoint& high = kChargeCurve[index];
            return static_cast<uint8_t>(low.percent +
                (static_cast<uint32_t>(millivolts - low.millivolts) *
                     (high.percent - low.percent) +
                 (high.millivolts - low.millivolts) / 2) /
                    (high.millivolts - low.millivolts));
        }
    }
    return 100;
}
#endif
} // namespace

namespace hal {

esp_err_t BatteryMonitor::begin() {
#if !FUSIONBEAT_HAS_BATTERY
    return ESP_OK;
#elif defined(FUSIONBEAT_BATTERY_AXP2101)
    if (!axp2101Ready()) {
        ESP_LOGW(kTag, "AXP2101 PMU not ready");
        return ESP_ERR_INVALID_STATE;
    }
    initialized_ = true;
    sample();
    next_sample_us_ = esp_timer_get_time() + kSampleIntervalUs;
    ESP_LOGI(kTag,
             "battery AXP2101 ready: valid=%d cell=%u mV %u%% charging=%d vbus=%d",
             reading_.available, static_cast<unsigned>(reading_.voltage_mv),
             static_cast<unsigned>(reading_.percent),
             reading_.charging, reading_.vbus_present);
    return ESP_OK;
#else
    adc_unit_t unit_id = ADC_UNIT_1;
    esp_err_t result = adc_oneshot_io_to_channel(
        board::kBatteryAdcGpio, &unit_id, &channel_);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "GPIO%d is not ADC capable: %s",
                 board::kBatteryAdcGpio, esp_err_to_name(result));
        return result;
    }

    adc_oneshot_unit_init_cfg_t unit_config{};
    unit_config.unit_id = unit_id;
    unit_config.ulp_mode = ADC_ULP_MODE_DISABLE;
    result = adc_oneshot_new_unit(&unit_config, &unit_);
    if (result != ESP_OK) return result;

    adc_oneshot_chan_cfg_t channel_config{};
    channel_config.atten = FUSIONBEAT_BATTERY_ADC_ATTENUATION;
    channel_config.bitwidth = ADC_BITWIDTH_DEFAULT;
    result = adc_oneshot_config_channel(unit_, channel_, &channel_config);
    if (result != ESP_OK) return result;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t calibration_config{};
    calibration_config.unit_id = unit_id;
    calibration_config.chan = channel_;
    calibration_config.atten = FUSIONBEAT_BATTERY_ADC_ATTENUATION;
    calibration_config.bitwidth = ADC_BITWIDTH_DEFAULT;
    result = adc_cali_create_scheme_curve_fitting(
        &calibration_config, &calibration_);
#else
    result = ESP_ERR_NOT_SUPPORTED;
#endif
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "ADC calibration unavailable: %s",
                 esp_err_to_name(result));
        return result;
    }

    initialized_ = true;
    sample();
    next_sample_us_ = esp_timer_get_time() + kSampleIntervalUs;
    ESP_LOGI(kTag,
             "battery ADC ready: GPIO%d unit=%u channel=%u divider=%lu/%lu ohm valid=%d cell=%u mV %u%%",
             board::kBatteryAdcGpio, static_cast<unsigned>(unit_id),
             static_cast<unsigned>(channel_),
             static_cast<unsigned long>(board::kBatteryDividerTopOhm),
             static_cast<unsigned long>(board::kBatteryDividerBottomOhm),
             reading_.available, static_cast<unsigned>(reading_.voltage_mv),
             static_cast<unsigned>(reading_.percent));
    return ESP_OK;
#endif
}

void BatteryMonitor::sampleIfDue(int64_t now_us) {
#if FUSIONBEAT_HAS_BATTERY
    if (!initialized_ || now_us < next_sample_us_) return;
    sample();
    next_sample_us_ = now_us + kSampleIntervalUs;
#else
    (void)now_us;
#endif
}

#if FUSIONBEAT_HAS_BATTERY
bool BatteryMonitor::sample() {
#if defined(FUSIONBEAT_BATTERY_AXP2101)
    Axp2101Status status{};
    if (axp2101ReadStatus(status) != ESP_OK) {
        const bool changed = reading_.available || reading_.charging ||
                             reading_.vbus_present;
        reading_ = {};
        return changed;
    }
    BatteryReading next{};
    next.charging = status.charging;
    next.vbus_present = status.vbus_present;
    if (status.battery_connected && status.voltage_mv >= 2500 &&
        status.voltage_mv <= 4500) {
        next.available = true;
        next.voltage_mv = status.voltage_mv;
        next.percent = (status.percent >= 0 && status.percent <= 100)
            ? static_cast<uint8_t>(status.percent)
            : chargePercent(status.voltage_mv);
    }
    const bool changed = reading_.available != next.available ||
        reading_.percent != next.percent ||
        reading_.charging != next.charging ||
        reading_.vbus_present != next.vbus_present ||
        std::abs(static_cast<int>(reading_.voltage_mv) -
                 static_cast<int>(next.voltage_mv)) >= 10;
    reading_ = next;
    return changed;
#else
    std::array<int, 12> raw{};
    for (int& value : raw) {
        if (adc_oneshot_read(unit_, channel_, &value) != ESP_OK) {
            const bool changed = reading_.available;
            reading_ = {};
            return changed;
        }
    }
    std::sort(raw.begin(), raw.end());
    uint32_t total = 0;
    for (size_t index = 1; index + 1 < raw.size(); ++index) {
        total += static_cast<uint32_t>(raw[index]);
    }
    const int average_raw = static_cast<int>(
        (total + (raw.size() - 2) / 2) / (raw.size() - 2));
    int adc_mv = 0;
    if (adc_cali_raw_to_voltage(calibration_, average_raw, &adc_mv) != ESP_OK ||
        adc_mv < 50) {
        const bool changed = reading_.available;
        reading_ = {};
        return changed;
    }

    const uint64_t divider = static_cast<uint64_t>(adc_mv) *
        (board::kBatteryDividerTopOhm + board::kBatteryDividerBottomOhm);
    int32_t cell_mv = static_cast<int32_t>(
        (divider + board::kBatteryDividerBottomOhm / 2) /
        board::kBatteryDividerBottomOhm) + board::kBatteryVoltageOffsetMv;
    if (cell_mv < 2500 || cell_mv > 4500) {
        const bool changed = reading_.available;
        reading_ = {};
        return changed;
    }

    const uint16_t measured = static_cast<uint16_t>(cell_mv);
    const uint16_t filtered = reading_.available
        ? static_cast<uint16_t>((static_cast<uint32_t>(reading_.voltage_mv) * 3 +
                                 measured + 2) / 4)
        : measured;
    const uint8_t percent = chargePercent(filtered);
    const bool changed = !reading_.available || reading_.percent != percent ||
        std::abs(static_cast<int>(reading_.voltage_mv) -
                 static_cast<int>(filtered)) >= 10;
    reading_.available = true;
    reading_.voltage_mv = filtered;
    reading_.percent = percent;
    reading_.charging = false;
    reading_.vbus_present = false;
    return changed;
#endif
}
#endif

} // namespace hal
