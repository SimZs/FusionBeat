#include "audio/local_track_info.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <limits>

#include "esp_heap_caps.h"
#include "esp_log.h"

namespace {
constexpr char kTag[] = "fusionbeat_sd_info";
constexpr size_t kProbeBytes = 64 * 1024;
constexpr size_t kOggTailBytes = 256 * 1024;
constexpr size_t kSeekPrerollBytes = 16 * 1024;

uint16_t readLe16(const uint8_t* data) {
    return static_cast<uint16_t>(data[0]) |
           (static_cast<uint16_t>(data[1]) << 8);
}

uint32_t readLe32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) |
           (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) |
           (static_cast<uint32_t>(data[3]) << 24);
}

uint64_t readLe64(const uint8_t* data) {
    return static_cast<uint64_t>(readLe32(data)) |
           (static_cast<uint64_t>(readLe32(data + 4)) << 32);
}

struct OggPage {
    size_t size = 0;
    size_t header_size = 0;
    uint64_t granule = UINT64_MAX;
    uint32_t serial = 0;
    uint32_t sequence = 0;
    uint8_t flags = 0;
    uint16_t completed_packets = 0;
};

bool parseOggPage(const uint8_t* data, size_t available, OggPage& page) {
    if (!data || available < 27 || std::memcmp(data, "OggS", 4) != 0 ||
        data[4] != 0) return false;
    const size_t segment_count = data[26];
    const size_t header_size = 27 + segment_count;
    if (header_size > available) return false;
    size_t payload_size = 0;
    uint16_t completed_packets = 0;
    for (size_t segment = 0; segment < segment_count; ++segment) {
        const uint8_t amount = data[27 + segment];
        payload_size += amount;
        if (amount < 255) ++completed_packets;
    }
    if (payload_size > available - header_size) return false;
    page.size = header_size + payload_size;
    page.header_size = header_size;
    page.granule = readLe64(data + 6);
    page.serial = readLe32(data + 14);
    page.sequence = readLe32(data + 18);
    page.flags = data[5];
    page.completed_packets = completed_packets;
    return true;
}

uint32_t readBe32(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24) |
           (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) |
           static_cast<uint32_t>(data[3]);
}

uint64_t readBe64(const uint8_t* data) {
    return (static_cast<uint64_t>(readBe32(data)) << 32) | readBe32(data + 4);
}

bool seekFile(FILE* file, uint64_t offset) {
    return file && offset <= static_cast<uint64_t>(std::numeric_limits<off_t>::max()) &&
           fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0;
}

uint64_t fileSize(FILE* file) {
    if (!file || fseeko(file, 0, SEEK_END) != 0) return 0;
    const off_t end = ftello(file);
    return end > 0 ? static_cast<uint64_t>(end) : 0;
}

bool extensionIs(const char* path, const char* wanted) {
    if (!path || !wanted) return false;
    const char* actual = std::strrchr(path, '.');
    if (!actual) return false;
    while (*actual && *wanted &&
           std::tolower(static_cast<unsigned char>(*actual)) ==
               std::tolower(static_cast<unsigned char>(*wanted))) {
        ++actual;
        ++wanted;
    }
    return !*actual && !*wanted;
}

uint32_t milliseconds(uint64_t samples, uint32_t sample_rate) {
    if (!samples || !sample_rate) return 0;
    const uint64_t value = samples * 1000ULL / sample_rate;
    return static_cast<uint32_t>(std::min<uint64_t>(value, UINT32_MAX));
}

bool probeFlac(FILE* file, uint64_t size, audio::LocalTrackInfo& info) {
    const size_t amount = static_cast<size_t>(std::min<uint64_t>(size, kProbeBytes));
    auto* data = static_cast<uint8_t*>(heap_caps_malloc(amount, MALLOC_CAP_SPIRAM));
    if (!data || !seekFile(file, 0) || std::fread(data, 1, amount, file) != amount) {
        heap_caps_free(data);
        return false;
    }
    bool okay = false;
    for (size_t i = 0; i + 42 <= amount; ++i) {
        if (std::memcmp(data + i, "fLaC", 4) != 0) continue;
        const uint32_t block_size = (static_cast<uint32_t>(data[i + 5]) << 16) |
                                    (static_cast<uint32_t>(data[i + 6]) << 8) |
                                    data[i + 7];
        if ((data[i + 4] & 0x7f) != 0 || block_size < 34 || i + 8 + 34 > amount) break;
        const uint64_t packed = readBe64(data + i + 18);
        const uint32_t sample_rate = static_cast<uint32_t>(packed >> 44);
        const uint64_t total_samples = packed & 0x0fffffffffULL;
        info.max_frame_size = (static_cast<uint32_t>(data[i + 15]) << 16) |
                              (static_cast<uint32_t>(data[i + 16]) << 8) |
                              data[i + 17];
        size_t metadata = i + 4;
        while (metadata + 4 <= amount) {
            const bool last = (data[metadata] & 0x80U) != 0;
            const uint8_t metadata_type = data[metadata] & 0x7fU;
            const uint32_t metadata_size =
                (static_cast<uint32_t>(data[metadata + 1]) << 16) |
                (static_cast<uint32_t>(data[metadata + 2]) << 8) |
                data[metadata + 3];
            if (metadata_size > amount - metadata - 4) break;
            if (metadata_type == 3) {
                const uint8_t* entries = data + metadata + 4;
                for (uint32_t offset = 0;
                     offset + 18 <= metadata_size &&
                     info.seek_entry_count < audio::LocalTrackInfo::kMaxSeekEntries;
                     offset += 18) {
                    const uint64_t sample = readBe64(entries + offset);
                    const uint64_t stream_offset = readBe64(entries + offset + 8);
                    if (sample == UINT64_MAX) continue;
                    auto& entry = info.seek_entries[info.seek_entry_count++];
                    entry.sample = sample;
                    entry.stream_offset = stream_offset;
                }
            }
            metadata += 4 + metadata_size;
            if (last) {
                info.audio_data_offset = metadata;
                info.audio_data_size = size > metadata ? size - metadata : 0;
                break;
            }
        }
        info.sample_rate = sample_rate;
        info.duration_ms = milliseconds(total_samples, sample_rate);
        info.duration_exact = info.duration_ms != 0;
        okay = info.duration_exact;
        break;
    }
    heap_caps_free(data);
    return okay;
}

