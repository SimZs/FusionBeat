#pragma once

#if defined(FUSIONBEAT_HARDWARE_AXS15231B)
#include "hardware_profiles/jc3248w535.h"
#elif defined(FUSIONBEAT_HARDWARE_WAVESHARE35B)
#include "hardware_profiles/waveshare35b.h"
#elif defined(FUSIONBEAT_HARDWARE_NV3041A)

#include "hardware_profiles/nv3041a_gt911.h"

#else

// FusionBeat hardware profile
// ---------------------------
// This is the only firmware header intended to be edited for a custom board.
// Comment out a FUSIONBEAT_* driver selection to disable that peripheral.
// Runtime settings (language, NTP, services, API keys, etc.) do not belong here.

// Display (one display driver must be selected). The ILI9341, ST7789 and
// ILI9488 test profiles use the same PCB, SPI bus and peripheral wiring as the
// ST7796 + XPT2046 build; their PlatformIO environments only replace the
// controller and, for ILI9341/ST7789, the geometry.
#if defined(FUSIONBEAT_HARDWARE_ILI9341)
#define FUSIONBEAT_DISPLAY_ILI9341
#elif defined(FUSIONBEAT_HARDWARE_ST7789_XPT2046)
#define FUSIONBEAT_DISPLAY_ST7789
#elif defined(FUSIONBEAT_HARDWARE_ILI9488_XPT2046)
#define FUSIONBEAT_DISPLAY_ILI9488
#else
#define FUSIONBEAT_DISPLAY_ST7796
#endif

#if defined(FUSIONBEAT_DISPLAY_ST7796) || \
    defined(FUSIONBEAT_DISPLAY_ILI9341) || \
    defined(FUSIONBEAT_DISPLAY_ST7789) || \
    defined(FUSIONBEAT_DISPLAY_ILI9488)
#if defined(FUSIONBEAT_DISPLAY_ILI9341) || \
    defined(FUSIONBEAT_DISPLAY_ST7789)
#define FUSIONBEAT_LCD_WIDTH 320
#define FUSIONBEAT_LCD_HEIGHT 240
#else
#define FUSIONBEAT_LCD_WIDTH 480
#define FUSIONBEAT_LCD_HEIGHT 320
#endif
#define FUSIONBEAT_LCD_SPI_HOST 2
#define FUSIONBEAT_LCD_SCK_GPIO 12
#define FUSIONBEAT_LCD_MOSI_GPIO 11
#define FUSIONBEAT_LCD_MISO_GPIO 13
#define FUSIONBEAT_LCD_CS_GPIO 18
#define FUSIONBEAT_LCD_DC_GPIO 10
#define FUSIONBEAT_LCD_RESET_GPIO (-1)
#define FUSIONBEAT_LCD_BACKLIGHT_GPIO 14
#define FUSIONBEAT_LCD_BACKLIGHT_ACTIVE_HIGH 1
// Hardware PWM used by brightness control and inactivity fading.
#define FUSIONBEAT_LCD_BACKLIGHT_PWM_FREQUENCY 4500
#define FUSIONBEAT_LCD_SPI_CLOCK_HZ 40000000
// Height of each of the two internal DMA draw buffers.  Keep the reference
// profile at 10 lines: the 16-line experiment was faster, but consumed the
// contiguous internal memory required by the Bluetooth I2S DMA descriptors
// while a decoder was active.  The direct RGB565-swapped render path retains
// the larger part of the measured UI speed-up without that memory trade-off.
#if defined(FUSIONBEAT_DISPLAY_ILI9488)
#define FUSIONBEAT_LCD_DRAW_LINES 6
#else
#define FUSIONBEAT_LCD_DRAW_LINES 10
#endif
#if defined(FUSIONBEAT_DISPLAY_ILI9341)
// Native 320x240 landscape: row/column exchange plus BGR element order.
#define FUSIONBEAT_LCD_INVERT_COLORS 0
#define FUSIONBEAT_LCD_MADCTL 0x28
#define FUSIONBEAT_LCD_THEME_POLARITY_INVERTED 0
// This common 2.8-inch module is mounted opposite to the reference ST7796
// panel on the shared PCB.  Treat that as the hardware's native orientation,
// not as a persisted user rotation, so display and touch always agree while
// the WebUI 180-degree switch remains meaningful.
#define FUSIONBEAT_LCD_NATIVE_ROTATION_180 1
#elif defined(FUSIONBEAT_DISPLAY_ST7789)
// This ST7789 panel needs controller inversion for the normal color polarity.
// Its valid landscape orientations are 0x68 and 0xA8.  The panel is mounted
// like the ILI9341 module, so the native half-turn below changes the 0x68 base
// into 0xA8 at startup while keeping the LCD and XPT2046 transforms paired.
#define FUSIONBEAT_LCD_INVERT_COLORS 1
#define FUSIONBEAT_LCD_MADCTL 0x68
// INVON restores the ST7789's RGB channels but reverses the visible black/
// white polarity, just like the reference ST7796.  Render the opposite
// logical palette so the user's Dark/Light selection remains intuitive.
#define FUSIONBEAT_LCD_THEME_POLARITY_INVERTED 1
#define FUSIONBEAT_LCD_NATIVE_ROTATION_180 1
#elif defined(FUSIONBEAT_DISPLAY_ILI9488)
// Native 480x320 landscape. ILI9488 SPI transfers use RGB666 on the wire.
#if defined(FUSIONBEAT_HARDWARE_ILI9488_XPT2046)
// The common red 3.5-inch ILI9488 + XPT2046 module needs INVON for the right
// RGB response, but that also reverses its visible light/dark polarity. The
// theme and artwork paths compensate for this panel variant in software.
#define FUSIONBEAT_LCD_INVERT_COLORS 1
#define FUSIONBEAT_LCD_THEME_POLARITY_INVERTED 1
#define FUSIONBEAT_LCD_MADCTL 0x20
#else
// The tested capacitive ILI9488 panel needs INVON for its native polarity.
#define FUSIONBEAT_LCD_INVERT_COLORS 1
#define FUSIONBEAT_LCD_THEME_POLARITY_INVERTED 0
#define FUSIONBEAT_LCD_MADCTL 0x28  // MV + BGR for the FT6x36 panel
#endif
#else
#define FUSIONBEAT_LCD_INVERT_COLORS 1
#define FUSIONBEAT_LCD_MADCTL 0xE0
// INVON reverses this panel's light/dark visual polarity.  The UI therefore
// selects the opposite palette, but keeps every palette color unchanged.
#define FUSIONBEAT_LCD_THEME_POLARITY_INVERTED 1
#endif
#endif

