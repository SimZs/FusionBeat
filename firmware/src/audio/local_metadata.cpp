#include "audio/local_metadata.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <limits>

#include "esp_heap_caps.h"
#include "esp_log.h"

namespace {
constexpr char kTag[] = "fusionbeat_sd_meta";
constexpr size_t kMaximumCommentBytes = 128 * 1024;
constexpr uint64_t kMaximumOggScanBytes = 512 * 1024;

uint32_t readBe32(const uint8_t* data) {
    return (static_cast<uint32_t>(data[0]) << 24) |
           (static_cast<uint32_t>(data[1]) << 16) |
           (static_cast<uint32_t>(data[2]) << 8) |
           static_cast<uint32_t>(data[3]);
}

uint64_t readBe64(const uint8_t* data) {
    return (static_cast<uint64_t>(readBe32(data)) << 32) | readBe32(data + 4);
}

uint32_t readLe24(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) |
           (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16);
}

uint32_t readLe32(const uint8_t* data) {
    return static_cast<uint32_t>(data[0]) |
           (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) |
           (static_cast<uint32_t>(data[3]) << 24);
}

uint32_t readSyncSafe32(const uint8_t* data) {
    if ((data[0] | data[1] | data[2] | data[3]) & 0x80) return 0;
    return (static_cast<uint32_t>(data[0]) << 21) |
           (static_cast<uint32_t>(data[1]) << 14) |
           (static_cast<uint32_t>(data[2]) << 7) |
           static_cast<uint32_t>(data[3]);
}

bool seekFile(FILE* file, uint64_t offset) {
    if (!file || offset > static_cast<uint64_t>(std::numeric_limits<off_t>::max())) {
        return false;
    }
    return fseeko(file, static_cast<off_t>(offset), SEEK_SET) == 0;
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
    return *actual == '\0' && *wanted == '\0';
}

size_t appendCodepoint(char* output, size_t capacity, size_t used, uint32_t codepoint) {
    if (!output || capacity == 0 || codepoint == 0) return used;
    uint8_t bytes[4]{};
    size_t count = 0;
    if (codepoint <= 0x7f) {
        bytes[0] = static_cast<uint8_t>(codepoint);
        count = 1;
    } else if (codepoint <= 0x7ff) {
        bytes[0] = static_cast<uint8_t>(0xc0 | (codepoint >> 6));
        bytes[1] = static_cast<uint8_t>(0x80 | (codepoint & 0x3f));
        count = 2;
    } else if (codepoint <= 0xffff && !(codepoint >= 0xd800 && codepoint <= 0xdfff)) {
        bytes[0] = static_cast<uint8_t>(0xe0 | (codepoint >> 12));
        bytes[1] = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3f));
        bytes[2] = static_cast<uint8_t>(0x80 | (codepoint & 0x3f));
        count = 3;
    } else if (codepoint <= 0x10ffff) {
        bytes[0] = static_cast<uint8_t>(0xf0 | (codepoint >> 18));
        bytes[1] = static_cast<uint8_t>(0x80 | ((codepoint >> 12) & 0x3f));
        bytes[2] = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3f));
        bytes[3] = static_cast<uint8_t>(0x80 | (codepoint & 0x3f));
        count = 4;
    }
    if (!count || used + count >= capacity) return used;
    std::memcpy(output + used, bytes, count);
    output[used + count] = '\0';
    return used + count;
}

uint32_t cp1252Codepoint(uint8_t byte) {
    static constexpr uint16_t kCp1252[32] = {
        0x20ac, 0x0081, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021,
        0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008d, 0x017d, 0x008f,
        0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014,
        0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x009d, 0x017e, 0x0178,
    };
    return byte >= 0x80 && byte <= 0x9f ? kCp1252[byte - 0x80] : byte;
}

