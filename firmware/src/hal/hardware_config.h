#pragma once

#include <cstdint>

#include "myhardware.h"

// Normalize the editable preprocessor profile into simple feature flags.
#if defined(FUSIONBEAT_DISPLAY_ST7796) || defined(FUSIONBEAT_DISPLAY_ILI9341) || \
    defined(FUSIONBEAT_DISPLAY_ST7789) || defined(FUSIONBEAT_DISPLAY_ILI9488) || \
    defined(FUSIONBEAT_DISPLAY_SSD1322) || \
    (defined(FUSIONBEAT_DISPLAY_NV3041A) || defined(FUSIONBEAT_DISPLAY_AXS15231B))
#define FUSIONBEAT_HAS_DISPLAY 1
#else
#define FUSIONBEAT_HAS_DISPLAY 0
#endif

#if defined(FUSIONBEAT_TOUCH_FT6X36) || defined(FUSIONBEAT_TOUCH_XPT2046) || \
    defined(FUSIONBEAT_TOUCH_AXS15231B) || defined(FUSIONBEAT_TOUCH_GT911)
#define FUSIONBEAT_HAS_TOUCH 1
#else
#define FUSIONBEAT_HAS_TOUCH 0
#endif

#if (defined(FUSIONBEAT_TOUCH_FT6X36) + \
     defined(FUSIONBEAT_TOUCH_XPT2046) + \
     defined(FUSIONBEAT_TOUCH_AXS15231B) + defined(FUSIONBEAT_TOUCH_GT911)) > 1
#error "Select exactly one touch controller in myhardware.h"
#endif

#if defined(FUSIONBEAT_TOUCH_FT6X36) || defined(FUSIONBEAT_TOUCH_GT911) || defined(FUSIONBEAT_TOUCH_AXS15231B)
#define FUSIONBEAT_HAS_I2C_TOUCH 1
#else
#define FUSIONBEAT_HAS_I2C_TOUCH 0
#endif

#if (defined(FUSIONBEAT_DISPLAY_NV3041A) || defined(FUSIONBEAT_DISPLAY_AXS15231B)) && \
    (!defined(FUSIONBEAT_LCD_WIDTH) || !defined(FUSIONBEAT_LCD_HEIGHT) || \
     !defined(FUSIONBEAT_LCD_SPI_HOST) || !defined(FUSIONBEAT_LCD_SCK_GPIO) || \
     !defined(FUSIONBEAT_LCD_DATA0_GPIO) || \
     !defined(FUSIONBEAT_LCD_DATA1_GPIO) || \
     !defined(FUSIONBEAT_LCD_DATA2_GPIO) || \
     !defined(FUSIONBEAT_LCD_DATA3_GPIO) || \
     !defined(FUSIONBEAT_LCD_CS_GPIO) || !defined(FUSIONBEAT_LCD_RESET_GPIO) || \
     !defined(FUSIONBEAT_LCD_BACKLIGHT_GPIO) || \
     !defined(FUSIONBEAT_LCD_BACKLIGHT_ACTIVE_HIGH) || \
     !defined(FUSIONBEAT_LCD_BACKLIGHT_PWM_FREQUENCY) || \
     !defined(FUSIONBEAT_LCD_SPI_CLOCK_HZ) || \
     !defined(FUSIONBEAT_LCD_DRAW_LINES) || \
     !defined(FUSIONBEAT_LCD_INVERT_COLORS) || \
     !defined(FUSIONBEAT_LCD_MADCTL) || \
     !defined(FUSIONBEAT_LCD_THEME_POLARITY_INVERTED))
#error "The selected QSPI display profile is incomplete in myhardware.h"
#endif

#if defined(FUSIONBEAT_ENCODER_EC11) && defined(FUSIONBEAT_ENCODER_MCP23017)
#error "Select one rotary encoder input backend"
#endif
#if defined(FUSIONBEAT_ENCODER_MCP23017) && !defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
#error "The expander encoder requires the MCP23017"
#endif

#if defined(FUSIONBEAT_ENCODER2_EC11) && defined(FUSIONBEAT_ENCODER2_MCP23017)
#error "Select one backend for encoder 2"
#endif
#if defined(FUSIONBEAT_ENCODER2_MCP23017) && !defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
#error "Encoder 2 requires the MCP23017"
#endif
#if defined(FUSIONBEAT_ENCODER_EC11) || defined(FUSIONBEAT_ENCODER_MCP23017)
#define FUSIONBEAT_HAS_PRIMARY_ENCODER 1
#else
#define FUSIONBEAT_HAS_PRIMARY_ENCODER 0
#endif
#if FUSIONBEAT_HAS_PRIMARY_ENCODER || defined(FUSIONBEAT_ENCODER2_EC11) || defined(FUSIONBEAT_ENCODER2_MCP23017)
#define FUSIONBEAT_HAS_ENCODER 1
#else
#define FUSIONBEAT_HAS_ENCODER 0
#endif

#if defined(FUSIONBEAT_BTN_PLAY) || defined(FUSIONBEAT_BTN_PREV) || defined(FUSIONBEAT_BTN_NEXT) || defined(FUSIONBEAT_BTN_MODE) || defined(FUSIONBEAT_BTN_RGB) || defined(FUSIONBEAT_BTN_SET) || defined(FUSIONBEAT_BTN_WTHR) || defined(FUSIONBEAT_BTN_PLIST)
#define FUSIONBEAT_HAS_PANEL_BUTTONS 1
#else
#define FUSIONBEAT_HAS_PANEL_BUTTONS 0
#endif

#if FUSIONBEAT_HAS_PANEL_BUTTONS || defined(FUSIONBEAT_ENCODER2_EC11) || defined(FUSIONBEAT_ENCODER2_MCP23017)
#define FUSIONBEAT_HAS_EXTRA_CONTROLS 1
#else
#define FUSIONBEAT_HAS_EXTRA_CONTROLS 0
#endif

#if defined(FUSIONBEAT_RTC_DS3231)
#define FUSIONBEAT_HAS_RTC 1
#else
#define FUSIONBEAT_HAS_RTC 0
#endif

