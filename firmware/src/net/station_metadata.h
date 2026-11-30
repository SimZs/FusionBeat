#pragma once

#include <cstddef>
#include "net/station_catalog.h"

namespace net {

struct ExternalMetadataSource {
    const char* id = nullptr;
    const char* referer = nullptr;
};

// Explicit fifth-column ID, or a legacy fallback for the three previously supported stations.
ExternalMetadataSource externalMetadataSource(const Station& station);

// Optional, bounded HTTPS lookup. Failure must never affect audio playback.
bool fetchExternalMetadata(const ExternalMetadataSource& source, char* title, size_t capacity);

} // namespace net