// Shared I2C bus. It is used only when at least one selected peripheral needs it.
#define FUSIONBEAT_I2C_PORT 0
#define FUSIONBEAT_I2C_SDA_GPIO 8
#define FUSIONBEAT_I2C_SCL_GPIO 9
#define FUSIONBEAT_I2C_INTERNAL_PULLUPS 1

// Touch controller. Comment out the driver line to build without touch.
// #define FUSIONBEAT_TOUCH_FT6X36

#if defined(FUSIONBEAT_TOUCH_FT6X36)
#define FUSIONBEAT_TOUCH_RESET_GPIO 42
#define FUSIONBEAT_TOUCH_INTERRUPT_GPIO 41
#define FUSIONBEAT_TOUCH_I2C_ADDRESS 0x38
#define FUSIONBEAT_TOUCH_I2C_CLOCK_HZ 400000
// Coordinate transform from the touch controller to the logical display.
#define FUSIONBEAT_TOUCH_SWAP_XY 1
#define FUSIONBEAT_TOUCH_INVERT_X 1
#define FUSIONBEAT_TOUCH_INVERT_Y 0
#endif

// Alternative resistive panel on the same SPI bus as the LCD and SD card.
// Select this by commenting FUSIONBEAT_TOUCH_FT6X36 above and uncommenting
// FUSIONBEAT_TOUCH_XPT2046. The raw limits are safe XPT2046 defaults and can
// be refined per panel without changing the driver.
#define FUSIONBEAT_TOUCH_XPT2046
#if defined(FUSIONBEAT_TOUCH_XPT2046)
#define FUSIONBEAT_TOUCH_SHARE_LCD_SPI 1
#define FUSIONBEAT_TOUCH_CS_GPIO 42
#define FUSIONBEAT_TOUCH_SPI_CLOCK_HZ 2500000
#define FUSIONBEAT_TOUCH_PRESSURE_THRESHOLD 200
#define FUSIONBEAT_TOUCH_RAW_X_MIN 400
#define FUSIONBEAT_TOUCH_RAW_X_MAX 3800
#define FUSIONBEAT_TOUCH_RAW_Y_MIN 400
#define FUSIONBEAT_TOUCH_RAW_Y_MAX 3800
#define FUSIONBEAT_TOUCH_SWAP_XY 1
#define FUSIONBEAT_TOUCH_INVERT_X 0
#define FUSIONBEAT_TOUCH_INVERT_Y 0
#endif

// Rotary encoder. Comment out the driver line to build without an encoder.
#define FUSIONBEAT_ENCODER_EC11

