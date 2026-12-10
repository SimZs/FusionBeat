#include "hal/axs15231b_display.h"
#include "hal/hardware_config.h"

#if defined(FUSIONBEAT_DISPLAY_AXS15231B)

#include <cstring>
#include <algorithm>
#include "esp_timer.h"

#include "hal/display_profile.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_io_spi.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "axs15231b";
constexpr ledc_mode_t kBacklightSpeedMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kBacklightTimer = LEDC_TIMER_3;
constexpr ledc_channel_t kBacklightChannel = LEDC_CHANNEL_7;
constexpr ledc_timer_bit_t kBacklightResolution = LEDC_TIMER_10_BIT;
constexpr uint32_t kBacklightMaximumDuty = (1U << 10) - 1U;

constexpr int kStripeLines = 16;
constexpr size_t kStripeBytes = board::kHeight * kStripeLines * sizeof(uint16_t);

// Guition JC3248W535EN board support package, lcd_init_cmds.
struct InitCommand {
    uint8_t reg;
    uint8_t count;
    uint16_t delay_ms;
    uint8_t data[32];
};
constexpr InitCommand kPanelInit[] = {
    {0xBB, 8, 0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5a, 0xa5}},
    {0xA0, 17, 0, {0xc0, 0x10, 0x00, 0x02, 0x00, 0x00, 0x04, 0x3f, 0x20, 0x05, 0x3f, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {0xA2, 31, 0, {0x30, 0x3c, 0x24, 0x14, 0xd0, 0x20, 0xff, 0xe0, 0x40, 0x19, 0x80, 0x80, 0x80, 0x20, 0xf9, 0x10, 0x02, 0xff, 0xff, 0xf0, 0x90, 0x01, 0x32, 0xa0, 0x91, 0xe0, 0x20, 0x7f, 0xff, 0x00, 0x5a}},
    {0xD0, 30, 0, {0xe0, 0x40, 0x51, 0x24, 0x08, 0x05, 0x10, 0x01, 0x20, 0x15, 0x42, 0xc2, 0x22, 0x22, 0xaa, 0x03, 0x10, 0x12, 0x60, 0x14, 0x1e, 0x51, 0x15, 0x00, 0x8a, 0x20, 0x00, 0x03, 0x3a, 0x12}},
    {0xA3, 22, 0, {0xa0, 0x06, 0xaa, 0x00, 0x08, 0x02, 0x0a, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x55, 0x55}},
    {0xC1, 30, 0, {0x31, 0x04, 0x02, 0x02, 0x71, 0x05, 0x24, 0x55, 0x02, 0x00, 0x41, 0x00, 0x53, 0xff, 0xff, 0xff, 0x4f, 0x52, 0x00, 0x4f, 0x52, 0x00, 0x45, 0x3b, 0x0b, 0x02, 0x0d, 0x00, 0xff, 0x40}},
    {0xC3, 11, 0, {0x00, 0x00, 0x00, 0x50, 0x03, 0x00, 0x00, 0x00, 0x01, 0x80, 0x01}},
    {0xC4, 29, 0, {0x00, 0x24, 0x33, 0x80, 0x00, 0xea, 0x64, 0x32, 0xc8, 0x64, 0xc8, 0x32, 0x90, 0x90, 0x11, 0x06, 0xdc, 0xfa, 0x00, 0x00, 0x80, 0xfe, 0x10, 0x10, 0x00, 0x0a, 0x0a, 0x44, 0x50}},
    {0xC5, 23, 0, {0x18, 0x00, 0x00, 0x03, 0xfe, 0x3a, 0x4a, 0x20, 0x30, 0x10, 0x88, 0xde, 0x0d, 0x08, 0x0f, 0x0f, 0x01, 0x3a, 0x4a, 0x20, 0x10, 0x10, 0x00}},
    {0xC6, 20, 0, {0x05, 0x0a, 0x05, 0x0a, 0x00, 0xe0, 0x2e, 0x0b, 0x12, 0x22, 0x12, 0x22, 0x01, 0x03, 0x00, 0x3f, 0x6a, 0x18, 0xc8, 0x22}},
    {0xC7, 20, 0, {0x50, 0x32, 0x28, 0x00, 0xa2, 0x80, 0x8f, 0x00, 0x80, 0xff, 0x07, 0x11, 0x9c, 0x67, 0xff, 0x24, 0x0c, 0x0d, 0x0e, 0x0f}},
    {0xC9, 4, 0, {0x33, 0x44, 0x44, 0x01}},
    {0xCF, 27, 0, {0x2c, 0x1e, 0x88, 0x58, 0x13, 0x18, 0x56, 0x18, 0x1e, 0x68, 0x88, 0x00, 0x65, 0x09, 0x22, 0xc4, 0x0c, 0x77, 0x22, 0x44, 0xaa, 0x55, 0x08, 0x08, 0x12, 0xa0, 0x08}},
    {0xD5, 30, 0, {0x40, 0x8e, 0x8d, 0x01, 0x35, 0x04, 0x92, 0x74, 0x04, 0x92, 0x74, 0x04, 0x08, 0x6a, 0x04, 0x46, 0x03, 0x03, 0x03, 0x03, 0x82, 0x01, 0x03, 0x00, 0xe0, 0x51, 0xa1, 0x00, 0x00, 0x00}},
    {0xD6, 30, 0, {0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe, 0x93, 0x00, 0x01, 0x83, 0x07, 0x07, 0x00, 0x07, 0x07, 0x00, 0x03, 0x03, 0x03, 0x03, 0x03, 0x03, 0x00, 0x84, 0x00, 0x20, 0x01, 0x00}},
    {0xD7, 19, 0, {0x03, 0x01, 0x0b, 0x09, 0x0f, 0x0d, 0x1e, 0x1f, 0x18, 0x1d, 0x1f, 0x19, 0x40, 0x8e, 0x04, 0x00, 0x20, 0xa0, 0x1f}},
    {0xD8, 12, 0, {0x02, 0x00, 0x0a, 0x08, 0x0e, 0x0c, 0x1e, 0x1f, 0x18, 0x1d, 0x1f, 0x19}},
    {0xD9, 12, 0, {0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f}},
    {0xDD, 12, 0, {0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f, 0x1f}},
    {0xDF, 8, 0, {0x44, 0x73, 0x4b, 0x69, 0x00, 0x0a, 0x02, 0x90}},
    {0xE0, 17, 0, {0x3b, 0x28, 0x10, 0x16, 0x0c, 0x06, 0x11, 0x28, 0x5c, 0x21, 0x0d, 0x35, 0x13, 0x2c, 0x33, 0x28, 0x0d}},
    {0xE1, 17, 0, {0x37, 0x28, 0x10, 0x16, 0x0b, 0x06, 0x11, 0x28, 0x5c, 0x21, 0x0d, 0x35, 0x14, 0x2c, 0x33, 0x28, 0x0f}},
    {0xE2, 17, 0, {0x3b, 0x07, 0x12, 0x18, 0x0e, 0x0d, 0x17, 0x35, 0x44, 0x32, 0x0c, 0x14, 0x14, 0x36, 0x3a, 0x2f, 0x0d}},
    {0xE3, 17, 0, {0x37, 0x07, 0x12, 0x18, 0x0e, 0x0d, 0x17, 0x35, 0x44, 0x32, 0x0c, 0x14, 0x14, 0x36, 0x32, 0x2f, 0x0f}},
    {0xE4, 17, 0, {0x3b, 0x07, 0x12, 0x18, 0x0e, 0x0d, 0x17, 0x39, 0x44, 0x2e, 0x0c, 0x14, 0x14, 0x36, 0x3a, 0x2f, 0x0d}},
    {0xE5, 17, 0, {0x37, 0x07, 0x12, 0x18, 0x0e, 0x0d, 0x17, 0x39, 0x44, 0x2e, 0x0c, 0x14, 0x14, 0x36, 0x3a, 0x2f, 0x0f}},
    {0xA4, 16, 0, {0x85, 0x85, 0x95, 0x82, 0xaf, 0xaa, 0xaa, 0x80, 0x10, 0x30, 0x40, 0x40, 0x20, 0xff, 0x60, 0x30}},
    {0xA4, 4, 0, {0x85, 0x85, 0x95, 0x85}},
    {0xBB, 8, 0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {0x13, 0, 0, {}},
    {0x11, 0, 120, {}},
    {0x2C, 4, 0, {0x00, 0x00, 0x00, 0x00}},
};

constexpr size_t kFrameBytes = board::kWidth * board::kHeight * sizeof(uint16_t);
static_assert(board::kWidth == 480 && board::kHeight == 320);
}

namespace hal {

esp_err_t Axs15231bDisplay::begin() {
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
        .max_transfer_sz = kStripeBytes,
        .flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_GPIO_PINS,
        .isr_cpu_id = ESP_INTR_CPU_AFFINITY_AUTO,
        .intr_flags = 0,
    };
    ESP_RETURN_ON_ERROR(
        spi_bus_initialize(static_cast<spi_host_device_t>(board::kSpiHost),
                           &bus, SPI_DMA_CH_AUTO),
        kTag, "QSPI bus");
    esp_lcd_panel_io_spi_config_t config{};
    config.cs_gpio_num = board::kLcdCs;
    config.dc_gpio_num = -1;
    config.spi_mode = 3;
    config.pclk_hz = board::kLcdClockHz;
    config.trans_queue_depth = 1;
    config.lcd_cmd_bits = 32;
    config.lcd_param_bits = 8;
    config.flags.quad_mode = true;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(board::kSpiHost, &config, &io_), kTag, "attach AXS15231B");

    ESP_RETURN_ON_ERROR(writeRegister(0x01), kTag, "software reset");
    vTaskDelay(pdMS_TO_TICKS(250));
    ESP_RETURN_ON_ERROR(writeRegister(0x11), kTag, "sleep out");
    vTaskDelay(pdMS_TO_TICKS(100));
    const uint8_t madctl = board::kLcdMadctl;
    const uint8_t rgb565 = 0x55;
    ESP_RETURN_ON_ERROR(writeRegister(0x36, &madctl, 1), kTag, "address mode");
    ESP_RETURN_ON_ERROR(writeRegister(0x3a, &rgb565, 1), kTag, "RGB565");
    for (const auto& cmd : kPanelInit) {
        ESP_RETURN_ON_ERROR(writeRegister(cmd.reg, cmd.data, cmd.count), kTag, "panel configuration");
        if (cmd.delay_ms) vTaskDelay(pdMS_TO_TICKS(cmd.delay_ms));
    }
    ESP_RETURN_ON_ERROR(writeRegister(0x29), kTag, "display on");

    frame_ = static_cast<uint16_t*>(heap_caps_calloc(1, kFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    stripe_ = static_cast<uint16_t*>(heap_caps_malloc(2 * kStripeBytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
    bus_lock_ = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(frame_ && stripe_ && bus_lock_, ESP_ERR_NO_MEM, kTag, "frame buffers");
#ifdef FUSIONBEAT_LCD_TE_GPIO
    te_edge_ = xSemaphoreCreateBinary();
    ESP_RETURN_ON_FALSE(te_edge_, ESP_ERR_NO_MEM, kTag, "TE semaphore");
    gpio_config_t te{};
    te.pin_bit_mask = 1ULL << FUSIONBEAT_LCD_TE_GPIO;
    te.mode = GPIO_MODE_INPUT;
    te.pull_up_en = GPIO_PULLUP_ENABLE;
    te.intr_type = GPIO_INTR_NEGEDGE;
    ESP_RETURN_ON_ERROR(gpio_config(&te), kTag, "TE input");
    const esp_err_t isr = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    ESP_RETURN_ON_FALSE(isr == ESP_OK || isr == ESP_ERR_INVALID_STATE, isr, kTag, "GPIO ISR");
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(static_cast<gpio_num_t>(FUSIONBEAT_LCD_TE_GPIO),
                                             teEdge, te_edge_), kTag, "TE interrupt");
#endif
    inverted_ = displayInverted();
    power_on_ = true;
    ESP_LOGI(kTag, "AXS15231B %dx%d QSPI=%dHz D0=%d D1=%d D2=%d D3=%d",
             width(), height(), board::kLcdClockHz, board::kLcdData0,
             board::kLcdData1, board::kLcdData2, board::kLcdData3);
    return ESP_OK;
}

esp_err_t Axs15231bDisplay::writeRegister(uint8_t command, const void* data,
                                        size_t size) {
    return esp_lcd_panel_io_tx_param(io_, 0x02000000 | (command << 8), data, size);
}

void IRAM_ATTR Axs15231bDisplay::teEdge(void* context) {
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(static_cast<SemaphoreHandle_t>(context), &wake);
    if (wake) portYIELD_FROM_ISR();
}

esp_err_t Axs15231bDisplay::sendFrame() {
    static_assert(board::kWidth % kStripeLines == 0);
    const int64_t start = esp_timer_get_time();
    bool synced = false;
    if (te_edge_) {
        xSemaphoreTake(te_edge_, 0);
        synced = xSemaphoreTake(te_edge_, pdMS_TO_TICKS(40)) == pdTRUE;
        if (!synced && logged_frames_ == 0) ESP_LOGW(kTag, "no initial TE edge");
    }
    const int last = height() - 1;
    const uint8_t columns[] = {0, 0, static_cast<uint8_t>(last >> 8), static_cast<uint8_t>(last)};
    ESP_RETURN_ON_ERROR(writeRegister(0x2a, columns, sizeof(columns)), kTag, "scan window");
    for (int line = 0; line < width(); line += kStripeLines) {
        const size_t count = kStripeBytes / sizeof(uint16_t);
        const size_t offset = static_cast<size_t>(line) * height();
        uint16_t* staging = stripe_ + ((line / kStripeLines) % 2) * count;
        if (rotation_180_) {
            const uint16_t* end = frame_ + kFrameBytes / sizeof(uint16_t) - offset;
            std::reverse_copy(end - count, end, staging);
        } else {
            std::memcpy(staging, frame_ + offset, kStripeBytes);
        }
        if (inverted_) {
            for (size_t i = 0; i < count; ++i) staging[i] = ~staging[i];
        }
        // The panel expects RAMWR for the first native scan lines, RAMWRC thereafter.
        const int command = line == 0 ? 0x32002c00 : 0x32003c00;
        ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_color(io_, command, staging, kStripeBytes), kTag, "pixels");
    }
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io_, -1, nullptr, 0), kTag, "finish frame");
    if (logged_frames_ < 3) {
        ESP_LOGI(kTag, "complete frame: %lld us, TE=%d", esp_timer_get_time() - start, synced);
        ++logged_frames_;
    }
    return ESP_OK;
}

