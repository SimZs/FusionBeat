#include "hal/es8311_codec.h"

#include "hal/hardware_config.h"
#include "hal/shared_i2c.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "es8311";

#if defined(FUSIONBEAT_AUDIO_ES8311)
constexpr uint8_t kRegReset = 0x00;
constexpr uint8_t kRegClkMgr1 = 0x01;
constexpr uint8_t kRegClkMgr2 = 0x02;
constexpr uint8_t kRegClkMgr3 = 0x03;
constexpr uint8_t kRegClkMgr4 = 0x04;
constexpr uint8_t kRegClkMgr5 = 0x05;
constexpr uint8_t kRegClkMgr6 = 0x06;
constexpr uint8_t kRegClkMgr7 = 0x07;
constexpr uint8_t kRegClkMgr8 = 0x08;
constexpr uint8_t kRegSdpIn = 0x09;
constexpr uint8_t kRegSdpOut = 0x0A;
constexpr uint8_t kRegSys0D = 0x0D;
constexpr uint8_t kRegSys0E = 0x0E;
constexpr uint8_t kRegSys12 = 0x12;
constexpr uint8_t kRegSys13 = 0x13;
constexpr uint8_t kRegSys14 = 0x14;
constexpr uint8_t kRegAdc16 = 0x16;
constexpr uint8_t kRegAdc17 = 0x17;
constexpr uint8_t kRegAdc1C = 0x1C;
constexpr uint8_t kRegDac31 = 0x31;
constexpr uint8_t kRegDac32 = 0x32;
constexpr uint8_t kRegDac37 = 0x37;
constexpr uint8_t kDacMuteMask = 0x60; // BIT(6) | BIT(5)

struct ClockCoeff {
    uint32_t mclk;
    uint32_t rate;
    uint8_t pre_div;
    uint8_t pre_multi;
    uint8_t adc_div;
    uint8_t dac_div;
    uint8_t fs_mode;
    uint8_t lrck_h;
    uint8_t lrck_l;
    uint8_t bclk_div;
    uint8_t adc_osr;
    uint8_t dac_osr;
};

// Matches ES8311 datasheet / yobbRadio clock coefficients for 256xFs (<=50 kHz)
// and 128xFs (>50 kHz) as configured by AudioOutput's dacClockConfig().
constexpr ClockCoeff kClockCoeffs[] = {
    {2048000, 8000, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {2822400, 11025, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {3072000, 12000, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {4096000, 16000, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {5644800, 22050, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {6144000, 24000, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {8192000, 32000, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {11289600, 44100, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {12288000, 48000, 0x01, 0x00, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {8192000, 64000, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {11289600, 88200, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
    {12288000, 96000, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0xFF, 0x04, 0x10, 0x10},
};

i2c_master_dev_handle_t g_device = nullptr;
SemaphoreHandle_t g_lock = nullptr;
bool g_ready = false;
bool g_muted = true;

esp_err_t writeRegLocked(uint8_t reg, uint8_t value) {
    const uint8_t data[2] = {reg, value};
    return i2c_master_transmit(g_device, data, sizeof(data), 50);
}

esp_err_t readRegLocked(uint8_t reg, uint8_t& value) {
    return i2c_master_transmit_receive(g_device, &reg, 1, &value, 1, 50);
}

const ClockCoeff* findCoeff(uint32_t rate) {
    const uint32_t mclk_hz = rate > 50000 ? rate * 128U : rate * 256U;
    for (const auto& entry : kClockCoeffs) {
        if (entry.rate == rate && entry.mclk == mclk_hz) return &entry;
    }
    return nullptr;
}

esp_err_t setSampleRateLocked(uint32_t rate) {
    const ClockCoeff* coeff = findCoeff(rate);
    ESP_RETURN_ON_FALSE(coeff != nullptr, ESP_ERR_INVALID_ARG, kTag,
                        "unsupported sample rate: %lu Hz", static_cast<unsigned long>(rate));
    uint8_t reg = 0;
    ESP_RETURN_ON_ERROR(readRegLocked(kRegClkMgr2, reg), kTag, "read reg 0x02");
    reg = static_cast<uint8_t>((reg & 0x07U) |
                               ((coeff->pre_div - 1U) << 5) |
                               (coeff->pre_multi << 3));
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegClkMgr2, reg), kTag, "write reg 0x02");
    const uint8_t reg03 = static_cast<uint8_t>((coeff->fs_mode << 6) | coeff->adc_osr);
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegClkMgr3, reg03), kTag, "write reg 0x03");
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegClkMgr4, coeff->dac_osr), kTag, "write reg 0x04");
    const uint8_t reg05 = static_cast<uint8_t>(((coeff->adc_div - 1U) << 4) | (coeff->dac_div - 1U));
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegClkMgr5, reg05), kTag, "write reg 0x05");
    ESP_RETURN_ON_ERROR(readRegLocked(kRegClkMgr6, reg), kTag, "read reg 0x06");
    const uint8_t bclk_field = coeff->bclk_div < 19 ? static_cast<uint8_t>(coeff->bclk_div - 1U)
                                                    : coeff->bclk_div;
    reg = static_cast<uint8_t>((reg & 0xE0U) | bclk_field);
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegClkMgr6, reg), kTag, "write reg 0x06");
    ESP_RETURN_ON_ERROR(readRegLocked(kRegClkMgr7, reg), kTag, "read reg 0x07");
    reg = static_cast<uint8_t>((reg & 0xC0U) | (coeff->lrck_h & 0x3FU));
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegClkMgr7, reg), kTag, "write reg 0x07");
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegClkMgr8, coeff->lrck_l), kTag, "write reg 0x08");
    return ESP_OK;
}

