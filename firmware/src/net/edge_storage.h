#pragma once

#include "esp_err.h"

namespace net {

// Mounts the LittleFS partition. A completely erased first-install partition
// is formatted once; an existing but damaged filesystem is never auto-erased.
esp_err_t mountEdgeStorage();

} // namespace net
