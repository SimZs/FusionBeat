#include "hal/spi_tft_display.h"
#include "hal/hardware_config.h"

#if !defined(FUSIONBEAT_DISPLAY_NV3041A) && !defined(FUSIONBEAT_DISPLAY_AXS15231B) && !defined(FUSIONBEAT_DISPLAY_SSD1322)

#include "hal/display_profile.h"
#include "hal/shared_spi_lock.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_lcd_io_spi.h"
#include "esp_heap_caps.h"
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
#include "esp_lcd_ili9488.h"
#elif defined(FUSIONBEAT_DISPLAY_ILI9341)
#include "esp_lcd_ili9341.h"
#elif defined(FUSIONBEAT_DISPLAY_ST7789)
#include "esp_lcd_panel_st7789.h"
#elif defined(FUSIONBEAT_DISPLAY_ST7796)
#include "esp_lcd_st7796.h"
#else
#error "No supported SPI TFT controller selected"
#endif
#include "esp_log.h"

namespace {
constexpr char kTag[] = "display";
constexpr ledc_mode_t kBacklightSpeedMode = LEDC_LOW_SPEED_MODE;
constexpr ledc_timer_t kBacklightTimer = LEDC_TIMER_3;
constexpr ledc_channel_t kBacklightChannel = LEDC_CHANNEL_7;
constexpr ledc_timer_bit_t kBacklightResolution = LEDC_TIMER_10_BIT;
constexpr uint32_t kBacklightMaximumDuty = (1U << 10) - 1U;
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
constexpr char kControllerName[] = "ILI9488";
constexpr size_t kWireBytesPerPixel = 3;
constexpr int kControllerBitsPerPixel = 18;
#elif defined(FUSIONBEAT_DISPLAY_ILI9341)
constexpr char kControllerName[] = "ILI9341";
constexpr size_t kWireBytesPerPixel = 2;
constexpr int kControllerBitsPerPixel = 16;
#elif defined(FUSIONBEAT_DISPLAY_ST7789)
constexpr char kControllerName[] = "ST7789";
constexpr size_t kWireBytesPerPixel = 2;
constexpr int kControllerBitsPerPixel = 16;
#else
constexpr char kControllerName[] = "ST7796";
constexpr size_t kWireBytesPerPixel = 2;
constexpr int kControllerBitsPerPixel = 16;
#endif

struct RawInitCommand {
    uint8_t command;
    const uint8_t* parameters;
    size_t parameter_size;
};

constexpr uint8_t kUnlockOne[] = {0xc3};
constexpr uint8_t kUnlockTwo[] = {0x96};
constexpr uint8_t kColumnInversion[] = {0x01};
constexpr uint8_t kEntryMode[] = {0xc6};
constexpr uint8_t kDisplayOutput[] = {0x40, 0x8a, 0x00, 0x00,
                                      0x29, 0x19, 0xa5, 0x33};
constexpr uint8_t kPowerControlTwo[] = {0x06};
constexpr uint8_t kPowerControlThree[] = {0xa7};
constexpr uint8_t kVcomControl[] = {0x18};
constexpr uint8_t kPositiveGamma[] = {0xf0, 0x09, 0x0b, 0x06, 0x04, 0x15, 0x2f,
                                      0x54, 0x42, 0x3c, 0x17, 0x14, 0x18, 0x1b};
constexpr uint8_t kNegativeGamma[] = {0xf0, 0x09, 0x0b, 0x06, 0x04, 0x03, 0x2d,
                                      0x43, 0x42, 0x3b, 0x16, 0x14, 0x17, 0x1b};
constexpr uint8_t kLockOne[] = {0x3c};
constexpr uint8_t kLockTwo[] = {0x69};

constexpr RawInitCommand kSt7796Initialization[] = {
    {0xf0, kUnlockOne, sizeof(kUnlockOne)},
    {0xf0, kUnlockTwo, sizeof(kUnlockTwo)},
    {0xb4, kColumnInversion, sizeof(kColumnInversion)},
    {0xb7, kEntryMode, sizeof(kEntryMode)},
    {0xe8, kDisplayOutput, sizeof(kDisplayOutput)},
    {0xc1, kPowerControlTwo, sizeof(kPowerControlTwo)},
    {0xc2, kPowerControlThree, sizeof(kPowerControlThree)},
    {0xc5, kVcomControl, sizeof(kVcomControl)},
    {0xe0, kPositiveGamma, sizeof(kPositiveGamma)},
    {0xe1, kNegativeGamma, sizeof(kNegativeGamma)},
    {0xf0, kLockOne, sizeof(kLockOne)},
    {0xf0, kLockTwo, sizeof(kLockTwo)},
};

// Default vendor sequence used by Espressif's ILI9341 component. The strict
// shared-SPI path cannot use esp_lcd's private queued device because LCD, touch
// and SDSPI must be enclosed by one application-level transaction lock, so the
// same sequence is sent through our polling raw device instead.
constexpr uint8_t kIliPowerControlB[] = {0x00, 0xaa, 0xe0};
constexpr uint8_t kIliPowerOnSequence[] = {0x67, 0x03, 0x12, 0x81};
constexpr uint8_t kIliDriverTimingA[] = {0x8a, 0x01, 0x78};
constexpr uint8_t kIliPowerControlA[] = {0x39, 0x2c, 0x00, 0x34, 0x02};
constexpr uint8_t kIliPumpRatio[] = {0x20};
constexpr uint8_t kIliDriverTimingB[] = {0x00, 0x00};
constexpr uint8_t kIliPowerControl1[] = {0x23};
constexpr uint8_t kIliPowerControl2[] = {0x11};
constexpr uint8_t kIliVcomControl1[] = {0x43, 0x4c};
constexpr uint8_t kIliVcomControl2[] = {0xa0};
constexpr uint8_t kIliFrameRate[] = {0x00, 0x1b};
constexpr uint8_t kIliEnable3g[] = {0x00};
constexpr uint8_t kIliGammaCurve[] = {0x01};
constexpr uint8_t kIliPositiveGamma[] = {
    0x1f, 0x36, 0x36, 0x3a, 0x0c, 0x05, 0x4f, 0x87,
    0x3c, 0x08, 0x11, 0x35, 0x19, 0x13, 0x00};
constexpr uint8_t kIliNegativeGamma[] = {
    0x00, 0x09, 0x09, 0x05, 0x13, 0x0a, 0x30, 0x78,
    0x43, 0x07, 0x0e, 0x0a, 0x26, 0x2c, 0x1f};
constexpr uint8_t kIliEntryMode[] = {0x07};
constexpr uint8_t kIliDisplayFunction[] = {0x08, 0x82, 0x27};

constexpr RawInitCommand kIli9341Initialization[] = {
    {0xcf, kIliPowerControlB, sizeof(kIliPowerControlB)},
    {0xed, kIliPowerOnSequence, sizeof(kIliPowerOnSequence)},
    {0xe8, kIliDriverTimingA, sizeof(kIliDriverTimingA)},
    {0xcb, kIliPowerControlA, sizeof(kIliPowerControlA)},
    {0xf7, kIliPumpRatio, sizeof(kIliPumpRatio)},
    {0xea, kIliDriverTimingB, sizeof(kIliDriverTimingB)},
    {0xc0, kIliPowerControl1, sizeof(kIliPowerControl1)},
    {0xc1, kIliPowerControl2, sizeof(kIliPowerControl2)},
    {0xc5, kIliVcomControl1, sizeof(kIliVcomControl1)},
    {0xc7, kIliVcomControl2, sizeof(kIliVcomControl2)},
    {0xb1, kIliFrameRate, sizeof(kIliFrameRate)},
    {0xf2, kIliEnable3g, sizeof(kIliEnable3g)},
    {0x26, kIliGammaCurve, sizeof(kIliGammaCurve)},
    {0xe0, kIliPositiveGamma, sizeof(kIliPositiveGamma)},
    {0xe1, kIliNegativeGamma, sizeof(kIliNegativeGamma)},
    {0xb7, kIliEntryMode, sizeof(kIliEntryMode)},
    {0xb6, kIliDisplayFunction, sizeof(kIliDisplayFunction)},
};

// ESP-IDF's native ST7789 driver needs no module-specific gamma table. Its
// only additional initialization command selects big-endian RGB565 transfers;
// mirror that command in the strict shared-SPI path used with XPT2046 + SD.
constexpr uint8_t kSt7789RamControl[] = {0x00, 0xf0};
constexpr RawInitCommand kSt7789Initialization[] = {
    {0xb0, kSt7789RamControl, sizeof(kSt7789RamControl)},
};

// Default sequence from the atanisoft ILI9488 component. In SPI mode this
// controller only accepts 18-bit RGB666 pixel data even though LVGL renders
// into the same native RGB565 buffers used by the other display profiles.
constexpr uint8_t kIli9488PositiveGamma[] = {
    0x00, 0x03, 0x09, 0x08, 0x16, 0x0a, 0x3f, 0x78,
    0x4c, 0x09, 0x0a, 0x08, 0x16, 0x1a, 0x0f};
constexpr uint8_t kIli9488NegativeGamma[] = {
    0x00, 0x16, 0x19, 0x03, 0x0f, 0x05, 0x32, 0x45,
    0x46, 0x04, 0x0e, 0x0d, 0x35, 0x37, 0x0f};
constexpr uint8_t kIli9488PowerOne[] = {0x17, 0x15};
constexpr uint8_t kIli9488PowerTwo[] = {0x41};
constexpr uint8_t kIli9488Vcom[] = {0x00, 0x12, 0x80};
constexpr uint8_t kIli9488InterfaceMode[] = {0x00};
constexpr uint8_t kIli9488FrameRate[] = {0xa0};
constexpr uint8_t kIli9488InversionControl[] = {0x02};
constexpr uint8_t kIli9488DisplayFunction[] = {0x02, 0x02, 0x3b};
constexpr uint8_t kIli9488EntryMode[] = {0xc6};
constexpr uint8_t kIli9488AdjustControl[] = {0xa9, 0x51, 0x2c, 0x02};

constexpr RawInitCommand kIli9488InitializationBeforeFormat[] = {
    {0xe0, kIli9488PositiveGamma, sizeof(kIli9488PositiveGamma)},
    {0xe1, kIli9488NegativeGamma, sizeof(kIli9488NegativeGamma)},
    {0xc0, kIli9488PowerOne, sizeof(kIli9488PowerOne)},
    {0xc1, kIli9488PowerTwo, sizeof(kIli9488PowerTwo)},
    {0xc5, kIli9488Vcom, sizeof(kIli9488Vcom)},
};

constexpr RawInitCommand kIli9488InitializationAfterFormat[] = {
    {0xb0, kIli9488InterfaceMode, sizeof(kIli9488InterfaceMode)},
    {0xb1, kIli9488FrameRate, sizeof(kIli9488FrameRate)},
    {0xb4, kIli9488InversionControl, sizeof(kIli9488InversionControl)},
    {0xb6, kIli9488DisplayFunction, sizeof(kIli9488DisplayFunction)},
    {0xb7, kIli9488EntryMode, sizeof(kIli9488EntryMode)},
    {0xf7, kIli9488AdjustControl, sizeof(kIli9488AdjustControl)},
};
}

