#include "hal/axp2101_pmu.h"

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal/hardware_config.h"
#include "hal/shared_i2c.h"

namespace {
constexpr char kTag[] = "axp2101";

#if defined(FUSIONBEAT_PMU_AXP2101)
constexpr uint8_t kExpectedChipId = 0x4A;

// Registers (XPowersLib AXP2101Constants.h)
constexpr uint8_t kRegStatus1 = 0x00;
constexpr uint8_t kRegStatus2 = 0x01;
constexpr uint8_t kRegChipId = 0x03;

constexpr uint8_t kRegInputVolLimit = 0x15;
constexpr uint8_t kRegInputCurLimit = 0x16;
constexpr uint8_t kRegChargeGaugeWdtCtrl = 0x18;
constexpr uint8_t kRegWdtCtrl = 0x19;

constexpr uint8_t kRegVoffSet = 0x24;
constexpr uint8_t kRegIrqOffOnLevelCtrl = 0x27;

constexpr uint8_t kRegAdcChannelCtrl = 0x30;
constexpr uint8_t kRegAdcVbatHigh = 0x34;

constexpr uint8_t kRegIntEn1 = 0x40;
constexpr uint8_t kRegIntEn2 = 0x41;
constexpr uint8_t kRegIntEn3 = 0x42;
constexpr uint8_t kRegIntSts1 = 0x48;
constexpr uint8_t kRegIntSts2 = 0x49;
constexpr uint8_t kRegIntSts3 = 0x4A;

constexpr uint8_t kRegIprechgSet = 0x61;
constexpr uint8_t kRegIccChgSet = 0x62;
constexpr uint8_t kRegItermChgSetCtrl = 0x63;
constexpr uint8_t kRegCvChgVolSet = 0x64;
constexpr uint8_t kRegBatDetCtrl = 0x68;
constexpr uint8_t kRegChgledSetCtrl = 0x69;
constexpr uint8_t kRegBtnBatChgVolSet = 0x6A;

constexpr uint8_t kRegDcOnOffCtrl = 0x80;
constexpr uint8_t kRegDcForcePwmCtrl = 0x81;
constexpr uint8_t kRegDc1Vol = 0x82;
constexpr uint8_t kRegDc2Vol = 0x83;
constexpr uint8_t kRegDc3Vol = 0x84;
constexpr uint8_t kRegDc4Vol = 0x85;
constexpr uint8_t kRegDc5Vol = 0x86;

constexpr uint8_t kRegLdoOnOffCtrl0 = 0x90;
constexpr uint8_t kRegLdoOnOffCtrl1 = 0x91;
constexpr uint8_t kRegAldo1Vol = 0x92;
constexpr uint8_t kRegAldo2Vol = 0x93;
constexpr uint8_t kRegAldo3Vol = 0x94;
constexpr uint8_t kRegAldo4Vol = 0x95;
constexpr uint8_t kRegBldo1Vol = 0x96;
constexpr uint8_t kRegBldo2Vol = 0x97;
constexpr uint8_t kRegCpusldoVol = 0x98;
constexpr uint8_t kRegDldo1Vol = 0x99;
constexpr uint8_t kRegDldo2Vol = 0x9A;

constexpr uint8_t kRegBatPercent = 0xA4;

// Verified Waveshare ESP32-S3-Touch-LCD-3.5B BSP rail values:
// DC1=3300 mV, DC2=1000 mV, DC3=3300 mV, DC4=1000 mV, DC5=3300 mV,
// ALDO1..4=3300 mV, BLDO1=1500 mV, BLDO2=2800 mV, CPUSLDO=1000 mV,
// DLDO1=3300 mV. DLDO2 voltage register (0x9A) is preserved untouched.
constexpr uint8_t kDc1Vol3300mV = (3300 - 1500) / 100;         // 0x12
constexpr uint8_t kDc2Vol1000mV = (1000 - 500) / 10;           // 0x32
constexpr uint8_t kDc3Vol3300mV = (3300 - 1600) / 100 + 88;    // 0x69
constexpr uint8_t kDc4Vol1000mV = (1000 - 500) / 10;           // 0x32
constexpr uint8_t kDc5Vol3300mV = (3300 - 1400) / 100;         // 0x13
constexpr uint8_t kAldo3300mV = (3300 - 500) / 100;            // 0x1C
constexpr uint8_t kBldo1Vol1500mV = (1500 - 500) / 100;        // 0x0A
constexpr uint8_t kBldo2Vol2800mV = (2800 - 500) / 100;        // 0x17
constexpr uint8_t kCpusldoVol1000mV = (1000 - 500) / 50;       // 0x0A
constexpr uint8_t kDldo1Vol3300mV = (3300 - 500) / 100;        // 0x1C

// IRQ enable masks matching Waveshare BSP:
// 0x41: VBUS_INSERT(7) | VBUS_REMOVE(6) | BAT_INSERT(5) | BAT_REMOVE(4) |
//       PKEY_SHORT(3) | PKEY_LONG(2)
constexpr uint8_t kIntEn2Mask = 0xFC;
// 0x42: WDT_EXPIRE(7) | BAT_CHG_DONE(4) | BAT_CHG_START(3)
constexpr uint8_t kIntEn3Mask = 0x98;

constexpr uint8_t kDcForcePwmDc1Bit = 1U << 2;
constexpr uint8_t kWdtEnableBit = 1U << 0;
constexpr uint8_t kBtnBatChargeEnableBit = 1U << 2;
constexpr uint8_t kWdtClearBit = 1U << 3;
constexpr uint64_t kWdtFeedIntervalUs = 2000000;

i2c_master_dev_handle_t g_device = nullptr;
SemaphoreHandle_t g_lock = nullptr;
esp_timer_handle_t g_wdt_timer = nullptr;
bool g_ready = false;

esp_err_t readRegLocked(uint8_t reg, uint8_t& value) {
    return i2c_master_transmit_receive(g_device, &reg, 1, &value, 1, 100);
}

esp_err_t readRegsLocked(uint8_t reg, uint8_t* data, size_t len) {
    return i2c_master_transmit_receive(g_device, &reg, 1, data, len, 100);
}

esp_err_t writeRegLocked(uint8_t reg, uint8_t value) {
    const uint8_t data[2] = {reg, value};
    return i2c_master_transmit(g_device, data, sizeof(data), 100);
}

esp_err_t updateRegLocked(uint8_t reg, uint8_t clear_mask, uint8_t set_bits) {
    uint8_t value = 0;
    ESP_RETURN_ON_ERROR(readRegLocked(reg, value), kTag, "read reg 0x%02X", reg);
    const uint8_t next = static_cast<uint8_t>((value & ~clear_mask) | set_bits);
    if (next == value) return ESP_OK;
    return writeRegLocked(reg, next);
}

void watchdogTimerCallback(void*) {
    if (!g_ready || !g_lock) return;
    // Never block the esp_timer task behind another task's I2C read.
    if (xSemaphoreTake(g_lock, 0) != pdTRUE) return;
    (void)updateRegLocked(kRegWdtCtrl, 0, kWdtClearBit);
    xSemaphoreGive(g_lock);
}

esp_err_t logDcdcStateLocked(const char* stage, uint8_t* pwm_out = nullptr) {
    uint8_t outputs = 0;
    uint8_t pwm = 0;
    ESP_RETURN_ON_ERROR(readRegLocked(kRegDcOnOffCtrl, outputs), kTag, "read 0x80");
    ESP_RETURN_ON_ERROR(readRegLocked(kRegDcForcePwmCtrl, pwm), kTag, "read 0x81");
    ESP_LOGI(kTag, "[%s] DCDC 0x80=0x%02X 0x81=0x%02X (DC1 forced PWM=%s)",
             stage, outputs, pwm, (pwm & kDcForcePwmDc1Bit) ? "ON" : "OFF");
    if (pwm_out) *pwm_out = pwm;
    return ESP_OK;
}
#endif
} // namespace

