#include "audio/sd_player.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>

#include "app/event_bus.h"
#include "audio/decoder_registry.h"
#include "audio/local_metadata.h"
#include "audio/local_track_info.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "hal/hardware_config.h"
#include "hal/shared_spi_lock.h"

namespace {
constexpr char kTag[] = "fusionbeat_sd_audio";
constexpr char kLoudnessTag[] = "fusionbeat_loudness";
constexpr float kLoudnessProbeTargetLufs = -18.0f;
constexpr float kLoudnessMinimumGainDb = -15.0f;
constexpr float kLoudnessMaximumGainDb = 6.0f;
constexpr float kLimiterCeilingDbfs = -1.0f;
constexpr size_t kFileReadBytes = 8 * 1024;
constexpr size_t kDecodedBufferBytes = 16 * 1024;
constexpr size_t kStereoBufferBytes = 32 * 1024;
constexpr size_t kMaxDecodedBufferBytes = 128 * 1024;
constexpr size_t kMaxStereoBufferBytes = 256 * 1024;
constexpr size_t kMaxCompressedBufferBytes = 128 * 1024;
constexpr size_t kMaxM4aMoovBytes = 2 * 1024 * 1024;
constexpr int64_t kDecoderYieldIntervalUs = 200000;

constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint8_t>(d);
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

void writeBe32(uint8_t* data, uint32_t value) {
    data[0] = static_cast<uint8_t>(value >> 24);
    data[1] = static_cast<uint8_t>(value >> 16);
    data[2] = static_cast<uint8_t>(value >> 8);
    data[3] = static_cast<uint8_t>(value);
}

void writeBe64(uint8_t* data, uint64_t value) {
    writeBe32(data, static_cast<uint32_t>(value >> 32));
    writeBe32(data + 4, static_cast<uint32_t>(value));
}

struct Mp4Atom {
    uint64_t offset = 0;
    uint64_t size = 0;
    uint32_t type = 0;
    size_t header_size = 0;
};

bool seekFile(FILE* file, uint64_t offset) {
    if (!file || offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) {
        return false;
    }
    return fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0;
}

bool readFileAtom(FILE* file, uint64_t offset, uint64_t file_size, Mp4Atom& atom) {
    if (offset > file_size || file_size - offset < 8 || !seekFile(file, offset)) {
        return false;
    }
    uint8_t header[16]{};
    if (std::fread(header, 1, 8, file) != 8) return false;
    const uint32_t size32 = readBe32(header);
    atom = {};
    atom.offset = offset;
    atom.type = readBe32(header + 4);
    atom.header_size = 8;
    if (size32 == 1) {
        if (file_size - offset < 16 || std::fread(header + 8, 1, 8, file) != 8) {
            return false;
        }
        atom.size = readBe64(header + 8);
        atom.header_size = 16;
    } else if (size32 == 0) {
        atom.size = file_size - offset;
    } else {
        atom.size = size32;
    }
    return atom.size >= atom.header_size && atom.size <= file_size - offset;
}

bool readMemoryAtom(const uint8_t* data, size_t available, Mp4Atom& atom) {
    if (!data || available < 8) return false;
    const uint32_t size32 = readBe32(data);
    atom = {};
    atom.type = readBe32(data + 4);
    atom.header_size = 8;
    if (size32 == 1) {
        if (available < 16) return false;
        atom.size = readBe64(data + 8);
        atom.header_size = 16;
    } else if (size32 == 0) {
        atom.size = available;
    } else {
        atom.size = size32;
    }
    return atom.size >= atom.header_size && atom.size <= available;
}

struct MemoryAtomView {
    uint8_t* data = nullptr;
    size_t size = 0;
    size_t header_size = 0;

    uint8_t* payload() const { return data + header_size; }
    size_t payloadSize() const { return size - header_size; }
};

bool findMemoryChild(uint8_t* data, size_t size, uint32_t type,
                     MemoryAtomView& view) {
    for (size_t position = 0; position < size;) {
        Mp4Atom atom{};
        if (!readMemoryAtom(data + position, size - position, atom) ||
            atom.size > SIZE_MAX) return false;
        if (atom.type == type) {
            view.data = data + position;
            view.size = static_cast<size_t>(atom.size);
            view.header_size = atom.header_size;
            return true;
        }
        position += static_cast<size_t>(atom.size);
    }
    return false;
}

uint8_t aacFrequencyIndex(uint32_t sample_rate) {
    static constexpr uint32_t rates[] = {
        96000, 88200, 64000, 48000, 44100, 32000, 24000,
        22050, 16000, 12000, 11025, 8000, 7350,
    };
    for (uint8_t index = 0; index < sizeof(rates) / sizeof(rates[0]); ++index) {
        if (rates[index] == sample_rate) return index;
    }
    return 0xff;
}

bool parseAacSpecificConfig(const MemoryAtomView& sample_entry,
                            uint8_t& object_type, uint8_t& frequency_index,
                            uint8_t& channel_config) {
    // AudioSampleEntry is 36 bytes including its atom header. Child boxes such
    // as esds follow it. Restrict descriptor scanning to esds so a coincidental
    // 0x05 in unrelated metadata cannot become an AAC configuration.
    if (sample_entry.size < 44) return false;
    MemoryAtomView esds{};
    if (!findMemoryChild(sample_entry.data + 36, sample_entry.size - 36,
                         fourcc('e', 's', 'd', 's'), esds) ||
        esds.payloadSize() < 7) return false;
    uint8_t* data = esds.payload() + 4; // FullBox version/flags
    const size_t size = esds.payloadSize() - 4;
    for (size_t position = 0; position + 4 <= size; ++position) {
        if (data[position] != 0x05) continue; // DecoderSpecificInfo
        size_t cursor = position + 1;
        uint32_t length = 0;
        unsigned length_bytes = 0;
        while (cursor < size && length_bytes < 4) {
            const uint8_t byte = data[cursor++];
            length = (length << 7) | (byte & 0x7fU);
            ++length_bytes;
            if (!(byte & 0x80U)) break;
        }
        if (length < 2 || cursor + length > size) continue;
        object_type = data[cursor] >> 3;
        frequency_index = static_cast<uint8_t>(((data[cursor] & 7U) << 1) |
                                               (data[cursor + 1] >> 7));
        channel_config = static_cast<uint8_t>((data[cursor + 1] >> 3) & 0x0fU);
        return object_type >= 1 && object_type <= 4 &&
               frequency_index < 13 && channel_config >= 1 && channel_config <= 7;
    }
    return false;
}

bool isMp4Container(uint32_t type) {
    return type == fourcc('m', 'o', 'o', 'v') ||
           type == fourcc('t', 'r', 'a', 'k') ||
           type == fourcc('m', 'd', 'i', 'a') ||
           type == fourcc('m', 'i', 'n', 'f') ||
           type == fourcc('s', 't', 'b', 'l');
}

bool patchM4aChunkOffsets(uint8_t* data, size_t size, uint64_t delta,
                          uint64_t mdat_begin, uint64_t mdat_end,
                          size_t& patched, unsigned depth = 0) {
    if (!data || depth > 8) return false;
    size_t position = 0;
    while (position < size) {
        Mp4Atom atom{};
        if (!readMemoryAtom(data + position, size - position, atom)) return false;
        uint8_t* payload = data + position + atom.header_size;
        const size_t payload_size = static_cast<size_t>(atom.size - atom.header_size);
        if (atom.type == fourcc('s', 't', 'c', 'o') ||
            atom.type == fourcc('c', 'o', '6', '4')) {
            const size_t entry_bytes = atom.type == fourcc('s', 't', 'c', 'o') ? 4 : 8;
            if (payload_size < 8) return false;
            const uint32_t count = readBe32(payload + 4);
            if (count > (payload_size - 8) / entry_bytes) return false;
            for (uint32_t index = 0; index < count; ++index) {
                uint8_t* entry = payload + 8 + static_cast<size_t>(index) * entry_bytes;
                const uint64_t old_offset = entry_bytes == 4
                    ? readBe32(entry) : readBe64(entry);
                if (old_offset < mdat_begin || old_offset >= mdat_end) continue;
                if (old_offset > std::numeric_limits<uint64_t>::max() - delta) return false;
                const uint64_t new_offset = old_offset + delta;
                if (entry_bytes == 4) {
                    if (new_offset > std::numeric_limits<uint32_t>::max()) return false;
                    writeBe32(entry, static_cast<uint32_t>(new_offset));
                } else {
                    writeBe64(entry, new_offset);
                }
                ++patched;
            }
        } else if (isMp4Container(atom.type) &&
                   !patchM4aChunkOffsets(payload, payload_size, delta,
                                         mdat_begin, mdat_end, patched, depth + 1)) {
            return false;
        }
        position += static_cast<size_t>(atom.size);
    }
    return position == size;
}

// The Espressif M4A parser currently accepts only MOOV-before-MDAT files.
// For a local seekable file, expose a read-only virtual fast-start layout:
// original prefix + patched MOOV + original MDAT. The SD file is never changed.
class TrackReader final {
public:
    explicit TrackReader(FILE* file) : file_(file) {}
    ~TrackReader() {
        heap_caps_free(moov_);
        heap_caps_free(m4a_sample_offsets_);
        heap_caps_free(m4a_sample_sizes_);
    }