namespace hal {

bool SpiTftDisplay::transfer_done(esp_lcd_panel_io_handle_t,
                                  esp_lcd_panel_io_event_data_t*,
                                  void* context) {
    auto* self = static_cast<SpiTftDisplay*>(context);
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(self->transfer_complete_, &woken);
    return woken == pdTRUE;
}

esp_err_t SpiTftDisplay::begin() {
    if (!board::kStrictSharedSpiTransactions) {
        transfer_complete_ = xSemaphoreCreateBinary();
        if (!transfer_complete_) return ESP_ERR_NO_MEM;
    }

    const ledc_timer_config_t backlight_timer = {
        .speed_mode = kBacklightSpeedMode,
        .duty_resolution = kBacklightResolution,
        .timer_num = kBacklightTimer,
        .freq_hz = static_cast<uint32_t>(board::kBacklightPwmFrequency),
        .clk_cfg = LEDC_AUTO_CLK,
        .deconfigure = false,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&backlight_timer), kTag,
                        "backlight PWM timer");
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
                        "backlight PWM channel");
    backlight_pwm_ready_ = true;

    const spi_bus_config_t bus = {
        .mosi_io_num = board::kLcdMosi,
        .miso_io_num = board::kLcdMiso,
        .sclk_io_num = board::kLcdSck,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = static_cast<int>(
            board::kWidth * board::kDrawLines * kWireBytesPerPixel + 8),
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(
                            static_cast<spi_host_device_t>(board::kSpiHost),
                            &bus, SPI_DMA_CH_AUTO),
                        kTag, "SPI bus");

    if (board::kStrictSharedSpiTransactions) {
        ESP_RETURN_ON_ERROR(beginStrictSpiPanel(), kTag,
                            "strict SPI panel initialization");
        power_on_ = true;
        ESP_RETURN_ON_ERROR(applyBacklight(brightness_percent_), kTag,
                            "backlight enable");
        ESP_LOGI(kTag,
                 "%s %dx%d SPI=%dHz wire=%u-bit backlight=%dHz PWM, "
                 "atomic raw transactions",
                 kControllerName, width(), height(), board::kLcdClockHz,
                 static_cast<unsigned>(kControllerBitsPerPixel),
                 board::kBacklightPwmFrequency);
        return ESP_OK;
    }

    const esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = board::kLcdCs,
        .dc_gpio_num = board::kLcdDc,
        .spi_mode = 0,
        .pclk_hz = board::kLcdClockHz,
        .trans_queue_depth = board::kStrictSharedSpiTransactions ? 1 : 2,
        .on_color_trans_done = transfer_done,
        .user_ctx = this,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(
                            board::kSpiHost, &io_config, &io_),
                        kTag, "LCD SPI IO");

    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = board::kLcdReset,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = kControllerBitsPerPixel,
    };
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
    // ILI9488 SPI accepts RGB666 only. The component keeps LVGL at RGB565 and
    // owns a DMA-capable conversion buffer for exactly one draw stripe.
    constexpr size_t kConversionPixels =
        static_cast<size_t>(board::kWidth) * board::kDrawLines;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_ili9488(
                            io_, &panel_config, kConversionPixels, &panel_),
                        kTag, "ILI9488 driver");
