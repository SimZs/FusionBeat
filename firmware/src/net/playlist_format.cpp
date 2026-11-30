#include "net/playlist_format.h"

#include <cstdio>
#include <cstring>

namespace {
constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

void updateRevision(uint64_t& revision, const char* data, size_t size) {
    for (size_t index = 0; index < size; ++index) {
        revision ^= static_cast<uint8_t>(data[index]);
        revision *= kFnvPrime;
    }
}
} // namespace

namespace net {

bool inspectPlaylistFile(const char* path, PlaylistFileInfo& info) {
    info = {};
    if (!path) return false;
    FILE* file = std::fopen(path, "rb");
    if (!file) return false;

    uint64_t revision = kFnvOffset;
    char line[1024];
    while (std::fgets(line, sizeof(line), file)) {
        const size_t length = std::strlen(line);
        updateRevision(revision, line, length);

        const char* text = line;
        if (length >= 3 && std::memcmp(text, "\xEF\xBB\xBF", 3) == 0) {
            text += 3;
        }
        const size_t text_length = std::strcspn(text, "\r\n");
        const bool v2 = text_length == std::strlen(kFusionBeatPlaylistSchemaV2) &&
                        std::memcmp(text, kFusionBeatPlaylistSchemaV2, text_length) == 0;
        const bool v3 = text_length == std::strlen(kFusionBeatPlaylistSchema) &&
                        std::memcmp(text, kFusionBeatPlaylistSchema, text_length) == 0;
        if (v2 || v3) {
            info.favorite_schema = true;
        }
        if (v3) info.gain_schema = true;
    }
    const bool ok = std::feof(file) && !std::ferror(file);
    std::fclose(file);
    if (!ok) return false;

    // Zero is reserved for "no synchronized CSV" in NVS.
    info.revision = revision ? revision : 1;
    return true;
}

} // namespace net
