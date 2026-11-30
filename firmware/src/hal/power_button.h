#pragma once

#include "esp_err.h"

#include <cstdint>

namespace hal {

// Debounced, edge-triggered front-panel power key.  A key which is still held
// after a deep-sleep wake must first be released, so boot can never immediately
// turn the unit off again.
class PowerButton final {
public:
    esp_err_t begin();
    bool pollPressed();

private:
    bool initialized_ = false;
    bool armed_ = false;
    bool raw_pressed_ = false;
    bool stable_pressed_ = false;
    int64_t raw_changed_us_ = 0;
};

} // namespace hal