#if defined(FUSIONBEAT_IR_RMT)
#define FUSIONBEAT_HAS_IR 1
#else
#define FUSIONBEAT_HAS_IR 0
#endif

#if defined(FUSIONBEAT_AUDIO_PCM5102A) || defined(FUSIONBEAT_AUDIO_ES8311)
#define FUSIONBEAT_HAS_AUDIO_OUTPUT 1
#else
#define FUSIONBEAT_HAS_AUDIO_OUTPUT 0
#endif

#if FUSIONBEAT_HAS_I2C_TOUCH || FUSIONBEAT_HAS_RTC || \
    defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017) || \
    defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554) || \
    defined(FUSIONBEAT_PMU_AXP2101) || \
    defined(FUSIONBEAT_AUDIO_ES8311)
#define FUSIONBEAT_HAS_I2C 1
#else
#define FUSIONBEAT_HAS_I2C 0
#endif

#if defined(FUSIONBEAT_BLUETOOTH_FSC_BT1058)
#define FUSIONBEAT_HAS_BLUETOOTH 1
#else
#define FUSIONBEAT_HAS_BLUETOOTH 0
#endif

#if defined(FUSIONBEAT_SD_SPI) && defined(FUSIONBEAT_SD_SDMMC)
#error "Select either FUSIONBEAT_SD_SPI or FUSIONBEAT_SD_SDMMC, not both"
#endif

#if (defined(FUSIONBEAT_SD_SPI) || defined(FUSIONBEAT_SD_SDMMC)) && !defined(FUSIONBEAT_SD_DISABLED)
#define FUSIONBEAT_HAS_SD 1
#else
#define FUSIONBEAT_HAS_SD 0
#endif

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO) && defined(FUSIONBEAT_BATTERY_AXP2101)
#error "Select either FUSIONBEAT_BATTERY_ADC_GPIO or FUSIONBEAT_BATTERY_AXP2101, not both"
#endif
#if defined(FUSIONBEAT_BATTERY_AXP2101) && !defined(FUSIONBEAT_PMU_AXP2101)
#error "FUSIONBEAT_BATTERY_AXP2101 requires FUSIONBEAT_PMU_AXP2101"
#endif

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO)
#define FUSIONBEAT_HAS_BATTERY_ADC 1
#else
#define FUSIONBEAT_HAS_BATTERY_ADC 0
#endif

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO) || defined(FUSIONBEAT_BATTERY_AXP2101)
#define FUSIONBEAT_HAS_BATTERY 1
#else
#define FUSIONBEAT_HAS_BATTERY 0
#endif

#if defined(FUSIONBEAT_LED_STRIP_GPIO)
#define FUSIONBEAT_HAS_LED_STRIP 1
#else
#define FUSIONBEAT_HAS_LED_STRIP 0
#endif

#if defined(FUSIONBEAT_POWER_BUTTON_GPIO) && defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554)
#error "Select either direct GPIO or TCA9554 expander power button, not both"
#endif
#if defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554) && !defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554)
#error "Expander power button requires FUSIONBEAT_GPIO_EXPANDER_TCA9554"
#endif

#if defined(FUSIONBEAT_POWER_BUTTON_GPIO) || defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554)
#define FUSIONBEAT_HAS_POWER_BUTTON 1
#else
#define FUSIONBEAT_HAS_POWER_BUTTON 0
#endif

#if defined(FUSIONBEAT_AMPLIFIER_POWER_GPIO) || \
    defined(FUSIONBEAT_AMPLIFIER_POWER_EXPANDER_TCA9554)
#define FUSIONBEAT_HAS_AMPLIFIER_POWER 1
#else
#define FUSIONBEAT_HAS_AMPLIFIER_POWER 0
#endif

#if defined(FUSIONBEAT_POWER_BUTTON_GPIO) || defined(FUSIONBEAT_WAKE_BUTTON_GPIO) || defined(FUSIONBEAT_ENCODER_EC11) || defined(FUSIONBEAT_ENCODER2_EC11) || FUSIONBEAT_HAS_IR
#define FUSIONBEAT_HAS_DEEP_SLEEP_WAKE 1
#else
#define FUSIONBEAT_HAS_DEEP_SLEEP_WAKE 0
#endif

#if !FUSIONBEAT_HAS_DISPLAY
#error "Select a supported display driver in myhardware.h"
#endif

#if (defined(FUSIONBEAT_DISPLAY_ST7796) || \
     defined(FUSIONBEAT_DISPLAY_ILI9341) || \
     defined(FUSIONBEAT_DISPLAY_ST7789) || \
     defined(FUSIONBEAT_DISPLAY_ILI9488) || \
     defined(FUSIONBEAT_DISPLAY_SSD1322)) && \
    (!defined(FUSIONBEAT_LCD_WIDTH) || !defined(FUSIONBEAT_LCD_HEIGHT) || \
     !defined(FUSIONBEAT_LCD_SPI_HOST) || !defined(FUSIONBEAT_LCD_SCK_GPIO) || \
     !defined(FUSIONBEAT_LCD_MOSI_GPIO) || !defined(FUSIONBEAT_LCD_MISO_GPIO) || \
     !defined(FUSIONBEAT_LCD_CS_GPIO) || !defined(FUSIONBEAT_LCD_DC_GPIO) || \
     !defined(FUSIONBEAT_LCD_RESET_GPIO) || \
     !defined(FUSIONBEAT_LCD_BACKLIGHT_GPIO) || \
     !defined(FUSIONBEAT_LCD_BACKLIGHT_ACTIVE_HIGH) || \
     !defined(FUSIONBEAT_LCD_BACKLIGHT_PWM_FREQUENCY) || \
     !defined(FUSIONBEAT_LCD_SPI_CLOCK_HZ) || !defined(FUSIONBEAT_LCD_DRAW_LINES) || \
     !defined(FUSIONBEAT_LCD_INVERT_COLORS) || !defined(FUSIONBEAT_LCD_MADCTL) || \
     !defined(FUSIONBEAT_LCD_THEME_POLARITY_INVERTED))
