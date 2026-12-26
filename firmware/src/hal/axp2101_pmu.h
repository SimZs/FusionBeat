#pragma once

#include <cstdint>

#include "esp_err.h"

namespace hal {

struct Axp2101Status {
    bool battery_connected = false;
    bool charging = false;
    bool vbus_present = false;
    uint16_t voltage_mv = 0;
    int8_t percent = -1;
};

esp_err_t beginAxp2101();
bool axp2101Ready();
esp_err_t axp2101ReadStatus(Axp2101Status& out);
esp_err_t axp2101StopWatchdog();

} // namespace hal