void trimText(char* text) {
    if (!text || !text[0]) return;
    char* read = text;
    char* write = text;
    bool pending_space = false;
    while (*read) {
        const unsigned char value = static_cast<unsigned char>(*read++);
        if (value == '\r' || value == '\n' || value == '\t' || value == ' ') {
            if (write != text) pending_space = true;
            continue;
        }
        if (pending_space) *write++ = ' ';
        pending_space = false;
        *write++ = static_cast<char>(value);
    }
    *write = '\0';
}

void trimIncompleteUtf8(char* text) {
    if (!text) return;
    size_t position = 0;
    size_t valid = 0;
    while (text[position]) {
        const uint8_t lead = static_cast<uint8_t>(text[position]);
        size_t count = 1;
        if ((lead & 0xe0) == 0xc0) count = 2;
        else if ((lead & 0xf0) == 0xe0) count = 3;
        else if ((lead & 0xf8) == 0xf0) count = 4;
        else if (lead & 0x80) break;
        bool complete = true;
        for (size_t tail = 1; tail < count; ++tail) {
            const uint8_t value = static_cast<uint8_t>(text[position + tail]);
            if (!value || (value & 0xc0) != 0x80) {
                complete = false;
                break;
            }
        }
        if (!complete) break;
        position += count;
        valid = position;
    }
    text[valid] = '\0';
}

void decodeLatin(const uint8_t* input, size_t length, char* output, size_t capacity) {
    if (!output || !capacity) return;
    output[0] = '\0';
    size_t used = 0;
    for (size_t index = 0; index < length && input[index]; ++index) {
        used = appendCodepoint(output, capacity, used, cp1252Codepoint(input[index]));
    }
    trimText(output);
}

void decodeUtf8(const uint8_t* input, size_t length, char* output, size_t capacity) {
    if (!output || !capacity) return;
    output[0] = '\0';
    size_t used = 0;
    for (size_t index = 0; index < length && input[index];) {
        const uint8_t lead = input[index];
        size_t count = 1;
        if ((lead & 0xe0) == 0xc0) count = 2;
        else if ((lead & 0xf0) == 0xe0) count = 3;
        else if ((lead & 0xf8) == 0xf0) count = 4;
        else if (lead & 0x80) {
            ++index;
            continue;
        }
        if (index + count > length || used + count >= capacity) break;
        bool valid = true;
        for (size_t tail = 1; tail < count; ++tail) {
            if ((input[index + tail] & 0xc0) != 0x80) valid = false;
        }
        if (!valid) {
            ++index;
            continue;
        }
        std::memcpy(output + used, input + index, count);
        used += count;
        output[used] = '\0';
        index += count;
    }
    trimText(output);
}

void decodeUtf16(const uint8_t* input, size_t length, bool default_big_endian,
                 char* output, size_t capacity) {
    if (!output || !capacity) return;
    output[0] = '\0';
    bool big_endian = default_big_endian;
    size_t index = 0;
    if (length >= 2 && input[0] == 0xfe && input[1] == 0xff) {
        big_endian = true;
        index = 2;
    } else if (length >= 2 && input[0] == 0xff && input[1] == 0xfe) {
        big_endian = false;
        index = 2;
    }
    size_t used = 0;
    while (index + 1 < length) {
        const uint16_t first = big_endian
            ? static_cast<uint16_t>((input[index] << 8) | input[index + 1])
            : static_cast<uint16_t>(input[index] | (input[index + 1] << 8));
        index += 2;
        if (!first) break;
        uint32_t codepoint = first;
        if (first >= 0xd800 && first <= 0xdbff && index + 1 < length) {
            const uint16_t second = big_endian
                ? static_cast<uint16_t>((input[index] << 8) | input[index + 1])
                : static_cast<uint16_t>(input[index] | (input[index + 1] << 8));
            if (second >= 0xdc00 && second <= 0xdfff) {
                codepoint = 0x10000 + ((first - 0xd800) << 10) + (second - 0xdc00);
                index += 2;
            }
        }
        used = appendCodepoint(output, capacity, used, codepoint);
    }
    trimText(output);
}

