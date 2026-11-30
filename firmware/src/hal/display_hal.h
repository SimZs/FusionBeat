#pragma once

#include <cstdint>
#include "esp_err.h"

namespace hal {

// Coordinates are logical landscape pixels. Pixel input is RGB565, DMA-capable.
// flush() returns only after transfer completion, so LVGL can reuse its buffer.
class DisplayHal {
public:
    virtual ~DisplayHal() = default;
    virtual esp_err_t begin() = 0;
    virtual esp_err_t flush(int x1, int y1, int x2_exclusive, int y2_exclusive,
                            const void* rgb565) = 0;
    virtual esp_err_t setPower(bool on) = 0;
    virtual esp_err_t setBrightness(uint8_t percent) = 0;
    virtual int width() const = 0;
    virtual int height() const = 0;
};

} // namespace hal