    bool prepareM4aAacSeek(uint32_t requested_ms, uint32_t& base_ms) {
        if (!file_ || !requested_ms || fseeko(file_, 0, SEEK_END) != 0) return false;
        const off_t end = ftello(file_);
        if (end <= 0) return false;
        file_size_ = static_cast<uint64_t>(end);

        Mp4Atom moov{};
        for (uint64_t position = 0; position < file_size_;) {
            Mp4Atom atom{};
            if (!readFileAtom(file_, position, file_size_, atom)) return false;
            if (atom.type == fourcc('m', 'o', 'o', 'v')) {
                moov = atom;
                break;
            }
            position += atom.size;
        }
        if (!moov.size || moov.size > kMaxM4aMoovBytes || moov.size > SIZE_MAX) {
            return false;
        }
        moov_ = static_cast<uint8_t*>(
            heap_caps_malloc(static_cast<size_t>(moov.size), MALLOC_CAP_SPIRAM));
        if (!moov_ || !seekFile(file_, moov.offset) ||
            std::fread(moov_, 1, static_cast<size_t>(moov.size), file_) != moov.size) {
            return false;
        }

        MemoryAtomView moov_view{moov_, static_cast<size_t>(moov.size),
                                 moov.header_size};
        MemoryAtomView mdia{};
        bool audio_track_found = false;
        uint8_t* moov_children = moov_view.payload();
        const size_t moov_children_size = moov_view.payloadSize();
        for (size_t position = 0; position < moov_children_size;) {
            Mp4Atom atom{};
            if (!readMemoryAtom(moov_children + position,
                                moov_children_size - position, atom) ||
                atom.size > SIZE_MAX) return false;
            if (atom.type == fourcc('t', 'r', 'a', 'k')) {
                MemoryAtomView trak{moov_children + position,
                                    static_cast<size_t>(atom.size), atom.header_size};
                MemoryAtomView candidate_mdia{};
                MemoryAtomView hdlr{};
                if (findMemoryChild(trak.payload(), trak.payloadSize(),
                                    fourcc('m', 'd', 'i', 'a'), candidate_mdia) &&
                    findMemoryChild(candidate_mdia.payload(), candidate_mdia.payloadSize(),
                                    fourcc('h', 'd', 'l', 'r'), hdlr) &&
                    hdlr.payloadSize() >= 12 &&
                    readBe32(hdlr.payload() + 8) == fourcc('s', 'o', 'u', 'n')) {
                    mdia = candidate_mdia;
                    audio_track_found = true;
                    break;
                }
            }
            position += static_cast<size_t>(atom.size);
        }
        if (!audio_track_found) return false;

        MemoryAtomView mdhd{}, minf{}, stbl{}, stsd{}, stts{}, stsc{}, stsz{}, stco{};
        if (!findMemoryChild(mdia.payload(), mdia.payloadSize(),
                             fourcc('m', 'd', 'h', 'd'), mdhd) ||
            !findMemoryChild(mdia.payload(), mdia.payloadSize(),
                             fourcc('m', 'i', 'n', 'f'), minf) ||
            !findMemoryChild(minf.payload(), minf.payloadSize(),
                             fourcc('s', 't', 'b', 'l'), stbl) ||
            !findMemoryChild(stbl.payload(), stbl.payloadSize(),
                             fourcc('s', 't', 's', 'd'), stsd) ||
            !findMemoryChild(stbl.payload(), stbl.payloadSize(),
                             fourcc('s', 't', 't', 's'), stts) ||
            !findMemoryChild(stbl.payload(), stbl.payloadSize(),
                             fourcc('s', 't', 's', 'c'), stsc) ||
            !findMemoryChild(stbl.payload(), stbl.payloadSize(),
                             fourcc('s', 't', 's', 'z'), stsz)) return false;
        bool co64 = false;
        if (!findMemoryChild(stbl.payload(), stbl.payloadSize(),
                             fourcc('s', 't', 'c', 'o'), stco)) {
            if (!findMemoryChild(stbl.payload(), stbl.payloadSize(),
                                 fourcc('c', 'o', '6', '4'), stco)) return false;
            co64 = true;
        }

        const uint8_t* mdhd_data = mdhd.payload();
        if (mdhd.payloadSize() < 20) return false;
        const uint32_t timescale = mdhd_data[0] == 1
            ? (mdhd.payloadSize() >= 24 ? readBe32(mdhd_data + 20) : 0)
            : readBe32(mdhd_data + 12);
        if (!timescale) return false;

        if (stsd.payloadSize() < 16 || readBe32(stsd.payload() + 4) == 0) return false;
        Mp4Atom sample_atom{};
        if (!readMemoryAtom(stsd.payload() + 8, stsd.payloadSize() - 8,
                            sample_atom) ||
            sample_atom.type != fourcc('m', 'p', '4', 'a') ||
            sample_atom.size > SIZE_MAX || sample_atom.size < 36) return false;
        MemoryAtomView sample_entry{stsd.payload() + 8,
                                    static_cast<size_t>(sample_atom.size),
                                    sample_atom.header_size};
        const uint16_t entry_channels = static_cast<uint16_t>(
            (sample_entry.data[24] << 8) | sample_entry.data[25]);
        const uint32_t entry_rate = readBe32(sample_entry.data + 32) >> 16;
        uint8_t object_type = 2;
        uint8_t frequency_index = aacFrequencyIndex(entry_rate);
        uint8_t channel_config = static_cast<uint8_t>(entry_channels);
        uint8_t asc_object = 0, asc_frequency = 0, asc_channels = 0;
        if (parseAacSpecificConfig(sample_entry, asc_object, asc_frequency,
                                   asc_channels)) {
            object_type = asc_object;
            frequency_index = asc_frequency;
            channel_config = asc_channels;
        }
        if (object_type < 1 || object_type > 4 || frequency_index >= 13 ||
            !channel_config || channel_config > 7) return false;

        if (stsz.payloadSize() < 12) return false;
        const uint32_t fixed_sample_size = readBe32(stsz.payload() + 4);
        const uint32_t sample_count = readBe32(stsz.payload() + 8);
        if (!sample_count || sample_count > 1000000 ||
            (!fixed_sample_size &&
             sample_count > (stsz.payloadSize() - 12) / 4)) return false;
        m4a_sample_offsets_ = static_cast<uint64_t*>(heap_caps_malloc(
            static_cast<size_t>(sample_count) * sizeof(uint64_t), MALLOC_CAP_SPIRAM));
        m4a_sample_sizes_ = static_cast<uint32_t*>(heap_caps_malloc(
            static_cast<size_t>(sample_count) * sizeof(uint32_t), MALLOC_CAP_SPIRAM));
        if (!m4a_sample_offsets_ || !m4a_sample_sizes_) return false;
        for (uint32_t index = 0; index < sample_count; ++index) {
            m4a_sample_sizes_[index] = fixed_sample_size
                ? fixed_sample_size : readBe32(stsz.payload() + 12 + index * 4);
            if (!m4a_sample_sizes_[index] || m4a_sample_sizes_[index] > 0x1ff8U) {
                return false;
            }
        }

        if (stsc.payloadSize() < 8 || stco.payloadSize() < 8) return false;
        const uint32_t stsc_count = readBe32(stsc.payload() + 4);
        const uint32_t chunk_count = readBe32(stco.payload() + 4);
        const size_t chunk_entry_size = co64 ? 8 : 4;
        if (!stsc_count || stsc_count > (stsc.payloadSize() - 8) / 12 ||
            !chunk_count || chunk_count > (stco.payloadSize() - 8) / chunk_entry_size) {
            return false;
        }
        uint32_t sample_index = 0;
        uint32_t stsc_index = 0;
        for (uint32_t chunk = 1; chunk <= chunk_count && sample_index < sample_count;
             ++chunk) {
            while (stsc_index + 1 < stsc_count &&
                   readBe32(stsc.payload() + 8 + (stsc_index + 1) * 12) <= chunk) {
                ++stsc_index;
            }
            const uint8_t* mapping = stsc.payload() + 8 + stsc_index * 12;
            const uint32_t first_chunk = readBe32(mapping);
            const uint32_t samples_per_chunk = readBe32(mapping + 4);
            if (!first_chunk || first_chunk > chunk || !samples_per_chunk) return false;
            const uint8_t* chunk_entry = stco.payload() + 8 +
                                         (chunk - 1) * chunk_entry_size;
            uint64_t file_offset = co64 ? readBe64(chunk_entry) : readBe32(chunk_entry);
            for (uint32_t in_chunk = 0;
                 in_chunk < samples_per_chunk && sample_index < sample_count;
                 ++in_chunk, ++sample_index) {
                if (file_offset >= file_size_ ||
                    m4a_sample_sizes_[sample_index] > file_size_ - file_offset) {
                    return false;
                }
                m4a_sample_offsets_[sample_index] = file_offset;
                file_offset += m4a_sample_sizes_[sample_index];
            }
        }
        if (sample_index != sample_count) return false;

        if (stts.payloadSize() < 8) return false;
        const uint32_t stts_count = readBe32(stts.payload() + 4);
        if (!stts_count || stts_count > (stts.payloadSize() - 8) / 8) return false;
        const uint64_t target_time = static_cast<uint64_t>(requested_ms) * timescale / 1000;
        uint64_t media_time = 0;
        uint32_t target_sample = 0;
        bool target_found = false;
        for (uint32_t entry = 0; entry < stts_count; ++entry) {
            const uint32_t count = readBe32(stts.payload() + 8 + entry * 8);
            const uint32_t delta = readBe32(stts.payload() + 12 + entry * 8);
            if (!count || !delta) return false;
            const uint64_t run_time = static_cast<uint64_t>(count) * delta;
            if (target_time < media_time + run_time) {
                const uint32_t inside = static_cast<uint32_t>(
                    std::min<uint64_t>((target_time - media_time) / delta, count - 1));
                target_sample += inside;
                media_time += static_cast<uint64_t>(inside) * delta;
                target_found = true;
                break;
            }
            media_time += run_time;
            if (target_sample > UINT32_MAX - count) return false;
            target_sample += count;
        }
        if (!target_found || target_sample >= sample_count) return false;

        m4a_sample_count_ = sample_count;
        m4a_sample_index_ = target_sample;
        m4a_object_profile_ = static_cast<uint8_t>(object_type - 1);
        m4a_frequency_index_ = frequency_index;
        m4a_channel_config_ = channel_config;
        m4a_file_position_ = UINT64_MAX;
        m4a_aac_seek_ = true;
        base_ms = static_cast<uint32_t>(media_time * 1000ULL / timescale);
        heap_caps_free(moov_);
        moov_ = nullptr;
        ESP_LOGI(kTag,
                 "M4A indexed AAC seek: sample=%lu/%lu offset=%llu pre-roll=%lu ms",
                 static_cast<unsigned long>(target_sample),
                 static_cast<unsigned long>(sample_count),
                 static_cast<unsigned long long>(m4a_sample_offsets_[target_sample]),
                 static_cast<unsigned long>(requested_ms - base_ms));
        return true;
    }

