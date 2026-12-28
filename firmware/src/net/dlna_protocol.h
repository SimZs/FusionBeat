#pragma once

#include <cstddef>
#include <cstdint>

namespace net::dlna {

inline constexpr size_t kLocationCapacity = 256;
inline constexpr size_t kServerNameCapacity = 80;
inline constexpr size_t kUdnCapacity = 128;
inline constexpr size_t kUrlCapacity = 512;
inline constexpr size_t kObjectIdCapacity = 160;
inline constexpr size_t kTitleCapacity = 160;
inline constexpr size_t kMetadataCapacity = 128;
inline constexpr size_t kMimeCapacity = 48;

struct SsdpResponse {
    char location[kLocationCapacity]{};
    char usn[kUdnCapacity]{};
};

struct DeviceDescription {
    char friendly_name[kServerNameCapacity]{};
    char udn[kUdnCapacity]{};
    char control_url[kUrlCapacity]{};
};

enum class EntryKind : uint8_t { Container = 0, AudioItem };

// Fixed-size records are intentionally used here. They can live in PSRAM and
// cross task boundaries without C++ heap ownership or Arduino String objects.
struct BrowseEntry {
    EntryKind kind = EntryKind::Container;
    bool can_play = false;
    bool inspect_children = false;
    char object_id[kObjectIdCapacity]{};
    char parent_id[kObjectIdCapacity]{};
    char title[kTitleCapacity]{};
    char artist[kMetadataCapacity]{};
    char album[kMetadataCapacity]{};
    char resource_url[kUrlCapacity]{};
    char album_art_url[kUrlCapacity]{};
    char mime_type[kMimeCapacity]{};
    uint32_t duration_ms = 0;
};

// Compact, playback-owned copy of an audio item. Browser object IDs and album
// art URLs are deliberately excluded: after a queue is built the decoder only
// needs stable metadata and the resource URL. This keeps a 512-track queue
// comfortably bounded in PSRAM.
struct PlaybackTrack {
    char title[kTitleCapacity]{};
    char artist[kMetadataCapacity]{};
    char album[kMetadataCapacity]{};
    char resource_url[kUrlCapacity]{};
    char mime_type[kMimeCapacity]{};
    uint32_t duration_ms = 0;
};

struct BrowseSummary {
    uint32_t number_returned = 0;
    uint32_t total_matches = 0;
    size_t count = 0;
    bool truncated = false;
};

bool parseSsdpResponse(const char* response, size_t length,
                       SsdpResponse& output);

bool parseDeviceDescription(const char* xml, size_t length,
                            const char* description_url,
                            DeviceDescription& output);

// Writes a complete SOAP BrowseDirectChildren body. Returns the number of
// bytes excluding the terminating NUL, or zero when the destination is too
// small or the object id is invalid.
size_t buildBrowseRequest(const char* object_id, uint32_t starting_index,
                          uint32_t requested_count, char* destination,
                          size_t capacity, bool all_fields = false);

// Decodes the SOAP Result element into caller-owned scratch storage and then
// parses DIDL-Lite entries into caller-owned records. The scratch buffer may
// be allocated in PSRAM; the service retries oversized pages in smaller parts.
bool parseBrowseResponse(const char* soap, size_t length, char* scratch,
                         size_t scratch_capacity, BrowseEntry* entries,
                         size_t entry_capacity, BrowseSummary& summary);

} // namespace net::dlna
