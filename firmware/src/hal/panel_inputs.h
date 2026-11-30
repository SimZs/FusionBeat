#pragma once

#include "hal/hardware_config.h"
#include "driver/gpio.h"
#include <array>

namespace hal {

// Direct GPIOs and expander pins have independent number spaces.
struct ContactPin {
    constexpr ContactPin(int number = -1, bool expanded = false) : number(number), expanded(expanded) {}
    int number;
    bool expanded;
    constexpr bool used() const { return number >= 0; }
};
#define FUSIONBEAT_MCP_PIN(n) ::hal::ContactPin{n, true}

enum class PanelButton { Play, Previous, Next, Mode, Rgb, Settings, Weather, Playlist, Count, SecondEncoder };
#ifndef FUSIONBEAT_BTN_PLAY
#define FUSIONBEAT_BTN_PLAY -1
#endif
#ifndef FUSIONBEAT_BTN_PREV
#define FUSIONBEAT_BTN_PREV -1
#endif
#ifndef FUSIONBEAT_BTN_NEXT
#define FUSIONBEAT_BTN_NEXT -1
#endif
#ifndef FUSIONBEAT_BTN_MODE
#define FUSIONBEAT_BTN_MODE -1
#endif
#ifndef FUSIONBEAT_BTN_RGB
#define FUSIONBEAT_BTN_RGB -1
#endif
#ifndef FUSIONBEAT_BTN_SET
#define FUSIONBEAT_BTN_SET -1
#endif
#ifndef FUSIONBEAT_BTN_WTHR
#define FUSIONBEAT_BTN_WTHR -1
#endif
#ifndef FUSIONBEAT_BTN_PLIST
#define FUSIONBEAT_BTN_PLIST -1
#endif
inline constexpr std::array<ContactPin, static_cast<size_t>(PanelButton::Count)> panelButtons = {{
    FUSIONBEAT_BTN_PLAY, FUSIONBEAT_BTN_PREV, FUSIONBEAT_BTN_NEXT, FUSIONBEAT_BTN_MODE,
    FUSIONBEAT_BTN_RGB, FUSIONBEAT_BTN_SET, FUSIONBEAT_BTN_WTHR, FUSIONBEAT_BTN_PLIST
}};

struct EncoderPins {
    ContactPin a, b, button;
    int steps = 4;
    int direction = 1;
};
inline constexpr std::array<EncoderPins, 2> encoderPins = {{
#if defined(FUSIONBEAT_ENCODER_EC11)
    {FUSIONBEAT_ENCODER_A_GPIO, FUSIONBEAT_ENCODER_B_GPIO, FUSIONBEAT_ENCODER_BUTTON_GPIO,
     FUSIONBEAT_ENCODER_STEPS_PER_DETENT, FUSIONBEAT_ENCODER_DIRECTION},
#elif defined(FUSIONBEAT_ENCODER_MCP23017)
    {FUSIONBEAT_MCP_PIN(FUSIONBEAT_ENCODER_A_EXPANDER_PIN), FUSIONBEAT_MCP_PIN(FUSIONBEAT_ENCODER_B_EXPANDER_PIN),
     FUSIONBEAT_MCP_PIN(FUSIONBEAT_ENCODER_BUTTON_EXPANDER_PIN), FUSIONBEAT_ENCODER_STEPS_PER_DETENT, FUSIONBEAT_ENCODER_DIRECTION},
#else
    {},
#endif
#if defined(FUSIONBEAT_ENCODER2_EC11)
    {FUSIONBEAT_ENCODER2_A_GPIO, FUSIONBEAT_ENCODER2_B_GPIO, FUSIONBEAT_ENCODER2_BUTTON_GPIO,
     FUSIONBEAT_ENCODER2_STEPS_PER_DETENT, FUSIONBEAT_ENCODER2_DIRECTION},
#elif defined(FUSIONBEAT_ENCODER2_MCP23017)
    {FUSIONBEAT_MCP_PIN(FUSIONBEAT_ENCODER2_A_EXPANDER_PIN), FUSIONBEAT_MCP_PIN(FUSIONBEAT_ENCODER2_B_EXPANDER_PIN),
     FUSIONBEAT_MCP_PIN(FUSIONBEAT_ENCODER2_BUTTON_EXPANDER_PIN), FUSIONBEAT_ENCODER2_STEPS_PER_DETENT, FUSIONBEAT_ENCODER2_DIRECTION},
#else
    {},
#endif
}};

constexpr bool validPanelWiring() {
    uint64_t gpioMask = 0;
    uint16_t expanderMask = 0;
#if FUSIONBEAT_HAS_BLUETOOTH
    for (int pin : {board::kBtUartTx, board::kBtUartRx, board::kBtI2sBclk, board::kBtI2sLrck,
                    board::kBtI2sRxData, board::kBtI2sTxData})
        if (GPIO_IS_VALID_GPIO(pin)) gpioMask |= 1ULL << pin;
#endif
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
    if (!GPIO_IS_VALID_GPIO(board::kExpanderIntGpio)) return false;
    if (gpioMask & (1ULL << board::kExpanderIntGpio)) return false;
    gpioMask |= 1ULL << board::kExpanderIntGpio;
#endif
    auto assign = [&](ContactPin pin) {
        if (pin.expanded) {
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
            if (pin.number < 0 || pin.number > 14 || pin.number == 7) return false;
            const uint16_t bit = 1U << pin.number;
            if (expanderMask & bit) return false;
            expanderMask |= bit;
            return true;
#else
            return false;
#endif
        }
        if (!GPIO_IS_VALID_GPIO(pin.number)) return false;
        const uint64_t bit = 1ULL << pin.number;
        if (gpioMask & bit) return false;
        gpioMask |= bit;
        return true;
    };
    for (const auto &pins : encoderPins) {
        if (!pins.a.used() && !pins.b.used() && !pins.button.used()) continue;
        if (pins.steps < 1 || pins.steps > 16 || (pins.direction != -1 && pins.direction != 1) ||
            !assign(pins.a) || !assign(pins.b) || !assign(pins.button)) return false;
    }
    for (ContactPin pin : panelButtons)
        if ((pin.number != -1 || pin.expanded) && !assign(pin)) return false;
    (void)expanderMask;
    return true;
}
static_assert(validPanelWiring(), "Check encoder/button pin numbers, backend and duplicate assignments");
} // namespace hal
