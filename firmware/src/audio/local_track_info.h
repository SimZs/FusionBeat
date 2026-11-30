#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace audio {

struct LocalTrackInfo {
    struct SeekEntry {
        uint64_t sample = 0;
        uint64_t stream_offset = 0;
    };
    static constexpr size_t kMaxSeekEntries = 128;

    uint64_t file_size = 0;
    uint64_t audio_data_offset = 0;
    uint64_t audio_data_size = 0;
    uint32_t duration_ms = 0;
    uint32_t sample_rate = 0;
    uint32_t byte_rate = 0;
    uint32_t max_frame_size = 0;
    uint32_t ogg_serial = 0;
    uint16_t block_align = 0;
    uint16_t seek_entry_count = 0;
    uint16_t ogg_pre_skip = 0;
    bool mp3_toc_valid = false;
    bool duration_exact = false;
    uint8_t mp3_toc[100]{};
    SeekEntry seek_entries[kMaxSeekEntries]{};
};

struct LocalSeekPoint {
    uint64_t file_offset = 0;
    // Some containers need their original stream header before decoding can
    // resume at file_offset. When non-zero the reader exposes
    // [0, prefix_size) followed by [file_offset, EOF) without modifying the
    // SD file.
    uint64_t prefix_size = 0;
    uint32_t position_ms = 0;
};

// Probes container/header information and always rewinds the file.
bool probeLocalTrack(FILE* file, const char* path, LocalTrackInfo& info);

// Finds a decoder-safe compressed-frame boundary near the requested time.
// Returns false when a format cannot yet be entered in the middle; callers can
// then fall back to decoding from the beginning without changing UI semantics.
// The file position is unspecified on return.
bool findLocalSeekPoint(FILE* file, const char* path, const LocalTrackInfo& info,
                        uint32_t requested_ms, LocalSeekPoint& point);

} // namespace audio