bool probeWav(FILE* file, uint64_t size, audio::LocalTrackInfo& info) {
    uint8_t header[12]{};
    if (size < sizeof(header) || !seekFile(file, 0) ||
        std::fread(header, 1, sizeof(header), file) != sizeof(header) ||
        std::memcmp(header, "RIFF", 4) != 0 || std::memcmp(header + 8, "WAVE", 4) != 0) {
        return false;
    }
    uint32_t byte_rate = 0;
    uint32_t sample_rate = 0;
    uint16_t block_align = 0;
    uint64_t data_size = 0;
    uint64_t data_offset = 0;
    for (uint64_t position = 12; position + 8 <= size;) {
        uint8_t chunk[8]{};
        if (!seekFile(file, position) || std::fread(chunk, 1, 8, file) != 8) break;
        const uint32_t chunk_size = readLe32(chunk + 4);
        const uint64_t payload = position + 8;
        if (chunk_size > size - payload) break;
        if (std::memcmp(chunk, "fmt ", 4) == 0 && chunk_size >= 14) {
            uint8_t format[14]{};
            if (seekFile(file, payload) && std::fread(format, 1, sizeof(format), file) ==
                    sizeof(format)) {
                sample_rate = readLe32(format + 4);
                byte_rate = readLe32(format + 8);
                block_align = readLe16(format + 12);
            }
        } else if (std::memcmp(chunk, "data", 4) == 0) {
            data_size = chunk_size;
            data_offset = payload;
        }
        if (byte_rate && data_size) break;
        position = payload + chunk_size + (chunk_size & 1U);
    }
    if (!byte_rate || !data_size) return false;
    info.audio_data_offset = data_offset;
    info.audio_data_size = data_size;
    info.sample_rate = sample_rate;
    info.byte_rate = byte_rate;
    info.block_align = block_align;
    info.duration_ms = static_cast<uint32_t>(std::min<uint64_t>(
        data_size * 1000ULL / byte_rate, UINT32_MAX));
    info.duration_exact = info.duration_ms != 0;
    return info.duration_exact;
}

struct Mp4Atom {
    uint64_t offset = 0;
    uint64_t size = 0;
    size_t header_size = 0;
    uint32_t type = 0;
};

constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint8_t>(d);
}

bool readAtom(FILE* file, uint64_t offset, uint64_t limit, Mp4Atom& atom) {
    uint8_t header[16]{};
    if (offset > limit || limit - offset < 8 || !seekFile(file, offset) ||
        std::fread(header, 1, 8, file) != 8) return false;
    atom = {};
    atom.offset = offset;
    atom.type = readBe32(header + 4);
    atom.size = readBe32(header);
    atom.header_size = 8;
    if (atom.size == 1) {
        if (limit - offset < 16 || std::fread(header + 8, 1, 8, file) != 8) return false;
        atom.size = readBe64(header + 8);
        atom.header_size = 16;
    } else if (atom.size == 0) {
        atom.size = limit - offset;
    }
    return atom.size >= atom.header_size && atom.size <= limit - offset;
}

bool probeMp4(FILE* file, uint64_t size, audio::LocalTrackInfo& info) {
    Mp4Atom moov{};
    for (uint64_t position = 0; position < size;) {
        Mp4Atom atom{};
        if (!readAtom(file, position, size, atom)) return false;
        if (atom.type == fourcc('m', 'o', 'o', 'v')) {
            moov = atom;
            break;
        }
        position += atom.size;
    }
    if (!moov.size) return false;
    const uint64_t end = moov.offset + moov.size;
    for (uint64_t position = moov.offset + moov.header_size; position < end;) {
        Mp4Atom atom{};
        if (!readAtom(file, position, end, atom)) return false;
        if (atom.type == fourcc('m', 'v', 'h', 'd')) {
            uint8_t payload[32]{};
            const size_t wanted = static_cast<size_t>(std::min<uint64_t>(
                sizeof(payload), atom.size - atom.header_size));
            if (wanted < 20 || !seekFile(file, atom.offset + atom.header_size) ||
                std::fread(payload, 1, wanted, file) != wanted) return false;
            uint32_t timescale = 0;
            uint64_t duration = 0;
            if (payload[0] == 1) {
                if (wanted < 32) return false;
                timescale = readBe32(payload + 20);
                duration = readBe64(payload + 24);
            } else {
                timescale = readBe32(payload + 12);
                duration = readBe32(payload + 16);
            }
            if (!timescale || !duration || duration == UINT64_MAX || duration == UINT32_MAX) {
                return false;
            }
            info.duration_ms = static_cast<uint32_t>(std::min<uint64_t>(
                duration * 1000ULL / timescale, UINT32_MAX));
            info.duration_exact = info.duration_ms != 0;
            return info.duration_exact;
        }
        position += atom.size;
    }
    return false;
}

struct Mp3Header {
    uint32_t bitrate = 0;
    uint32_t sample_rate = 0;
    uint32_t frame_size = 0;
    uint16_t samples = 0;
    uint8_t version = 0;
    uint8_t layer = 0;
    bool mono = false;
    bool crc = false;
};

