#include "hal/shared_spi_lock.h"

#include "hal/hardware_config.h"
#include "driver/gpio.h"

namespace {
SemaphoreHandle_t sharedSpiMutex() {
    static SemaphoreHandle_t mutex = xSemaphoreCreateRecursiveMutex();
    configASSERT(mutex != nullptr);
    return mutex;
}

void deselectSharedDevices() {
#if defined(FUSIONBEAT_TOUCH_XPT2046) && FUSIONBEAT_HAS_SD
    if (!board::kStrictSharedSpiTransactions) return;
    // Do not rely on the individual peripheral driver's hardware-CS idle
    // timing at a protocol hand-off. Cheap combined TFT/touch/SD modules can
    // otherwise leave one slave selected for the first clocks of the next
    // slave's transaction.
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);
    gpio_set_level(static_cast<gpio_num_t>(board::kTouchCs), 1);
    gpio_set_level(static_cast<gpio_num_t>(board::kSdCs), 1);
#endif
}
} // namespace

namespace hal {

SharedSpiLock::SharedSpiLock(TickType_t timeout) {
    // Outside the strict LCD/XPT/SD profile this guard is intentionally a
    // successful no-op. Callers can therefore use locked() uniformly without
    // disabling otherwise independent SPI devices such as the XPT2046.
    if (!board::kStrictSharedSpiTransactions) {
        locked_ = true;
        return;
    }
    mutex_ = sharedSpiMutex();
    locked_ = xSemaphoreTakeRecursive(mutex_, timeout) == pdTRUE;
    if (locked_) deselectSharedDevices();
}

SharedSpiLock::~SharedSpiLock() { release(); }

void SharedSpiLock::release() {
    if (!locked_) return;
    if (!mutex_) {
        locked_ = false;
        return;
    }
    deselectSharedDevices();
    xSemaphoreGiveRecursive(mutex_);
    locked_ = false;
}

} // namespace hal