#error "The selected SPI TFT display profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_I2C && \
    (!defined(FUSIONBEAT_I2C_PORT) || !defined(FUSIONBEAT_I2C_SDA_GPIO) || \
     !defined(FUSIONBEAT_I2C_SCL_GPIO) || \
     !defined(FUSIONBEAT_I2C_INTERNAL_PULLUPS))
#error "An enabled I2C peripheral requires the I2C bus pins in myhardware.h"
#endif

#if defined(FUSIONBEAT_TOUCH_FT6X36) && \
    (!defined(FUSIONBEAT_TOUCH_RESET_GPIO) || \
     !defined(FUSIONBEAT_TOUCH_INTERRUPT_GPIO) || \
     !defined(FUSIONBEAT_TOUCH_I2C_ADDRESS) || \
     !defined(FUSIONBEAT_TOUCH_I2C_CLOCK_HZ) || \
     !defined(FUSIONBEAT_TOUCH_SWAP_XY) || !defined(FUSIONBEAT_TOUCH_INVERT_X) || \
     !defined(FUSIONBEAT_TOUCH_INVERT_Y))
#error "The selected touch profile is incomplete in myhardware.h"
#endif

#if (defined(FUSIONBEAT_TOUCH_GT911) || defined(FUSIONBEAT_TOUCH_AXS15231B)) && \
    (!defined(FUSIONBEAT_TOUCH_RESET_GPIO) || \
     !defined(FUSIONBEAT_TOUCH_INTERRUPT_GPIO) || \
     !defined(FUSIONBEAT_TOUCH_I2C_ADDRESS) || \
     !defined(FUSIONBEAT_TOUCH_I2C_CLOCK_HZ) || \
     !defined(FUSIONBEAT_TOUCH_SWAP_XY) || \
     !defined(FUSIONBEAT_TOUCH_INVERT_X) || \
     !defined(FUSIONBEAT_TOUCH_INVERT_Y))
#error "The selected I2C touch profile is incomplete in myhardware.h"
#endif

#if defined(FUSIONBEAT_TOUCH_XPT2046) && \
    (!defined(FUSIONBEAT_TOUCH_SHARE_LCD_SPI) || \
     !defined(FUSIONBEAT_TOUCH_CS_GPIO) || \
     !defined(FUSIONBEAT_TOUCH_SPI_CLOCK_HZ) || \
     !defined(FUSIONBEAT_TOUCH_PRESSURE_THRESHOLD) || \
     !defined(FUSIONBEAT_TOUCH_RAW_X_MIN) || \
     !defined(FUSIONBEAT_TOUCH_RAW_X_MAX) || \
     !defined(FUSIONBEAT_TOUCH_RAW_Y_MIN) || \
     !defined(FUSIONBEAT_TOUCH_RAW_Y_MAX) || \
     !defined(FUSIONBEAT_TOUCH_SWAP_XY) || \
     !defined(FUSIONBEAT_TOUCH_INVERT_X) || \
     !defined(FUSIONBEAT_TOUCH_INVERT_Y))
#error "The selected XPT2046 touch profile is incomplete in myhardware.h"
#endif

#if defined(FUSIONBEAT_ENCODER_EC11) && \
    (!defined(FUSIONBEAT_ENCODER_A_GPIO) || !defined(FUSIONBEAT_ENCODER_B_GPIO) || \
     !defined(FUSIONBEAT_ENCODER_BUTTON_GPIO))
#error "The direct encoder requires A, B and button GPIOs"
#endif
#if FUSIONBEAT_HAS_PRIMARY_ENCODER && \
    (!defined(FUSIONBEAT_ENCODER_STEPS_PER_DETENT) || \
     !defined(FUSIONBEAT_ENCODER_DIRECTION) || \
     !defined(FUSIONBEAT_ENCODER_LONG_PRESS_MS))
#error "The selected encoder profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_RTC && \
    (!defined(FUSIONBEAT_RTC_I2C_ADDRESS) || !defined(FUSIONBEAT_RTC_I2C_CLOCK_HZ))
#error "The selected RTC profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_IR && \
    (!defined(FUSIONBEAT_IR_GPIO) || !defined(FUSIONBEAT_IR_ACTIVE_LOW) || \
     !defined(FUSIONBEAT_IR_RMT_RESOLUTION_HZ))
#error "The selected infrared receiver profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_AUDIO_OUTPUT && \
    (!defined(FUSIONBEAT_AUDIO_DATA_GPIO) || !defined(FUSIONBEAT_AUDIO_BCLK_GPIO) || \
     !defined(FUSIONBEAT_AUDIO_LRCK_GPIO))
#error "The selected audio output profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_POWER_BUTTON && \
    (!defined(FUSIONBEAT_POWER_BUTTON_ACTIVE_LOW) || \
     !defined(FUSIONBEAT_POWER_BUTTON_DEBOUNCE_MS))
#error "The enabled power button profile is incomplete in myhardware.h"
#endif

#if defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554) && \
    !defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_PIN)
#error "The TCA9554 power button profile requires FUSIONBEAT_POWER_BUTTON_EXPANDER_PIN"
#endif

#if defined(FUSIONBEAT_WAKE_BUTTON_GPIO) && !defined(FUSIONBEAT_WAKE_BUTTON_ACTIVE_LOW)
#error "The enabled wake button profile requires FUSIONBEAT_WAKE_BUTTON_ACTIVE_LOW"
#endif

#if defined(FUSIONBEAT_PMU_AXP2101) && \
    (!defined(FUSIONBEAT_AXP2101_I2C_ADDRESS) || !defined(FUSIONBEAT_AXP2101_I2C_CLOCK_HZ))
#error "The selected AXP2101 PMU profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_AMPLIFIER_POWER && \
    (!defined(FUSIONBEAT_AMPLIFIER_POWER_ACTIVE_HIGH) || \
     !defined(FUSIONBEAT_AMPLIFIER_POWER_STARTUP_MS) || \
     !defined(FUSIONBEAT_AMPLIFIER_POWER_HOLD_MS))