bool parseMp3Header(const uint8_t* data, Mp3Header& parsed) {
    const uint32_t word = readBe32(data);
    if ((word & 0xffe00000U) != 0xffe00000U) return false;
    const uint8_t version_bits = static_cast<uint8_t>((word >> 19) & 3);
    const uint8_t layer_bits = static_cast<uint8_t>((word >> 17) & 3);
    const uint8_t bitrate_index = static_cast<uint8_t>((word >> 12) & 15);
    const uint8_t rate_index = static_cast<uint8_t>((word >> 10) & 3);
    if (version_bits == 1 || layer_bits == 0 || bitrate_index == 0 ||
        bitrate_index == 15 || rate_index == 3) return false;
    static constexpr uint16_t mpeg1[3][14] = {
        {32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448},
        {32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384},
        {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
    };
    static constexpr uint16_t mpeg2[3][14] = {
        {32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256},
        {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
        {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160},
    };
    const uint8_t layer = static_cast<uint8_t>(4 - layer_bits); // I=1, II=2, III=3
    const bool version1 = version_bits == 3;
    const uint32_t bitrate_kbps = (version1 ? mpeg1 : mpeg2)[layer - 1][bitrate_index - 1];
    static constexpr uint32_t rates[3] = {44100, 48000, 32000};
    uint32_t sample_rate = rates[rate_index];
    if (version_bits == 2) sample_rate /= 2;
    else if (version_bits == 0) sample_rate /= 4;
    const uint32_t padding = (word >> 9) & 1;
    uint32_t frame_size = 0;
    if (layer == 1) frame_size = (12 * bitrate_kbps * 1000 / sample_rate + padding) * 4;
    else if (layer == 3 && !version1)
        frame_size = 72 * bitrate_kbps * 1000 / sample_rate + padding;
    else frame_size = 144 * bitrate_kbps * 1000 / sample_rate + padding;
    parsed.bitrate = bitrate_kbps * 1000;
    parsed.sample_rate = sample_rate;
    parsed.frame_size = frame_size;
    parsed.samples = layer == 1 ? 384 : (layer == 3 && !version1 ? 576 : 1152);
    parsed.version = version_bits;
    parsed.layer = layer;
    parsed.mono = ((word >> 6) & 3) == 3;
    parsed.crc = ((word >> 16) & 1) == 0;
    return frame_size >= 4;
}

bool probeMp3(FILE* file, uint64_t size, audio::LocalTrackInfo& info) {
    const size_t amount = static_cast<size_t>(std::min<uint64_t>(size, kProbeBytes));
    auto* data = static_cast<uint8_t*>(heap_caps_malloc(amount, MALLOC_CAP_SPIRAM));
    if (!data || !seekFile(file, 0) || std::fread(data, 1, amount, file) != amount) {
        heap_caps_free(data);
        return false;
    }
    size_t first = 0;
    if (amount >= 10 && std::memcmp(data, "ID3", 3) == 0) {
        first = 10 + ((data[6] & 0x7fU) << 21) + ((data[7] & 0x7fU) << 14) +
                ((data[8] & 0x7fU) << 7) + (data[9] & 0x7fU);
    }
    Mp3Header header{};
    bool found = false;
    for (; first + 8 <= amount; ++first) {
        if (!parseMp3Header(data + first, header)) continue;
        Mp3Header next{};
        if (first + header.frame_size + 4 <= amount &&
            !parseMp3Header(data + first + header.frame_size, next)) continue;
        found = true;
        break;
    }
    if (!found) {
        heap_caps_free(data);
        return false;
    }
    uint64_t audio_bytes = size - first;
    if (audio_bytes >= 128 && seekFile(file, size - 128)) {
        uint8_t id3[3]{};
        if (std::fread(id3, 1, 3, file) == 3 && std::memcmp(id3, "TAG", 3) == 0) {
            audio_bytes -= 128;
        }
    }
    info.audio_data_offset = first;
    info.audio_data_size = audio_bytes;
    uint32_t frames = 0;
    if (header.layer == 3) {
        const size_t side = header.version == 3
            ? (header.mono ? 17 : 32) : (header.mono ? 9 : 17);
        const size_t xing = first + 4 + (header.crc ? 2 : 0) + side;
        if (xing + 12 <= amount &&
            (std::memcmp(data + xing, "Xing", 4) == 0 ||
             std::memcmp(data + xing, "Info", 4) == 0)) {
            const uint32_t flags = readBe32(data + xing + 4);
            size_t cursor = xing + 8;
            if ((flags & 1U) && cursor + 4 <= amount) {
                frames = readBe32(data + cursor);
                cursor += 4;
            }
            if ((flags & 2U) && cursor + 4 <= amount) cursor += 4;
            if ((flags & 4U) && cursor + sizeof(info.mp3_toc) <= amount) {
                std::memcpy(info.mp3_toc, data + cursor, sizeof(info.mp3_toc));
                info.mp3_toc_valid = true;
            }
        }
        const size_t vbri = first + 4 + 32;
        if (!frames && vbri + 18 <= amount && std::memcmp(data + vbri, "VBRI", 4) == 0) {
            frames = readBe32(data + vbri + 14);
        }
    }
    if (frames) {
        info.duration_ms = milliseconds(static_cast<uint64_t>(frames) * header.samples,
                                        header.sample_rate);
        info.duration_exact = info.duration_ms != 0;
    } else if (header.bitrate && audio_bytes) {
        info.duration_ms = static_cast<uint32_t>(std::min<uint64_t>(
            audio_bytes * 8000ULL / header.bitrate, UINT32_MAX));
        info.duration_exact = false;
    }
    heap_caps_free(data);
    return info.duration_ms != 0;
}

bool probeAac(FILE* file, uint64_t size, audio::LocalTrackInfo& info) {
    const size_t amount = static_cast<size_t>(std::min<uint64_t>(size, kProbeBytes));
    auto* data = static_cast<uint8_t*>(heap_caps_malloc(amount, MALLOC_CAP_SPIRAM));
    if (!data || !seekFile(file, 0) || std::fread(data, 1, amount, file) != amount) {
        heap_caps_free(data);
        return false;
    }
    static constexpr uint32_t rates[] = {
        96000, 88200, 64000, 48000, 44100, 32000, 24000,
        22050, 16000, 12000, 11025, 8000, 7350,
    };
    bool okay = false;
    uint8_t expected_profile = 0;
    uint8_t expected_channels = 0;
    uint8_t expected_rate_index = 0;
    for (size_t i = 0; i + 7 <= amount; ++i) {
        if (data[i] != 0xff || (data[i + 1] & 0xf6) != 0xf0) continue;
        const uint8_t rate_index = (data[i + 2] >> 2) & 0x0f;
        const uint32_t frame_size = ((data[i + 3] & 3U) << 11) |
                                    (static_cast<uint32_t>(data[i + 4]) << 3) |
                                    (data[i + 5] >> 5);
        if (rate_index >= sizeof(rates) / sizeof(rates[0]) || frame_size < 7) continue;
        const uint8_t profile = static_cast<uint8_t>((data[i + 2] >> 6) & 3U);
        const uint8_t channels = static_cast<uint8_t>(((data[i + 2] & 1U) << 2) |
                                                      (data[i + 3] >> 6));
        if (channels && size > i) {
            info.audio_data_offset = i;
            info.audio_data_size = size - i;
            info.sample_rate = rates[rate_index];
            expected_profile = profile;
            expected_channels = channels;
            expected_rate_index = rate_index;
            okay = true;
        }
        break;
    }
    if (!okay) {
        heap_caps_free(data);
        return false;
    }

    // ADTS has no global duration field and a single frame is a particularly
    // poor VBR estimator. Sample several small, evenly distributed windows;
    // this keeps first-open latency bounded while producing a useful duration
    // and byte/time mapping for direct frame-safe seeking.
    uint64_t sampled_bytes = 0;
    uint64_t sampled_samples = 0;
    auto collect_frames = [&](const uint8_t* bytes, size_t length) {
        for (size_t offset = 0; offset + 14 <= length;) {
            if (bytes[offset] != 0xff || (bytes[offset + 1] & 0xf6U) != 0xf0U) {
                ++offset;
                continue;
            }
            const uint8_t rate_index = (bytes[offset + 2] >> 2) & 0x0fU;
            const uint8_t profile = static_cast<uint8_t>((bytes[offset + 2] >> 6) & 3U);
            const uint8_t channels = static_cast<uint8_t>(
                ((bytes[offset + 2] & 1U) << 2) | (bytes[offset + 3] >> 6));
            const uint32_t frame_size = ((bytes[offset + 3] & 3U) << 11) |
                                        (static_cast<uint32_t>(bytes[offset + 4]) << 3) |
                                        (bytes[offset + 5] >> 5);
            if (rate_index != expected_rate_index || profile != expected_profile ||
                channels != expected_channels || frame_size < 7 ||
                offset + frame_size + 7 > length) {
                ++offset;
                continue;
            }
            const size_t next = offset + frame_size;
            const uint8_t next_rate = (bytes[next + 2] >> 2) & 0x0fU;
            const uint8_t next_profile = static_cast<uint8_t>((bytes[next + 2] >> 6) & 3U);
            const uint8_t next_channels = static_cast<uint8_t>(
                ((bytes[next + 2] & 1U) << 2) | (bytes[next + 3] >> 6));
            if (bytes[next] != 0xff || (bytes[next + 1] & 0xf6U) != 0xf0U ||
                next_rate != expected_rate_index || next_profile != expected_profile ||
                next_channels != expected_channels) {
                ++offset;
                continue;
            }
            sampled_bytes += frame_size;
            sampled_samples += static_cast<uint64_t>((bytes[offset + 6] & 3U) + 1) * 1024;
            offset = next;
        }
    };
    constexpr unsigned kSampleWindows = 8;
    constexpr size_t kSampleWindowBytes = 16 * 1024;
    auto* sample = static_cast<uint8_t*>(
        heap_caps_malloc(kSampleWindowBytes, MALLOC_CAP_SPIRAM));
    if (sample && info.audio_data_size > kSampleWindowBytes) {
        const uint64_t travel = info.audio_data_size - kSampleWindowBytes;
        for (unsigned window = 0; window < kSampleWindows; ++window) {
            const uint64_t relative = travel * (window * 2ULL + 1) /
                                      (kSampleWindows * 2ULL);
            const uint64_t start = info.audio_data_offset + relative;
            if (!seekFile(file, start)) continue;
            const size_t got = std::fread(sample, 1, kSampleWindowBytes, file);
            if (got >= 14) collect_frames(sample, got);
        }
    }
    heap_caps_free(sample);
    // Very small files cannot provide distributed windows. In that case the
    // already-read head remains the best bounded estimate.
    if (!sampled_bytes) collect_frames(data, amount);
    if (sampled_bytes && sampled_samples) {
        info.byte_rate = static_cast<uint32_t>(std::min<uint64_t>(
            sampled_bytes * info.sample_rate / sampled_samples, UINT32_MAX));
        info.duration_ms = static_cast<uint32_t>(std::min<uint64_t>(
            info.audio_data_size * sampled_samples * 1000ULL /
                sampled_bytes / info.sample_rate,
            UINT32_MAX));
        info.duration_exact = false;
    }
    heap_caps_free(data);
    return info.duration_ms != 0;
}

bool probeOgg(FILE* file, uint64_t size, audio::LocalTrackInfo& info) {
    const size_t head_amount = static_cast<size_t>(std::min<uint64_t>(size, kProbeBytes));
    auto* head = static_cast<uint8_t*>(heap_caps_malloc(head_amount, MALLOC_CAP_SPIRAM));
    if (!head || !seekFile(file, 0) ||
        std::fread(head, 1, head_amount, file) != head_amount) {
        heap_caps_free(head);
        return false;
    }
    uint32_t sample_rate = 0;
    uint16_t pre_skip = 0;
    uint32_t stream_serial = 0;
    unsigned header_packets = 0;
    bool stream_found = false;
    OggPage first_page{};
    if (parseOggPage(head, head_amount, first_page)) {
        const uint8_t* payload = head + first_page.header_size;
        const size_t payload_size = first_page.size - first_page.header_size;
        if (payload_size >= 19 && std::memcmp(payload, "OpusHead", 8) == 0) {
            sample_rate = 48000;
            pre_skip = readLe16(payload + 10);
            header_packets = 2;
            stream_found = true;
        } else if (payload_size >= 16 && payload[0] == 1 &&
                   std::memcmp(payload + 1, "vorbis", 6) == 0) {
            sample_rate = readLe32(payload + 12);
            header_packets = 3;
            stream_found = true;
        }
        stream_serial = first_page.serial;
    }
    if (!stream_found || !sample_rate) {
        heap_caps_free(head);
        return false;
    }

    size_t prefix_size = 0;
    unsigned completed_headers = 0;
    for (size_t position = 0; position + 27 <= head_amount;) {
        OggPage page{};
        if (!parseOggPage(head + position, head_amount - position, page) ||
            page.serial != stream_serial) break;
        completed_headers += page.completed_packets;
        position += page.size;
        if (completed_headers >= header_packets) {
            prefix_size = position;
            break;
        }
    }
    heap_caps_free(head);
    if (!prefix_size || prefix_size >= size) return false;

    info.sample_rate = sample_rate;
    info.ogg_pre_skip = pre_skip;
    info.ogg_serial = stream_serial;
    info.audio_data_offset = prefix_size;
    info.audio_data_size = size - prefix_size;

    const size_t tail_amount = static_cast<size_t>(std::min<uint64_t>(size, kOggTailBytes));
    auto* tail = static_cast<uint8_t*>(heap_caps_malloc(tail_amount, MALLOC_CAP_SPIRAM));
    if (!tail || !seekFile(file, size - tail_amount) ||
        std::fread(tail, 1, tail_amount, file) != tail_amount) {
        heap_caps_free(tail);
        return false;
    }
    uint64_t granule = 0;
    for (size_t i = 0; i + 27 <= tail_amount; ++i) {
        if (std::memcmp(tail + i, "OggS", 4) != 0) continue;
        OggPage page{};
        if (!parseOggPage(tail + i, tail_amount - i, page) ||
            page.serial != stream_serial) continue;
        if (page.granule != UINT64_MAX) granule = std::max(granule, page.granule);
        i += page.size - 1;
    }
    heap_caps_free(tail);
    if (granule <= pre_skip) return false;
    info.duration_ms = milliseconds(granule - pre_skip, sample_rate);
    info.duration_exact = info.duration_ms != 0;
    return info.duration_exact;
}

bool compatibleMp3Headers(const Mp3Header& first, const Mp3Header& second) {
    return first.version == second.version && first.layer == second.layer &&
           first.sample_rate == second.sample_rate;
}

struct AacHeader {
    uint32_t sample_rate = 0;
    uint32_t frame_size = 0;
    uint8_t profile = 0;
    uint8_t channel_config = 0;
};

bool parseAacHeader(const uint8_t* data, AacHeader& parsed) {
    if (!data || data[0] != 0xff || (data[1] & 0xf6U) != 0xf0U) return false;
    static constexpr uint32_t rates[] = {
        96000, 88200, 64000, 48000, 44100, 32000, 24000,
        22050, 16000, 12000, 11025, 8000, 7350,
    };
    const uint8_t rate_index = (data[2] >> 2) & 0x0fU;
    if (rate_index >= sizeof(rates) / sizeof(rates[0])) return false;
    const uint32_t frame_size = ((data[3] & 3U) << 11) |
                                (static_cast<uint32_t>(data[4]) << 3) |
                                (data[5] >> 5);
    const uint8_t header_size = (data[1] & 1U) ? 7 : 9;
    if (frame_size < header_size) return false;
    parsed.sample_rate = rates[rate_index];
    parsed.frame_size = frame_size;
    parsed.profile = static_cast<uint8_t>((data[2] >> 6) & 3U);
    parsed.channel_config = static_cast<uint8_t>(((data[2] & 1U) << 2) |
                                                 (data[3] >> 6));
    return parsed.channel_config != 0;
}

bool compatibleAacHeaders(const AacHeader& first, const AacHeader& second) {
    return first.sample_rate == second.sample_rate &&
           first.profile == second.profile &&
           first.channel_config == second.channel_config;
}

bool findAacSeekPoint(FILE* file, const audio::LocalTrackInfo& info,
                      uint32_t requested_ms, audio::LocalSeekPoint& point) {
    if (!file || !requested_ms || !info.duration_ms || !info.audio_data_size ||
        requested_ms >= info.duration_ms) return false;
    const uint64_t audio_end = info.audio_data_offset + info.audio_data_size;
    const uint64_t target = info.audio_data_offset +
        info.audio_data_size * requested_ms / info.duration_ms;
    const uint64_t scan_begin = target > info.audio_data_offset + kSeekPrerollBytes
        ? target - kSeekPrerollBytes : info.audio_data_offset;
    const size_t amount = static_cast<size_t>(std::min<uint64_t>(
        kProbeBytes, audio_end - scan_begin));
    auto* data = static_cast<uint8_t*>(heap_caps_malloc(amount, MALLOC_CAP_SPIRAM));
    if (!data || !seekFile(file, scan_begin) ||
        std::fread(data, 1, amount, file) != amount) {
        heap_caps_free(data);
        return false;
    }
    bool found = false;
    AacHeader header{};
    for (size_t offset = 0; offset + 14 <= amount; ++offset) {
        if (!parseAacHeader(data + offset, header) ||
            offset + header.frame_size + 7 > amount) continue;
        AacHeader next{};
        if (!parseAacHeader(data + offset + header.frame_size, next) ||
            !compatibleAacHeaders(header, next)) continue;
        const uint64_t candidate = scan_begin + offset;
        if (candidate > target && found) break;
        point.file_offset = candidate;
        const uint64_t before_target = target > candidate ? target - candidate : 0;
        const uint64_t preroll_ms = info.byte_rate
            ? before_target * 1000ULL / info.byte_rate : 0;
        point.position_ms = requested_ms > preroll_ms
            ? requested_ms - static_cast<uint32_t>(preroll_ms) : 0;
        found = true;
        if (candidate >= target) break;
    }
    heap_caps_free(data);
    return found;
}

bool findOggSeekPoint(FILE* file, const audio::LocalTrackInfo& info,
                      uint32_t requested_ms, audio::LocalSeekPoint& point) {
    if (!file || !requested_ms || !info.duration_ms || !info.sample_rate ||
        !info.audio_data_offset || !info.audio_data_size ||
        requested_ms >= info.duration_ms) return false;
    const uint64_t file_end = info.audio_data_offset + info.audio_data_size;
    const uint64_t target_granule = info.ogg_pre_skip +
        static_cast<uint64_t>(requested_ms) * info.sample_rate / 1000;
    const uint64_t end_granule = info.ogg_pre_skip +
        static_cast<uint64_t>(info.duration_ms) * info.sample_rate / 1000;
    constexpr size_t kScanBytes = 128 * 1024;
    auto* data = static_cast<uint8_t*>(
        heap_caps_malloc(kScanBytes, MALLOC_CAP_SPIRAM));
    if (!data) return false;

    uint64_t low_offset = info.audio_data_offset;
    uint64_t high_offset = file_end;
    uint64_t low_granule = info.ogg_pre_skip;
    uint64_t high_granule = std::max<uint64_t>(end_granule, target_granule + 1);
    uint64_t best_granule = 0;
    bool found = false;
    for (unsigned iteration = 0; iteration < 6 && low_offset < high_offset;
         ++iteration) {
        const uint64_t granule_span = high_granule > low_granule
            ? high_granule - low_granule : 1;
        const uint64_t wanted_span = target_granule > low_granule
            ? target_granule - low_granule : 0;
        uint64_t estimate = low_offset +
            (high_offset - low_offset) * wanted_span / granule_span;
        if (estimate >= file_end) estimate = file_end - 1;
        const uint64_t lead = kScanBytes / 4;
        const uint64_t scan_begin = estimate > info.audio_data_offset + lead
            ? estimate - lead : info.audio_data_offset;
        const size_t amount = static_cast<size_t>(std::min<uint64_t>(
            kScanBytes, file_end - scan_begin));
        if (amount < 54 || !seekFile(file, scan_begin) ||
            std::fread(data, 1, amount, file) != amount) break;

        bool have_previous = false;
        uint64_t previous_granule = 0;
        uint64_t below_granule = 0;
        uint64_t below_offset = 0;
        uint64_t above_granule = UINT64_MAX;
        uint64_t above_offset = 0;
        for (size_t offset = 0; offset + 27 <= amount;) {
            if (std::memcmp(data + offset, "OggS", 4) != 0) {
                ++offset;
                continue;
            }
            OggPage page{};
            if (!parseOggPage(data + offset, amount - offset, page)) {
                ++offset;
                continue;
            }
            const uint64_t absolute = scan_begin + offset;
            if (page.serial == info.ogg_serial && page.granule != UINT64_MAX) {
                if (have_previous && previous_granule <= target_granule &&
                    !(page.flags & 1U) && absolute > info.audio_data_offset &&
                    (!found || previous_granule > best_granule)) {
                    point.file_offset = absolute;
                    point.prefix_size = info.audio_data_offset;
                    point.position_ms = previous_granule > info.ogg_pre_skip
                        ? milliseconds(previous_granule - info.ogg_pre_skip,
                                       info.sample_rate)
                        : 0;
                    best_granule = previous_granule;
                    found = true;
                }
                if (page.granule <= target_granule &&
                    page.granule >= below_granule) {
                    below_granule = page.granule;
                    below_offset = absolute;
                } else if (page.granule > target_granule &&
                           page.granule < above_granule) {
                    above_granule = page.granule;
                    above_offset = absolute;
                }
                previous_granule = page.granule;
                have_previous = true;
            }
            offset += page.size;
        }
        if (found && target_granule - best_granule <= info.sample_rate * 2ULL) {
            break;
        }
        if (below_offset) {
            low_offset = below_offset + 1;
            low_granule = below_granule + 1;
        }
        if (above_offset) {
            high_offset = above_offset;
            high_granule = above_granule;
        }
        if (!below_offset && !above_offset) break;
    }
    heap_caps_free(data);
    return found;
}

uint8_t flacCrc8(const uint8_t* data, size_t size) {
    uint8_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = static_cast<uint8_t>((crc & 0x80U)
                ? (crc << 1) ^ 0x07U : crc << 1);
        }
    }
    return crc;
}

