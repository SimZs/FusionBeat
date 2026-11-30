#include "hal/display_profile.h"

#include <atomic>

#include "hal/hardware_config.h"

namespace {
std::atomic<bool> inverted{board::kLcdInvertColors};
std::atomic<uint8_t> current_brightness{100};
}

namespace hal {

bool displayInverted() {
    return inverted.load(std::memory_order_acquire);
}

void setDisplayInverted(bool enabled) {
    inverted.store(enabled, std::memory_order_release);
}

uint8_t currentDisplayBrightness() {
    return current_brightness.load(std::memory_order_acquire);
}

void setCurrentDisplayBrightness(uint8_t percent) {
    current_brightness.store(percent, std::memory_order_release);
}

} // namespace hal