#error "The enabled amplifier power profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_BLUETOOTH && \
    (!defined(FUSIONBEAT_BT_UART_PORT) || \
     !defined(FUSIONBEAT_BT_UART_TX_GPIO) || \
     !defined(FUSIONBEAT_BT_UART_RX_GPIO) || \
     !defined(FUSIONBEAT_BT_UART_BAUD) || \
     !defined(FUSIONBEAT_BT_I2S_PORT) || \
     !defined(FUSIONBEAT_BT_I2S_BCLK_GPIO) || \
     !defined(FUSIONBEAT_BT_I2S_LRCK_GPIO) || \
     !defined(FUSIONBEAT_BT_I2S_RX_DATA_GPIO) || \
     !defined(FUSIONBEAT_BT_I2S_TX_DATA_GPIO) || \
     !defined(FUSIONBEAT_BT_I2S_SAMPLE_RATE) || \
     !defined(FUSIONBEAT_BT_I2S_BITS) || \
     !defined(FUSIONBEAT_BT_I2S_SAMPLE_SHIFT))
#error "The selected Bluetooth profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_SD && defined(FUSIONBEAT_SD_SPI) && \
    (!defined(FUSIONBEAT_SD_SHARE_LCD_SPI) || \
     !defined(FUSIONBEAT_SD_SPI_HOST) || !defined(FUSIONBEAT_SD_SCK_GPIO) || \
     !defined(FUSIONBEAT_SD_MOSI_GPIO) || !defined(FUSIONBEAT_SD_MISO_GPIO) || \
     !defined(FUSIONBEAT_SD_CS_GPIO) || !defined(FUSIONBEAT_SD_SPI_CLOCK_HZ) || \
     !defined(FUSIONBEAT_SD_SCAN_MAX_DEPTH))
#error "The selected SD SPI profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_SD && defined(FUSIONBEAT_SD_SDMMC) && \
    (!defined(FUSIONBEAT_SD_CLK_GPIO) || !defined(FUSIONBEAT_SD_CMD_GPIO) || \
     !defined(FUSIONBEAT_SD_D0_GPIO) || !defined(FUSIONBEAT_SD_SCAN_MAX_DEPTH))
#error "The selected SDMMC profile is incomplete in myhardware.h"
#endif

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO) && \
    (!defined(FUSIONBEAT_BATTERY_DIVIDER_TOP_OHM) || \
     !defined(FUSIONBEAT_BATTERY_DIVIDER_BOTTOM_OHM) || \
     !defined(FUSIONBEAT_BATTERY_ADC_ATTENUATION) || \
     !defined(FUSIONBEAT_BATTERY_VOLTAGE_OFFSET_MV))
#error "The enabled battery ADC profile is incomplete in myhardware.h"
#endif

#if FUSIONBEAT_HAS_LED_STRIP && \
    (!defined(FUSIONBEAT_LED_STRIP_DEFAULT_COUNT) || \
     !defined(FUSIONBEAT_LED_STRIP_MAX_COUNT) || \
     !defined(FUSIONBEAT_LED_STRIP_GRB_ORDER) || \
     !defined(FUSIONBEAT_LED_STRIP_DEFAULT_ENABLED) || \
     !defined(FUSIONBEAT_LED_STRIP_DEFAULT_BRIGHTNESS))
#error "The enabled LED strip profile is incomplete in myhardware.h"
#endif

namespace board {

inline constexpr bool kHasDisplay = FUSIONBEAT_HAS_DISPLAY != 0;
inline constexpr bool kHasTouch = FUSIONBEAT_HAS_TOUCH != 0;
inline constexpr bool kHasEncoder = FUSIONBEAT_HAS_ENCODER != 0;
inline constexpr bool kHasRtc = FUSIONBEAT_HAS_RTC != 0;
inline constexpr bool kHasIr = FUSIONBEAT_HAS_IR != 0;
inline constexpr bool kHasI2c = FUSIONBEAT_HAS_I2C != 0;
inline constexpr bool kHasAudioOutput = FUSIONBEAT_HAS_AUDIO_OUTPUT != 0;
inline constexpr bool kHasBluetooth = FUSIONBEAT_HAS_BLUETOOTH != 0;
inline constexpr bool kHasSd = FUSIONBEAT_HAS_SD != 0;
inline constexpr bool kHasBattery = FUSIONBEAT_HAS_BATTERY != 0;
inline constexpr bool kHasLedStrip = FUSIONBEAT_HAS_LED_STRIP != 0;
inline constexpr bool kHasPowerButton = FUSIONBEAT_HAS_POWER_BUTTON != 0;
inline constexpr bool kHasAmplifierPower =
    FUSIONBEAT_HAS_AMPLIFIER_POWER != 0;
inline constexpr bool kHasDeepSleepWake =
    FUSIONBEAT_HAS_DEEP_SLEEP_WAKE != 0;
#if FUSIONBEAT_HAS_POWER_BUTTON
#if defined(FUSIONBEAT_POWER_BUTTON_GPIO)
inline constexpr int kPowerButtonGpio = FUSIONBEAT_POWER_BUTTON_GPIO;
static_assert(kPowerButtonGpio >= 0 && kPowerButtonGpio < 64);
#else
inline constexpr int kPowerButtonGpio = -1;
#endif
#if defined(FUSIONBEAT_POWER_BUTTON_EXPANDER_TCA9554)
inline constexpr int kPowerButtonExpanderPin = FUSIONBEAT_POWER_BUTTON_EXPANDER_PIN;
static_assert(kPowerButtonExpanderPin >= 0 && kPowerButtonExpanderPin <= 7);
#endif
inline constexpr bool kPowerButtonActiveLow =
    FUSIONBEAT_POWER_BUTTON_ACTIVE_LOW != 0;
inline constexpr uint32_t kPowerButtonDebounceMs =
    FUSIONBEAT_POWER_BUTTON_DEBOUNCE_MS;
static_assert(kPowerButtonDebounceMs >= 5 && kPowerButtonDebounceMs <= 250);
#endif
#if defined(FUSIONBEAT_WAKE_BUTTON_GPIO)
inline constexpr int kWakeButtonGpio = FUSIONBEAT_WAKE_BUTTON_GPIO;
inline constexpr bool kWakeButtonActiveLow =
    FUSIONBEAT_WAKE_BUTTON_ACTIVE_LOW != 0;
static_assert(kWakeButtonGpio >= 0 && kWakeButtonGpio < 64);
#endif
#if FUSIONBEAT_HAS_LED_STRIP
inline constexpr int kLedStripGpio = FUSIONBEAT_LED_STRIP_GPIO;
inline constexpr uint16_t kLedStripDefaultCount =
    FUSIONBEAT_LED_STRIP_DEFAULT_COUNT;
inline constexpr uint16_t kLedStripMaxCount = FUSIONBEAT_LED_STRIP_MAX_COUNT;
inline constexpr bool kLedStripGrbOrder = FUSIONBEAT_LED_STRIP_GRB_ORDER != 0;
inline constexpr bool kLedStripDefaultEnabled =
    FUSIONBEAT_LED_STRIP_DEFAULT_ENABLED != 0;
inline constexpr uint8_t kLedStripDefaultBrightness =
    FUSIONBEAT_LED_STRIP_DEFAULT_BRIGHTNESS;
static_assert(kLedStripGpio >= 0 && kLedStripDefaultCount >= 1);
static_assert(kLedStripDefaultCount <= kLedStripMaxCount);
static_assert(kLedStripDefaultBrightness <= 100);
#endif

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO)
inline constexpr int kBatteryAdcGpio = FUSIONBEAT_BATTERY_ADC_GPIO;
inline constexpr uint32_t kBatteryDividerTopOhm =
    FUSIONBEAT_BATTERY_DIVIDER_TOP_OHM;