bool decodeUtf8Integer(const uint8_t* data, size_t available,
                       uint64_t& value, size_t& used) {
    if (!data || !available) return false;
    const uint8_t lead = data[0];
    if ((lead & 0x80U) == 0) {
        value = lead;
        used = 1;
        return true;
    }
    unsigned count = 0;
    for (uint8_t mask = 0x80U; lead & mask; mask >>= 1) ++count;
    if (count < 2 || count > 7 || count > available) return false;
    value = lead & static_cast<uint8_t>(0x7fU >> count);
    for (unsigned i = 1; i < count; ++i) {
        if ((data[i] & 0xc0U) != 0x80U) return false;
        value = (value << 6) | (data[i] & 0x3fU);
    }
    used = count;
    return true;
}

bool parseFlacFrameHeader(const uint8_t* data, size_t available,
                          uint32_t stream_rate, uint64_t& sample_number) {
    if (!data || available < 8 || data[0] != 0xff ||
        (data[1] & 0xfcU) != 0xf8U || (data[1] & 0x02U)) return false;
    const uint8_t block_code = data[2] >> 4;
    const uint8_t rate_code = data[2] & 0x0fU;
    const uint8_t channel = data[3] >> 4;
    const uint8_t sample_size = (data[3] >> 1) & 7U;
    if (!block_code || rate_code == 15 || channel > 10 ||
        sample_size == 3 || sample_size == 7 || (data[3] & 1U)) return false;
    uint64_t coded_number = 0;
    size_t coded_size = 0;
    if (!decodeUtf8Integer(data + 4, available - 4, coded_number, coded_size)) {
        return false;
    }
    size_t cursor = 4 + coded_size;
    uint32_t block_size = 0;
    if (block_code == 1) block_size = 192;
    else if (block_code >= 2 && block_code <= 5)
        block_size = 576U << (block_code - 2);
    else if (block_code == 6) {
        if (cursor + 1 >= available) return false;
        block_size = static_cast<uint32_t>(data[cursor++]) + 1;
    } else if (block_code == 7) {
        if (cursor + 2 >= available) return false;
        block_size = ((static_cast<uint32_t>(data[cursor]) << 8) |
                      data[cursor + 1]) + 1;
        cursor += 2;
    } else {
        block_size = 256U << (block_code - 8);
    }
    if (rate_code == 12) cursor += 1;
    else if (rate_code == 13 || rate_code == 14) cursor += 2;
    if (cursor >= available || flacCrc8(data, cursor + 1) != 0) return false;
    const bool variable_block = (data[1] & 1U) != 0;
    sample_number = variable_block ? coded_number : coded_number * block_size;
    return stream_rate != 0;
}