void decodeId3Text(uint8_t* data, size_t length, bool unsynchronised,
                   char* output, size_t capacity) {
    if (!data || !length || !output || !capacity) return;
    if (unsynchronised) {
        size_t write = 0;
        for (size_t read = 0; read < length; ++read) {
            data[write++] = data[read];
            if (data[read] == 0xff && read + 1 < length && data[read + 1] == 0x00) ++read;
        }
        length = write;
    }
    const uint8_t encoding = data[0];
    if (encoding == 0) decodeLatin(data + 1, length - 1, output, capacity);
    else if (encoding == 1) decodeUtf16(data + 1, length - 1, false, output, capacity);
    else if (encoding == 2) decodeUtf16(data + 1, length - 1, true, output, capacity);
    else if (encoding == 3) decodeUtf8(data + 1, length - 1, output, capacity);
}

bool equalsFrame(const char* id, const char* v22, const char* v23) {
    return std::strcmp(id, v22) == 0 || std::strcmp(id, v23) == 0;
}

bool parseId3v2(FILE* file, uint64_t file_size, audio::LocalMetadata& metadata,
                uint64_t& audio_offset) {
    audio_offset = 0;
    if (!seekFile(file, 0)) return false;
    uint8_t header[10]{};
    if (std::fread(header, 1, sizeof(header), file) != sizeof(header) ||
        std::memcmp(header, "ID3", 3) != 0 || header[3] < 2 || header[3] > 4) {
        seekFile(file, 0);
        return false;
    }
    const uint8_t version = header[3];
    const uint8_t flags = header[5];
    const uint32_t body_size = readSyncSafe32(header + 6);
    const uint64_t tag_end = 10ULL + body_size;
    if (!body_size || tag_end > file_size) {
        seekFile(file, 0);
        return false;
    }
    audio_offset = tag_end + ((version == 4 && (flags & 0x10)) ? 10 : 0);
    uint64_t position = 10;
    if (flags & 0x40) {
        uint8_t size_bytes[4]{};
        if (!seekFile(file, position) || std::fread(size_bytes, 1, 4, file) != 4) {
            seekFile(file, 0);
            return false;
        }
        const uint32_t extended = version == 4
            ? readSyncSafe32(size_bytes) : readBe32(size_bytes) + 4;
        if (extended < 4 || position + extended > tag_end) {
            seekFile(file, 0);
            return false;
        }
        position += extended;
    }

    char album_artist[sizeof(metadata.artist)]{};
    while (position < tag_end) {
        const size_t header_size = version == 2 ? 6 : 10;
        uint8_t frame_header[10]{};
        if (tag_end - position < header_size || !seekFile(file, position) ||
            std::fread(frame_header, 1, header_size, file) != header_size) break;
        if (!frame_header[0]) break;
        char id[5]{};
        const size_t id_size = version == 2 ? 3 : 4;
        std::memcpy(id, frame_header, id_size);
        const uint32_t frame_size = version == 2
            ? (static_cast<uint32_t>(frame_header[3]) << 16) |
                  (static_cast<uint32_t>(frame_header[4]) << 8) | frame_header[5]
            : version == 4 ? readSyncSafe32(frame_header + 4)
                           : readBe32(frame_header + 4);
        position += header_size;
        if (!frame_size || frame_size > tag_end - position) break;

        char* destination = nullptr;
        if (equalsFrame(id, "TT2", "TIT2")) destination = metadata.title;
        else if (equalsFrame(id, "TP1", "TPE1")) destination = metadata.artist;
        else if (equalsFrame(id, "TAL", "TALB")) destination = metadata.album;
        else if (equalsFrame(id, "TP2", "TPE2")) destination = album_artist;
        if (destination && !destination[0]) {
            const bool unsupported_flags = version >= 3 &&
                ((version == 3 && (frame_header[9] & 0xc0)) ||
                 (version == 4 && (frame_header[9] & 0x0c)));
            if (!unsupported_flags) {
                uint8_t data[512]{};
                const size_t amount = std::min<size_t>(frame_size, sizeof(data));
                if (seekFile(file, position) && std::fread(data, 1, amount, file) == amount) {
                    const bool unsynchronised = (flags & 0x80) ||
                        (version == 4 && (frame_header[9] & 0x02));
                    decodeId3Text(data, amount, unsynchronised, destination,
                                  sizeof(metadata.title));
                }
            }
        }
        position += frame_size;
        if (metadata.title[0] && metadata.artist[0] && metadata.album[0]) break;
    }
    if (!metadata.artist[0] && album_artist[0]) {
        std::snprintf(metadata.artist, sizeof(metadata.artist), "%s", album_artist);
    }
    seekFile(file, 0);
    return !metadata.empty();
}