inline constexpr uint32_t kBatteryDividerBottomOhm =
    FUSIONBEAT_BATTERY_DIVIDER_BOTTOM_OHM;
inline constexpr int32_t kBatteryVoltageOffsetMv =
    FUSIONBEAT_BATTERY_VOLTAGE_OFFSET_MV;
static_assert(kBatteryAdcGpio >= 0);
static_assert(kBatteryDividerBottomOhm > 0);
#endif

#if defined(FUSIONBEAT_DISPLAY_ST7796) || defined(FUSIONBEAT_DISPLAY_ILI9341) || \
    defined(FUSIONBEAT_DISPLAY_ST7789) || defined(FUSIONBEAT_DISPLAY_ILI9488) || \
   defined(FUSIONBEAT_DISPLAY_SSD1322) || \
 (defined(FUSIONBEAT_DISPLAY_NV3041A) || defined(FUSIONBEAT_DISPLAY_AXS15231B))
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
inline constexpr const char* kDisplayControllerName = "ili9488";
#elif defined(FUSIONBEAT_DISPLAY_ST7789)
inline constexpr const char* kDisplayControllerName = "st7789";
#elif defined(FUSIONBEAT_DISPLAY_ILI9341)
inline constexpr const char* kDisplayControllerName = "ili9341";
#elif defined(FUSIONBEAT_DISPLAY_SSD1322)
inline constexpr const char* kDisplayControllerName = "ssd1322";


#elif defined(FUSIONBEAT_DISPLAY_AXS15231B)
inline constexpr const char* kDisplayControllerName = "axs15231b";
#elif defined(FUSIONBEAT_DISPLAY_NV3041A)
inline constexpr const char* kDisplayControllerName = "nv3041a";
#else
inline constexpr const char* kDisplayControllerName = "st7796";
#endif
#if defined(FUSIONBEAT_DISPLAY_ST7789)
// The first experimental ST7789 profile used the same controller name but
// stored the wrong non-inverted polarity.  Keep the public controller name
// stable while versioning the persisted color profile so existing devices
// reset that single setting to the corrected compile-time default once.
inline constexpr const char* kDisplaySettingsProfile = "st7789-inv1";
#else
inline constexpr const char* kDisplaySettingsProfile = kDisplayControllerName;
#endif
inline constexpr int kWidth = FUSIONBEAT_LCD_WIDTH;
inline constexpr int kHeight = FUSIONBEAT_LCD_HEIGHT;
inline constexpr int kSpiHost = FUSIONBEAT_LCD_SPI_HOST;
inline constexpr int kLcdSck = FUSIONBEAT_LCD_SCK_GPIO;
inline constexpr int kLcdCs = FUSIONBEAT_LCD_CS_GPIO;
inline constexpr int kLcdReset = FUSIONBEAT_LCD_RESET_GPIO;
inline constexpr int kBacklight = FUSIONBEAT_LCD_BACKLIGHT_GPIO;
inline constexpr bool kBacklightActiveHigh = FUSIONBEAT_LCD_BACKLIGHT_ACTIVE_HIGH != 0;
inline constexpr int kBacklightPwmFrequency =
    FUSIONBEAT_LCD_BACKLIGHT_PWM_FREQUENCY;
inline constexpr int kLcdClockHz = FUSIONBEAT_LCD_SPI_CLOCK_HZ;
inline constexpr int kDrawLines = FUSIONBEAT_LCD_DRAW_LINES;
inline constexpr bool kLcdInvertColors = FUSIONBEAT_LCD_INVERT_COLORS != 0;
inline constexpr uint8_t kLcdMadctl = FUSIONBEAT_LCD_MADCTL;
inline constexpr bool kThemePolarityInverted =
    FUSIONBEAT_LCD_THEME_POLARITY_INVERTED != 0;
#if defined(FUSIONBEAT_LCD_DEFAULT_ROTATION_180)
inline constexpr bool kDefaultDisplayRotation180 =
    FUSIONBEAT_LCD_DEFAULT_ROTATION_180 != 0;
#else
inline constexpr bool kDefaultDisplayRotation180 = false;
#endif
#if defined(FUSIONBEAT_LCD_NATIVE_ROTATION_180)
inline constexpr bool kNativeDisplayRotation180 =
    FUSIONBEAT_LCD_NATIVE_ROTATION_180 != 0;