bool findFlacSeekTablePoint(FILE* file, const audio::LocalTrackInfo& info,
                            uint64_t target_sample,
                            audio::LocalSeekPoint& point) {
    if (info.seek_entry_count) {
        bool found = false;
        for (uint16_t index = 0; index < info.seek_entry_count; ++index) {
            const auto& entry = info.seek_entries[index];
            if (entry.sample > target_sample) break;
            if (entry.stream_offset >= info.audio_data_size) continue;
            point.file_offset = info.audio_data_offset + entry.stream_offset;
            point.prefix_size = info.audio_data_offset;
            point.position_ms = milliseconds(entry.sample, info.sample_rate);
            found = true;
        }
        return found;
    }
    if (!file || info.audio_data_offset < 8) return false;
    const size_t head_size = static_cast<size_t>(std::min<uint64_t>(
        info.audio_data_offset, kProbeBytes));
    auto* head = static_cast<uint8_t*>(heap_caps_malloc(head_size, MALLOC_CAP_SPIRAM));
    if (!head || !seekFile(file, 0) ||
        std::fread(head, 1, head_size, file) != head_size) {
        heap_caps_free(head);
        return false;
    }
    uint64_t marker = 0;
    bool marker_found = false;
    for (size_t i = 0; i + 4 <= head_size; ++i) {
        if (std::memcmp(head + i, "fLaC", 4) == 0) {
            marker = i;
            marker_found = true;
            break;
        }
    }
    if (!marker_found) {
        heap_caps_free(head);
        return false;
    }

    bool found = false;
    for (uint64_t position = marker + 4;
         position + 4 <= info.audio_data_offset;) {
        // STREAMINFO and SEEKTABLE normally fit in the already-read FLAC
        // prefix. Parse them from that single block instead of issuing an SD
        // seek/read for every 18-byte entry. On a shared display/SD SPI bus the
        // difference is visible to the user.
        if (position + 4 > head_size) break;
        const uint8_t* header = head + position;
        const bool last = (header[0] & 0x80U) != 0;
        const uint8_t type = header[0] & 0x7fU;
        const uint32_t size = (static_cast<uint32_t>(header[1]) << 16) |
                              (static_cast<uint32_t>(header[2]) << 8) |
                              header[3];
        if (size > info.audio_data_offset - position - 4 ||
            position + 4 + size > head_size) break;
        if (type == 3 && size >= 18) {
            for (uint32_t offset = 0; offset + 18 <= size; offset += 18) {
                const uint8_t* entry = head + position + 4 + offset;
                const uint64_t sample = readBe64(entry);
                if (sample == UINT64_MAX || sample > target_sample) break;
                const uint64_t stream_offset = readBe64(entry + 8);
                if (stream_offset >= info.audio_data_size) continue;
                point.file_offset = info.audio_data_offset + stream_offset;
                point.prefix_size = info.audio_data_offset;
                point.position_ms = milliseconds(sample, info.sample_rate);
                found = true;
            }
        }
        position += 4 + size;
        if (last) break;
    }
    heap_caps_free(head);
    return found;
}