    bool prepare(bool m4a, uint64_t start_offset = 0,
                 uint64_t header_prefix_size = 0) {
        if (!file_) return false;
        if (!m4a) {
            if (header_prefix_size && start_offset > header_prefix_size) {
                jump_prefix_size_ = header_prefix_size;
                jump_start_offset_ = start_offset;
                prefix_jump_ = true;
                return seekFile(file_, 0);
            }
            return seekFile(file_, start_offset);
        }
        if (fseeko(file_, 0, SEEK_END) != 0) return false;
        const off_t end = ftello(file_);
        if (end <= 0) return false;
        file_size_ = static_cast<uint64_t>(end);

        Mp4Atom moov{};
        Mp4Atom mdat{};
        for (uint64_t position = 0; position < file_size_;) {
            Mp4Atom atom{};
            if (!readFileAtom(file_, position, file_size_, atom)) return false;
            if (atom.type == fourcc('m', 'o', 'o', 'v') && moov.size == 0) moov = atom;
            if (atom.type == fourcc('m', 'd', 'a', 't') && mdat.size == 0) mdat = atom;
            position += atom.size;
        }
        if (!moov.size || !mdat.size || mdat.offset >= moov.offset) {
            return seekFile(file_, 0);
        }
        if (moov.size > kMaxM4aMoovBytes || moov.size > SIZE_MAX) {
            ESP_LOGE(kTag, "M4A MOOV atom too large for virtual fast-start: %llu bytes",
                     static_cast<unsigned long long>(moov.size));
            return false;
        }
        moov_ = static_cast<uint8_t*>(
            heap_caps_malloc(static_cast<size_t>(moov.size), MALLOC_CAP_SPIRAM));
        if (!moov_ || !seekFile(file_, moov.offset) ||
            std::fread(moov_, 1, static_cast<size_t>(moov.size), file_) != moov.size) {
            return false;
        }
        size_t patched = 0;
        const uint64_t mdat_data = mdat.offset + mdat.header_size;
        if (!patchM4aChunkOffsets(moov_, static_cast<size_t>(moov.size), moov.size,
                                  mdat_data, mdat.offset + mdat.size, patched)) {
            ESP_LOGE(kTag, "M4A MOOV atom could not be patched safely");
            return false;
        }
        prefix_size_ = mdat.offset;
        moov_size_ = static_cast<size_t>(moov.size);
        mdat_offset_ = mdat.offset;
        mdat_size_ = mdat.size;
        reordered_ = true;
        phase_ = Phase::Prefix;
        phase_position_ = 0;
        ESP_LOGI(kTag,
                 "M4A virtual fast-start: MOOV=%u KiB MDAT=%llu KiB chunk_offsets=%u",
                 static_cast<unsigned>(moov_size_ / 1024),
                 static_cast<unsigned long long>(mdat_size_ / 1024),
                 static_cast<unsigned>(patched));
        return seekFile(file_, 0);
    }

