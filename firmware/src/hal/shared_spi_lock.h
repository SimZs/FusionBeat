#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace hal {

// Application-level transaction lock for the ST7796/XPT2046/SD three-device
// bus. ESP-IDF arbitrates individual SPI transactions, but both ST7796 window
// writes and SDSPI commands are multi-transaction protocols. This recursive
// guard keeps those protocol sequences intact while remaining a zero-cost
// no-op on displays whose SD card does not share the LCD bus.
class SharedSpiLock final {
public:
    explicit SharedSpiLock(TickType_t timeout = portMAX_DELAY);
    ~SharedSpiLock();

    SharedSpiLock(const SharedSpiLock&) = delete;
    SharedSpiLock& operator=(const SharedSpiLock&) = delete;

    bool locked() const { return locked_; }
    void release();

private:
    SemaphoreHandle_t mutex_ = nullptr;
    bool locked_ = false;
};

} // namespace hal