#if defined(FUSIONBEAT_ENCODER_EC11)
#define FUSIONBEAT_ENCODER_A_GPIO 6
#define FUSIONBEAT_ENCODER_B_GPIO 4
#define FUSIONBEAT_ENCODER_BUTTON_GPIO 5
#define FUSIONBEAT_ENCODER_STEPS_PER_DETENT 4
// Use 1 or -1. This profile is reversed relative to the original EDGE direction.
#define FUSIONBEAT_ENCODER_DIRECTION (-1)
#define FUSIONBEAT_ENCODER_LONG_PRESS_MS 700
#endif

// Dedicated front-panel power button.  This is deliberately independent from
// the encoder push button: while running it executes the Standby/Shutdown
// action selected in the WebUI, and in deep sleep it is the primary wake
// source.  Comment out the GPIO line on boards without a separate power key.
#define FUSIONBEAT_POWER_BUTTON_GPIO 1
#if defined(FUSIONBEAT_POWER_BUTTON_GPIO)
#define FUSIONBEAT_POWER_BUTTON_ACTIVE_LOW 1
#define FUSIONBEAT_POWER_BUTTON_DEBOUNCE_MS 35
#endif

// Infrared receiver.  The current board keeps the FusionEdge receiver wiring
// on GPIO17.  Comment out the driver line to build without remote control.
#define FUSIONBEAT_IR_RMT

#if defined(FUSIONBEAT_IR_RMT)
#define FUSIONBEAT_IR_GPIO 17
// Common 38 kHz demodulator modules drive their output low while receiving.
#define FUSIONBEAT_IR_ACTIVE_LOW 1
#define FUSIONBEAT_IR_RMT_RESOLUTION_HZ 1000000
#endif

// Deep-sleep wake inputs are derived automatically from the enabled physical
// controls: dedicated power button first, then encoder button and IR receiver.
// No duplicate WAKE_PIN aliases are required in this editable profile.

// Real-time clock. Comment out the driver line for an NTP-only clock.
#define FUSIONBEAT_RTC_DS3231

#if defined(FUSIONBEAT_RTC_DS3231)
#define FUSIONBEAT_RTC_I2C_ADDRESS 0x68
#define FUSIONBEAT_RTC_I2C_CLOCK_HZ 100000
#endif

// I2S audio output. Comment out the driver line for a UI/network-only build.
#define FUSIONBEAT_AUDIO_PCM5102A

#if defined(FUSIONBEAT_AUDIO_PCM5102A)
#define FUSIONBEAT_AUDIO_DATA_GPIO 38
#define FUSIONBEAT_AUDIO_BCLK_GPIO 21
#define FUSIONBEAT_AUDIO_LRCK_GPIO 47
// Optional DAC master clock. Set to the GPIO wired to MCLK.
// #define FUSIONBEAT_AUDIO_MCLK_GPIO -1
#endif

// Optional external amplifier/final-stage power or enable output.  This is not
// a DAC mute signal: it is enabled only while audio is actually needed.  TTS,
// alarm playback and the diagnostic tone also request amplifier power when the
// normal player is stopped.  Comment out the GPIO line if the amplifier is
// permanently powered or controlled externally.
#define FUSIONBEAT_AMPLIFIER_POWER_GPIO 2
#if defined(FUSIONBEAT_AMPLIFIER_POWER_GPIO)
#define FUSIONBEAT_AMPLIFIER_POWER_ACTIVE_HIGH 1
// Let the power stage settle before the first non-zero PCM block.
#define FUSIONBEAT_AMPLIFIER_POWER_STARTUP_MS 30
// Avoid power cycling between stations and across short buffer underruns.
#define FUSIONBEAT_AMPLIFIER_POWER_HOLD_MS 1000
#endif

// SD card over SPI. The EDGE reference hardware shares the display's SPI
// wires and uses a separate chip-select on GPIO39. Set SHARE_LCD_SPI to 0 and
// provide another host/pin set when a custom board has a dedicated SD bus.
// The factory ST7796 + XPT2046 panel ties LCD, touch and SD to the same SPI
// wiring. Native ESP-IDF SDSPI proved electrically unstable on that display,
// so it remains disabled there. The ILI9341 module uses the same pinout but a
// stable card interface, therefore the ILI9341, ST7789 and ILI9488 builds
// enable SD.
#define FUSIONBEAT_SD_SPI
#if !defined(FUSIONBEAT_HARDWARE_ILI9341) && \
    !defined(FUSIONBEAT_HARDWARE_ST7789_XPT2046) && \
    !defined(FUSIONBEAT_HARDWARE_ILI9488_XPT2046)
#define FUSIONBEAT_SD_DISABLED
#endif

