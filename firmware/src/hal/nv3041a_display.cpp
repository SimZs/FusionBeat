#include "hal/nv3041a_display.h"
#include "hal/hardware_config.h"

#if defined(FUSIONBEAT_DISPLAY_NV3041A)

#include <array>
#include <cstring>

#include "hal/display_profile.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "nv3041a";
constexpr ledc_mode_t kBacklightSpeedMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kBacklightTimer = LEDC_TIMER_3;
constexpr ledc_channel_t kBacklightChannel = LEDC_CHANNEL_7;
constexpr ledc_timer_bit_t kBacklightResolution = LEDC_TIMER_10_BIT;
constexpr uint32_t kBacklightMaximumDuty = (1U << 10) - 1U;

struct InitPair {
    uint8_t command;
    uint8_t data;
};

// NV3041A vendor sequence used by the original panel implementation. Every
// entry is intentionally one command plus one data byte; do not merge them.
constexpr InitPair kInitialization[] = {
    {0xff, 0xa5}, {0x36, 0xc0}, {0x3a, 0x01}, {0x41, 0x03},
    {0x44, 0x15}, {0x45, 0x15}, {0x7d, 0x03}, {0xc1, 0xbb},
    {0xc2, 0x05}, {0xc3, 0x10}, {0xc6, 0x3e}, {0xc7, 0x25},
    {0xc8, 0x11}, {0x7a, 0x5f}, {0x6f, 0x44}, {0x78, 0x70},
    {0xc9, 0x00}, {0x67, 0x21}, {0x51, 0x0a}, {0x52, 0x76},
    {0x53, 0x0a}, {0x54, 0x76}, {0x46, 0x0a}, {0x47, 0x2a},
    {0x48, 0x0a}, {0x49, 0x1a}, {0x56, 0x43}, {0x57, 0x42},
    {0x58, 0x3c}, {0x59, 0x64}, {0x5a, 0x41}, {0x5b, 0x3c},
    {0x5c, 0x02}, {0x5d, 0x3c}, {0x5e, 0x1f}, {0x60, 0x80},
    {0x61, 0x3f}, {0x62, 0x21}, {0x63, 0x07}, {0x64, 0xe0},
    {0x65, 0x02}, {0xca, 0x20}, {0xcb, 0x52}, {0xcc, 0x10},
    {0xcd, 0x42}, {0xd0, 0x20}, {0xd1, 0x52}, {0xd2, 0x10},
    {0xd3, 0x42}, {0xd4, 0x0a}, {0xd5, 0x32}, {0x80, 0x00},
    {0xa0, 0x00}, {0x81, 0x07}, {0xa1, 0x06}, {0x82, 0x02},
    {0xa2, 0x01}, {0x86, 0x11}, {0xa6, 0x10}, {0x87, 0x27},
    {0xa7, 0x27}, {0x83, 0x37}, {0xa3, 0x37}, {0x84, 0x35},
    {0xa4, 0x35}, {0x85, 0x3f}, {0xa5, 0x3f}, {0x88, 0x0b},
    {0xa8, 0x0b}, {0x89, 0x14}, {0xa9, 0x14}, {0x8a, 0x1a},
    {0xaa, 0x1a}, {0x8b, 0x0a}, {0xab, 0x0a}, {0x8c, 0x14},
    {0xac, 0x08}, {0x8d, 0x17}, {0xad, 0x07}, {0x8e, 0x16},
    {0xae, 0x06}, {0x8f, 0x1b}, {0xaf, 0x07}, {0x90, 0x04},
    {0xb0, 0x04}, {0x91, 0x0a}, {0xb1, 0x0a}, {0x92, 0x16},
    {0xb2, 0x15}, {0xff, 0x00},
};
}