#elif defined(FUSIONBEAT_DISPLAY_ILI9341)
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_ili9341(
                            io_, &panel_config, &panel_),
                        kTag, "ILI9341 driver");
#elif defined(FUSIONBEAT_DISPLAY_ST7789)
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7789(
                            io_, &panel_config, &panel_),
                        kTag, "ST7789 driver");
#else
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st7796(
                            io_, &panel_config, &panel_),
                        kTag, "ST7796 driver");
#endif
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel_), kTag, "LCD reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel_), kTag, "LCD init");
    inverted_ = displayInverted();
    ESP_RETURN_ON_ERROR(esp_lcd_panel_invert_color(panel_, inverted_),
                        kTag, "LCD inversion");
    const uint8_t madctl = rotation_180_
        ? static_cast<uint8_t>(board::kLcdMadctl ^ 0xc0U)
        : board::kLcdMadctl;
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_tx_param(io_, 0x36, &madctl, 1),
                        kTag, "LCD orientation");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_disp_on_off(panel_, true),
                        kTag, "LCD enable");
    power_on_ = true;
    ESP_RETURN_ON_ERROR(applyBacklight(brightness_percent_), kTag,
                        "backlight enable");
    ESP_LOGI(kTag, "%s %dx%d SPI=%dHz wire=%u-bit backlight=%dHz PWM",
             kControllerName, width(), height(), board::kLcdClockHz,
             static_cast<unsigned>(kControllerBitsPerPixel),
             board::kBacklightPwmFrequency);
    return ESP_OK;
}