#if defined(FUSIONBEAT_SD_SPI)
#define FUSIONBEAT_SD_SHARE_LCD_SPI 1
#define FUSIONBEAT_SD_SPI_HOST 2
#define FUSIONBEAT_SD_SCK_GPIO 12
#define FUSIONBEAT_SD_MOSI_GPIO 11
#define FUSIONBEAT_SD_MISO_GPIO 13
#define FUSIONBEAT_SD_CS_GPIO 39
// Conservative clock used by the known-good EDGE shared-bus profile.
#define FUSIONBEAT_SD_SPI_CLOCK_HZ 4000000
#define FUSIONBEAT_SD_SCAN_MAX_DEPTH 8
#endif

// FSC-BT1058 Bluetooth module (QCC5181). Comment out the driver line to build
// without the module. In sink/input mode the module owns the I2S clocks and
// the ESP32-S3 receives them as an I2S slave.
#define FUSIONBEAT_BLUETOOTH_FSC_BT1058

#if defined(FUSIONBEAT_BLUETOOTH_FSC_BT1058)
#define FUSIONBEAT_BT_UART_PORT 2
#define FUSIONBEAT_BT_UART_TX_GPIO 45
#define FUSIONBEAT_BT_UART_RX_GPIO 46
#define FUSIONBEAT_BT_UART_BAUD 115200
#define FUSIONBEAT_BT_I2S_PORT 1
#define FUSIONBEAT_BT_I2S_BCLK_GPIO 7
#define FUSIONBEAT_BT_I2S_LRCK_GPIO 15
#define FUSIONBEAT_BT_I2S_RX_DATA_GPIO 40
// Separate module I2S input. Required when FusionBeat sends Web/SD/DLNA PCM
// to a Bluetooth speaker in FSC-BT1058 source mode.
#define FUSIONBEAT_BT_I2S_TX_DATA_GPIO 16
#define FUSIONBEAT_BT_I2S_SAMPLE_RATE 48000
#define FUSIONBEAT_BT_I2S_BITS 16
// Only used when a module exposes audio in 32-bit slots.
#define FUSIONBEAT_BT_I2S_SAMPLE_SHIFT 0
#endif

// WS2812/SK6812-compatible addressable RGB LED or strip. Comment out the GPIO
// line to compile without LED lighting. GPIO48 is the addressable RGB LED built
// into many ESP32-S3 development boards; the same driver also handles an
// external strip on any suitable output GPIO. A single LED is fully supported.
#define FUSIONBEAT_LED_STRIP_GPIO 48

#if defined(FUSIONBEAT_LED_STRIP_GPIO)
#define FUSIONBEAT_LED_STRIP_DEFAULT_COUNT 1
#define FUSIONBEAT_LED_STRIP_MAX_COUNT 144
// WS2812 and the built-in ESP32-S3 RGB LED use GRB byte order.
#define FUSIONBEAT_LED_STRIP_GRB_ORDER 1
#define FUSIONBEAT_LED_STRIP_DEFAULT_ENABLED 0
#define FUSIONBEAT_LED_STRIP_DEFAULT_BRIGHTNESS 60
#endif

// Optional 1-cell Li-ion battery monitor. Uncomment the ADC GPIO to enable it.
// The voltage divider must connect BAT+ to the ADC; never connect BAT+ directly.
// GPIO5 from the EDGE example is already used by this profile's encoder button,
// therefore select a genuinely free ADC-capable pin for the actual board.
// #define FUSIONBEAT_BATTERY_ADC_GPIO 3
// #define FUSIONBEAT_BATTERY_DIVIDER_TOP_OHM 33000UL
// #define FUSIONBEAT_BATTERY_DIVIDER_BOTTOM_OHM 100000UL
// Native ESP-IDF name for the Arduino ADC_11db/high-attenuation setting.
// #define FUSIONBEAT_BATTERY_ADC_ATTENUATION ADC_ATTEN_DB_12
// #define FUSIONBEAT_BATTERY_VOLTAGE_OFFSET_MV 0

#if defined(FUSIONBEAT_BATTERY_ADC_GPIO)
#ifndef FUSIONBEAT_BATTERY_DIVIDER_TOP_OHM
#define FUSIONBEAT_BATTERY_DIVIDER_TOP_OHM 33000UL
#endif
#ifndef FUSIONBEAT_BATTERY_DIVIDER_BOTTOM_OHM
#define FUSIONBEAT_BATTERY_DIVIDER_BOTTOM_OHM 100000UL
#endif
#ifndef FUSIONBEAT_BATTERY_ADC_ATTENUATION
#define FUSIONBEAT_BATTERY_ADC_ATTENUATION ADC_ATTEN_DB_12
#endif
#ifndef FUSIONBEAT_BATTERY_VOLTAGE_OFFSET_MV
#define FUSIONBEAT_BATTERY_VOLTAGE_OFFSET_MV 0
#endif
#endif

#endif // FUSIONBEAT_HARDWARE_NV3041A