bool findFlacSeekPoint(FILE* file, const audio::LocalTrackInfo& info,
                       uint32_t requested_ms, audio::LocalSeekPoint& point) {
    if (!file || !requested_ms || !info.duration_ms || !info.sample_rate ||
        !info.audio_data_size || requested_ms >= info.duration_ms) return false;
    const uint64_t target_sample =
        static_cast<uint64_t>(requested_ms) * info.sample_rate / 1000;
    if (findFlacSeekTablePoint(file, info, target_sample, point)) return true;

    const uint64_t audio_end = info.audio_data_offset + info.audio_data_size;
    const uint64_t total_samples =
        static_cast<uint64_t>(info.duration_ms) * info.sample_rate / 1000;
    const size_t scan_capacity = std::min<size_t>(
        64 * 1024, std::max<size_t>(16 * 1024,
                                   static_cast<size_t>(info.max_frame_size) * 4));
    auto* data = static_cast<uint8_t*>(
        heap_caps_malloc(scan_capacity, MALLOC_CAP_SPIRAM));
    if (!data) return false;

    uint64_t low_offset = info.audio_data_offset;
    uint64_t high_offset = audio_end;
    uint64_t low_sample = 0;
    uint64_t high_sample = std::max<uint64_t>(total_samples, target_sample + 1);
    bool found = false;
    uint64_t best_distance = UINT64_MAX;
    for (unsigned iteration = 0; iteration < 5 && low_offset < high_offset;
         ++iteration) {
        const uint64_t sample_span = high_sample > low_sample
            ? high_sample - low_sample : 1;
        const uint64_t wanted_span = target_sample > low_sample
            ? target_sample - low_sample : 0;
        uint64_t estimate = low_offset +
            (high_offset - low_offset) * wanted_span / sample_span;
        if (estimate >= audio_end) estimate = audio_end - 1;
        const uint64_t lead = scan_capacity / 4;
        const uint64_t scan_begin = estimate > info.audio_data_offset + lead
            ? estimate - lead : info.audio_data_offset;
        const size_t amount = static_cast<size_t>(std::min<uint64_t>(
            scan_capacity, audio_end - scan_begin));
        if (amount < 16 || !seekFile(file, scan_begin) ||
            std::fread(data, 1, amount, file) != amount) break;

        bool saw_below = false;
        bool saw_above = false;
        uint64_t below_sample = 0;
        uint64_t below_offset = 0;
        uint64_t above_sample = UINT64_MAX;
        uint64_t above_offset = 0;
        for (size_t offset = 0; offset + 16 <= amount; ++offset) {
            uint64_t sample = 0;
            if (!parseFlacFrameHeader(data + offset, amount - offset,
                                      info.sample_rate, sample)) continue;
            if (sample <= target_sample) {
                if (!saw_below || sample > below_sample) {
                    saw_below = true;
                    below_sample = sample;
                    below_offset = scan_begin + offset;
                }
            } else if (!saw_above || sample < above_sample) {
                saw_above = true;
                above_sample = sample;
                above_offset = scan_begin + offset;
            }
        }
        if (saw_below) {
            const uint64_t distance = target_sample - below_sample;
            if (distance < best_distance) {
                best_distance = distance;
                point.file_offset = below_offset;
                point.prefix_size = info.audio_data_offset;
                point.position_ms = milliseconds(below_sample, info.sample_rate);
                found = true;
            }
            if (saw_above || distance <= info.sample_rate / 2) break;
            low_offset = below_offset + 1;
            low_sample = below_sample + 1;
        }
        if (saw_above) {
            high_offset = above_offset;
            high_sample = above_sample;
        }
        if (!saw_below && !saw_above) break;
    }
    heap_caps_free(data);
    return found;
}