esp_err_t SpiTftDisplay::flush(int x1, int y1, int x2_exclusive,
                               int y2_exclusive, const void* rgb565) {
    if (board::kStrictSharedSpiTransactions) {
        return rawDrawBitmap(x1, y1, x2_exclusive, y2_exclusive, rgb565);
    }
    ESP_RETURN_ON_ERROR(queueFlush(
                            x1, y1, x2_exclusive, y2_exclusive, rgb565),
                        kTag, "queue LCD transfer");
    return waitFlush();
}

esp_err_t SpiTftDisplay::queueFlush(int x1, int y1, int x2_exclusive,
                                    int y2_exclusive, const void* rgb565) {
    if (board::kStrictSharedSpiTransactions) {
        return rawDrawBitmap(x1, y1, x2_exclusive, y2_exclusive, rgb565);
    }
    // The SPI completion callback is ISR-only; it never calls LVGL.
    if (x1 < 0 || y1 < 0 || x2_exclusive > width() ||
        y2_exclusive > height()) {
        return ESP_ERR_INVALID_ARG;
    }
    while (xSemaphoreTake(transfer_complete_, 0) == pdTRUE) {}
    return esp_lcd_panel_draw_bitmap(
        panel_, x1, y1, x2_exclusive, y2_exclusive, rgb565);
}

