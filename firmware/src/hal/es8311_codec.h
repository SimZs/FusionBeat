#pragma once

#include <cstdint>

#include "esp_err.h"

namespace hal {

esp_err_t beginEs8311(uint32_t sample_rate_hz, uint8_t dac_volume_reg);
bool es8311Ready();
esp_err_t es8311SetSampleRate(uint32_t sample_rate_hz);
esp_err_t es8311SetMuted(bool muted);
bool es8311Muted();

} // namespace hal