bool findWavSeekPoint(const audio::LocalTrackInfo& info, uint32_t requested_ms,
                      audio::LocalSeekPoint& point) {
    if (!requested_ms || !info.duration_ms || !info.audio_data_size ||
        !info.audio_data_offset || !info.byte_rate ||
        requested_ms >= info.duration_ms) return false;
    uint64_t byte_offset = static_cast<uint64_t>(requested_ms) *
                           info.byte_rate / 1000;
    const uint16_t alignment = std::max<uint16_t>(info.block_align, 1);
    byte_offset -= byte_offset % alignment;
    if (byte_offset >= info.audio_data_size) return false;
    point.file_offset = info.audio_data_offset + byte_offset;
    point.prefix_size = info.audio_data_offset;
    point.position_ms = static_cast<uint32_t>(
        byte_offset * 1000ULL / info.byte_rate);
    return true;
}

bool findMp3SeekPoint(FILE* file, const audio::LocalTrackInfo& info,
                      uint32_t requested_ms, audio::LocalSeekPoint& point) {
    if (!file || !requested_ms || !info.duration_ms ||
        !info.audio_data_size || requested_ms >= info.duration_ms) return false;

    uint64_t target_offset = info.audio_data_offset +
        info.audio_data_size * requested_ms / info.duration_ms;

    // The initial probe already cached Xing's 100-entry VBR table. Avoid
    // rereading the first frame on every seek.
    if (info.mp3_toc_valid) {
        const uint64_t scaled_percent =
            static_cast<uint64_t>(requested_ms) * 10000 / info.duration_ms;
        const size_t index = static_cast<size_t>(std::min<uint64_t>(
            scaled_percent / 100, 99));
        const uint32_t fraction = static_cast<uint32_t>(scaled_percent % 100);
        const uint32_t begin = info.mp3_toc[index];
        const uint32_t end = index < 99 ? info.mp3_toc[index + 1] : 256;
        if (end >= begin) {
            const uint32_t interpolated =
                begin * 100 + (end - begin) * fraction;
            target_offset = info.audio_data_offset +
                info.audio_data_size * interpolated / 25600ULL;
        }
    }

    const uint64_t audio_end = info.audio_data_offset + info.audio_data_size;
    if (target_offset >= audio_end) target_offset = audio_end - 1;
    const uint64_t scan_begin = target_offset > info.audio_data_offset + kSeekPrerollBytes
        ? target_offset - kSeekPrerollBytes : info.audio_data_offset;
    const size_t scan_amount = static_cast<size_t>(std::min<uint64_t>(
        kSeekPrerollBytes + 8 * 1024ULL, audio_end - scan_begin));
    auto* data = static_cast<uint8_t*>(heap_caps_malloc(scan_amount, MALLOC_CAP_SPIRAM));
    if (!data || !seekFile(file, scan_begin) ||
        std::fread(data, 1, scan_amount, file) != scan_amount) {
        heap_caps_free(data);
        return false;
    }

    bool found = false;
    Mp3Header header{};
    for (size_t offset = 0; offset + 8 <= scan_amount; ++offset) {
        if (!parseMp3Header(data + offset, header) ||
            offset + header.frame_size + 4 > scan_amount) continue;
        Mp3Header next{};
        if (!parseMp3Header(data + offset + header.frame_size, next) ||
            !compatibleMp3Headers(header, next)) continue;
        point.file_offset = scan_begin + offset;
        const uint64_t preroll_bytes = target_offset > point.file_offset
            ? target_offset - point.file_offset : 0;
        const uint64_t preroll_ms = header.bitrate
            ? preroll_bytes * 8000ULL / header.bitrate : 0;
        point.position_ms = requested_ms > preroll_ms
            ? requested_ms - static_cast<uint32_t>(preroll_ms) : 0;
        found = true;
        break;
    }
    heap_caps_free(data);
    return found;
}
} // namespace

