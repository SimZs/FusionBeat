#include "hal/battery_monitor.h"

#include <algorithm>
#include <array>
#include <cstdlib>

#if FUSIONBEAT_HAS_BATTERY
#if defined(FUSIONBEAT_BATTERY_AXP2101)
#include "hal/axp2101_pmu.h"
#else
#include "esp_adc/adc_cali_scheme.h"
#include "nvs.h"
#endif
#include "esp_log.h"
#include "esp_timer.h"
#endif

namespace {
#if FUSIONBEAT_HAS_BATTERY
constexpr char kTag[] = "fusionbeat_battery";
constexpr int64_t kSampleIntervalUs = 2000000;

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO)
constexpr char kNamespace[] = "fb_battery";
constexpr char kKey[] = "adc_gain_v1";
constexpr uint32_t kUnity = 1000000;
struct Calibration {
    uint32_t gpio = board::kBatteryAdcGpio;
    uint32_t top = board::kBatteryDividerTopOhm;
    uint32_t bottom = board::kBatteryDividerBottomOhm;
    uint32_t attenuation = FUSIONBEAT_BATTERY_ADC_ATTENUATION;
    int32_t offset = board::kBatteryVoltageOffsetMv;
    uint32_t gain = kUnity;
};

constexpr bool validGain(uint32_t gain) {
    return gain >= kUnity / 2 && gain <= 2 * kUnity;
}

constexpr uint32_t calculateGain(uint32_t base, int32_t target, int32_t offset) {
    if (!base || target <= offset) return 0;
    const uint64_t gain = (static_cast<uint64_t>(target - offset) * kUnity + base / 2) / base;
    return gain <= 2 * kUnity && validGain(static_cast<uint32_t>(gain)) ? gain : 0;
}

constexpr int32_t correctedMv(uint32_t base, uint32_t gain, int32_t offset) {
    return static_cast<int32_t>((static_cast<uint64_t>(base) * gain + kUnity / 2) / kUnity) + offset;
}

static_assert(correctedMv(2650, calculateGain(2650, 3460, 0), 0) == 3460);
static_assert(correctedMv(2650, calculateGain(2650, 3460, -50), -50) == 3460);
static_assert(!calculateGain(0, 3460, 0) && !calculateGain(800, 3460, 0));

uint32_t loadGain() {
    nvs_handle_t handle;
    if (nvs_open(kNamespace, NVS_READONLY, &handle) != ESP_OK) return kUnity;
    Calibration saved{}, profile{};
    size_t size = sizeof(saved);
    const auto status = nvs_get_blob(handle, kKey, &saved, &size);
    nvs_close(handle);
    if (status != ESP_OK || size != sizeof(saved) || !validGain(saved.gain) ||
        saved.gpio != profile.gpio || saved.top != profile.top ||
        saved.bottom != profile.bottom || saved.attenuation != profile.attenuation ||
        saved.offset != profile.offset) return kUnity;
    return saved.gain;
}

#endif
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
    if (!axp2101Ready()) return ESP_ERR_INVALID_STATE;
    initialized_ = true;
    sampleIfDue(esp_timer_get_time());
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

    gain_ppm_.store(loadGain());
    initialized_ = true;
    sample();
    next_sample_us_ = esp_timer_get_time() + kSampleIntervalUs;
    const auto initial = reading();
    ESP_LOGI(kTag,
             "battery ADC ready: GPIO%d unit=%u channel=%u divider=%lu/%lu ohm valid=%d cell=%u mV %u%%",
             board::kBatteryAdcGpio, static_cast<unsigned>(unit_id),
             static_cast<unsigned>(channel_),
             static_cast<unsigned long>(board::kBatteryDividerTopOhm),
             static_cast<unsigned long>(board::kBatteryDividerBottomOhm),
             initial.available, static_cast<unsigned>(initial.voltage_mv),
             static_cast<unsigned>(initial.percent));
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

BatteryReading BatteryMonitor::reading() const {
#if defined(FUSIONBEAT_BATTERY_AXP2101)
    return pmu_reading_;
#elif defined(FUSIONBEAT_BATTERY_ADC_GPIO)
    const uint32_t base = freshBaseMv();
    if (!base) return {};
    const int32_t mv = correctedMv(base, gainPpm(), board::kBatteryVoltageOffsetMv);
    if (mv < 2500 || mv > 4500) return {};
    const auto voltage = static_cast<uint16_t>(mv);
    return {true, voltage, chargePercent(voltage)};
#else
    return {};
#endif
}

#if defined(FUSIONBEAT_BATTERY_AXP2101)
void BatteryMonitor::sample() {
    Axp2101Status status{};
    pmu_reading_ = {};
    if (axp2101ReadStatus(status) != ESP_OK) return;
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
    pmu_reading_ = next;
}
#elif defined(FUSIONBEAT_BATTERY_ADC_GPIO)
uint32_t BatteryMonitor::freshBaseMv() const {
    const uint32_t base = base_mv_.load();
    const uint32_t timestamp = sampled_ms_.load();
    const uint32_t now = static_cast<uint32_t>(esp_timer_get_time() / 1000);
    return now - timestamp < 6000 ? base : 0;
}

esp_err_t BatteryMonitor::setCalibration(unsigned reference_mv, bool reset) {
    Calibration value{};
    if (!reset) {
        if (reference_mv < 2500 || reference_mv > 4500) return ESP_ERR_INVALID_ARG;
        const auto base = freshBaseMv();
        if (!base) return ESP_ERR_INVALID_STATE;
        value.gain = calculateGain(base, reference_mv, value.offset);
        if (!value.gain) return ESP_ERR_INVALID_ARG;
    }
    if (value.gain == gainPpm()) return ESP_OK;
    nvs_handle_t handle;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle);
    if (result != ESP_OK) return result;
    result = reset ? nvs_erase_key(handle, kKey) : nvs_set_blob(handle, kKey, &value, sizeof(value));
    if (reset && result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
    if (result == ESP_OK) gain_ppm_.store(value.gain);
    return result;
}

void BatteryMonitor::sample() {
    std::array<int, 12> raw{};
    for (int& value : raw) {
        if (adc_oneshot_read(unit_, channel_, &value) != ESP_OK) {
            base_mv_.store(0);
            return;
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
        adc_mv < 50 || average_raw >= 4095) {
        base_mv_.store(0);
        return;
    }
    // Filter the divider output before user gain and the fixed profile offset.
    // Recalibrating always starts with this independent measurement.
    const uint64_t divider = static_cast<uint64_t>(adc_mv) *
        (board::kBatteryDividerTopOhm + board::kBatteryDividerBottomOhm);
    const auto base = (divider + board::kBatteryDividerBottomOhm / 2) /
                      board::kBatteryDividerBottomOhm;
    if (!base || base > 13000) {
        base_mv_.store(0);
        return;
    }
    const auto previous = freshBaseMv();
    const uint32_t measured = static_cast<uint32_t>(base);
    base_mv_.store(previous ? (previous * 3 + measured + 2) / 4 : measured);
    sampled_ms_.store(static_cast<uint32_t>(esp_timer_get_time() / 1000));
}
#endif

} // namespace hal
