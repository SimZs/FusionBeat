#pragma once

#include "driver/i2c_master.h"
#include "esp_err.h"

namespace hal {

// Selected I2C peripherals share the bus configured in myhardware.h. The bus is
// created once in app_main; device drivers only add their own address handle.
esp_err_t beginSharedI2c();
i2c_master_bus_handle_t sharedI2c();

} // namespace hal