esp_err_t SpiTftDisplay::waitFlush() {
    if (board::kStrictSharedSpiTransactions) return ESP_OK;
    return xSemaphoreTake(transfer_complete_, portMAX_DELAY) == pdTRUE
        ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t SpiTftDisplay::setPower(bool on) {
    if (!panel_ && !raw_spi_) return ESP_ERR_INVALID_STATE;
    if (power_on_ == on) return ESP_OK;
    if (!on) {
        ESP_RETURN_ON_ERROR(applyBacklight(0), kTag, "backlight off");
        const esp_err_t result = raw_spi_
            ? rawCommand(0x28)
            : esp_lcd_panel_disp_on_off(panel_, false);
        ESP_RETURN_ON_ERROR(result, kTag, "LCD standby");
    } else {
        const esp_err_t result = raw_spi_
            ? rawCommand(0x29)
            : esp_lcd_panel_disp_on_off(panel_, true);
        ESP_RETURN_ON_ERROR(result, kTag, "LCD wake");
        ESP_RETURN_ON_ERROR(applyBacklight(brightness_percent_), kTag,
                            "backlight wake");
    }
    power_on_ = on;
    ESP_LOGI(kTag, "display power %s", on ? "ON" : "STANDBY");
    return ESP_OK;
}

esp_err_t SpiTftDisplay::applyBacklight(uint8_t percent) {
    if (!backlight_pwm_ready_) return ESP_ERR_INVALID_STATE;
    const uint32_t active_duty =
        static_cast<uint32_t>(percent) * kBacklightMaximumDuty / 100U;
    const uint32_t duty = board::kBacklightActiveHigh
        ? active_duty : kBacklightMaximumDuty - active_duty;
    ESP_RETURN_ON_ERROR(
        ledc_set_duty(kBacklightSpeedMode, kBacklightChannel, duty),
        kTag, "backlight duty");
    return ledc_update_duty(kBacklightSpeedMode, kBacklightChannel);
}

esp_err_t SpiTftDisplay::setBrightness(uint8_t percent) {
    if (percent > 100) return ESP_ERR_INVALID_ARG;
    brightness_percent_ = percent;
    if (!power_on_) return ESP_OK;
    return applyBacklight(percent);
}

esp_err_t SpiTftDisplay::setRotation180(bool enabled) {
    if ((!panel_ || !io_) && !raw_spi_) return ESP_ERR_INVALID_STATE;
    if (rotation_180_ == enabled) return ESP_OK;
    // A half turn keeps the logical 480x320 geometry unchanged. Toggle the
    // controller row/column mirror bits while preserving the selected
    // board-specific BGR and landscape bits from myhardware.h.
    const uint8_t madctl = enabled
        ? static_cast<uint8_t>(board::kLcdMadctl ^ 0xc0U)
        : board::kLcdMadctl;
    const esp_err_t result = raw_spi_
        ? rawCommand(0x36, &madctl, 1)
        : esp_lcd_panel_io_tx_param(io_, 0x36, &madctl, 1);
    ESP_RETURN_ON_ERROR(result, kTag, "LCD rotation");
    rotation_180_ = enabled;
    ESP_LOGI(kTag, "display rotation=%u", enabled ? 180U : 0U);
    return ESP_OK;
}

esp_err_t SpiTftDisplay::setInverted(bool enabled) {
    if (!panel_ && !raw_spi_) return ESP_ERR_INVALID_STATE;
    if (inverted_ == enabled) return ESP_OK;
    const esp_err_t result = raw_spi_
        ? rawCommand(enabled ? 0x21 : 0x20)
        : esp_lcd_panel_invert_color(panel_, enabled);
    ESP_RETURN_ON_ERROR(result, kTag, "LCD inversion");
    inverted_ = enabled;
    ESP_LOGI(kTag, "display inversion %s", enabled ? "ON" : "OFF");
    return ESP_OK;
}

int SpiTftDisplay::width() const { return board::kWidth; }
int SpiTftDisplay::height() const { return board::kHeight; }

esp_err_t SpiTftDisplay::beginStrictSpiPanel() {
#if !defined(FUSIONBEAT_DISPLAY_ST7796) && \
    !defined(FUSIONBEAT_DISPLAY_ILI9341) && \
    !defined(FUSIONBEAT_DISPLAY_ST7789) && \
    !defined(FUSIONBEAT_DISPLAY_ILI9488)
    return ESP_ERR_NOT_SUPPORTED;
#else
    gpio_config_t output{};
    output.pin_bit_mask = (1ULL << board::kLcdDc) |
                          (1ULL << board::kLcdCs);
    if constexpr (board::kLcdReset >= 0) {
        output.pin_bit_mask |= 1ULL << board::kLcdReset;
    }
    output.mode = GPIO_MODE_OUTPUT;
    output.pull_up_en = GPIO_PULLUP_DISABLE;
    output.pull_down_en = GPIO_PULLDOWN_DISABLE;
    output.intr_type = GPIO_INTR_DISABLE;
    ESP_RETURN_ON_ERROR(gpio_config(&output), kTag, "LCD control GPIOs");
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdDc), 1);
    // Combined LCD/XPT2046/SD boards are sensitive to the LCD CS line remaining
    // asserted while another device owns the shared bus. Use software CS in
    // the strict profile so every command/frame has an explicit deselect edge.
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);

    const spi_device_interface_config_t device_config = {
        .command_bits = 0,
        .address_bits = 0,
        .dummy_bits = 0,
        .mode = 0,
        .clock_source = SPI_CLK_SRC_DEFAULT,
        .duty_cycle_pos = 128,
        .cs_ena_pretrans = 0,
        .cs_ena_posttrans = 0,
        .clock_speed_hz = board::kLcdClockHz,
        .input_delay_ns = 0,
        .spics_io_num = -1,
        .flags = 0,
        .queue_size = 1,
        .pre_cb = nullptr,
        .post_cb = nullptr,
    };
    ESP_RETURN_ON_ERROR(
        spi_bus_add_device(static_cast<spi_host_device_t>(board::kSpiHost),
                           &device_config, &raw_spi_),
        kTag, "attach strict SPI panel");

