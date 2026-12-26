#pragma once

#include <cstdint>

#include "esp_err.h"

namespace hal {

esp_err_t beginTca9554();
bool tca9554Ready();
esp_err_t tca9554SetPin(uint8_t pin, bool high);
esp_err_t tca9554ReadPin(uint8_t pin, bool& high);

} // namespace hal
