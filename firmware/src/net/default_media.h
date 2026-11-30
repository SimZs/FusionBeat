#pragma once

#include "esp_err.h"

namespace net {

// Installs the embedded station list and logo set only when neither the
// FusionBeat nor the legacy playlist exists. Existing user data is untouched.
esp_err_t installDefaultMediaIfNeeded();

} // namespace net