esp_err_t Axs15231bDisplay::flush(int x1, int y1, int x2, int y2, const void* rgb565) {
    return queueFlush(x1, y1, x2, y2, rgb565, true);
}

esp_err_t Axs15231bDisplay::queueFlush(int x1, int y1, int x2, int y2,
                                      const void* rgb565, bool last) {
    if (!bus_lock_) return ESP_ERR_INVALID_STATE;
    if (!rgb565 || x1 < 0 || y1 < 0 || x2 > width() || y2 > height() || x2 <= x1 || y2 <= y1)
        return ESP_ERR_INVALID_ARG;
    auto* src = static_cast<const uint16_t*>(rgb565);
    xSemaphoreTake(bus_lock_, portMAX_DELAY);
    // Store native scan lines. Tile the transpose so both source and destination
    // stay cache-local, even for full-width landscape invalidations.
    constexpr int tile = 8;
    const int stride = x2 - x1;
    for (int top = y1; top < y2; top += tile) {
        for (int x = x1; x < x2; ++x) {
            uint16_t* out = frame_ + (width() - 1 - x) * height() + top;
            const uint16_t* in = src + (top - y1) * stride + (x - x1);
            for (int y = 0; y < std::min(tile, y2 - top); ++y) out[y] = in[y * stride];
        }
    }
    esp_err_t err = ESP_OK;
    if (last && power_on_) {
        err = sendFrame();
        if (err == ESP_OK && first_frame_) {
            first_frame_ = false;
            err = applyBacklight(brightness_percent_);
        }
    }
    xSemaphoreGive(bus_lock_);
    return err;
}

