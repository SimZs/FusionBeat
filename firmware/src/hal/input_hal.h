#pragma once

#include "esp_err.h"

namespace hal {
struct TouchPoint {
    bool pressed = false;
    int x = 0;
    int y = 0;
};

// poll() performs at most one short hardware read. It never calls LVGL.
class InputHal {
public:
    virtual ~InputHal() = default;
    virtual esp_err_t begin() = 0;
    virtual TouchPoint poll() = 0;
};
} // namespace hal