#if defined(FUSIONBEAT_DISPLAY_ILI9488)
    raw_color_buffer_size_ = static_cast<size_t>(board::kWidth) *
                             board::kDrawLines * kWireBytesPerPixel;
    raw_color_buffer_ = static_cast<uint8_t*>(heap_caps_malloc(
        raw_color_buffer_size_, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    if (!raw_color_buffer_) {
        ESP_LOGE(kTag, "cannot allocate %u-byte ILI9488 RGB666 buffer",
                 static_cast<unsigned>(raw_color_buffer_size_));
        return ESP_ERR_NO_MEM;
    }
#endif

    if (board::kLcdReset >= 0) {
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdReset), 0);
        vTaskDelay(pdMS_TO_TICKS(10));
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdReset), 1);
        vTaskDelay(pdMS_TO_TICKS(120));
    } else {
        ESP_RETURN_ON_ERROR(rawCommand(0x01), kTag, "LCD software reset");
        vTaskDelay(pdMS_TO_TICKS(120));
    }

    const uint8_t madctl = board::kLcdMadctl;
    const uint8_t color_mode =
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
        0x66;
#else
        0x55;
#endif

#if defined(FUSIONBEAT_DISPLAY_ILI9488)
    for (const RawInitCommand& entry : kIli9488InitializationBeforeFormat) {
        ESP_RETURN_ON_ERROR(
            rawCommand(entry.command, entry.parameters, entry.parameter_size),
            kTag, "ILI9488 vendor initialization");
    }
    ESP_RETURN_ON_ERROR(rawCommand(0x36, &madctl, 1), kTag, "LCD orientation");
    ESP_RETURN_ON_ERROR(rawCommand(0x3a, &color_mode, 1), kTag, "LCD color mode");
    for (const RawInitCommand& entry : kIli9488InitializationAfterFormat) {
        ESP_RETURN_ON_ERROR(
            rawCommand(entry.command, entry.parameters, entry.parameter_size),
            kTag, "ILI9488 vendor initialization");
    }
    ESP_RETURN_ON_ERROR(rawCommand(0x11), kTag, "LCD sleep out");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(rawCommand(0x38), kTag, "LCD idle mode off");