esp_err_t Axs15231bDisplay::waitFlush() { return ESP_OK; }

esp_err_t Axs15231bDisplay::applyBacklight(uint8_t percent) {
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

esp_err_t Axs15231bDisplay::setBrightness(uint8_t percent) {
    if (percent > 100) return ESP_ERR_INVALID_ARG;
    brightness_percent_ = percent;
    return power_on_ && !first_frame_ ? applyBacklight(percent) : ESP_OK;
}

esp_err_t Axs15231bDisplay::setPower(bool on) {
    if (!bus_lock_) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(bus_lock_, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    if (on != power_on_) {
        err = writeRegister(on ? 0x29 : 0x28);
        if (err == ESP_OK) {
            power_on_ = on;
            if (on && !first_frame_) err = sendFrame();
            if (err == ESP_OK) err = applyBacklight(on && !first_frame_ ? brightness_percent_ : 0);
        }
    }
    xSemaphoreGive(bus_lock_);
    return err;
}

esp_err_t Axs15231bDisplay::setRotation180(bool enabled) {
    if (!bus_lock_) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(bus_lock_, portMAX_DELAY);
    const bool changed = rotation_180_ != enabled;
    rotation_180_ = enabled;
    const esp_err_t err = changed && power_on_ && !first_frame_ ? sendFrame() : ESP_OK;
    xSemaphoreGive(bus_lock_);
    return err;
}

esp_err_t Axs15231bDisplay::setInverted(bool enabled) {
    if (!bus_lock_) return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(bus_lock_, portMAX_DELAY);
    const bool changed = inverted_ != enabled;
    inverted_ = enabled;
    const esp_err_t err = changed && power_on_ && !first_frame_ ? sendFrame() : ESP_OK;
    xSemaphoreGive(bus_lock_);
    return err;
}

int Axs15231bDisplay::width() const { return board::kWidth; }
int Axs15231bDisplay::height() const { return board::kHeight; }

} // namespace hal

#endif // FUSIONBEAT_DISPLAY_AXS15231B