#else
inline constexpr bool kNativeDisplayRotation180 = false;
#endif
#if (defined(FUSIONBEAT_DISPLAY_NV3041A) || defined(FUSIONBEAT_DISPLAY_AXS15231B))
inline constexpr int kLcdData0 = FUSIONBEAT_LCD_DATA0_GPIO;
inline constexpr int kLcdData1 = FUSIONBEAT_LCD_DATA1_GPIO;
inline constexpr int kLcdData2 = FUSIONBEAT_LCD_DATA2_GPIO;
inline constexpr int kLcdData3 = FUSIONBEAT_LCD_DATA3_GPIO;
#else
inline constexpr int kLcdMosi = FUSIONBEAT_LCD_MOSI_GPIO;
inline constexpr int kLcdMiso = FUSIONBEAT_LCD_MISO_GPIO;
inline constexpr int kLcdDc = FUSIONBEAT_LCD_DC_GPIO;
#endif
static_assert(kWidth > 0 && kHeight > 0 && kDrawLines > 0);
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
// ILI9488 needs a second, 3-byte-per-pixel DMA conversion stripe in addition
// to LVGL's two RGB565 draw buffers. Four lines preserve enough internal SRAM
// for Wi-Fi/TLS, HTTP and both I2S controllers on the fully populated board.
static_assert(kDrawLines >= 4 && kDrawLines <= kHeight);
#elif defined(FUSIONBEAT_DISPLAY_NV3041A)
static_assert(kWidth == 480 && kHeight == 272);
static_assert(kDrawLines >= 6 && kDrawLines <= kHeight);
#elif defined(FUSIONBEAT_DISPLAY_ILI9341) || \
      defined(FUSIONBEAT_DISPLAY_ST7789)
static_assert(kWidth == 320 && kHeight == 240);
static_assert(kDrawLines >= 6 && kDrawLines <= kHeight);
#else
static_assert(kDrawLines >= 10 && kDrawLines <= kHeight);
#endif
static_assert(kBacklightPwmFrequency >= 100 &&
              kBacklightPwmFrequency <= 40000);
#endif

#if FUSIONBEAT_HAS_I2C
inline constexpr int kI2cPort = FUSIONBEAT_I2C_PORT;
inline constexpr int kI2cSda = FUSIONBEAT_I2C_SDA_GPIO;
inline constexpr int kI2cScl = FUSIONBEAT_I2C_SCL_GPIO;
inline constexpr bool kI2cInternalPullups = FUSIONBEAT_I2C_INTERNAL_PULLUPS != 0;
#endif

#if defined(FUSIONBEAT_TOUCH_FT6X36) || defined(FUSIONBEAT_TOUCH_GT911) || defined(FUSIONBEAT_TOUCH_AXS15231B)
inline constexpr int kTouchReset = FUSIONBEAT_TOUCH_RESET_GPIO;
inline constexpr int kTouchInterrupt = FUSIONBEAT_TOUCH_INTERRUPT_GPIO;
inline constexpr int kTouchAddress = FUSIONBEAT_TOUCH_I2C_ADDRESS;
inline constexpr int kTouchClockHz = FUSIONBEAT_TOUCH_I2C_CLOCK_HZ;
inline constexpr bool kTouchSwapXy = FUSIONBEAT_TOUCH_SWAP_XY != 0;
inline constexpr bool kTouchInvertX = FUSIONBEAT_TOUCH_INVERT_X != 0;
inline constexpr bool kTouchInvertY = FUSIONBEAT_TOUCH_INVERT_Y != 0;
#if defined(FUSIONBEAT_TOUCH_REPEATED_START)
inline constexpr bool kTouchRepeatedStart = FUSIONBEAT_TOUCH_REPEATED_START != 0;
#else
inline constexpr bool kTouchRepeatedStart = false;
#endif
#if defined(FUSIONBEAT_TOUCH_PACKET_SIZE)
inline constexpr int kTouchPacketSize = FUSIONBEAT_TOUCH_PACKET_SIZE;
#else
inline constexpr int kTouchPacketSize = 8;
#endif
#if defined(FUSIONBEAT_TOUCH_FILTER_RELEASE_EVENT)
inline constexpr bool kTouchFilterReleaseEvent = FUSIONBEAT_TOUCH_FILTER_RELEASE_EVENT != 0;
#else
inline constexpr bool kTouchFilterReleaseEvent = false;
#endif
#elif defined(FUSIONBEAT_TOUCH_XPT2046)
inline constexpr bool kTouchSharesLcdSpi =
    FUSIONBEAT_TOUCH_SHARE_LCD_SPI != 0;
inline constexpr int kTouchCs = FUSIONBEAT_TOUCH_CS_GPIO;
inline constexpr int kTouchClockHz = FUSIONBEAT_TOUCH_SPI_CLOCK_HZ;
inline constexpr int kTouchPressureThreshold =
    FUSIONBEAT_TOUCH_PRESSURE_THRESHOLD;
inline constexpr int kTouchRawXMin = FUSIONBEAT_TOUCH_RAW_X_MIN;
inline constexpr int kTouchRawXMax = FUSIONBEAT_TOUCH_RAW_X_MAX;
inline constexpr int kTouchRawYMin = FUSIONBEAT_TOUCH_RAW_Y_MIN;
inline constexpr int kTouchRawYMax = FUSIONBEAT_TOUCH_RAW_Y_MAX;
inline constexpr bool kTouchSwapXy = FUSIONBEAT_TOUCH_SWAP_XY != 0;
inline constexpr bool kTouchInvertX = FUSIONBEAT_TOUCH_INVERT_X != 0;
inline constexpr bool kTouchInvertY = FUSIONBEAT_TOUCH_INVERT_Y != 0;
static_assert(kTouchSharesLcdSpi,
              "The XPT2046 adapter currently requires the LCD SPI bus");
static_assert(kTouchCs >= 0 && kTouchCs < 49 && kTouchCs != kLcdCs,
              "XPT2046 needs a separate valid chip-select pin");
static_assert(kTouchClockHz >= 100000 && kTouchClockHz <= 2500000,
              "XPT2046 SPI clock must not exceed 2.5 MHz");
static_assert(kTouchPressureThreshold > 0 &&
              kTouchPressureThreshold < 4096);
static_assert(kTouchRawXMin >= 0 && kTouchRawXMin < kTouchRawXMax &&
              kTouchRawXMax <= 4095);
static_assert(kTouchRawYMin >= 0 && kTouchRawYMin < kTouchRawYMax &&
              kTouchRawYMax <= 4095);