#else
    ESP_RETURN_ON_ERROR(rawCommand(0x11), kTag, "LCD sleep out");
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_RETURN_ON_ERROR(rawCommand(0x36, &madctl, 1), kTag, "LCD orientation");
    ESP_RETURN_ON_ERROR(rawCommand(0x3a, &color_mode, 1), kTag, "LCD color mode");
#if defined(FUSIONBEAT_DISPLAY_ILI9341)
    constexpr const auto& initialization = kIli9341Initialization;
#elif defined(FUSIONBEAT_DISPLAY_ST7789)
    constexpr const auto& initialization = kSt7789Initialization;
#else
    constexpr const auto& initialization = kSt7796Initialization;
#endif
    for (const RawInitCommand& entry : initialization) {
        ESP_RETURN_ON_ERROR(
            rawCommand(entry.command, entry.parameters, entry.parameter_size),
            kTag, "LCD vendor initialization");
    }
#endif
    inverted_ = displayInverted();
    ESP_RETURN_ON_ERROR(rawCommand(inverted_ ? 0x21 : 0x20), kTag,
                        "LCD inversion");
    ESP_RETURN_ON_ERROR(rawCommand(0x29), kTag, "LCD enable");
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
    vTaskDelay(pdMS_TO_TICKS(100));
#endif
    return ESP_OK;
#endif
}

esp_err_t SpiTftDisplay::rawTransmitLocked(bool data, const void* bytes,
                                           size_t size,
                                           bool keep_chip_select) {
    if (!raw_spi_ || !bytes || size == 0) return ESP_ERR_INVALID_ARG;
    ESP_RETURN_ON_ERROR(
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdDc), data ? 1 : 0),
        kTag, "LCD data/command select");
    spi_transaction_t transaction{};
    transaction.length = size * 8U;
    transaction.tx_buffer = bytes;
    // CS is controlled explicitly by rawCommand()/rawDrawBitmap(). Keeping it
    // out of the SPI peripheral also guarantees that an error cannot leave the
    // panel selected while SDSPI starts its next protocol sequence.
    (void)keep_chip_select;
    return spi_device_polling_transmit(raw_spi_, &transaction);
}

esp_err_t SpiTftDisplay::rawCommandLocked(uint8_t command,
                                          const void* parameters,
                                          size_t parameter_size) {
    ESP_RETURN_ON_ERROR(
        rawTransmitLocked(false, &command, 1, parameter_size != 0),
        kTag, "LCD command");
    if (parameter_size != 0) {
        ESP_RETURN_ON_ERROR(
            rawTransmitLocked(true, parameters, parameter_size),
            kTag, "LCD parameters");
    }
    return ESP_OK;
}

