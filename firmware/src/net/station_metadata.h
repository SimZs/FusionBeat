#pragma once

#include <cstddef>
#include "net/station_catalog.h"

namespace net {

struct ExternalMetadataSource {
    const char* id = nullptr;
    const char* referer = nullptr;
};

// An empty fifth-column ID selects the metadata embedded in the stream.
ExternalMetadataSource externalMetadataSource(const Station& station);

// Optional, bounded HTTPS lookup. Failure must never affect audio playback.
bool fetchExternalMetadata(const ExternalMetadataSource& source, char* title, size_t capacity);

} // namespace net
