#pragma once

#include <cstdint>

namespace net {

inline constexpr char kFusionBeatPlaylistSchemaV2[] =
    "#FUSIONBEAT_PLAYLIST_V2";
inline constexpr char kFusionBeatPlaylistSchema[] =
    "#FUSIONBEAT_PLAYLIST_V3";

struct PlaylistFileInfo {
    uint64_t revision = 0;
    bool favorite_schema = false;
    bool gain_schema = false;
};

// Inspects the exact bytes stored on disk. The revision lets the NVS-backed
// favorite store import a changed CSV once without re-importing the same,
// potentially stale flags after every boot.
bool inspectPlaylistFile(const char* path, PlaylistFileInfo& info);

} // namespace net