namespace hal {

esp_err_t beginAxp2101() {
#if !defined(FUSIONBEAT_PMU_AXP2101)
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (g_ready) return ESP_OK;
    i2c_master_bus_handle_t bus = sharedI2c();
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, kTag, "shared I2C unavailable");
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, board::kAxp2101Address, 100),
                        kTag, "AXP2101 not detected at 0x%02X", board::kAxp2101Address);
    if (!g_device) {
        const i2c_device_config_t config = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = board::kAxp2101Address,
            .scl_speed_hz = board::kAxp2101ClockHz,
        };
        ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &g_device),
                            kTag, "add AXP2101 device");
    }
    if (!g_lock) g_lock = xSemaphoreCreateMutex();
    if (!g_lock) return ESP_ERR_NO_MEM;

    xSemaphoreTake(g_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    uint8_t chip_id = 0;
    err = readRegLocked(kRegChipId, chip_id);
    if (err == ESP_OK && chip_id != kExpectedChipId) {
        ESP_LOGE(kTag, "unexpected chip ID 0x%02X (expected 0x%02X)", chip_id, kExpectedChipId);
        err = ESP_ERR_INVALID_RESPONSE;
    }

    if (err == ESP_OK) err = logDcdcStateLocked("before config");

    // Input limits & minimum system power-down voltage (2600 mV).
    if (err == ESP_OK) err = updateRegLocked(kRegInputVolLimit, 0x0F, 0x06); // 4.36 V
    if (err == ESP_OK) err = updateRegLocked(kRegInputCurLimit, 0x07, 0x04); // 1500 mA
    if (err == ESP_OK) err = updateRegLocked(kRegVoffSet, 0x07, 0x00);       // 2600 mV

    // DCDC voltages (preserving control/mode upper bits).
    if (err == ESP_OK) err = writeRegLocked(kRegDc1Vol, kDc1Vol3300mV);
    if (err == ESP_OK) err = updateRegLocked(kRegDc2Vol, 0x7F, kDc2Vol1000mV);
    if (err == ESP_OK) err = updateRegLocked(kRegDc3Vol, 0x7F, kDc3Vol3300mV);
    if (err == ESP_OK) err = updateRegLocked(kRegDc4Vol, 0x7F, kDc4Vol1000mV);
    if (err == ESP_OK) err = updateRegLocked(kRegDc5Vol, 0x1F, kDc5Vol3300mV);

    // LDO voltages (preserving upper bits). DLDO2 (0x9A) is preserved untouched
    // to match the Waveshare BSP (old 3300 mV write was rejected by XPowersLib).
    if (err == ESP_OK) err = updateRegLocked(kRegAldo1Vol, 0x1F, kAldo3300mV);
    if (err == ESP_OK) err = updateRegLocked(kRegAldo2Vol, 0x1F, kAldo3300mV);
    if (err == ESP_OK) err = updateRegLocked(kRegAldo3Vol, 0x1F, kAldo3300mV);
    if (err == ESP_OK) err = updateRegLocked(kRegAldo4Vol, 0x1F, kAldo3300mV);
    if (err == ESP_OK) err = updateRegLocked(kRegBldo1Vol, 0x1F, kBldo1Vol1500mV);
    if (err == ESP_OK) err = updateRegLocked(kRegBldo2Vol, 0x1F, kBldo2Vol2800mV);
    if (err == ESP_OK) err = updateRegLocked(kRegCpusldoVol, 0x1F, kCpusldoVol1000mV);
    if (err == ESP_OK) err = updateRegLocked(kRegDldo1Vol, 0x1F, kDldo1Vol3300mV);

    // Enable DC2..DC5 (keep DC1 enabled as-is), ALDO1..4, BLDO1..2, CPUSLDO, DLDO1..2.
    if (err == ESP_OK) err = updateRegLocked(kRegDcOnOffCtrl, 0x00, 0x1E);
    if (err == ESP_OK) err = updateRegLocked(kRegLdoOnOffCtrl0, 0x00, 0xFF);
    if (err == ESP_OK) err = updateRegLocked(kRegLdoOnOffCtrl1, 0x00, 0x01);

    // Register 0x27 (IRQ_OFF_ON_LEVEL_CTRL):
    //   bits 5:4 (mask 0x30 / ~0xCF) = IRQLEVEL = 0 (1.0 s)
    //   bits 3:2 (mask 0x0C / ~0xF3) = OFFLEVEL = 0 (4 s)
    //   bits 1:0 (mask 0x03 / ~0xFC) = ONLEVEL  = 0 (128 ms)
    // Using the proper masks avoids XPowersLib's unused setIrqLevel() 0xFC mask bug.
    if (err == ESP_OK) err = updateRegLocked(kRegIrqOffOnLevelCtrl, 0x30, 0x00);
    if (err == ESP_OK) err = updateRegLocked(kRegIrqOffOnLevelCtrl, 0x0C, 0x00);
    if (err == ESP_OK) err = updateRegLocked(kRegIrqOffOnLevelCtrl, 0x03, 0x00);

    // Disable TS pin ADC (no NTC thermistor fitted) and enable VBAT/VBUS/VSYS ADCs.
    if (err == ESP_OK) err = updateRegLocked(kRegAdcChannelCtrl, 0x02, 0x0D);
    // Enable battery detection and charger-controlled LED (type A).
    if (err == ESP_OK) err = updateRegLocked(kRegBatDetCtrl, 0x00, 0x01);
    if (err == ESP_OK) err = updateRegLocked(kRegChgledSetCtrl, 0x06, 0x01);

    // Clear and configure IRQs.
    if (err == ESP_OK) err = writeRegLocked(kRegIntEn1, 0x00);
    if (err == ESP_OK) err = writeRegLocked(kRegIntEn2, 0x00);
    if (err == ESP_OK) err = writeRegLocked(kRegIntEn3, 0x00);
    if (err == ESP_OK) err = writeRegLocked(kRegIntSts1, 0xFF);
    if (err == ESP_OK) err = writeRegLocked(kRegIntSts2, 0xFF);
    if (err == ESP_OK) err = writeRegLocked(kRegIntSts3, 0xFF);
    if (err == ESP_OK) err = writeRegLocked(kRegIntEn2, kIntEn2Mask);
    if (err == ESP_OK) err = writeRegLocked(kRegIntEn3, kIntEn3Mask);

    // Charger configuration: precharge 50 mA, constant 200 mA, target 4.1 V.
    // Register 0x63 (ITERM_CHG_SET_CTRL): bit 4 (0x10) enables charging termination,
    // bits 3:0 = 0x01 sets termination current to 25 mA (XPOWERS_AXP2101_CHG_ITERM_25MA).
    if (err == ESP_OK) err = updateRegLocked(kRegIprechgSet, 0x03, 0x02);
    if (err == ESP_OK) err = updateRegLocked(kRegIccChgSet, 0x1F, 0x08);
    if (err == ESP_OK) err = updateRegLocked(kRegItermChgSetCtrl, 0x1F, 0x10 | 0x01);
    if (err == ESP_OK) err = updateRegLocked(kRegCvChgVolSet, 0x07, 0x02);

    // RTC backup coin-cell charging at 3300 mV.
    if (err == ESP_OK) err = updateRegLocked(kRegChargeGaugeWdtCtrl, 0x00, kBtnBatChargeEnableBit);
    if (err == ESP_OK) err = updateRegLocked(kRegBtnBatChgVolSet, 0x07, 0x07);

    // Watchdog: IRQ to pin, 4 s timeout (enabled after timer starts).
    if (err == ESP_OK) err = updateRegLocked(kRegWdtCtrl, 0x37, 0x02);
    if (err == ESP_OK) err = updateRegLocked(kRegWdtCtrl, 0x00, kWdtClearBit);

    // Force DCDC1 (3.3 V) into PWM mode to prevent low-brightness backlight flicker.
    uint8_t pwm_after = 0;
    if (err == ESP_OK) err = updateRegLocked(kRegDcForcePwmCtrl, 0x00, kDcForcePwmDc1Bit);
    if (err == ESP_OK) err = logDcdcStateLocked("after config", &pwm_after);
    if (err == ESP_OK && !(pwm_after & kDcForcePwmDc1Bit)) {
        ESP_LOGE(kTag, "DCDC1 forced PWM verification failed: 0x81=0x%02X", pwm_after);
        err = ESP_ERR_INVALID_RESPONSE;
    }

    uint8_t dldo2_raw = 0;
    if (err == ESP_OK) err = readRegLocked(kRegDldo2Vol, dldo2_raw);
    const uint16_t dldo2_mv = static_cast<uint16_t>((dldo2_raw & 0x1FU) * 100U + 500U);

    if (err == ESP_OK) {
        if (!g_wdt_timer) {
            esp_timer_create_args_t timer_args{};
            timer_args.callback = watchdogTimerCallback;
            timer_args.name = "axp2101_wdt";
            err = esp_timer_create(&timer_args, &g_wdt_timer);
        }
        if (err == ESP_OK) {
            err = esp_timer_start_periodic(g_wdt_timer, kWdtFeedIntervalUs);
        }
        if (err == ESP_OK) {
            err = updateRegLocked(kRegChargeGaugeWdtCtrl, 0x00, kWdtEnableBit);
            if (err != ESP_OK) {
                esp_timer_stop(g_wdt_timer);
            }
        }
    }

    if (err == ESP_OK) {
        g_ready = true;
        ESP_LOGI(kTag, "AXP2101 ready (chip=0x%02X, DLDO2 retained=%u mV, DCDC1 PWM verified)",
                 chip_id, static_cast<unsigned>(dldo2_mv));
    } else {
        ESP_LOGE(kTag, "AXP2101 init failed: %s", esp_err_to_name(err));
    }
    xSemaphoreGive(g_lock);
    return err;
#endif
}