    size_t read(uint8_t* output, size_t capacity) {
        hal::SharedSpiLock protocol_lock;
        if (board::kStrictSharedSpiTransactions && !protocol_lock.locked()) {
            failed_ = true;
            return 0;
        }
        if (m4a_aac_seek_) return readM4aAac(output, capacity);
        if (prefix_jump_) {
            size_t produced = 0;
            while (produced < capacity) {
                if (jump_position_ < jump_prefix_size_) {
                    const size_t amount = static_cast<size_t>(std::min<uint64_t>(
                        jump_prefix_size_ - jump_position_, capacity - produced));
                    const size_t got = std::fread(output + produced, 1, amount, file_);
                    produced += got;
                    jump_position_ += got;
                    if (got != amount) {
                        failed_ = true;
                        break;
                    }
                    continue;
                }
                if (!jump_tail_started_) {
                    if (!seekFile(file_, jump_start_offset_)) {
                        failed_ = true;
                        break;
                    }
                    jump_tail_started_ = true;
                }
                const size_t got = std::fread(
                    output + produced, 1, capacity - produced, file_);
                produced += got;
                break;
            }
            return produced;
        }
        if (!reordered_) return std::fread(output, 1, capacity, file_);
        size_t produced = 0;
        while (produced < capacity && phase_ != Phase::Done) {
            if (phase_ == Phase::Prefix) {
                const uint64_t remaining = prefix_size_ - phase_position_;
                if (!remaining) {
                    phase_ = Phase::Moov;
                    phase_position_ = 0;
                    continue;
                }
                const size_t amount = static_cast<size_t>(std::min<uint64_t>(
                    remaining, capacity - produced));
                const size_t got = std::fread(output + produced, 1, amount, file_);
                produced += got;
                phase_position_ += got;
                if (got != amount) failed_ = true;
                if (got != amount) break;
            } else if (phase_ == Phase::Moov) {
                const size_t remaining = moov_size_ - static_cast<size_t>(phase_position_);
                if (!remaining) {
                    heap_caps_free(moov_);
                    moov_ = nullptr;
                    phase_ = Phase::Mdat;
                    phase_position_ = 0;
                    if (!seekFile(file_, mdat_offset_)) failed_ = true;
                    continue;
                }
                const size_t amount = std::min(remaining, capacity - produced);
                std::memcpy(output + produced, moov_ + phase_position_, amount);
                produced += amount;
                phase_position_ += amount;
            } else {
                const uint64_t remaining = mdat_size_ - phase_position_;
                if (!remaining) {
                    phase_ = Phase::Done;
                    continue;
                }
                const size_t amount = static_cast<size_t>(std::min<uint64_t>(
                    remaining, capacity - produced));
                const size_t got = std::fread(output + produced, 1, amount, file_);
                produced += got;
                phase_position_ += got;
                if (got != amount) failed_ = true;
                if (got != amount) break;
            }
        }
        return produced;
    }

    bool failed() const { return failed_ || std::ferror(file_); }

private:
    size_t readM4aAac(uint8_t* output, size_t capacity) {
        size_t produced = 0;
        while (produced < capacity && m4a_sample_index_ < m4a_sample_count_) {
            const uint32_t payload_size = m4a_sample_sizes_[m4a_sample_index_];
            const uint32_t frame_size = payload_size + 7;
            uint8_t header[7] = {
                0xff, 0xf1,
                static_cast<uint8_t>((m4a_object_profile_ << 6) |
                                     (m4a_frequency_index_ << 2) |
                                     (m4a_channel_config_ >> 2)),
                static_cast<uint8_t>(((m4a_channel_config_ & 3U) << 6) |
                                     ((frame_size >> 11) & 3U)),
                static_cast<uint8_t>(frame_size >> 3),
                static_cast<uint8_t>(((frame_size & 7U) << 5) | 0x1fU),
                0xfc,
            };
            if (m4a_frame_position_ < sizeof(header)) {
                const size_t amount = std::min(
                    sizeof(header) - m4a_frame_position_, capacity - produced);
                std::memcpy(output + produced, header + m4a_frame_position_, amount);
                produced += amount;
                m4a_frame_position_ += amount;
                continue;
            }
            const uint32_t payload_position = static_cast<uint32_t>(
                m4a_frame_position_ - sizeof(header));
            const uint64_t wanted_file_position =
                m4a_sample_offsets_[m4a_sample_index_] + payload_position;
            if (m4a_file_position_ != wanted_file_position) {
                if (!seekFile(file_, wanted_file_position)) {
                    failed_ = true;
                    break;
                }
                m4a_file_position_ = wanted_file_position;
            }
            const size_t amount = std::min<size_t>(
                payload_size - payload_position, capacity - produced);
            const size_t got = std::fread(output + produced, 1, amount, file_);
            produced += got;
            m4a_frame_position_ += got;
            m4a_file_position_ += got;
            if (got != amount) {
                failed_ = true;
                break;
            }
            if (m4a_frame_position_ == frame_size) {
                ++m4a_sample_index_;
                m4a_frame_position_ = 0;
            }
        }
        return produced;
    }

    enum class Phase : uint8_t { Prefix, Moov, Mdat, Done };
    FILE* file_ = nullptr;
    uint8_t* moov_ = nullptr;
    uint64_t file_size_ = 0;
    uint64_t prefix_size_ = 0;
    size_t moov_size_ = 0;
    uint64_t mdat_offset_ = 0;
    uint64_t mdat_size_ = 0;
    uint64_t phase_position_ = 0;
    uint64_t jump_prefix_size_ = 0;
    uint64_t jump_start_offset_ = 0;
    uint64_t jump_position_ = 0;
    uint64_t* m4a_sample_offsets_ = nullptr;
    uint32_t* m4a_sample_sizes_ = nullptr;
    uint64_t m4a_file_position_ = UINT64_MAX;
    uint32_t m4a_sample_count_ = 0;
    uint32_t m4a_sample_index_ = 0;
    size_t m4a_frame_position_ = 0;
    uint8_t m4a_object_profile_ = 1;
    uint8_t m4a_frequency_index_ = 4;
    uint8_t m4a_channel_config_ = 2;
    Phase phase_ = Phase::Done;
    bool prefix_jump_ = false;
    bool jump_tail_started_ = false;
    bool reordered_ = false;
    bool m4a_aac_seek_ = false;
    bool failed_ = false;
};

const char* extension(const char* path) {
    return path ? std::strrchr(path, '.') : nullptr;
}

bool extensionIs(const char* path, const char* wanted) {
    const char* actual = extension(path);
    if (!actual) return false;
    while (*actual && *wanted &&
           std::tolower(static_cast<unsigned char>(*actual)) ==
               std::tolower(static_cast<unsigned char>(*wanted))) {
        ++actual;
        ++wanted;
    }
    return *actual == '\0' && *wanted == '\0';
}

esp_audio_simple_dec_type_t codecForPath(const char* path) {
    if (extensionIs(path, ".mp3")) return ESP_AUDIO_SIMPLE_DEC_TYPE_MP3;
    if (extensionIs(path, ".aac")) return ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
    if (extensionIs(path, ".flac")) return ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC;
    if (extensionIs(path, ".ogg") || extensionIs(path, ".opus")) {
        return ESP_AUDIO_SIMPLE_DEC_TYPE_OGG;
    }
    if (extensionIs(path, ".wav")) return ESP_AUDIO_SIMPLE_DEC_TYPE_WAV;
    if (extensionIs(path, ".m4a")) return ESP_AUDIO_SIMPLE_DEC_TYPE_M4A;
    return ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
}

const char* codecName(esp_audio_simple_dec_type_t type) {
    switch (type) {
    case ESP_AUDIO_SIMPLE_DEC_TYPE_AAC: return "AAC";
    case ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC: return "FLAC";
    case ESP_AUDIO_SIMPLE_DEC_TYPE_OGG: return "Ogg";
    case ESP_AUDIO_SIMPLE_DEC_TYPE_WAV: return "WAV";
    case ESP_AUDIO_SIMPLE_DEC_TYPE_M4A: return "M4A";
    case ESP_AUDIO_SIMPLE_DEC_TYPE_MP3: return "MP3";
    default: return "unknown";
    }
}

app::TextId bufferingStatus(esp_audio_simple_dec_type_t type) {
    switch (type) {
    case ESP_AUDIO_SIMPLE_DEC_TYPE_AAC: return app::TextId::AacDecodedBuffering;
    case ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC: return app::TextId::FlacDecodedBuffering;
    case ESP_AUDIO_SIMPLE_DEC_TYPE_OGG: return app::TextId::OggDecodedBuffering;
    case ESP_AUDIO_SIMPLE_DEC_TYPE_MP3: return app::TextId::Mp3DecodedBuffering;
    default: return app::TextId::SdDecodedBuffering;
    }
}
} // namespace

