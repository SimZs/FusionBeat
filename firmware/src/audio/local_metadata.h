#pragma once

#include <cstddef>
#include <cstdio>
#include <cstdint>

namespace audio {

// Common local-file tags. Keeping this independent of LVGL and the decoder
// lets SD, future DLNA playback and cover-art lookup share the same parser.
struct LocalMetadata {
    char title[96]{};
    char artist[96]{};
    char album[96]{};

    bool empty() const { return !title[0] && !artist[0] && !album[0]; }
};

bool parseVorbisComments(const uint8_t* data, size_t length, LocalMetadata& metadata);

// Reads tags from an already-open seekable file and always rewinds it before
// returning. Unknown or malformed tags are ignored; audio playback can still
// continue normally.
bool readLocalMetadata(FILE* file, const char* path, LocalMetadata& metadata);

// Formats the compact line used by the player UI. If the file contains no
// usable tags, the filename (without its extension) is used as a fallback.
void formatLocalMetadata(const LocalMetadata& metadata, const char* fallback_name,
                         char* output, size_t capacity);

} // namespace audio
