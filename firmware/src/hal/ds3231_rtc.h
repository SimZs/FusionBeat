#pragma once

#include <ctime>

#include "driver/i2c_master.h"
#include "esp_err.h"

namespace hal {

class Ds3231Rtc final {
public:
    esp_err_t begin();
    bool available() const { return device_ != nullptr; }
    bool readUtc(std::time_t& epoch) const;
    bool writeUtc(std::time_t epoch) const;

private:
    i2c_master_dev_handle_t device_ = nullptr;
};

} // namespace hal
