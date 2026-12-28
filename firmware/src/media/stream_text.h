#pragma once

#include <cstddef>
#include <cstring>

namespace media::stream_text {

// Recover a byte that was read as Latin-1 or Windows-1252 and UTF-8 encoded
// again. Only consume it if the entire original UTF-8 character is valid.
inline unsigned relayByte(const unsigned char*& p) {
    if ((p[0] == 0xc2 || p[0] == 0xc3) && (p[1] & 0xc0) == 0x80) {
        const unsigned byte = (p[0] == 0xc2 ? 0x80 : 0xc0) | (p[1] & 63);
        p += 2;
        return byte;
    }
    if (p[0] < 0xc4 || p[0] > 0xef || (p[1] & 0xc0) != 0x80) return 0;
    unsigned cp = ((p[0] & 31) << 6) | (p[1] & 63);
    if (p[0] >= 0xe0) {
        if ((p[2] & 0xc0) != 0x80) return 0;
        cp = ((cp & 1023) << 6) | (p[2] & 63);
    }
    constexpr unsigned short win[] = {
        0x20ac,0,0x201a,0x192,0x201e,0x2026,0x2020,0x2021,
        0x2c6,0x2030,0x160,0x2039,0x152,0,0x17d,0,
        0,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
        0x2dc,0x2122,0x161,0x203a,0x153,0,0x17e,0x178
    };
    for (unsigned i = 0; i < 32; ++i) {
        if (cp && win[i] == cp) {
            p += p[0] >= 0xe0 ? 3 : 2;
            return 0x80 + i;
        }
    }
    return 0;
}

inline void clean(char* text) {
    if (!text) return;
    auto* out = reinterpret_cast<unsigned char*>(text);
    const auto* in = out;
    bool space = false;
    while (*in) {
        if (*in <= 32 || *in == 127 || (in[0] == 0xc2 && in[1] == 0xa0)) {
            space = out != reinterpret_cast<unsigned char*>(text);
            in += *in == 0xc2 ? 2 : 1;
            continue;
        }
        if (space) *out++ = ' ';
        space = false;
        const auto* next = in;
        const unsigned lead = *in == 0xc3 ? relayByte(next) : 0;
        if (lead >= 0xc2 && lead <= 0xf4) {
            const unsigned width = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
            unsigned char bytes[4]{static_cast<unsigned char>(lead)};
            unsigned i = 1;
            for (; i < width; ++i) {
                unsigned b = relayByte(next);
                if (b < 0x80 || b > 0xbf) break;
                bytes[i] = static_cast<unsigned char>(b);
            }
            if (i == width && !(lead == 0xe0 && bytes[1] < 0xa0) &&
                !(lead == 0xed && bytes[1] >= 0xa0) && !(lead == 0xf0 && bytes[1] < 0x90) &&
                !(lead == 0xf4 && bytes[1] > 0x8f)) {
                std::memcpy(out, bytes, width);
                out += width;
                in = next;
                continue;
            }
        }
        *out++ = *in++;
    }
    *out = 0;
}

// Only infer a boundary for unstructured station text. Keep additional
// separators in the title, except for a repeated single-word artist.
inline void normalize(char* text) {
    clean(text);
    if (!text || !*text) return;
    char* first = nullptr;
    for (char* p = text; *p; ++p) {
        if (*p != ' ') continue;
        if (std::strncmp(p, " – ", 5) == 0 || std::strncmp(p, " — ", 5) == 0) {
            p[1] = '-';
            std::memmove(p + 2, p + 4, std::strlen(p + 4) + 1);
        }
        if (std::strncmp(p, " - ", 3) != 0) continue;
        if (!first) { first = p; continue; }
        const auto len = static_cast<size_t>(first - text);
        if (len >= 2 && !std::memchr(text, ' ', len) && p - first == static_cast<std::ptrdiff_t>(len + 3)
            && p[3] && std::memcmp(text, first + 3, len) == 0) {
            *first = '-';
            std::memmove(first + 1, first + 3, std::strlen(first + 3) + 1);
        }
        break;
    }
}
} // namespace media::stream_text