#endif

#if defined(FUSIONBEAT_ENCODER_EC11)
inline constexpr int kEncoderA = FUSIONBEAT_ENCODER_A_GPIO;
inline constexpr int kEncoderB = FUSIONBEAT_ENCODER_B_GPIO;
inline constexpr int kEncoderButton = FUSIONBEAT_ENCODER_BUTTON_GPIO;
static_assert(kEncoderA != kEncoderB && kEncoderA != kEncoderButton &&
              kEncoderB != kEncoderButton);
#endif
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
inline constexpr int kExpanderAddress = FUSIONBEAT_MCP23017_I2C_ADDRESS;
inline constexpr int kExpanderIntGpio = FUSIONBEAT_MCP23017_INT_GPIO;
static_assert(kExpanderAddress >= 0x20 && kExpanderAddress <= 0x27);
#endif

#if FUSIONBEAT_HAS_PRIMARY_ENCODER
inline constexpr int kEncoderStepsPerDetent = FUSIONBEAT_ENCODER_STEPS_PER_DETENT;
inline constexpr int kEncoderDirection = FUSIONBEAT_ENCODER_DIRECTION;
inline constexpr uint16_t kEncoderLongPressMs = FUSIONBEAT_ENCODER_LONG_PRESS_MS;
static_assert(kEncoderStepsPerDetent > 0);
static_assert(kEncoderDirection == 1 || kEncoderDirection == -1,
              "Encoder direction must be 1 or -1");
#endif

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO) && defined(FUSIONBEAT_ENCODER_EC11)
static_assert(kBatteryAdcGpio != kEncoderA &&
              kBatteryAdcGpio != kEncoderB &&
              kBatteryAdcGpio != kEncoderButton,
              "Battery ADC GPIO conflicts with the rotary encoder profile");
#endif

#if defined(FUSIONBEAT_RTC_DS3231)
inline constexpr int kRtcAddress = FUSIONBEAT_RTC_I2C_ADDRESS;
inline constexpr int kRtcClockHz = FUSIONBEAT_RTC_I2C_CLOCK_HZ;
#endif

#if defined(FUSIONBEAT_IR_RMT)
inline constexpr int kIrGpio = FUSIONBEAT_IR_GPIO;
inline constexpr bool kIrActiveLow = FUSIONBEAT_IR_ACTIVE_LOW != 0;
inline constexpr uint32_t kIrResolutionHz = FUSIONBEAT_IR_RMT_RESOLUTION_HZ;
static_assert(kIrGpio >= 0);
static_assert(kIrResolutionHz >= 1000000);
#endif

#if defined(FUSIONBEAT_PMU_AXP2101)
inline constexpr int kAxp2101Address = FUSIONBEAT_AXP2101_I2C_ADDRESS;
inline constexpr int kAxp2101ClockHz = FUSIONBEAT_AXP2101_I2C_CLOCK_HZ;
static_assert(kAxp2101Address == 0x34);
#endif

#if defined(FUSIONBEAT_GPIO_EXPANDER_TCA9554)
inline constexpr int kTca9554Address = FUSIONBEAT_TCA9554_I2C_ADDRESS;
inline constexpr int kTca9554ClockHz = FUSIONBEAT_TCA9554_I2C_CLOCK_HZ;
#if defined(FUSIONBEAT_LCD_RESET_EXPANDER_PIN)
inline constexpr int kLcdResetExpanderPin = FUSIONBEAT_LCD_RESET_EXPANDER_PIN;
#else
inline constexpr int kLcdResetExpanderPin = -1;
#endif
#if defined(FUSIONBEAT_PA_CTRL_EXPANDER_PIN)
inline constexpr int kPaCtrlExpanderPin = FUSIONBEAT_PA_CTRL_EXPANDER_PIN;
#else
inline constexpr int kPaCtrlExpanderPin = -1;
#endif
static_assert(kTca9554Address >= 0x20 && kTca9554Address <= 0x27);
#endif

#if defined(FUSIONBEAT_AUDIO_PCM5102A) || defined(FUSIONBEAT_AUDIO_ES8311)
inline constexpr int kDacData = FUSIONBEAT_AUDIO_DATA_GPIO;
inline constexpr int kDacBclk = FUSIONBEAT_AUDIO_BCLK_GPIO;
inline constexpr int kDacLrck = FUSIONBEAT_AUDIO_LRCK_GPIO;
static_assert(kDacData >= 0 && kDacBclk >= 0 && kDacLrck >= 0);
#endif
#if defined(FUSIONBEAT_AUDIO_ES8311)
inline constexpr int kEs8311Address = FUSIONBEAT_ES8311_I2C_ADDRESS;
inline constexpr int kEs8311ClockHz = FUSIONBEAT_ES8311_I2C_CLOCK_HZ;
inline constexpr uint8_t kEs8311DacVolumeReg = FUSIONBEAT_ES8311_DAC_VOLUME_REG;
static_assert(kEs8311Address == 0x18 || kEs8311Address == 0x19);
#endif
#if FUSIONBEAT_HAS_AUDIO_OUTPUT && defined(FUSIONBEAT_AUDIO_MCLK_GPIO)
inline constexpr int kDacMclk = FUSIONBEAT_AUDIO_MCLK_GPIO;
#else
inline constexpr int kDacMclk = -1;
#endif

#if FUSIONBEAT_HAS_AMPLIFIER_POWER
#if defined(FUSIONBEAT_AMPLIFIER_POWER_GPIO)
inline constexpr int kAmplifierPowerGpio = FUSIONBEAT_AMPLIFIER_POWER_GPIO;
static_assert(kAmplifierPowerGpio >= 0 && kAmplifierPowerGpio < 64);
#else
inline constexpr int kAmplifierPowerGpio = -1;
#endif
inline constexpr bool kAmplifierPowerActiveHigh =
    FUSIONBEAT_AMPLIFIER_POWER_ACTIVE_HIGH != 0;
inline constexpr uint32_t kAmplifierPowerStartupMs =
    FUSIONBEAT_AMPLIFIER_POWER_STARTUP_MS;