esp_err_t SpiTftDisplay::rawCommand(uint8_t command, const void* parameters,
                                    size_t parameter_size) {
    if (!raw_spi_) return ESP_ERR_INVALID_STATE;
    SharedSpiLock protocol_lock;
    if (!protocol_lock.locked()) return ESP_ERR_TIMEOUT;
    ESP_RETURN_ON_ERROR(spi_device_acquire_bus(raw_spi_, portMAX_DELAY), kTag,
                        "acquire LCD bus");
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 0);
    const esp_err_t result = rawCommandLocked(command, parameters, parameter_size);
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);
    spi_device_release_bus(raw_spi_);
    return result;
}

esp_err_t SpiTftDisplay::rawDrawBitmap(int x1, int y1, int x2_exclusive,
                                       int y2_exclusive,
                                       const void* rgb565) {
    if (!raw_spi_) return ESP_ERR_INVALID_STATE;
    if (!rgb565 || x1 < 0 || y1 < 0 || x1 >= x2_exclusive ||
        y1 >= y2_exclusive || x2_exclusive > width() ||
        y2_exclusive > height()) {
        return ESP_ERR_INVALID_ARG;
    }
    SharedSpiLock protocol_lock;
    if (!protocol_lock.locked()) return ESP_ERR_TIMEOUT;
    const uint8_t columns[] = {
        static_cast<uint8_t>(x1 >> 8), static_cast<uint8_t>(x1),
        static_cast<uint8_t>((x2_exclusive - 1) >> 8),
        static_cast<uint8_t>(x2_exclusive - 1),
    };
    const uint8_t rows[] = {
        static_cast<uint8_t>(y1 >> 8), static_cast<uint8_t>(y1),
        static_cast<uint8_t>((y2_exclusive - 1) >> 8),
        static_cast<uint8_t>(y2_exclusive - 1),
    };
    const size_t pixel_count = static_cast<size_t>(x2_exclusive - x1) *
                               (y2_exclusive - y1);
    const void* color_data = rgb565;
    size_t color_bytes = pixel_count * 2U;
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
    color_bytes = pixel_count * 3U;
    if (!raw_color_buffer_ || color_bytes > raw_color_buffer_size_) {
        ESP_LOGE(kTag, "ILI9488 stripe exceeds RGB666 conversion buffer");
        return ESP_ERR_INVALID_SIZE;
    }
    const auto* source = static_cast<const uint16_t*>(rgb565);
    for (size_t source_index = 0, target_index = 0;
         source_index < pixel_count; ++source_index) {
        const uint16_t value = source[source_index];
        raw_color_buffer_[target_index++] = static_cast<uint8_t>(
            ((value & 0xf800U) >> 8U) | ((value & 0x8000U) >> 13U));
        raw_color_buffer_[target_index++] =
            static_cast<uint8_t>((value & 0x07e0U) >> 3U);
        raw_color_buffer_[target_index++] = static_cast<uint8_t>(
            ((value & 0x001fU) << 3U) | ((value & 0x0010U) >> 2U));
    }
    color_data = raw_color_buffer_;
#endif

    ESP_RETURN_ON_ERROR(spi_device_acquire_bus(raw_spi_, portMAX_DELAY), kTag,
                        "acquire atomic LCD frame bus");
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 0);
    esp_err_t result = rawCommandLocked(0x2a, columns, sizeof(columns));
    if (result == ESP_OK) {
        result = rawCommandLocked(0x2b, rows, sizeof(rows));
    }
    const uint8_t memory_write = 0x2c;
    if (result == ESP_OK) {
        result = rawTransmitLocked(false, &memory_write, 1, true);
    }
    if (result == ESP_OK) {
        result = rawTransmitLocked(true, color_data, color_bytes);
    }
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);
    spi_device_release_bus(raw_spi_);
    return result;
}

} // namespace hal

#endif // !FUSIONBEAT_DISPLAY_NV3041A