namespace hal {

esp_err_t Nv3041aDisplay::begin() {
#if !defined(FUSIONBEAT_DISPLAY_NV3041A)
    return ESP_ERR_NOT_SUPPORTED;
#else
    const ledc_timer_config_t backlight_timer = {
        .speed_mode = kBacklightSpeedMode,
        .duty_resolution = kBacklightResolution,
        .timer_num = kBacklightTimer,
        .freq_hz = static_cast<uint32_t>(board::kBacklightPwmFrequency),
        .clk_cfg = LEDC_AUTO_CLK,
        .deconfigure = false,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&backlight_timer), kTag,
                        "backlight timer");
    const ledc_channel_config_t backlight_channel = {
        .gpio_num = board::kBacklight,
        .speed_mode = kBacklightSpeedMode,
        .channel = kBacklightChannel,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = kBacklightTimer,
        .duty = board::kBacklightActiveHigh ? 0U : kBacklightMaximumDuty,
        .hpoint = 0,
        .sleep_mode = LEDC_SLEEP_MODE_NO_ALIVE_NO_PD,
        .flags = {},
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&backlight_channel), kTag,
                        "backlight channel");
    backlight_pwm_ready_ = true;

    gpio_config_t output{};
    output.pin_bit_mask = 1ULL << board::kLcdCs;
    if constexpr (board::kLcdReset >= 0) {
        output.pin_bit_mask |= 1ULL << board::kLcdReset;
    }
    output.mode = GPIO_MODE_OUTPUT;
    output.pull_up_en = GPIO_PULLUP_DISABLE;
    output.pull_down_en = GPIO_PULLDOWN_DISABLE;
    output.intr_type = GPIO_INTR_DISABLE;
    ESP_RETURN_ON_ERROR(gpio_config(&output), kTag, "control GPIOs");
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);

    const spi_bus_config_t bus = {
        .mosi_io_num = board::kLcdData0,
        .miso_io_num = board::kLcdData1,
        .sclk_io_num = board::kLcdSck,
        .quadwp_io_num = board::kLcdData2,
        .quadhd_io_num = board::kLcdData3,
        .data4_io_num = -1,
        .data5_io_num = -1,
        .data6_io_num = -1,
        .data7_io_num = -1,
        .max_transfer_sz = board::kWidth * board::kDrawLines * 2 + 8,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_GPIO_PINS,
        .isr_cpu_id = ESP_INTR_CPU_AFFINITY_AUTO,
        .intr_flags = 0,
    };
    ESP_RETURN_ON_ERROR(
        spi_bus_initialize(static_cast<spi_host_device_t>(board::kSpiHost),
                           &bus, SPI_DMA_CH_AUTO),
        kTag, "QSPI bus");
    const spi_device_interface_config_t device = {
        .command_bits = 8,
        .address_bits = 24,
        .dummy_bits = 0,
        .mode = 0,
        .clock_source = SPI_CLK_SRC_DEFAULT,
        .duty_cycle_pos = 128,
        .cs_ena_pretrans = 0,
        .cs_ena_posttrans = 0,
        .clock_speed_hz = board::kLcdClockHz,
        .input_delay_ns = 0,
        .spics_io_num = -1,
        .flags = SPI_DEVICE_HALFDUPLEX,
        .queue_size = 1,
        .pre_cb = nullptr,
        .post_cb = nullptr,
    };
    ESP_RETURN_ON_ERROR(
        spi_bus_add_device(static_cast<spi_host_device_t>(board::kSpiHost),
                           &device, &spi_),
        kTag, "attach NV3041A");

    if constexpr (board::kLcdReset >= 0) {
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdReset), 1);
        vTaskDelay(pdMS_TO_TICKS(100));
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdReset), 0);
        vTaskDelay(pdMS_TO_TICKS(120));
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdReset), 1);
        vTaskDelay(pdMS_TO_TICKS(120));
    } else {
        ESP_RETURN_ON_ERROR(writeRegister(0x01), kTag, "software reset");
        vTaskDelay(pdMS_TO_TICKS(120));
    }

    for (const InitPair& item : kInitialization) {
        ESP_RETURN_ON_ERROR(writeRegister(item.command, &item.data, 1), kTag,
                            "vendor initialization");
    }
    const uint8_t zero = 0;
    ESP_RETURN_ON_ERROR(writeRegister(0x11, &zero, 1), kTag, "sleep out");
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_RETURN_ON_ERROR(writeRegister(0x29, &zero, 1), kTag, "display on");
    vTaskDelay(pdMS_TO_TICKS(100));

    const uint8_t madctl = board::kLcdMadctl;
    ESP_RETURN_ON_ERROR(writeRegister(0x36, &madctl, 1), kTag,
                        "orientation");
    inverted_ = displayInverted();
    ESP_RETURN_ON_ERROR(writeRegister(inverted_ ? 0x21 : 0x20), kTag,
                        "inversion");
    power_on_ = true;
    ESP_RETURN_ON_ERROR(applyBacklight(brightness_percent_), kTag,
                        "backlight enable");
    ESP_LOGI(kTag, "NV3041A %dx%d QSPI=%dHz D0=%d D1=%d D2=%d D3=%d",
             width(), height(), board::kLcdClockHz, board::kLcdData0,
             board::kLcdData1, board::kLcdData2, board::kLcdData3);
    return ESP_OK;
#endif
}

esp_err_t Nv3041aDisplay::writeRegister(uint8_t command, const void* data,
                                        size_t size) {
    if (!spi_ || size > 4 || (size && !data)) return ESP_ERR_INVALID_ARG;
    spi_transaction_t transaction{};
    transaction.flags = SPI_TRANS_MULTILINE_CMD | SPI_TRANS_MULTILINE_ADDR;
    transaction.cmd = 0x02;
    transaction.addr = static_cast<uint32_t>(command) << 8;
    transaction.length = size * 8U;
    if (size) {
        transaction.flags |= SPI_TRANS_USE_TXDATA;
        std::memcpy(transaction.tx_data, data, size);
    }
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 0);
    const esp_err_t result = spi_device_polling_transmit(spi_, &transaction);
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);
    return result;
}