void parseId3v1(FILE* file, uint64_t file_size, audio::LocalMetadata& metadata) {
    if (file_size < 128 || !seekFile(file, file_size - 128)) return;
    uint8_t tag[128]{};
    if (std::fread(tag, 1, sizeof(tag), file) != sizeof(tag) ||
        std::memcmp(tag, "TAG", 3) != 0) return;
    if (!metadata.title[0]) decodeLatin(tag + 3, 30, metadata.title, sizeof(metadata.title));
    if (!metadata.artist[0]) decodeLatin(tag + 33, 30, metadata.artist, sizeof(metadata.artist));
    if (!metadata.album[0]) decodeLatin(tag + 63, 30, metadata.album, sizeof(metadata.album));
}

bool startsWithField(const uint8_t* data, size_t length, const char* field,
                     const uint8_t*& value, size_t& value_length) {
    const size_t field_length = std::strlen(field);
    if (length <= field_length || data[field_length] != '=') return false;
    for (size_t index = 0; index < field_length; ++index) {
        if (std::tolower(data[index]) != std::tolower(static_cast<unsigned char>(field[index]))) {
            return false;
        }
    }
    value = data + field_length + 1;
    value_length = length - field_length - 1;
    return true;
}

} // namespace

bool audio::parseVorbisComments(const uint8_t* data, size_t length,
                         audio::LocalMetadata& metadata) {
    if (!data || length < 8) return false;
    size_t position = 0;
    const uint32_t vendor_length = readLe32(data + position);
    position += 4;
    if (vendor_length > length - position) return false;
    position += vendor_length;
    if (length - position < 4) return false;
    const uint32_t count = readLe32(data + position);
    position += 4;
    char album_artist[sizeof(metadata.artist)]{};
    for (uint32_t index = 0; index < count && length - position >= 4; ++index) {
        const uint32_t item_length = readLe32(data + position);
        position += 4;
        if (item_length > length - position) break;
        const uint8_t* value = nullptr;
        size_t value_length = 0;
        char* destination = nullptr;
        if (startsWithField(data + position, item_length, "TITLE", value, value_length)) {
            destination = metadata.title;
        } else if (startsWithField(data + position, item_length, "ARTIST", value, value_length)) {
            destination = metadata.artist;
        } else if (startsWithField(data + position, item_length, "ALBUM", value, value_length)) {
            destination = metadata.album;
        } else if (startsWithField(data + position, item_length, "ALBUMARTIST",
                                   value, value_length)) {
            destination = album_artist;
        }
        if (destination && !destination[0]) {
            decodeUtf8(value, value_length, destination, sizeof(metadata.title));
        }
        position += item_length;
    }
    if (!metadata.artist[0] && album_artist[0]) {
        std::snprintf(metadata.artist, sizeof(metadata.artist), "%s", album_artist);
    }
    return !metadata.empty();
}