namespace audio {

bool probeLocalTrack(FILE* file, const char* path, LocalTrackInfo& info) {
    info = {};
    info.file_size = fileSize(file);
    if (!info.file_size) {
        seekFile(file, 0);
        return false;
    }
    info.audio_data_size = info.file_size;
    bool found = false;
    if (extensionIs(path, ".flac")) found = probeFlac(file, info.file_size, info);
    else if (extensionIs(path, ".wav")) found = probeWav(file, info.file_size, info);
    else if (extensionIs(path, ".m4a")) found = probeMp4(file, info.file_size, info);
    else if (extensionIs(path, ".mp3")) found = probeMp3(file, info.file_size, info);
    else if (extensionIs(path, ".aac")) found = probeAac(file, info.file_size, info);
    else if (extensionIs(path, ".ogg") || extensionIs(path, ".opus")) {
        found = probeOgg(file, info.file_size, info);
    }
    seekFile(file, 0);
    if (found) {
        ESP_LOGI(kTag, "duration=%lu ms (%s): %s",
                 static_cast<unsigned long>(info.duration_ms),
                 info.duration_exact ? "exact" : "estimated", path ? path : "");
    } else {
        ESP_LOGW(kTag, "duration unavailable: %s", path ? path : "");
    }
    return found;
}

bool findLocalSeekPoint(FILE* file, const char* path, const LocalTrackInfo& info,
                        uint32_t requested_ms, LocalSeekPoint& point) {
    point = {};
    if (extensionIs(path, ".mp3")) {
        return findMp3SeekPoint(file, info, requested_ms, point);
    }
    if (extensionIs(path, ".aac")) {
        return findAacSeekPoint(file, info, requested_ms, point);
    }
    if (extensionIs(path, ".flac")) {
        return findFlacSeekPoint(file, info, requested_ms, point);
    }
    if (extensionIs(path, ".wav")) {
        return findWavSeekPoint(info, requested_ms, point);
    }
    if (extensionIs(path, ".ogg") || extensionIs(path, ".opus")) {
        return findOggSeekPoint(file, info, requested_ms, point);
    }
    return false;
}

} // namespace audio