esp_err_t Nv3041aDisplay::setAddressWindow(int x1, int y1,
                                           int x2_exclusive,
                                           int y2_exclusive) {
    const std::array<uint8_t, 4> columns = {
        static_cast<uint8_t>(x1 >> 8), static_cast<uint8_t>(x1),
        static_cast<uint8_t>((x2_exclusive - 1) >> 8),
        static_cast<uint8_t>(x2_exclusive - 1),
    };
    const std::array<uint8_t, 4> rows = {
        static_cast<uint8_t>(y1 >> 8), static_cast<uint8_t>(y1),
        static_cast<uint8_t>((y2_exclusive - 1) >> 8),
        static_cast<uint8_t>(y2_exclusive - 1),
    };
    ESP_RETURN_ON_ERROR(writeRegister(0x2a, columns.data(), columns.size()),
                        kTag, "column window");
    ESP_RETURN_ON_ERROR(writeRegister(0x2b, rows.data(), rows.size()),
                        kTag, "row window");
    return writeRegister(0x2c);
}

esp_err_t Nv3041aDisplay::writePixels(const void* data, size_t size) {
    if (!spi_ || !data || size == 0) return ESP_ERR_INVALID_ARG;
    spi_transaction_t transaction{};
    transaction.flags = SPI_TRANS_MODE_QIO;
    transaction.cmd = 0x32;
    transaction.addr = 0x003c00;
    transaction.length = size * 8U;
    transaction.tx_buffer = data;
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 0);
    const esp_err_t result = spi_device_polling_transmit(spi_, &transaction);
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);
    return result;
}

esp_err_t Nv3041aDisplay::flush(int x1, int y1, int x2_exclusive,
                                int y2_exclusive, const void* rgb565) {
    if (!rgb565 || x1 < 0 || y1 < 0 || x1 >= x2_exclusive ||
        y1 >= y2_exclusive || x2_exclusive > width() ||
        y2_exclusive > height()) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(setAddressWindow(x1, y1, x2_exclusive, y2_exclusive),
                        kTag, "set draw window");
    const size_t bytes = static_cast<size_t>(x2_exclusive - x1) *
                         (y2_exclusive - y1) * 2U;
    return writePixels(rgb565, bytes);
}

esp_err_t Nv3041aDisplay::queueFlush(int x1, int y1, int x2_exclusive,
                                     int y2_exclusive, const void* rgb565) {
    // The first native port deliberately completes a full QSPI transaction
    // before returning. This establishes correct command framing and leaves a
    // clean seam for a later queued-DMA optimisation without exposing LVGL's
    // draw buffer early.
    return flush(x1, y1, x2_exclusive, y2_exclusive, rgb565);
}

esp_err_t Nv3041aDisplay::waitFlush() { return ESP_OK; }

esp_err_t Nv3041aDisplay::applyBacklight(uint8_t percent) {
    if (!backlight_pwm_ready_) return ESP_ERR_INVALID_STATE;
    const uint32_t active = static_cast<uint32_t>(percent) *
                            kBacklightMaximumDuty / 100U;
    const uint32_t duty = board::kBacklightActiveHigh
        ? active : kBacklightMaximumDuty - active;
    ESP_RETURN_ON_ERROR(
        ledc_set_duty(kBacklightSpeedMode, kBacklightChannel, duty), kTag,
        "backlight duty");
    return ledc_update_duty(kBacklightSpeedMode, kBacklightChannel);
}

esp_err_t Nv3041aDisplay::setBrightness(uint8_t percent) {
    if (percent > 100) return ESP_ERR_INVALID_ARG;
    brightness_percent_ = percent;
    return power_on_ ? applyBacklight(percent) : ESP_OK;
}

esp_err_t Nv3041aDisplay::setPower(bool on) {
    if (!spi_) return ESP_ERR_INVALID_STATE;
    if (power_on_ == on) return ESP_OK;
    if (!on) {
        ESP_RETURN_ON_ERROR(applyBacklight(0), kTag, "backlight off");
        ESP_RETURN_ON_ERROR(writeRegister(0x28), kTag, "display off");
    } else {
        ESP_RETURN_ON_ERROR(writeRegister(0x29), kTag, "display on");
        ESP_RETURN_ON_ERROR(applyBacklight(brightness_percent_), kTag,
                            "backlight on");
    }
    power_on_ = on;
    return ESP_OK;
}

esp_err_t Nv3041aDisplay::setRotation180(bool enabled) {
    if (!spi_) return ESP_ERR_INVALID_STATE;
    if (rotation_180_ == enabled) return ESP_OK;
    const uint8_t madctl = enabled
        ? static_cast<uint8_t>(board::kLcdMadctl ^ 0xc0U)
        : board::kLcdMadctl;
    ESP_RETURN_ON_ERROR(writeRegister(0x36, &madctl, 1), kTag, "rotation");
    rotation_180_ = enabled;
    return ESP_OK;
}

esp_err_t Nv3041aDisplay::setInverted(bool enabled) {
    if (!spi_) return ESP_ERR_INVALID_STATE;
    if (inverted_ == enabled) return ESP_OK;
    ESP_RETURN_ON_ERROR(writeRegister(enabled ? 0x21 : 0x20), kTag,
                        "inversion");
    inverted_ = enabled;
    return ESP_OK;
}

int Nv3041aDisplay::width() const { return board::kWidth; }
int Nv3041aDisplay::height() const { return board::kHeight; }

} // namespace hal

#endif // FUSIONBEAT_DISPLAY_NV3041A