bool axp2101Ready() {
#if !defined(FUSIONBEAT_PMU_AXP2101)
    return false;
#else
    return g_ready;
#endif
}

esp_err_t axp2101ReadStatus(Axp2101Status& out) {
    out = {};
#if !defined(FUSIONBEAT_PMU_AXP2101)
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!g_ready || !g_lock) return ESP_ERR_INVALID_STATE;
    if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    uint8_t status1 = 0;
    uint8_t status2 = 0;
    esp_err_t err = readRegLocked(kRegStatus1, status1);
    if (err == ESP_OK) err = readRegLocked(kRegStatus2, status2);

    Axp2101Status result{};
    if (err == ESP_OK) {
        const bool vbus_good = (status1 & (1U << 5)) != 0;
        result.battery_connected = (status1 & (1U << 3)) != 0;
        result.charging = ((status2 >> 5) & 0x07U) == 0x01U;
        result.vbus_present = ((status2 & (1U << 3)) == 0) && vbus_good;

        if (result.battery_connected) {
            uint8_t vbat_raw[2]{};
            err = readRegsLocked(kRegAdcVbatHigh, vbat_raw, sizeof(vbat_raw));
            if (err == ESP_OK) {
                result.voltage_mv = static_cast<uint16_t>(
                    ((static_cast<uint16_t>(vbat_raw[0]) & 0x1FU) << 8) | vbat_raw[1]);
            }
            uint8_t percent_raw = 0;
            if (err == ESP_OK) err = readRegLocked(kRegBatPercent, percent_raw);
            if (err == ESP_OK && percent_raw <= 100) {
                result.percent = static_cast<int8_t>(percent_raw);
            }
        }
    }

    xSemaphoreGive(g_lock);
    if (err == ESP_OK) out = result;
    return err;
#endif
}

esp_err_t axp2101StopWatchdog() {
#if !defined(FUSIONBEAT_PMU_AXP2101)
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!g_ready || !g_lock) return ESP_OK;
    if (g_wdt_timer) {
        esp_timer_stop(g_wdt_timer);
    }
    if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(50)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    const esp_err_t err = updateRegLocked(kRegChargeGaugeWdtCtrl, kWdtEnableBit, 0);
    xSemaphoreGive(g_lock);
    return err;
#endif
}

} // namespace hal