inline constexpr uint32_t kAmplifierPowerHoldMs =
    FUSIONBEAT_AMPLIFIER_POWER_HOLD_MS;
static_assert(kAmplifierPowerStartupMs <= 1000);
static_assert(kAmplifierPowerHoldMs <= 10000);
#endif

#if defined(FUSIONBEAT_BLUETOOTH_FSC_BT1058)
inline constexpr int kBtUartPort = FUSIONBEAT_BT_UART_PORT;
inline constexpr int kBtUartTx = FUSIONBEAT_BT_UART_TX_GPIO;
inline constexpr int kBtUartRx = FUSIONBEAT_BT_UART_RX_GPIO;
inline constexpr int kBtUartBaud = FUSIONBEAT_BT_UART_BAUD;
inline constexpr int kBtI2sPort = FUSIONBEAT_BT_I2S_PORT;
inline constexpr int kBtI2sBclk = FUSIONBEAT_BT_I2S_BCLK_GPIO;
inline constexpr int kBtI2sLrck = FUSIONBEAT_BT_I2S_LRCK_GPIO;
inline constexpr int kBtI2sRxData = FUSIONBEAT_BT_I2S_RX_DATA_GPIO;
inline constexpr int kBtI2sTxData = FUSIONBEAT_BT_I2S_TX_DATA_GPIO;
inline constexpr uint32_t kBtI2sSampleRate = FUSIONBEAT_BT_I2S_SAMPLE_RATE;
inline constexpr int kBtI2sBits = FUSIONBEAT_BT_I2S_BITS;
inline constexpr int kBtI2sSampleShift = FUSIONBEAT_BT_I2S_SAMPLE_SHIFT;
static_assert(kBtUartTx >= 0 && kBtUartRx >= 0 && kBtUartTx != kBtUartRx);
static_assert(kBtI2sBclk >= 0 && kBtI2sLrck >= 0 && kBtI2sRxData >= 0);
static_assert(kBtI2sBits == 16 || kBtI2sBits == 32,
              "Bluetooth I2S currently supports 16- or 32-bit slots");
static_assert(kBtI2sSampleRate >= 8000 && kBtI2sSampleRate <= 96000);
#endif

#if defined(FUSIONBEAT_SD_SDMMC)
inline constexpr int kSdClk = FUSIONBEAT_SD_CLK_GPIO;
inline constexpr int kSdCmd = FUSIONBEAT_SD_CMD_GPIO;
inline constexpr int kSdD0 = FUSIONBEAT_SD_D0_GPIO;
#if defined(FUSIONBEAT_SD_SDMMC_FREQ_KHZ)
inline constexpr uint32_t kSdSdmmcFreqKhz = FUSIONBEAT_SD_SDMMC_FREQ_KHZ;
#else
inline constexpr uint32_t kSdSdmmcFreqKhz = 10000;
#endif
inline constexpr uint8_t kSdScanMaxDepth = FUSIONBEAT_SD_SCAN_MAX_DEPTH;
static_assert(kSdClk >= 0 && kSdCmd >= 0 && kSdD0 >= 0 &&
              kSdSdmmcFreqKhz >= 400 && kSdSdmmcFreqKhz <= 40000 &&
              kSdScanMaxDepth > 0);
#endif

#if defined(FUSIONBEAT_SD_SPI)
inline constexpr bool kSdSharesLcdSpi = FUSIONBEAT_SD_SHARE_LCD_SPI != 0;
inline constexpr int kSdSpiHost = FUSIONBEAT_SD_SPI_HOST;
inline constexpr int kSdSck = FUSIONBEAT_SD_SCK_GPIO;
inline constexpr int kSdMosi = FUSIONBEAT_SD_MOSI_GPIO;
inline constexpr int kSdMiso = FUSIONBEAT_SD_MISO_GPIO;
inline constexpr int kSdCs = FUSIONBEAT_SD_CS_GPIO;
inline constexpr int kSdClockHz = FUSIONBEAT_SD_SPI_CLOCK_HZ;
inline constexpr uint8_t kSdScanMaxDepth = FUSIONBEAT_SD_SCAN_MAX_DEPTH;
static_assert(kSdCs >= 0 && kSdClockHz > 0 && kSdScanMaxDepth > 0);
#if !defined(FUSIONBEAT_DISPLAY_NV3041A) && !defined(FUSIONBEAT_DISPLAY_AXS15231B)
static_assert(!kSdSharesLcdSpi ||
                  (kSdSpiHost == kSpiHost && kSdSck == kLcdSck &&
                   kSdMosi == kLcdMosi && kSdMiso == kLcdMiso),
              "A shared SD/LCD SPI profile must use the same host and data pins");
static_assert(!kSdSharesLcdSpi || kSdCs != kLcdCs,
              "The SD card and display need separate chip-select pins");
#else
static_assert(!kSdSharesLcdSpi,
              "QSPI display and microSD cannot share one SPI bus");
#endif
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
static_assert(!kSdSharesLcdSpi && kSdSpiHost != kSpiHost, "SSD1322 and SD need dedicated SPI hosts");
#endif
#if defined(FUSIONBEAT_DISPLAY_AXS15231B)
static_assert(kSpiHost != kSdSpiHost, "AXS15231B requires a dedicated SPI host");
#endif
#if defined(FUSIONBEAT_TOUCH_XPT2046)
static_assert(!kSdSharesLcdSpi || kSdCs != kTouchCs,
              "The SD card and XPT2046 need separate chip-select pins");
#endif
#endif

// Resistive ST7796 modules with LCD, XPT2046 and SD on one wire set are
// electrically sound, but some boards corrupt panel writes when a queued LCD
// DMA transfer overlaps the next SDSPI transaction.  Keep the faster
// double-buffered path for the other hardware profiles and use an
// AdafruitGFX-like, fully completed transaction on this three-device bus.
#if defined(FUSIONBEAT_TOUCH_XPT2046) && FUSIONBEAT_HAS_SD
inline constexpr bool kStrictSharedSpiTransactions = kSdSharesLcdSpi;
#else
inline constexpr bool kStrictSharedSpiTransactions = false;
#endif

} // namespace board