namespace audio {

bool SdPlayer::begin() {
    // Match the proven web decoder's stack/core placement. The blocking I2S
    // writer remains higher priority on core 1. Keep the large decoder stack
    // in PSRAM: unlike LittleFS work this task only accesses the SD VFS, so it
    // never runs while the external-memory cache is disabled. This also avoids
    // requiring a second contiguous 24 KiB internal block after RadioStream.
    return xTaskCreatePinnedToCoreWithCaps(
               taskEntry, "sd_player", 24 * 1024, this, 4, nullptr, 1,
               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
}

bool SdPlayer::selectTrack(size_t index, uint32_t ui_generation,
                           uint32_t start_position_ms) {
    if (index >= card_.trackCount()) return false;
    selected_.store(index, std::memory_order_release);
    requested_position_ms_.store(start_position_ms, std::memory_order_release);
    position_ms_.store(start_position_ms, std::memory_order_release);
    duration_ms_.store(0, std::memory_order_release);
    ui_generation_.store(ui_generation, std::memory_order_release);
    revision_.fetch_add(1, std::memory_order_acq_rel);
    return true;
}

void SdPlayer::setEnabled(bool enabled) {
    if (!enabled) paused_.store(false, std::memory_order_release);
    enabled_.store(enabled, std::memory_order_release);
    revision_.fetch_add(1, std::memory_order_acq_rel);
}

void SdPlayer::setPaused(bool paused) {
    paused_.store(paused, std::memory_order_release);
}

bool SdPlayer::waitIdle(TickType_t timeout) const {
    const TickType_t started = xTaskGetTickCount();
    while (active_.load(std::memory_order_acquire)) {
        if (xTaskGetTickCount() - started >= timeout) return false;
        vTaskDelay(1);
    }
    return true;
}

bool SdPlayer::waitParked(TickType_t timeout) const {
    const TickType_t started = xTaskGetTickCount();
    while (active_.load(std::memory_order_acquire) &&
           !parked_.load(std::memory_order_acquire)) {
        if (xTaskGetTickCount() - started >= timeout) return false;
        vTaskDelay(1);
    }
    return true;
}

bool SdPlayer::isCurrent(uint32_t revision) const {
    return enabled_.load(std::memory_order_acquire) &&
           revision_.load(std::memory_order_acquire) == revision;
}

void SdPlayer::status(app::TextId message, uint32_t generation) const {
    app::UiEvent event{};
    event.kind = app::UiEventKind::StatusChanged;
    event.generation = generation;
    event.text_id = message;
    app::post_ui(event);
}

void SdPlayer::publishProgress(DecodeContext& context, bool force) {
    if (!context.sample_rate || !isCurrent(context.revision)) return;
    const int64_t now = esp_timer_get_time();
    if (!force && now < context.next_progress_us) return;
    context.next_progress_us = now + 500000;
    const uint32_t position = static_cast<uint32_t>(std::min<uint64_t>(
        context.position_frames * 1000ULL / context.sample_rate, UINT32_MAX));
    position_ms_.store(position, std::memory_order_release);
    duration_ms_.store(context.duration_ms, std::memory_order_release);
    app::UiEvent event{};
    event.kind = app::UiEventKind::PlaybackProgress;
    event.generation = context.ui_generation;
    event.position_ms = position;
    event.duration_ms = context.duration_ms;
    app::post_ui(event);
}

bool SdPlayer::waitPlayable(DecodeContext& context) {
    bool waited = false;
    while (isCurrent(context.revision) && paused_.load(std::memory_order_acquire)) {
        parked_.store(true, std::memory_order_release);
        waited = true;
        // CONFIG_FREERTOS_HZ is 100. pdMS_TO_TICKS(5) rounds to zero and
        // otherwise turns a paused decoder into a CPU1 busy loop.
        vTaskDelay(1);
    }
    parked_.store(false, std::memory_order_release);
    if (!isCurrent(context.revision)) return false;
    if (waited) context.output_epoch = output_.epoch();
    return true;
}

bool SdPlayer::consume(DecodeContext& context, const uint8_t* data, size_t length,
                       bool eos) {
    const size_t needed = context.compressed_used + length;
    if (needed > kMaxCompressedBufferBytes) {
        ESP_LOGE(kTag, "%s compressed input stalled at %u bytes",
                 codecName(context.decoder_type),
                 static_cast<unsigned>(context.compressed_used));
        return false;
    }
    if (needed > context.compressed_capacity) {
        size_t capacity = context.compressed_capacity ? context.compressed_capacity : 8192;
        while (capacity < needed) capacity *= 2;
        auto* resized = static_cast<uint8_t*>(heap_caps_realloc(
            context.compressed, capacity, MALLOC_CAP_SPIRAM));
        if (!resized) return false;
        context.compressed = resized;
        context.compressed_capacity = capacity;
    }
    if (length) std::memcpy(context.compressed + context.compressed_used, data, length);
    context.compressed_used = needed;

    esp_audio_simple_dec_raw_t raw{};
    raw.buffer = context.compressed;
    raw.len = static_cast<uint32_t>(context.compressed_used);
    raw.eos = eos;
    bool empty_eos_call = eos && raw.len == 0;
    unsigned output_without_input = 0;
    while ((raw.len || empty_eos_call) && isCurrent(context.revision)) {
        empty_eos_call = false;
        esp_audio_simple_dec_out_t out{};
        out.buffer = context.decoded;
        out.len = context.decoded_capacity;
        const int64_t decode_started = esp_timer_get_time();
        esp_audio_err_t result = esp_audio_simple_dec_process(context.decoder, &raw, &out);
        if (result == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
            if (out.needed_size <= context.decoded_capacity ||
                out.needed_size > kMaxDecodedBufferBytes) {
                ESP_LOGE(kTag, "%s PCM block too large: %lu bytes",
                         codecName(context.decoder_type),
                         static_cast<unsigned long>(out.needed_size));
                return false;
            }
            auto* resized = static_cast<uint8_t*>(heap_caps_realloc(
                context.decoded, out.needed_size, MALLOC_CAP_SPIRAM));
            if (!resized) return false;
            context.decoded = resized;
            context.decoded_capacity = out.needed_size;
            out = {};
            out.buffer = context.decoded;
            out.len = context.decoded_capacity;
            result = esp_audio_simple_dec_process(context.decoder, &raw, &out);
        }
        context.decode_us += esp_timer_get_time() - decode_started;
        if (result != ESP_AUDIO_ERR_OK) {
            // Some container parsers report DATA_LACK/FAIL after emitting all
            // complete frames when the final short read carries EOS. Once a
            // valid format and PCM have already been produced, this is a
            // terminal parser condition rather than a broken track.
            const bool terminal_eos = eos && context.format_ready &&
                context.decoded_bytes > 0 &&
                (result == ESP_AUDIO_ERR_FAIL ||
                 result == ESP_AUDIO_ERR_DATA_LACK ||
                 result == ESP_AUDIO_ERR_HEADER_PARSE ||
                 result == ESP_AUDIO_ERR_NOT_FOUND);
            if (terminal_eos) {
                ESP_LOGW(kTag, "%s terminal result %d accepted at EOS",
                         codecName(context.decoder_type), static_cast<int>(result));
                context.compressed_used = 0;
                return true;
            }
            ESP_LOGE(kTag, "%s decode failed: %d", codecName(context.decoder_type),
                     static_cast<int>(result));
            return false;
        }

        if (out.decoded_size) {
            esp_audio_simple_dec_info_t info{};
            const bool info_ready =
                esp_audio_simple_dec_get_info(context.decoder, &info) == ESP_AUDIO_ERR_OK;
            const bool packed24 = info.bits_per_sample == 24 &&
                (context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC ||
                 context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_WAV);
            const bool supported_sample_width = info.bits_per_sample == 16 || packed24 ||
                (context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_WAV &&
                 info.bits_per_sample == 8);
            if (!info_ready || !supported_sample_width ||
                (info.channel != 1 && info.channel != 2) ||
                info.sample_rate < 8000 || info.sample_rate > 96000) {
                ESP_LOGE(kTag, "unsupported %s PCM format: %lu Hz, %u ch, %u bits",
                         codecName(context.decoder_type),
                         static_cast<unsigned long>(info.sample_rate), info.channel,
                         info.bits_per_sample);
                return false;
            }
            if (!context.format_ready) {
                info.bitrate = decoderBitrateBps(context.decoder_type, info.bitrate);
                if (!info.bitrate && context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_FLAC &&
                    context.duration_ms && context.file_size) {
                    info.bitrate = context.file_size * 8000ULL / context.duration_ms;
                }
                if (!context.duration_ms && info.bitrate && context.file_size) {
                    context.duration_ms = static_cast<uint32_t>(std::min<uint64_t>(
                        context.file_size * 8000ULL / info.bitrate, UINT32_MAX));
                    duration_ms_.store(context.duration_ms, std::memory_order_release);
                }
                output_.setStreamRate(info.sample_rate);
                if (context.loudness) context.loudness->reset(info.sample_rate, info.channel);
                context.gain.reset(info.sample_rate);
                context.format_ready = true;
                context.sample_rate = info.sample_rate;
                if (context.seek_base_ms) {
                    context.position_frames =
                        static_cast<uint64_t>(context.seek_base_ms) * info.sample_rate / 1000;
                }
                status(bufferingStatus(context.display_type), context.ui_generation);
                ESP_LOGI(kTag, "decoded %s: %lu Hz, %u ch, %u bits, %lu kbps",
                         codecName(context.display_type),
                         static_cast<unsigned long>(info.sample_rate), info.channel,
                         info.bits_per_sample,
                         static_cast<unsigned long>(info.bitrate / 1000));
                app::UiEvent format{};
                format.kind = app::UiEventKind::AudioFormatChanged;
                format.generation = context.ui_generation;
                format.sample_rate_hz = info.sample_rate;
                format.bitrate_bps = info.bitrate;
                format.channels = info.channel;
                format.bits_per_sample = info.bits_per_sample;
                std::snprintf(format.text, sizeof(format.text), "%s",
                              codecName(context.display_type));
                app::post_ui(format);
            }
            const size_t bytes_per_sample = info.bits_per_sample / 8;
            const size_t source_frame_bytes = bytes_per_sample * info.channel;
            if (!source_frame_bytes || out.decoded_size % source_frame_bytes != 0) {
                return false;
            }
            if (!waitPlayable(context)) return false;

            size_t frame_count = out.decoded_size / source_frame_bytes;
            const size_t sample_count = frame_count * info.channel;
            const int16_t* source = nullptr;
            if (info.bits_per_sample == 8) {
                const size_t converted_bytes = sample_count * sizeof(int16_t);
                if (converted_bytes > context.converted_capacity) {
                    if (converted_bytes > kMaxStereoBufferBytes) return false;
                    auto* resized = static_cast<int16_t*>(heap_caps_realloc(
                        context.converted, converted_bytes, MALLOC_CAP_SPIRAM));
                    if (!resized) return false;
                    context.converted = resized;
                    context.converted_capacity = converted_bytes;
                }
                const auto* unsigned_pcm = static_cast<const uint8_t*>(out.buffer);
                for (size_t index = 0; index < sample_count; ++index) {
                    context.converted[index] = static_cast<int16_t>(
                        (static_cast<int32_t>(unsigned_pcm[index]) - 128) * 256);
                }
                source = context.converted;
            } else {
                if (packed24) compactPcm24To16(out.buffer, sample_count);
                source = reinterpret_cast<const int16_t*>(out.buffer);
            }
            // Formats with a safe compressed-frame entry point decode only a
            // short pre-roll. Other formats retain the reliable from-start
            // fallback until they gain a container-specific seek index.
            if (context.seek_target_ms) {
                const uint64_t target_frames =
                    static_cast<uint64_t>(context.seek_target_ms) * info.sample_rate / 1000;
                if (context.position_frames < target_frames) {
                    const size_t skipped = static_cast<size_t>(std::min<uint64_t>(
                        frame_count, target_frames - context.position_frames));
                    source += skipped * info.channel;
                    frame_count -= skipped;
                    context.position_frames += skipped;
                }
                if (context.position_frames >= target_frames) {
                    context.seek_target_ms = 0;
                    requested_position_ms_.store(0, std::memory_order_release);
                    publishProgress(context, true);
                    ESP_LOGI(kTag, "seek target reached at %lu ms",
                             static_cast<unsigned long>(position_ms_.load(
                                 std::memory_order_acquire)));
                }
            }
            if (frame_count) {
                const size_t stereo_bytes = frame_count * 2 * sizeof(int16_t);
                if (context.loudness) {
                    const int64_t started = esp_timer_get_time();
                    context.loudness->processInterleaved16(source, frame_count, info.channel);
                    context.loudness_us += esp_timer_get_time() - started;
                }
                if (stereo_bytes > context.stereo_capacity) {
                    if (stereo_bytes > kMaxStereoBufferBytes) return false;
                    auto* resized = static_cast<int16_t*>(heap_caps_realloc(
                        context.stereo, stereo_bytes, MALLOC_CAP_SPIRAM));
                    if (!resized) return false;
                    context.stereo = resized;
                    context.stereo_capacity = stereo_bytes;
                }
                const int64_t gain_started = esp_timer_get_time();
                context.gain.processInterleaved16(
                    source, frame_count, info.channel, context.stereo);
                context.gain_us += esp_timer_get_time() - gain_started;
                const int64_t push_started = esp_timer_get_time();
                const bool pushed = output_.pushStereoPcm(
                    context.stereo, stereo_bytes, context.output_epoch);
                context.pcm_wait_us += esp_timer_get_time() - push_started;
                if (!pushed) return false;
                context.frames += static_cast<uint32_t>(frame_count);
                context.position_frames += frame_count;
                publishProgress(context);
            }
            context.decoded_bytes += out.decoded_size;

            const int64_t now = esp_timer_get_time();
            if (now - context.last_log >= 5000000) {
                const uint64_t input_delta = context.input_bytes -
                                             context.last_log_input_bytes;
                const uint32_t source_kbps = static_cast<uint32_t>(
                    input_delta * 8000 / (now - context.last_log));
                ESP_LOGI(kTag,
                         "%s frames=%lu decoded=%llu KiB source=%lu kbps dec=%llu ms meter=%llu ms level=%llu ms pcmwait=%llu ms stack_hwm=%u",
                         codecName(context.decoder_type),
                         static_cast<unsigned long>(context.frames),
                         static_cast<unsigned long long>(context.decoded_bytes / 1024),
                         static_cast<unsigned long>(source_kbps),
                         static_cast<unsigned long long>(context.decode_us / 1000),
                         static_cast<unsigned long long>(context.loudness_us / 1000),
                         static_cast<unsigned long long>(context.gain_us / 1000),
                         static_cast<unsigned long long>(context.pcm_wait_us / 1000),
                         static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
                if (context.loudness) {
                    const LoudnessMeter::Snapshot loudness =
                        context.loudness->takeSnapshot(kLoudnessProbeTargetLufs);
                    if (loudness.integrated_valid) {
                        float target_gain_db = std::clamp(
                            loudness.recommended_gain_db,
                            kLoudnessMinimumGainDb, kLoudnessMaximumGainDb);
                        if (loudness.stream_peak_valid) {
                            target_gain_db = std::min(
                                target_gain_db,
                                kLimiterCeilingDbfs - loudness.stream_peak_dbfs);
                        }
                        context.gain.setTargetGainDb(target_gain_db);
                    }
                    const LoudnessGain::Status gain = context.gain.takeStatus();
                    if (loudness.integrated_valid) {
                        ESP_LOGI(kLoudnessTag,
                                 "SD M=%.1f S=%.1f I=%.1f LUFS peak=%.1f max=%.1f dBFS raw=%+.1f target=%+.1f gain=%+.1f dB limiter=%.1f dB frames=%lu blocks=%lu",
                                 loudness.momentary_valid ? loudness.momentary_lufs : -99.0f,
                                 loudness.short_term_valid ? loudness.short_term_lufs : -99.0f,
                                 loudness.integrated_lufs,
                                 loudness.peak_valid ? loudness.sample_peak_dbfs : -99.0f,
                                 loudness.stream_peak_valid ? loudness.stream_peak_dbfs : -99.0f,
                                 loudness.recommended_gain_db, gain.target_gain_db,
                                 gain.current_gain_db, gain.maximum_limiter_reduction_db,
                                 static_cast<unsigned long>(gain.limiter_active_frames),
                                 static_cast<unsigned long>(loudness.gated_blocks));
                    }
                }
                context.last_log = now;
                context.last_log_input_bytes = context.input_bytes;
                context.decode_us = context.loudness_us = context.gain_us =
                    context.pcm_wait_us = 0;
            }
            if (now >= context.next_cooperative_yield_us) {
                const bool seeking = context.seek_target_ms != 0;
                context.next_cooperative_yield_us = now +
                    (seeking ? 50000 : kDecoderYieldIntervalUs);
                // CONFIG_FREERTOS_HZ is 100, so pdMS_TO_TICKS(1/5) rounds to
                // zero and behaves only as a priority yield. Sleep for one
                // real tick so the lower-priority IDLE1 task can feed TWDT.
                vTaskDelay(1);
            }
        }

        if (raw.consumed > raw.len) return false;
        if (raw.consumed == 0) {
            if (out.decoded_size == 0) break;
            if (++output_without_input > 256) return false;
            if (eos && raw.len == 0) empty_eos_call = true;
        } else {
            output_without_input = 0;
        }
        raw.buffer += raw.consumed;
        raw.len -= raw.consumed;
    }
    if (raw.len && raw.buffer != context.compressed) {
        std::memmove(context.compressed, raw.buffer, raw.len);
    }
    context.compressed_used = raw.len;
    return isCurrent(context.revision);
}

SdPlayer::PlayResult SdPlayer::playOnce(const media::SdCard::Track& track,
                                        uint32_t revision) {
    DecodeContext context{};
    context.revision = revision;
    context.ui_generation = ui_generation_.load(std::memory_order_acquire);
    context.output_epoch = output_.epoch();
    context.decoder_type = codecForPath(track.path);
    context.display_type = context.decoder_type;
    if (context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_NONE) {
        status(app::TextId::SdUnsupportedFile, context.ui_generation);
        return PlayResult::Failed;
    }

    hal::SharedSpiLock setup_lock;
    if (board::kStrictSharedSpiTransactions && !setup_lock.locked()) {
        return PlayResult::Failed;
    }
    FILE* file = std::fopen(track.path, "rb");
    if (!file) {
        ESP_LOGE(kTag, "open failed: %s", track.path);
        return PlayResult::Failed;
    }
    const bool cached_track = cached_track_valid_ &&
                              std::strcmp(cached_track_path_, track.path) == 0;
    LocalTrackInfo track_info{};
    LocalMetadata metadata{};
    if (cached_track) {
        track_info = cached_track_info_;
        metadata = cached_metadata_;
        ESP_LOGI(kTag, "reusing track probe for seek: %s", track.path);
    } else {
        probeLocalTrack(file, track.path, track_info);
        readLocalMetadata(file, track.path, metadata);
        cached_track_info_ = track_info;
        cached_metadata_ = metadata;
        std::snprintf(cached_track_path_, sizeof(cached_track_path_), "%s",
                      track.path);
        cached_track_valid_ = true;
    }
    context.file_size = track_info.file_size;
    context.duration_ms = track_info.duration_ms;
    context.seek_target_ms = requested_position_ms_.load(std::memory_order_acquire);
    if (context.duration_ms && context.seek_target_ms >= context.duration_ms) {
        context.seek_target_ms = context.duration_ms > 1000
            ? context.duration_ms - 1000 : 0;
    }
    position_ms_.store(context.seek_target_ms, std::memory_order_release);
    duration_ms_.store(context.duration_ms, std::memory_order_release);
    if (isCurrent(revision)) {
        app::UiEvent progress{};
        progress.kind = app::UiEventKind::PlaybackProgress;
        progress.generation = context.ui_generation;
        progress.position_ms = context.seek_target_ms;
        progress.duration_ms = context.duration_ms;
        app::post_ui(progress);
    }
    // A seek restarts the SD decoder generation. Re-publish the cached tags so
    // controllers that clear transient metadata during that restart retain the
    // current artist/title. The expensive file parsing itself remains cached.
    if (isCurrent(revision)) {
        app::UiEvent event{};
        event.kind = app::UiEventKind::MetadataChanged;
        event.generation = context.ui_generation;
        event.metadata_structured = true;
        std::snprintf(event.text, sizeof(event.text), "%s", metadata.artist);
        if (metadata.title[0]) {
            std::snprintf(event.secondary_text, sizeof(event.secondary_text),
                          "%s", metadata.title);
        } else if (!metadata.artist[0]) {
            formatLocalMetadata(metadata, track.name, event.secondary_text,
                                sizeof(event.secondary_text));
        }
        if (event.text[0] || event.secondary_text[0]) app::post_ui(event);
    }
    uint64_t reader_start_offset = 0;
    LocalSeekPoint seek_point{};
    if (context.seek_target_ms &&
        findLocalSeekPoint(file, track.path, track_info,
                           context.seek_target_ms, seek_point)) {
        reader_start_offset = seek_point.file_offset;
        context.seek_base_ms = seek_point.position_ms;
        ESP_LOGI(kTag,
                 "%s direct seek: offset=%llu prefix=%llu pre-roll=%lu ms",
                 codecName(context.display_type),
                 static_cast<unsigned long long>(reader_start_offset),
                 static_cast<unsigned long long>(seek_point.prefix_size),
                 static_cast<unsigned long>(context.seek_target_ms -
                                            context.seek_base_ms));
    }
    TrackReader reader(file);
    bool reader_prepared = false;
    if (context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_M4A &&
        context.seek_target_ms) {
        uint32_t indexed_base_ms = 0;
        if (reader.prepareM4aAacSeek(context.seek_target_ms, indexed_base_ms)) {
            context.seek_base_ms = indexed_base_ms;
            context.decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_AAC;
            reader_prepared = true;
        } else {
            ESP_LOGW(kTag,
                     "M4A indexed seek unavailable; using safe decode fallback");
        }
    }
    if (!reader_prepared &&
        !reader.prepare(context.decoder_type == ESP_AUDIO_SIMPLE_DEC_TYPE_M4A,
                        reader_start_offset, seek_point.prefix_size)) {
        ESP_LOGE(kTag, "input preparation failed: %s", track.path);
        std::fclose(file);
        return PlayResult::Failed;
    }
    setup_lock.release();
    status(app::TextId::SdOpening, context.ui_generation);

    context.decoded = static_cast<uint8_t*>(
        heap_caps_malloc(kDecodedBufferBytes, MALLOC_CAP_SPIRAM));
    context.stereo = static_cast<int16_t*>(
        heap_caps_malloc(kStereoBufferBytes, MALLOC_CAP_SPIRAM));
    auto* input = static_cast<uint8_t*>(
        heap_caps_malloc(kFileReadBytes, MALLOC_CAP_SPIRAM));
    void* loudness_storage = heap_caps_malloc(sizeof(LoudnessMeter), MALLOC_CAP_SPIRAM);
    if (loudness_storage) context.loudness = new (loudness_storage) LoudnessMeter();
    context.decoded_capacity = kDecodedBufferBytes;
    context.stereo_capacity = kStereoBufferBytes;

    PlayResult result = PlayResult::Failed;
    if (context.decoded && context.stereo && input) {
        esp_audio_simple_dec_cfg_t decoder_config{};
        decoder_config.dec_type = context.decoder_type;
        decoder_config.use_frame_dec = false;
        const esp_audio_err_t open_result =
            esp_audio_simple_dec_open(&decoder_config, &context.decoder);
        if (open_result == ESP_AUDIO_ERR_OK) {
            ESP_LOGI(kTag, "opening track %u: %s (%s)",
                     static_cast<unsigned>(selected_.load(std::memory_order_acquire) + 1),
                     track.path, codecName(context.display_type));
            context.last_log = esp_timer_get_time();
            context.next_progress_us = context.last_log;
            context.next_cooperative_yield_us = context.last_log +
                                                kDecoderYieldIntervalUs;
            while (isCurrent(revision)) {
                if (!waitPlayable(context)) break;
                const size_t bytes = reader.read(input, kFileReadBytes);
                context.input_bytes += bytes;
                const bool eos = bytes < kFileReadBytes;
                const bool consumed = consume(context, input, bytes, eos);
                if (!consumed) {
                    // WAV and a few other parsers can emit every complete PCM
                    // frame and still reject the trailing container bytes. At
                    // a clean physical EOF this is a completed track, not a
                    // playback failure. Preserve the queued tail before the
                    // controller advances to the next item.
                    if (eos && !reader.failed() && context.format_ready &&
                        context.decoded_bytes > 0 && isCurrent(revision)) {
                        ESP_LOGW(kTag,
                                 "%s parser rejected only the final tail; accepting EOF",
                                 codecName(context.decoder_type));
                        result = PlayResult::Completed;
                        output_.markStreamEnd(context.output_epoch);
                    }
                    break;
                }
                if (eos) {
                    result = reader.failed() || !context.format_ready
                        ? PlayResult::Failed : PlayResult::Completed;
                    if (result == PlayResult::Completed) {
                        output_.markStreamEnd(context.output_epoch);
                    }
                    break;
                }
            }
            if (!isCurrent(revision)) result = PlayResult::Stopped;
        } else {
            ESP_LOGE(kTag, "%s decoder open failed: %d",
                     codecName(context.decoder_type), static_cast<int>(open_result));
            status(app::TextId::SdUnsupportedFile, context.ui_generation);
        }
    } else {
        status(app::TextId::NotEnoughPsram, context.ui_generation);
    }

    if (result == PlayResult::Completed) {
        // Let already decoded PCM leave the output queue before asking the
        // controller for the next file. This preserves the final notes.
        while (isCurrent(revision) && output_.pcmFillPercent() > 0) {
            if (!waitPlayable(context)) break;
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        if (!isCurrent(revision)) result = PlayResult::Stopped;
        else if (context.sample_rate) publishProgress(context, true);
    }

    if (context.decoder) esp_audio_simple_dec_close(context.decoder);
    if (context.loudness) context.loudness->~LoudnessMeter();
    heap_caps_free(loudness_storage);
    heap_caps_free(context.decoded);
    heap_caps_free(context.converted);
    heap_caps_free(context.stereo);
    heap_caps_free(context.compressed);
    heap_caps_free(input);
    {
        hal::SharedSpiLock close_lock;
        std::fclose(file);
    }
    ESP_LOGI(kTag, "track closed: result=%u frames=%lu input=%llu KiB",
             static_cast<unsigned>(result), static_cast<unsigned long>(context.frames),
             static_cast<unsigned long long>(context.input_bytes / 1024));
    return result;
}

void SdPlayer::taskEntry(void* context) {
    static_cast<SdPlayer*>(context)->run();
}

void SdPlayer::run() {
    bool decoders_ready = false;
    while (true) {
        if (!enabled_.load(std::memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (!decoders_ready) {
            decoders_ready = ensureDecodersRegistered();
            if (!decoders_ready) {
                status(app::TextId::DecoderRegistrationFailed,
                       ui_generation_.load(std::memory_order_acquire));
                const uint32_t failed_revision = revision();
                enabled_.store(false, std::memory_order_release);
                app::Command command{};
                command.kind = app::CommandKind::SdPlaybackFailed;
                command.playback_revision = failed_revision;
                app::post_command(command);
                continue;
            }
        }

        const uint32_t selected_revision = revision();
        media::SdCard::Track track{};
        if (!card_.trackAt(selected_.load(std::memory_order_acquire), track)) {
            enabled_.store(false, std::memory_order_release);
            app::Command command{};
            command.kind = app::CommandKind::SdPlaybackFailed;
            command.playback_revision = selected_revision;
            app::post_command(command);
            continue;
        }

        active_.store(true, std::memory_order_release);
        const PlayResult result = playOnce(track, selected_revision);
        parked_.store(false, std::memory_order_release);
        active_.store(false, std::memory_order_release);
        if (!isCurrent(selected_revision)) continue;

        enabled_.store(false, std::memory_order_release);
        app::Command command{};
        command.kind = result == PlayResult::Completed
            ? app::CommandKind::SdTrackEnded : app::CommandKind::SdPlaybackFailed;
        command.playback_revision = selected_revision;
        app::post_command(command);
    }
}

} // namespace audio