namespace {

void parseFlac(FILE* file, uint64_t file_size, uint64_t offset,
               audio::LocalMetadata& metadata) {
    uint8_t magic[4]{};
    if (offset + 4 > file_size || !seekFile(file, offset) ||
        std::fread(magic, 1, 4, file) != 4 || std::memcmp(magic, "fLaC", 4) != 0) return;
    uint64_t position = offset + 4;
    bool last = false;
    while (!last && position + 4 <= file_size) {
        uint8_t header[4]{};
        if (!seekFile(file, position) || std::fread(header, 1, 4, file) != 4) break;
        last = (header[0] & 0x80) != 0;
        const uint8_t type = header[0] & 0x7f;
        const uint32_t block_size = (static_cast<uint32_t>(header[1]) << 16) |
                                    (static_cast<uint32_t>(header[2]) << 8) | header[3];
        position += 4;
        if (block_size > file_size - position) break;
        if (type == 4 && block_size >= 8 && block_size <= kMaximumCommentBytes) {
            auto* block = static_cast<uint8_t*>(heap_caps_malloc(
                block_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (block && seekFile(file, position) &&
                std::fread(block, 1, block_size, file) == block_size) {
                parseVorbisComments(block, block_size, metadata);
            }
            heap_caps_free(block);
            break;
        }
        position += block_size;
    }
}

void parseOgg(FILE* file, uint64_t offset, audio::LocalMetadata& metadata) {
    auto* packet = static_cast<uint8_t*>(heap_caps_malloc(
        kMaximumCommentBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!packet || !seekFile(file, offset)) {
        heap_caps_free(packet);
        return;
    }
    size_t packet_used = 0;
    bool discard_packet = false;
    uint64_t scanned = 0;
    while (scanned < kMaximumOggScanBytes) {
        uint8_t header[27]{};
        if (std::fread(header, 1, sizeof(header), file) != sizeof(header) ||
            std::memcmp(header, "OggS", 4) != 0) break;
        scanned += sizeof(header);
        const size_t segment_count = header[26];
        uint8_t lacing[255]{};
        if (std::fread(lacing, 1, segment_count, file) != segment_count) break;
        scanned += segment_count;
        for (size_t segment = 0; segment < segment_count; ++segment) {
            const size_t amount = lacing[segment];
            if (!discard_packet && packet_used + amount <= kMaximumCommentBytes) {
                if (std::fread(packet + packet_used, 1, amount, file) != amount) {
                    discard_packet = true;
                    break;
                }
                packet_used += amount;
            } else {
                discard_packet = true;
                if (fseeko(file, static_cast<off_t>(amount), SEEK_CUR) != 0) break;
            }
            scanned += amount;
            if (amount < 255) {
                if (!discard_packet && packet_used > 7 &&
                    std::memcmp(packet, "\x03vorbis", 7) == 0) {
                    parseVorbisComments(packet + 7, packet_used - 7, metadata);
                    heap_caps_free(packet);
                    return;
                }
                if (!discard_packet && packet_used > 8 &&
                    std::memcmp(packet, "OpusTags", 8) == 0) {
                    parseVorbisComments(packet + 8, packet_used - 8, metadata);
                    heap_caps_free(packet);
                    return;
                }
                packet_used = 0;
                discard_packet = false;
            }
        }
    }
    heap_caps_free(packet);
}

struct Mp4Atom {
    uint64_t offset = 0;
    uint64_t size = 0;
    uint32_t type = 0;
    size_t header_size = 0;
};

constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint8_t>(d);
}

bool readMp4Atom(FILE* file, uint64_t offset, uint64_t end, Mp4Atom& atom) {
    if (offset > end || end - offset < 8 || !seekFile(file, offset)) return false;
    uint8_t header[16]{};
    if (std::fread(header, 1, 8, file) != 8) return false;
    const uint32_t size32 = readBe32(header);
    atom = {};
    atom.offset = offset;
    atom.type = readBe32(header + 4);
    atom.header_size = 8;
    if (size32 == 1) {
        if (end - offset < 16 || std::fread(header + 8, 1, 8, file) != 8) return false;
        atom.size = readBe64(header + 8);
        atom.header_size = 16;
    } else if (size32 == 0) {
        atom.size = end - offset;
    } else {
        atom.size = size32;
    }
    return atom.size >= atom.header_size && atom.size <= end - offset;
}

char* mp4Destination(uint32_t type, audio::LocalMetadata& metadata,
                     char* album_artist) {
    if (type == fourcc(static_cast<char>(0xa9), 'n', 'a', 'm')) return metadata.title;
    if (type == fourcc(static_cast<char>(0xa9), 'A', 'R', 'T')) return metadata.artist;
    if (type == fourcc(static_cast<char>(0xa9), 'a', 'l', 'b')) return metadata.album;
    if (type == fourcc('a', 'A', 'R', 'T')) return album_artist;
    return nullptr;
}

void parseMp4Tag(FILE* file, const Mp4Atom& tag, char* destination, size_t capacity) {
    if (!destination || destination[0]) return;
    uint64_t position = tag.offset + tag.header_size;
    const uint64_t end = tag.offset + tag.size;
    while (position < end) {
        Mp4Atom child{};
        if (!readMp4Atom(file, position, end, child)) break;
        if (child.type == fourcc('d', 'a', 't', 'a') &&
            child.size >= child.header_size + 8) {
            const size_t available = static_cast<size_t>(std::min<uint64_t>(
                child.size - child.header_size - 8, 511));
            uint8_t text[512]{};
            uint8_t flags[8]{};
            if (seekFile(file, child.offset + child.header_size) &&
                std::fread(flags, 1, sizeof(flags), file) == sizeof(flags) &&
                std::fread(text, 1, available, file) == available) {
                const uint32_t data_type = readBe32(flags) & 0x00ffffff;
                if (data_type == 2) decodeUtf16(text, available, true, destination, capacity);
                else decodeUtf8(text, available, destination, capacity);
            }
            return;
        }
        position += child.size;
    }
}

void parseMp4Range(FILE* file, uint64_t begin, uint64_t end,
                   audio::LocalMetadata& metadata, char* album_artist,
                   unsigned depth = 0) {
    if (depth > 6) return;
    uint64_t position = begin;
    while (position < end) {
        Mp4Atom atom{};
        if (!readMp4Atom(file, position, end, atom)) break;
        char* destination = mp4Destination(atom.type, metadata, album_artist);
        if (destination) {
            parseMp4Tag(file, atom, destination, sizeof(metadata.title));
        } else if (atom.type == fourcc('m', 'o', 'o', 'v') ||
                   atom.type == fourcc('u', 'd', 't', 'a') ||
                   atom.type == fourcc('i', 'l', 's', 't') ||
                   atom.type == fourcc('m', 'e', 't', 'a')) {
            uint64_t child_begin = atom.offset + atom.header_size;
            if (atom.type == fourcc('m', 'e', 't', 'a')) child_begin += 4;
            if (child_begin <= atom.offset + atom.size) {
                parseMp4Range(file, child_begin, atom.offset + atom.size,
                              metadata, album_artist, depth + 1);
            }
        }
        position += atom.size;
    }
}

void parseMp4(FILE* file, uint64_t file_size, audio::LocalMetadata& metadata) {
    char album_artist[sizeof(metadata.artist)]{};
    parseMp4Range(file, 0, file_size, metadata, album_artist);
    if (!metadata.artist[0] && album_artist[0]) {
        std::snprintf(metadata.artist, sizeof(metadata.artist), "%s", album_artist);
    }
}

void parseWavInfo(FILE* file, uint64_t file_size, audio::LocalMetadata& metadata) {
    uint8_t riff[12]{};
    if (!seekFile(file, 0) || std::fread(riff, 1, sizeof(riff), file) != sizeof(riff) ||
        std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) return;
    uint64_t position = 12;
    while (position + 8 <= file_size) {
        uint8_t header[8]{};
        if (!seekFile(file, position) || std::fread(header, 1, 8, file) != 8) break;
        const uint32_t chunk_size = readLe32(header + 4);
        const uint64_t data_begin = position + 8;
        if (chunk_size > file_size - data_begin) break;
        if (std::memcmp(header, "LIST", 4) == 0 && chunk_size >= 4) {
            uint8_t list_type[4]{};
            if (seekFile(file, data_begin) && std::fread(list_type, 1, 4, file) == 4 &&
                std::memcmp(list_type, "INFO", 4) == 0) {
                uint64_t item_position = data_begin + 4;
                const uint64_t list_end = data_begin + chunk_size;
                while (item_position + 8 <= list_end) {
                    uint8_t item_header[8]{};
                    if (!seekFile(file, item_position) ||
                        std::fread(item_header, 1, 8, file) != 8) break;
                    const uint32_t item_size = readLe32(item_header + 4);
                    if (item_size > list_end - item_position - 8) break;
                    char* destination = nullptr;
                    if (std::memcmp(item_header, "INAM", 4) == 0) destination = metadata.title;
                    else if (std::memcmp(item_header, "IART", 4) == 0) destination = metadata.artist;
                    else if (std::memcmp(item_header, "IPRD", 4) == 0) destination = metadata.album;
                    if (destination && !destination[0]) {
                        uint8_t text[384]{};
                        const size_t amount = std::min<size_t>(item_size, sizeof(text));
                        if (seekFile(file, item_position + 8) &&
                            std::fread(text, 1, amount, file) == amount) {
                            decodeLatin(text, amount, destination, sizeof(metadata.title));
                        }
                    }
                    item_position += 8 + item_size + (item_size & 1);
                }
            }
        }
        position = data_begin + chunk_size + (chunk_size & 1);
    }
}

void copyFallbackName(const char* fallback, char* output, size_t capacity) {
    if (!output || !capacity) return;
    output[0] = '\0';
    if (!fallback) return;
    const char* name = std::strrchr(fallback, '/');
    name = name ? name + 1 : fallback;
    std::snprintf(output, capacity, "%s", name);
    char* dot = std::strrchr(output, '.');
    if (dot && dot != output) *dot = '\0';
    trimText(output);
}
} // namespace

namespace audio {

bool readLocalMetadata(FILE* file, const char* path, LocalMetadata& metadata) {
    metadata = {};
    if (!file || !path) return false;
    const uint64_t size = fileSize(file);
    if (!size) {
        seekFile(file, 0);
        return false;
    }

    uint64_t audio_offset = 0;
    parseId3v2(file, size, metadata, audio_offset);
    if (extensionIs(path, ".flac")) {
        parseFlac(file, size, audio_offset, metadata);
    } else if (extensionIs(path, ".ogg") || extensionIs(path, ".opus")) {
        parseOgg(file, audio_offset, metadata);
    } else if (extensionIs(path, ".m4a")) {
        parseMp4(file, size, metadata);
    } else if (extensionIs(path, ".wav")) {
        parseWavInfo(file, size, metadata);
    } else if (extensionIs(path, ".mp3") || extensionIs(path, ".aac")) {
        parseId3v1(file, size, metadata);
    }
    seekFile(file, 0);
    if (!metadata.empty()) {
        ESP_LOGI(kTag, "tags: artist='%s' title='%s' album='%s'",
                 metadata.artist, metadata.title, metadata.album);
    } else {
        ESP_LOGI(kTag, "no local tags: %s", path);
    }
    return !metadata.empty();
}

void formatLocalMetadata(const LocalMetadata& metadata, const char* fallback_name,
                         char* output, size_t capacity) {
    if (!output || !capacity) return;
    output[0] = '\0';
    if (metadata.artist[0] && metadata.title[0]) {
        std::snprintf(output, capacity, "%s - %s", metadata.artist, metadata.title);
    } else if (metadata.title[0]) {
        std::snprintf(output, capacity, "%s", metadata.title);
    } else if (metadata.artist[0]) {
        std::snprintf(output, capacity, "%s", metadata.artist);
    } else if (metadata.album[0]) {
        std::snprintf(output, capacity, "%s", metadata.album);
    } else {
        copyFallbackName(fallback_name, output, capacity);
    }
    trimIncompleteUtf8(output);
}

} // namespace audio