esp_err_t setMutedLocked(bool muted) {
    uint8_t reg31 = 0;
    ESP_RETURN_ON_ERROR(readRegLocked(kRegDac31, reg31), kTag, "read reg 0x31");
    const uint8_t next = muted
        ? static_cast<uint8_t>(reg31 | kDacMuteMask)
        : static_cast<uint8_t>(reg31 & ~kDacMuteMask);
    ESP_RETURN_ON_ERROR(writeRegLocked(kRegDac31, next), kTag, "write reg 0x31");
    g_muted = muted;
    return ESP_OK;
}
#endif
} // namespace

namespace hal {

esp_err_t beginEs8311(uint32_t sample_rate_hz, uint8_t dac_volume_reg) {
#if !defined(FUSIONBEAT_AUDIO_ES8311)
    (void)sample_rate_hz;
    (void)dac_volume_reg;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (g_ready) return ESP_OK;
    i2c_master_bus_handle_t bus = sharedI2c();
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, kTag, "shared I2C unavailable");
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, board::kEs8311Address, 100),
                        kTag, "ES8311 not detected at 0x%02X", board::kEs8311Address);
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = board::kEs8311Address,
        .scl_speed_hz = board::kEs8311ClockHz,
    };
    if (!g_device) ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &g_device),
                        kTag, "add ES8311 device");
    if (!g_lock) g_lock = xSemaphoreCreateMutex();
    if (!g_lock) return ESP_ERR_NO_MEM;

    xSemaphoreTake(g_lock, portMAX_DELAY);
    esp_err_t err = writeRegLocked(kRegReset, 0x1F); // Soft reset
    vTaskDelay(pdMS_TO_TICKS(20));
    if (err == ESP_OK) err = writeRegLocked(kRegReset, 0x00); // Release reset
    if (err == ESP_OK) err = writeRegLocked(kRegReset, 0x80); // Power on
    if (err == ESP_OK) err = writeRegLocked(kRegClkMgr1, 0x3F); // Enable clocks

    uint8_t reg06 = 0;
    if (err == ESP_OK) err = readRegLocked(kRegClkMgr6, reg06);
    if (err == ESP_OK) err = writeRegLocked(kRegClkMgr6, static_cast<uint8_t>(reg06 & ~0x20U));

    if (err == ESP_OK) err = setSampleRateLocked(sample_rate_hz);

    // 16-bit I2S Philips word length (SDP_WL = 3 in bits 4:2).
    uint8_t reg09 = 0;
    uint8_t reg0a = 0;
    if (err == ESP_OK) err = readRegLocked(kRegSdpIn, reg09);
    if (err == ESP_OK) err = readRegLocked(kRegSdpOut, reg0a);
    if (err == ESP_OK) {
        err = writeRegLocked(kRegSdpIn, static_cast<uint8_t>((reg09 & ~0x1CU) | (3U << 2)));
    }
    if (err == ESP_OK) {
        err = writeRegLocked(kRegSdpOut, static_cast<uint8_t>((reg0a & ~0x1CU) | (3U << 2)));
    }

    if (err == ESP_OK) err = writeRegLocked(kRegSys0D, 0x01); // Power up analog
    if (err == ESP_OK) err = writeRegLocked(kRegSys0E, 0x02); // Enable analog PGA/ADC mod
    // Keep microphone input deselected and ADC muted.
    if (err == ESP_OK) err = writeRegLocked(kRegSys14, 0x00);
    if (err == ESP_OK) err = writeRegLocked(kRegAdc16, 0x00);
    if (err == ESP_OK) err = writeRegLocked(kRegAdc17, 0x00);
    if (err == ESP_OK) err = writeRegLocked(kRegSys12, 0x00); // Power up DAC
    if (err == ESP_OK) err = writeRegLocked(kRegSys13, 0x10); // Enable HP output drive
    if (err == ESP_OK) err = writeRegLocked(kRegAdc1C, 0x6A); // ADC EQ bypass, DC cancel
    if (err == ESP_OK) err = writeRegLocked(kRegDac37, 0x08); // Bypass DAC EQ
    // Fixed safe hardware ceiling; FusionBeat AudioOutput performs volume ramping.
    if (err == ESP_OK) err = writeRegLocked(kRegDac32, dac_volume_reg);
    // Start muted in lockstep with PA_CTRL off to prevent boot pops.
    if (err == ESP_OK) err = setMutedLocked(true);
    g_ready = err == ESP_OK;
    xSemaphoreGive(g_lock);

    if (err == ESP_OK) {
        ESP_LOGI(kTag, "ES8311 ready at 0x%02X: rate=%lu Hz reg0x32=0x%02X (muted)",
                 board::kEs8311Address, static_cast<unsigned long>(sample_rate_hz),
                 dac_volume_reg);
    } else {
        ESP_LOGE(kTag, "ES8311 init failed: %s", esp_err_to_name(err));
    }
    return err;
#endif
}

bool es8311Ready() {
#if !defined(FUSIONBEAT_AUDIO_ES8311)
    return false;
#else
    return g_ready;
#endif
}

esp_err_t es8311SetSampleRate(uint32_t sample_rate_hz) {
#if !defined(FUSIONBEAT_AUDIO_ES8311)
    (void)sample_rate_hz;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!g_ready) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(g_lock, portMAX_DELAY);
    const esp_err_t err = setSampleRateLocked(sample_rate_hz);
    xSemaphoreGive(g_lock);
    return err;
#endif
}

esp_err_t es8311SetMuted(bool muted) {
#if !defined(FUSIONBEAT_AUDIO_ES8311)
    (void)muted;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!g_ready) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(g_lock, portMAX_DELAY);
    const esp_err_t err = (muted == g_muted) ? ESP_OK : setMutedLocked(muted);
    xSemaphoreGive(g_lock);
    return err;
#endif
}

bool es8311Muted() {
#if !defined(FUSIONBEAT_AUDIO_ES8311)
    return true;
#else
    return g_muted;
#endif
}

} // namespace hal
