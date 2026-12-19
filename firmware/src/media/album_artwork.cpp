#include "media/album_artwork.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <ctime>

#include "app/event_bus.h"
#include "audio/audio_output.h"
#include "audio/radio_stream.h"
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/idf_additions.h"
#include "hal/display_profile.h"
#include "myhardware.h"
#include "hal/image_color_profile.h"
#include "lvgl.h"
#include "net/saved_wifi.h"
#include "tjpgd.h"

extern "C" unsigned lodepng_decode32(unsigned char** out, unsigned* width,
                                      unsigned* height,
                                      const unsigned char* input,
                                      size_t input_size);
extern "C" const char* lodepng_error_text(unsigned code);

namespace {

constexpr char kTag[] = "fusionbeat_album";
constexpr char kSearchEndpoint[] = "https://api.deezer.com/search";
constexpr char kMusicBrainzSearchEndpoint[] =
    "https://musicbrainz.org/ws/2/recording/";
constexpr char kCoverArtArchiveEndpoint[] =
    "https://coverartarchive.org/release-group";
constexpr char kHttpUserAgent[] =
    "FusionBeat/0.1.0 (https://github.com/zssimon/FusionBeat)";
constexpr size_t kMaximumJsonBytes = 32 * 1024;
constexpr size_t kMaximumImageBytes = 512 * 1024;
constexpr unsigned kMaximumJpegDimension = 512;
constexpr unsigned kArtworkDimension = 136;
constexpr unsigned kArtworkDetailDimension = 320;
// One 320x320 PNG needs the 512 KiB download buffer plus roughly three
// 400 KiB blocks (inflated scanlines, LVGL draw buffer, cover frame). Before
// a download, release least-recently-used cached covers until the largest
// free PSRAM block reaches this size, so a large network buffer and PSRAM
// fragmentation do not leave the decoder without contiguous memory.
constexpr size_t kCoverDecodeHeadroomBytes = 1280 * 1024;
constexpr uint32_t kWorkerStackBytes = 12 * 1024;
// Share spare network-core time with IDLE while downloading or decoding a cover.
constexpr UBaseType_t kWorkerPriority = tskIDLE_PRIORITY;
constexpr BaseType_t kWorkerCore = 0;
constexpr int64_t kRequestDebounceUs = 1500000;
constexpr int64_t kNetworkWindowUs = 15 * 1000000LL;
constexpr int64_t kHttpDeadlineUs = 9 * 1000000LL;
constexpr int64_t kImageDeadlineUs = 45 * 1000000LL;
constexpr int64_t kMusicBrainzIntervalUs = 1100000LL;
// Match the already proven external-metadata HTTPS reserve.  The JSON, image
// and decoder work buffers all live in PSRAM; the separate contiguous-block
// check protects the HTTP/TLS and DMA paths from internal fragmentation.
// Keeping this gate above the metadata gate would permanently suppress covers
// whenever MQTT is connected, even with full PCM and compressed reserves.
constexpr size_t kMinimumInternalHeap = 16 * 1024;
constexpr size_t kMinimumInternalBlock = 7 * 1024;
// High-bitrate (roughly 320 kb/s) stations commonly settle at 49-59 KiB in
// the compressed buffer even while PCM stays almost full.  Requiring 72 KiB
// therefore disabled artwork entirely for those streams.  Forty KiB remains
// above the decoder's 32 KiB minimum reserve, and the separate 75% PCM guard
// keeps the auxiliary HTTPS transfer away from an audio underrun.
constexpr size_t kWebCompressedReserve = 40 * 1024;
constexpr int kMinimumMatchScore = 85;
constexpr int64_t kNoMatchCacheUs = 30 * 60 * 1000000LL;
constexpr int64_t kTransientFailureCacheUs = 2 * 60 * 1000000LL;

size_t frameBytes(const media::ArtworkFrame* frame) {
    return frame ? offsetof(media::ArtworkFrame, pixels) + frame->data_size : 0;
}

char* trim(char* value) {
    while (*value && std::isspace(static_cast<unsigned char>(*value))) ++value;
    char* end = value + std::strlen(value);
    while (end > value && std::isspace(static_cast<unsigned char>(end[-1]))) --end;
    *end = '\0';
    return value;
}

// Only remove known presentation labels, optionally followed by a year.
bool videoPresentationLabel(const char* text, size_t length) {
    while (length && text[length - 1] == ' ') --length;
    if (length >= 5 && text[length - 5] == ' ' &&
        std::strspn(text + length - 4, "0123456789") == 4) length -= 5;
    for (const char* label : {"Official Audio", "Official Video", "Official Music Video",
                              "Official Lyric Video", "Official Lyrics Video", "Lyric Video", "Lyrics"}) {
        if (length == std::strlen(label) && strncasecmp(text, label, length) == 0) return true;
    }
    return false;
}

void cleanVideoLookupTitle(char* title) {
    if (char* channel = std::strchr(title, '|')) *channel = 0;
    for (char* pos = title; *pos;) {
        char close = *pos == '(' ? ')' : (*pos == '[' ? ']' : 0);
        char* end = close ? std::strchr(pos + 1, close) : nullptr;
        if (end && videoPresentationLabel(pos + 1, end - pos - 1)) {
            char* next = end + 1;
            if (pos == title || pos[-1] == ' ') while (*next == ' ') ++next;
            std::memmove(pos, next, std::strlen(next) + 1);
        } else if (*pos == ' ' && videoPresentationLabel(pos + 1, std::strlen(pos + 1))) {
            *pos = 0;
        } else {
            ++pos;
        }
    }
}

uint32_t readUtf8(const unsigned char*& cursor) {
    const uint8_t first = *cursor++;
    if (first < 0x80) return first;
    uint32_t codepoint = 0;
    size_t continuation = 0;
    if ((first & 0xe0) == 0xc0) {
        codepoint = first & 0x1f;
        continuation = 1;
    } else if ((first & 0xf0) == 0xe0) {
        codepoint = first & 0x0f;
        continuation = 2;
    } else if ((first & 0xf8) == 0xf0) {
        codepoint = first & 0x07;
        continuation = 3;
    } else {
        return ' ';
    }
    for (size_t index = 0; index < continuation; ++index) {
        if ((*cursor & 0xc0) != 0x80) return ' ';
        codepoint = (codepoint << 6) | (*cursor++ & 0x3f);
    }
    return codepoint;
}

char foldLatin(uint32_t codepoint) {
    if (codepoint >= 'A' && codepoint <= 'Z')
        return static_cast<char>(codepoint - 'A' + 'a');
    if ((codepoint >= 'a' && codepoint <= 'z') ||
        (codepoint >= '0' && codepoint <= '9'))
        return static_cast<char>(codepoint);
    switch (codepoint) {
    case 0x00c0: case 0x00c1: case 0x00c2: case 0x00c3: case 0x00c4:
    case 0x00c5: case 0x00e0: case 0x00e1: case 0x00e2: case 0x00e3:
    case 0x00e4: case 0x00e5: return 'a';
    case 0x00c7: case 0x00e7: return 'c';
    case 0x00c8: case 0x00c9: case 0x00ca: case 0x00cb:
    case 0x00e8: case 0x00e9: case 0x00ea: case 0x00eb: return 'e';
    case 0x00cc: case 0x00cd: case 0x00ce: case 0x00cf:
    case 0x00ec: case 0x00ed: case 0x00ee: case 0x00ef: return 'i';
    case 0x00d1: case 0x00f1: return 'n';
    case 0x00d2: case 0x00d3: case 0x00d4: case 0x00d5: case 0x00d6:
    case 0x00d8: case 0x00f2: case 0x00f3: case 0x00f4: case 0x00f5:
    case 0x00f6: case 0x00f8: case 0x0150: case 0x0151: return 'o';
    case 0x00d9: case 0x00da: case 0x00db: case 0x00dc:
    case 0x00f9: case 0x00fa: case 0x00fb: case 0x00fc:
    case 0x0170: case 0x0171: return 'u';
    case 0x00dd: case 0x00fd: case 0x00ff: return 'y';
    case 0x00df: return 's';
    default: return 0;
    }
}

// Compare complete labels. Keep punctuation and non-Latin characters so that
// unrelated names cannot collapse to the same search tokens.
bool sameRadioLabel(const char* artist, const char* label) {
    const auto* a = reinterpret_cast<const unsigned char*>(artist);
    const auto* b = reinterpret_cast<const unsigned char*>(label);
    auto next = [](const unsigned char*& cursor) -> uint32_t {
        if (!*cursor) return 0;
        if (std::isspace(*cursor)) {
            while (std::isspace(*cursor)) ++cursor;
            return *cursor ? ' ' : 0;
        }
        const uint32_t cp = readUtf8(cursor);
        const char folded = foldLatin(cp);
        return folded ? static_cast<uint32_t>(folded) : cp;
    };
    while (std::isspace(*a)) ++a;
    while (std::isspace(*b)) ++b;
    if (!*a || !*b) return false;
    for (;;) {
        const uint32_t left = next(a);
        if (left != next(b)) return false;
        if (!left) return true;
    }
}

void normalizeText(const char* source, char* destination, size_t capacity) {
    if (!destination || !capacity) return;
    destination[0] = '\0';
    if (!source) return;
    size_t used = 0;
    bool pending_space = false;
    const auto* cursor = reinterpret_cast<const unsigned char*>(source);
    while (*cursor && used + 1 < capacity) {
        const uint32_t codepoint = readUtf8(cursor);
        const char folded = foldLatin(codepoint);
        if (folded) {
            if (pending_space && used && used + 1 < capacity)
                destination[used++] = ' ';
            destination[used++] = folded;
            pending_space = false;
        } else {
            pending_space = used != 0;
        }
    }
    destination[used] = '\0';
}

bool primaryArtistQuery(const char* artist, char* destination,
                        size_t capacity) {
    if (!artist || !destination || capacity < 2) return false;
    constexpr const char* separators[] = {
        " / ", " & ", " feat. ", " feat ", " ft. ", " ft ",
        " x ", " vs. ", " vs "};
    const char* cut = nullptr;
    for (const char* separator : separators) {
        const char* match = std::strstr(artist, separator);
        if (match && match != artist && (!cut || match < cut)) cut = match;
    }
    if (!cut) return false;
    size_t length = static_cast<size_t>(cut - artist);
    while (length && std::isspace(
            static_cast<unsigned char>(artist[length - 1])))
        --length;
    if (!length || length >= capacity) return false;
    std::memcpy(destination, artist, length);
    destination[length] = '\0';
    return true;
}

uint64_t metadataIdentity(const char* normalized_artist,
                          const char* normalized_title) {
    uint64_t hash = 1469598103934665603ULL;
    for (const char* part : {normalized_artist, "\x1f", normalized_title}) {
        for (const unsigned char* cursor =
                 reinterpret_cast<const unsigned char*>(part); *cursor; ++cursor) {
            hash ^= *cursor;
            hash *= 1099511628211ULL;
        }
    }
    return hash ? hash : 1;
}

struct TokenSpan {
    const char* begin = nullptr;
    size_t length = 0;
};

size_t tokens(const char* text, TokenSpan* output, size_t capacity) {
    size_t count = 0;
    const char* cursor = text;
    while (*cursor && count < capacity) {
        while (*cursor == ' ') ++cursor;
        if (!*cursor) break;
        const char* begin = cursor;
        while (*cursor && *cursor != ' ') ++cursor;
        output[count++] = {begin, static_cast<size_t>(cursor - begin)};
    }
    return count;
}

bool sameToken(const TokenSpan& a, const TokenSpan& b) {
    return a.length == b.length && std::memcmp(a.begin, b.begin, a.length) == 0;
}

int textScore(const char* expected, const char* candidate, int maximum) {
    if (!expected[0] || !candidate[0]) return 0;
    if (std::strcmp(expected, candidate) == 0) return maximum;
    TokenSpan expected_tokens[16]{};
    TokenSpan candidate_tokens[16]{};
    const size_t expected_count = tokens(expected, expected_tokens, 16);
    const size_t candidate_count = tokens(candidate, candidate_tokens, 16);
    if (!expected_count || !candidate_count) return 0;
    bool used[16]{};
    size_t common = 0;
    for (size_t left = 0; left < expected_count; ++left) {
        for (size_t right = 0; right < candidate_count; ++right) {
            if (!used[right] && sameToken(expected_tokens[left],
                                          candidate_tokens[right])) {
                used[right] = true;
                ++common;
                break;
            }
        }
    }
    int score = static_cast<int>((2 * common * maximum) /
                                 (expected_count + candidate_count));
    if ((std::strstr(expected, candidate) || std::strstr(candidate, expected)) &&
        score < maximum * 3 / 4)
        score = maximum * 3 / 4;
    return score;
}

bool hasToken(const char* text, const char* token) {
    TokenSpan spans[20]{};
    const size_t count = tokens(text, spans, 20);
    const TokenSpan wanted{token, std::strlen(token)};
    for (size_t index = 0; index < count; ++index) {
        if (sameToken(spans[index], wanted)) return true;
    }
    return false;
}

int versionPenalty(const char* expected, const char* candidate) {
    constexpr const char* qualifiers[] = {
        "live", "remix", "karaoke", "tribute", "instrumental", "cover"};
    int penalty = 0;
    for (const char* qualifier : qualifiers) {
        if (hasToken(candidate, qualifier) && !hasToken(expected, qualifier))
            penalty += 18;
    }
    return penalty;
}

bool stripBracketedSegments(const char* source, char* destination,
                            size_t capacity) {
    if (!source || !destination || capacity < 2) return false;
    destination[0] = '\0';
    size_t used = 0;
    unsigned depth = 0;
    bool changed = false;
    bool pending_space = false;
    for (const unsigned char* cursor =
             reinterpret_cast<const unsigned char*>(source); *cursor; ++cursor) {
        const unsigned char value = *cursor;
        if (value == '(' || value == '[' || value == '{') {
            ++depth;
            changed = true;
            pending_space = used != 0;
            continue;
        }
        if (value == ')' || value == ']' || value == '}') {
            if (!depth) return false;
            --depth;
            changed = true;
            pending_space = used != 0;
            continue;
        }
        if (depth) continue;
        if (std::isspace(value)) {
            pending_space = used != 0;
            continue;
        }
        if (pending_space && used && used + 1 < capacity)
            destination[used++] = ' ';
        if (used + 1 >= capacity) return false;
        destination[used++] = static_cast<char>(value);
        pending_space = false;
    }
    if (depth || !changed) return false;
    while (used && (std::isspace(static_cast<unsigned char>(destination[used - 1])) ||
                    std::strchr("-|,;:/", destination[used - 1])))
        --used;
    destination[used] = '\0';
    char normalized[96]{};
    normalizeText(destination, normalized, sizeof(normalized));
    return normalized[0] != '\0';
}

bool stripApostropheMarks(const char* source, char* destination,
                          size_t capacity) {
    if (!source || !destination || capacity < 2) return false;
    destination[0] = '\0';
    size_t used = 0;
    bool changed = false;
    const auto* cursor = reinterpret_cast<const unsigned char*>(source);
    while (*cursor) {
        size_t skip = 0;
        if (*cursor == '\'') skip = 1;  // ASCII apostrophe
        else if (cursor[0] == 0xe2 && cursor[1] == 0x80 &&
                 (cursor[2] == 0x98 || cursor[2] == 0x99))
            skip = 3;  // Unicode left/right single quotation marks
        else if (cursor[0] == 0xca && cursor[1] == 0xbc)
            skip = 2;  // Unicode modifier letter apostrophe
        else if (cursor[0] == 0xef && cursor[1] == 0xbc && cursor[2] == 0x87)
            skip = 3;  // Full-width apostrophe
        if (skip) {
            cursor += skip;
            changed = true;
            continue;
        }
        if (used + 1 >= capacity) return false;
        destination[used++] = static_cast<char>(*cursor++);
    }
    destination[used] = '\0';
    if (!changed) return false;
    char normalized[96]{};
    normalizeText(destination, normalized, sizeof(normalized));
    return normalized[0] != '\0';
}

struct DeezerMatch {
    int score = -1;
    double rank = -1;
    int result_count = 0;
    char cover[384]{};
    char artist[96]{};
    char title[96]{};
};

struct MusicBrainzMatch {
    int score = -1;
    int catalog_score = -1;
    char release_group[37]{};
    char artist[96]{};
    char title[96]{};
};

bool urlEncode(const char* source, char* destination, size_t capacity) {
    constexpr char kHex[] = "0123456789ABCDEF";
    if (!source || !destination || capacity < 2) return false;
    size_t used = 0;
    for (const unsigned char* cursor =
             reinterpret_cast<const unsigned char*>(source); *cursor; ++cursor) {
        const bool unreserved = (*cursor >= 'a' && *cursor <= 'z') ||
            (*cursor >= 'A' && *cursor <= 'Z') ||
            (*cursor >= '0' && *cursor <= '9') || *cursor == '-' ||
            *cursor == '_' || *cursor == '.' || *cursor == '~';
        const size_t needed = unreserved ? 1 : 3;
        if (used + needed >= capacity) return false;
        if (unreserved) destination[used++] = static_cast<char>(*cursor);
        else {
            destination[used++] = '%';
            destination[used++] = kHex[*cursor >> 4];
            destination[used++] = kHex[*cursor & 0x0f];
        }
    }
    destination[used] = '\0';
    return used != 0;
}

bool makeDeezerPngUrl(const char* source, unsigned dimension,
                      char* destination, size_t capacity) {
    if (!source || !destination || capacity == 0) return false;
    // Deezer's CDN accepts arbitrary square sizes and PNG output.  Asking for
    // the display's native size avoids both a larger transfer and the
    // progressive-JPEG variant used by a subset of covers (TJpgDec only
    // supports baseline JPEG).
    const char* filename = std::strrchr(source, '/');
    if (!filename || std::strncmp(source, "https://cdn-images.dzcdn.net/", 29) != 0)
        return false;
    const size_t prefix = static_cast<size_t>(filename - source + 1);
    const int written = std::snprintf(
        destination, capacity, "%.*s%ux%u-000000-80-0-0.png",
        static_cast<int>(prefix), source, dimension, dimension);
    return written > 0 && static_cast<size_t>(written) < capacity;
}

struct Download {
    uint8_t* data = nullptr;
    size_t size = 0;
    int status = 0;
    char content_type[40]{};
};

esp_err_t httpEvent(esp_http_client_event_t* event) {
    auto* response = static_cast<Download*>(event->user_data);
    if (response && event->event_id == HTTP_EVENT_ON_HEADER &&
        event->header_key && event->header_value &&
        strcasecmp(event->header_key, "Content-Type") == 0) {
        std::snprintf(response->content_type, sizeof(response->content_type),
                      "%s", event->header_value);
    }
    return ESP_OK;
}

bool fetch(const char* url, size_t maximum_bytes, Download& response,
           const std::atomic<uint32_t>* latest = nullptr, uint32_t serial = 0) {
    response = {};
    response.data = static_cast<uint8_t*>(heap_caps_malloc(
        maximum_bytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!response.data) return false;
    esp_http_client_config_t config{};
    config.url = url;
    config.event_handler = httpEvent;
    config.user_data = &response;
    config.timeout_ms = 2500;
    config.buffer_size = 2048;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    // Native open/read mode does not automatically repeat a redirected
    // request, therefore redirects are advanced explicitly below.  HTTPS
    // downgrade protection remains enforced by esp_http_client_set_redirection.
    config.disable_auto_redirect = true;
    config.max_redirection_count = 4;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    bool okay = false;
    if (client) {
        esp_http_client_set_header(client, "Accept-Encoding", "identity");
        esp_http_client_set_header(client, "User-Agent", kHttpUserAgent);
        for (unsigned redirects = 0; redirects <= 4 && !okay; ++redirects) {
            response.size = 0;
            response.status = 0;
            response.content_type[0] = '\0';
            const esp_err_t opened = esp_http_client_open(client, 0);
            if (opened != ESP_OK) {
                ESP_LOGW(kTag, "HTTPS open failed: %s", esp_err_to_name(opened));
                break;
            }
            const int64_t content_length = esp_http_client_fetch_headers(client);
            response.status = esp_http_client_get_status_code(client);
            const bool redirected = response.status == 301 ||
                response.status == 302 || response.status == 303 ||
                response.status == 307 || response.status == 308;
            if (redirected && redirects < 4) {
                const esp_err_t redirection =
                    esp_http_client_set_redirection(client);
                esp_http_client_close(client);
                if (redirection == ESP_OK) continue;
                ESP_LOGW(kTag, "HTTPS redirect rejected: %s",
                         esp_err_to_name(redirection));
                break;
            }
            if (response.status == 200 && content_length >= 0 &&
                (content_length == 0 ||
                 content_length <= static_cast<int64_t>(maximum_bytes))) {
                const int64_t started = esp_timer_get_time();
                const int64_t deadline = started + (latest ? kImageDeadlineUs : kHttpDeadlineUs);
                int64_t progress_deadline = started + kHttpDeadlineUs;
                while (response.size < maximum_bytes &&
                       esp_timer_get_time() < std::min(deadline, progress_deadline) &&
                       (!latest || latest->load(std::memory_order_acquire) == serial)) {
                    const int bytes = esp_http_client_read(
                        client, reinterpret_cast<char*>(response.data + response.size),
                        static_cast<int>(std::min<size_t>(
                            2048, maximum_bytes - response.size)));
                    if (bytes > 0) {
                        response.size += static_cast<size_t>(bytes);
                        progress_deadline = esp_timer_get_time() + kHttpDeadlineUs;
                    } else if (bytes == -ESP_ERR_HTTP_EAGAIN) {
                        vTaskDelay(pdMS_TO_TICKS(10));
                        continue;
                    } else break;
                    if (content_length > 0 &&
                        response.size >= static_cast<size_t>(content_length))
                        break;
                }
                response.data[response.size] = 0;
                okay = (!latest || latest->load(std::memory_order_acquire) == serial) &&
                    response.size > 0 &&
                    (content_length <= 0 ||
                     response.size == static_cast<size_t>(content_length) ||
                     esp_http_client_is_complete_data_received(client));
            }
            esp_http_client_close(client);
            break;
        }
        esp_http_client_cleanup(client);
    }
    if (!okay) {
        ESP_LOGW(kTag, "download failed: HTTP=%d bytes=%u type=%s", response.status,
                 static_cast<unsigned>(response.size), response.content_type);
        heap_caps_free(response.data);
        response = {};
    }
    return okay;
}

bool validMusicBrainzId(const char* value) {
    if (!value || std::strlen(value) != 36) return false;
    for (size_t index = 0; index < 36; ++index) {
        const unsigned char character = static_cast<unsigned char>(value[index]);
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (character != '-') return false;
        } else if (!std::isxdigit(character)) {
            return false;
        }
    }
    return true;
}

bool musicBrainzArtist(const cJSON* recording, char* destination,
                       size_t capacity) {
    if (!recording || !destination || capacity < 2) return false;
    destination[0] = '\0';
    const cJSON* credits = cJSON_GetObjectItemCaseSensitive(
        recording, "artist-credit");
    if (!cJSON_IsArray(credits)) return false;
    size_t used = 0;
    const int count = cJSON_GetArraySize(credits);
    for (int index = 0; index < count; ++index) {
        const cJSON* credit = cJSON_GetArrayItem(credits, index);
        const cJSON* name = cJSON_GetObjectItemCaseSensitive(credit, "name");
        if (!cJSON_IsString(name)) {
            const cJSON* artist = cJSON_GetObjectItemCaseSensitive(
                credit, "artist");
            name = cJSON_GetObjectItemCaseSensitive(artist, "name");
        }
        if (!cJSON_IsString(name)) continue;
        const char* parts[2] = {name->valuestring, nullptr};
        const cJSON* join = cJSON_GetObjectItemCaseSensitive(
            credit, "joinphrase");
        if (cJSON_IsString(join)) parts[1] = join->valuestring;
        for (const char* part : parts) {
            if (!part) continue;
            const size_t length = std::strlen(part);
            if (used + length >= capacity) return false;
            std::memcpy(destination + used, part, length);
            used += length;
        }
    }
    destination[used] = '\0';
    return used != 0;
}

const char* musicBrainzReleaseGroup(const cJSON* recording) {
    const cJSON* releases = cJSON_GetObjectItemCaseSensitive(
        recording, "releases");
    if (!cJSON_IsArray(releases)) return nullptr;
    const int count = cJSON_GetArraySize(releases);
    for (int index = 0; index < count; ++index) {
        const cJSON* release = cJSON_GetArrayItem(releases, index);
        const cJSON* group = cJSON_GetObjectItemCaseSensitive(
            release, "release-group");
        const cJSON* id = cJSON_GetObjectItemCaseSensitive(group, "id");
        if (cJSON_IsString(id) && validMusicBrainzId(id->valuestring))
            return id->valuestring;
    }
    return nullptr;
}

bool resolveMusicBrainzCoverUrl(const char* artist, const char* title,
                                char* url, size_t capacity) {
    if (!artist || !title || !artist[0] || !title[0] || !url || !capacity)
        return false;
    // MusicBrainz requires no more than one request per second from an IP.
    // This worker is the sole caller, so a monotonic timestamp is sufficient.
    // One delayed retry absorbs the service's occasional transient 503 without
    // turning metadata changes into an aggressive retry loop.
    static int64_t previous_request_us = 0;

    char query[200]{};
    std::snprintf(query, sizeof(query), "%s %s", artist, title);
    char encoded[600]{};
    if (!urlEncode(query, encoded, sizeof(encoded))) return false;
    char endpoint[768]{};
    const int endpoint_length = std::snprintf(
        endpoint, sizeof(endpoint), "%s?query=%s&fmt=json&limit=5",
        kMusicBrainzSearchEndpoint, encoded);
    if (endpoint_length <= 0 ||
        static_cast<size_t>(endpoint_length) >= sizeof(endpoint))
        return false;

    Download response{};
    bool downloaded = false;
    for (unsigned attempt = 0; attempt < 2 && !downloaded; ++attempt) {
        const int64_t now = esp_timer_get_time();
        const int64_t remaining = previous_request_us +
            kMusicBrainzIntervalUs - now;
        if (previous_request_us && remaining > 0) {
            vTaskDelay(pdMS_TO_TICKS(static_cast<uint32_t>(
                (remaining + 999) / 1000)));
        }
        previous_request_us = esp_timer_get_time();
        downloaded = fetch(endpoint, kMaximumJsonBytes, response);
        if (!downloaded && attempt == 0)
            ESP_LOGW(kTag, "MusicBrainz lookup failed; retrying once");
    }
    if (!downloaded) return false;
    cJSON* root = cJSON_ParseWithLength(
        reinterpret_cast<const char*>(response.data), response.size);
    heap_caps_free(response.data);
    if (!root) {
        ESP_LOGW(kTag, "MusicBrainz response is not valid JSON");
        return false;
    }

    MusicBrainzMatch best{};
    const cJSON* recordings = cJSON_GetObjectItemCaseSensitive(
        root, "recordings");
    const int count = cJSON_IsArray(recordings)
        ? cJSON_GetArraySize(recordings) : 0;
    char expected_artist[96]{};
    char expected_title[96]{};
    normalizeText(artist, expected_artist, sizeof(expected_artist));
    normalizeText(title, expected_title, sizeof(expected_title));
    for (int index = 0; index < count; ++index) {
        const cJSON* recording = cJSON_GetArrayItem(recordings, index);
        const cJSON* candidate_title_json =
            cJSON_GetObjectItemCaseSensitive(recording, "title");
        if (!cJSON_IsString(candidate_title_json)) continue;
        char candidate_artist[96]{};
        if (!musicBrainzArtist(recording, candidate_artist,
                               sizeof(candidate_artist))) continue;
        const char* release_group = musicBrainzReleaseGroup(recording);
        if (!release_group) continue;
        char normalized_artist[96]{};
        char normalized_title[96]{};
        normalizeText(candidate_artist, normalized_artist,
                      sizeof(normalized_artist));
        normalizeText(candidate_title_json->valuestring, normalized_title,
                      sizeof(normalized_title));
        const int score = textScore(expected_artist, normalized_artist, 50) +
            textScore(expected_title, normalized_title, 70) -
            versionPenalty(expected_title, normalized_title);
        const cJSON* catalog_score_json =
            cJSON_GetObjectItemCaseSensitive(recording, "score");
        const int catalog_score = cJSON_IsNumber(catalog_score_json)
            ? catalog_score_json->valueint : 0;
        if (score > best.score ||
            (score == best.score && catalog_score > best.catalog_score)) {
            best.score = score;
            best.catalog_score = catalog_score;
            std::snprintf(best.release_group, sizeof(best.release_group),
                          "%s", release_group);
            std::snprintf(best.artist, sizeof(best.artist), "%s",
                          candidate_artist);
            std::snprintf(best.title, sizeof(best.title), "%s",
                          candidate_title_json->valuestring);
        }
    }
    cJSON_Delete(root);
    if (best.score < kMinimumMatchScore || !best.release_group[0]) {
        ESP_LOGW(kTag,
                 "no reliable MusicBrainz match: best score=%d for '%s' - '%s'",
                 best.score, artist, title);
        return false;
    }
    const int written = std::snprintf(
        url, capacity, "%s/%s/front-250", kCoverArtArchiveEndpoint,
        best.release_group);
    if (written <= 0 || static_cast<size_t>(written) >= capacity) return false;
    ESP_LOGI(kTag, "MusicBrainz match score=%d: '%s' - '%s' (%s)",
             best.score, best.artist, best.title, best.release_group);
    return true;
}

struct JpegInput {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t offset = 0;
};

struct JpegOutput {
    media::ArtworkFrame* frame = nullptr;
    uint16_t source_width = 0;
    uint16_t source_height = 0;
    uint16_t output_dimension = 0;
    const std::atomic<uint32_t>* latest_serial = nullptr;
    uint32_t serial = 0;
};

struct JpegSession {
    JpegInput input{};
    JpegOutput output{};
};

size_t jpegInput(JDEC* decoder, uint8_t* buffer, size_t requested) {
    auto* session = static_cast<JpegSession*>(decoder->device);
    const size_t available = session->input.offset < session->input.size
        ? session->input.size - session->input.offset : 0;
    const size_t count = std::min(requested, available);
    if (buffer && count) {
        std::memcpy(buffer, session->input.data + session->input.offset, count);
    }
    session->input.offset += count;
    return count;
}

// Mild midtone correction for the inverted panel color profile.
void writeCoverPixel(uint8_t* destination, uint8_t red, uint8_t green, uint8_t blue,
                     uint8_t alpha, bool inverted) {
#if FUSIONBEAT_INVERTED_PANEL_COLOR_PROFILE
    if (inverted) {
        green += (green * (255 - green) + 512) / 1024;
        blue -= (blue * (255 - blue) + 1024) / 2048;
    }
#endif
    hal::image_color_profile::writeArgb8888(destination, red, green, blue, alpha, inverted);
}

int jpegOutput(JDEC* decoder, void* bitmap, JRECT* rectangle) {
    auto* session = static_cast<JpegSession*>(decoder->device);
    JpegOutput& output = session->output;
    if (!output.frame || !bitmap || !rectangle ||
        output.latest_serial->load(std::memory_order_acquire) != output.serial)
        return 0;
    const auto* rgb = static_cast<const uint8_t*>(bitmap);
    const unsigned dimension = output.output_dimension;
    const unsigned block_width = rectangle->right - rectangle->left + 1;
    for (unsigned y = 0; y < dimension; ++y) {
        const unsigned source_y = dimension > 1 && output.source_height > 1
            ? static_cast<unsigned>((static_cast<uint64_t>(y) *
                  (output.source_height - 1) + (dimension - 1) / 2) /
                 (dimension - 1))
            : 0;
        if (source_y < rectangle->top || source_y > rectangle->bottom) continue;
        for (unsigned x = 0; x < dimension; ++x) {
            const unsigned source_x = dimension > 1 && output.source_width > 1
                ? static_cast<unsigned>((static_cast<uint64_t>(x) *
                      (output.source_width - 1) + (dimension - 1) / 2) /
                     (dimension - 1))
                : 0;
            if (source_x < rectangle->left || source_x > rectangle->right) continue;
            const size_t source =
                (static_cast<size_t>(source_y - rectangle->top) * block_width +
                 (source_x - rectangle->left)) * 3;
            const uint8_t red = rgb[source];
            const uint8_t green = rgb[source + 1];
            const uint8_t blue = rgb[source + 2];
            const size_t destination =
                (static_cast<size_t>(y) * dimension + x) * 4;
            writeCoverPixel(
                output.frame->pixels + destination,
                red, green, blue, 0xff, hal::displayInverted());
        }
    }
    return 1;
}

media::ArtworkFrame* decodeJpeg(const uint8_t* data, size_t size,
                                const std::atomic<uint32_t>& latest_serial,
                                uint32_t serial, unsigned dimension,
                                bool* out_of_memory = nullptr) {
    if (!data || size < 4 || data[0] != 0xff || data[1] != 0xd8) return nullptr;
    auto* work = static_cast<uint8_t*>(heap_caps_malloc(
        16 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!work) {
        if (out_of_memory) *out_of_memory = true;
        return nullptr;
    }
    JDEC decoder{};
    JpegSession session{};
    session.input = {data, size, 0};
    JRESULT result = jd_prepare(&decoder, jpegInput, work, 16 * 1024, &session);
    if (result != JDR_OK || !decoder.width || !decoder.height ||
        decoder.width > kMaximumJpegDimension ||
        decoder.height > kMaximumJpegDimension) {
        ESP_LOGW(kTag, "JPEG header rejected: result=%d size=%ux%u",
                 static_cast<int>(result), decoder.width, decoder.height);
        heap_caps_free(work);
        return nullptr;
    }
    const size_t payload = static_cast<size_t>(dimension) * dimension * 4;
    auto* frame = static_cast<media::ArtworkFrame*>(heap_caps_calloc(
        1, offsetof(media::ArtworkFrame, pixels) + payload,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!frame) {
        if (out_of_memory) *out_of_memory = true;
        heap_caps_free(work);
        return nullptr;
    }
    frame->width = dimension;
    frame->height = dimension;
    frame->stride = dimension * 4;
    frame->data_size = payload;
    session.output = {frame, decoder.width, decoder.height,
                      static_cast<uint16_t>(dimension),
                      &latest_serial, serial};
    result = jd_decomp(&decoder, jpegOutput, 0);
    heap_caps_free(work);
    if (result != JDR_OK ||
        latest_serial.load(std::memory_order_acquire) != serial) {
        ESP_LOGW(kTag, "JPEG decode stopped: result=%d", static_cast<int>(result));
        media::releaseArtworkFrame(frame);
        return nullptr;
    }
    ESP_LOGI(kTag, "album JPEG decoded: %ux%u -> %ux%u, checksum=%08lx",
             decoder.width, decoder.height, dimension, dimension,
             static_cast<unsigned long>(media::artworkFrameChecksum(frame)));
    return frame;
}

media::ArtworkFrame* decodePng(const uint8_t* data, size_t size,
                               const std::atomic<uint32_t>& latest_serial,
                               uint32_t serial, unsigned dimension,
                               bool* out_of_memory = nullptr) {
    static constexpr uint8_t signature[] =
        {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (!data || size < 24 ||
        std::memcmp(data, signature, sizeof(signature)) != 0)
        return nullptr;
    const auto read_be32 = [](const uint8_t* value) -> uint32_t {
        return (static_cast<uint32_t>(value[0]) << 24) |
               (static_cast<uint32_t>(value[1]) << 16) |
               (static_cast<uint32_t>(value[2]) << 8) |
               static_cast<uint32_t>(value[3]);
    };
    const unsigned header_width = read_be32(data + 16);
    const unsigned header_height = read_be32(data + 20);
    if (header_width != dimension || header_height != dimension) {
        ESP_LOGW(kTag, "album PNG dimensions rejected: %ux%u",
                 header_width, header_height);
        return nullptr;
    }

    unsigned char* decoded_handle = nullptr;
    unsigned width = 0;
    unsigned height = 0;
    const unsigned error = lodepng_decode32(&decoded_handle, &width, &height,
                                             data, size);
    auto* decoded = reinterpret_cast<lv_draw_buf_t*>(decoded_handle);
    if (error || !decoded || !decoded->data || width != header_width ||
        height != header_height ||
        decoded->header.cf != LV_COLOR_FORMAT_ARGB8888 ||
        decoded->header.w != width || decoded->header.h != height ||
        decoded->header.stride < width * 4u ||
        decoded->data_size < decoded->header.stride * height) {
        ESP_LOGW(kTag, "album PNG decode failed: %u: %s", error,
                 lodepng_error_text(error));
        // lodepng error 83: memory allocation failed.
        if (error == 83 && out_of_memory) *out_of_memory = true;
        if (decoded) lv_draw_buf_destroy(decoded);
        return nullptr;
    }
    if (latest_serial.load(std::memory_order_acquire) != serial) {
        lv_draw_buf_destroy(decoded);
        return nullptr;
    }

    const size_t payload = static_cast<size_t>(dimension) * dimension * 4;
    auto* frame = static_cast<media::ArtworkFrame*>(heap_caps_malloc(
        offsetof(media::ArtworkFrame, pixels) + payload,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!frame) {
        if (out_of_memory) *out_of_memory = true;
        lv_draw_buf_destroy(decoded);
        return nullptr;
    }
    frame->width = dimension;
    frame->height = dimension;
    frame->stride = dimension * 4;
    frame->data_size = payload;
    for (unsigned y = 0; y < dimension; ++y) {
        if (latest_serial.load(std::memory_order_acquire) != serial) {
            lv_draw_buf_destroy(decoded);
            media::releaseArtworkFrame(frame);
            return nullptr;
        }
        const uint8_t* source = decoded->data +
            static_cast<size_t>(y) * decoded->header.stride;
        uint8_t* destination = frame->pixels +
            static_cast<size_t>(y) * frame->stride;
        for (unsigned x = 0; x < dimension; ++x) {
            const uint8_t red = source[x * 4];
            const uint8_t green = source[x * 4 + 1];
            const uint8_t blue = source[x * 4 + 2];
            writeCoverPixel(
                destination + x * 4U, red, green, blue,
                source[x * 4 + 3], hal::displayInverted());
        }
    }
    lv_draw_buf_destroy(decoded);
    ESP_LOGI(kTag, "album PNG decoded: %ux%u, checksum=%08lx", width, height,
             static_cast<unsigned long>(media::artworkFrameChecksum(frame)));
    return frame;
}

media::ArtworkFrame* resizeFrame(
    const media::ArtworkFrame* source, unsigned dimension,
    const std::atomic<uint32_t>& latest_serial, uint32_t serial) {
    if (!source || !source->width || !source->height ||
        source->stride < source->width * 4u || !dimension)
        return nullptr;
    const size_t payload = static_cast<size_t>(dimension) * dimension * 4;
    auto* frame = static_cast<media::ArtworkFrame*>(heap_caps_malloc(
        offsetof(media::ArtworkFrame, pixels) + payload,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!frame) return nullptr;
    frame->width = dimension;
    frame->height = dimension;
    frame->stride = dimension * 4;
    frame->data_size = payload;

    // Bilinear downsampling runs only on the low-priority artwork worker.
    // 8.8 fixed-point weights keep the ESP32-S3 implementation compact while
    // preserving fine album-cover detail better than nearest-neighbour.
    for (unsigned y = 0; y < dimension; ++y) {
        if (latest_serial.load(std::memory_order_acquire) != serial) {
            media::releaseArtworkFrame(frame);
            return nullptr;
        }
        const uint32_t sy = dimension > 1 && source->height > 1
            ? static_cast<uint32_t>(
                  (static_cast<uint64_t>(y) * (source->height - 1) * 256u) /
                  (dimension - 1))
            : 0;
        const unsigned y0 = sy >> 8;
        const unsigned y1 = std::min<unsigned>(y0 + 1, source->height - 1);
        const uint32_t fy = sy & 0xffu;
        uint8_t* destination = frame->pixels +
            static_cast<size_t>(y) * frame->stride;
        for (unsigned x = 0; x < dimension; ++x) {
            const uint32_t sx = dimension > 1 && source->width > 1
                ? static_cast<uint32_t>(
                      (static_cast<uint64_t>(x) * (source->width - 1) * 256u) /
                      (dimension - 1))
                : 0;
            const unsigned x0 = sx >> 8;
            const unsigned x1 = std::min<unsigned>(x0 + 1, source->width - 1);
            const uint32_t fx = sx & 0xffu;
            const uint8_t* row0 = source->pixels +
                static_cast<size_t>(y0) * source->stride;
            const uint8_t* row1 = source->pixels +
                static_cast<size_t>(y1) * source->stride;
            for (unsigned channel = 0; channel < 4; ++channel) {
                const uint32_t top =
                    row0[x0 * 4 + channel] * (256u - fx) +
                    row0[x1 * 4 + channel] * fx;
                const uint32_t bottom =
                    row1[x0 * 4 + channel] * (256u - fx) +
                    row1[x1 * 4 + channel] * fx;
                destination[x * 4 + channel] = static_cast<uint8_t>(
                    (top * (256u - fy) + bottom * fy + 32768u) >> 16);
            }
        }
    }
    return frame;
}

} // namespace

namespace media {

AlbumArtworkService::~AlbumArtworkService() {
    app::set_ui_event_observer(nullptr, nullptr);
    if (task_) vTaskDeleteWithCaps(task_);
    if (queue_) vQueueDelete(queue_);
    clearCache();
    heap_caps_free(urls_);
}

bool AlbumArtworkService::begin() {
    if (queue_) return true;
    if (!urls_) {
        urls_ = static_cast<CoverUrl*>(heap_caps_calloc(
            kCacheEntries + 1, sizeof(CoverUrl), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!urls_) return false;
    }
    queue_ = xQueueCreate(1, sizeof(Request));
    if (!queue_) return false;
    if (xTaskCreatePinnedToCoreWithCaps(
            taskEntry, "album_art", kWorkerStackBytes, this, kWorkerPriority,
            &task_, kWorkerCore,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        vQueueDelete(queue_);
        queue_ = nullptr;
        return false;
    }
    app::set_ui_event_observer(eventObserver, this);
    ESP_LOGI(kTag, "Deezer album-art worker ready");
    return true;
}

void AlbumArtworkService::setDetailVisible(bool visible) {
    detail_visible_.store(visible, std::memory_order_release);
}

void AlbumArtworkService::refreshColorProfile() {
    if (!queue_) return;
    char artist[sizeof(current_artist_)]{};
    char title[sizeof(current_title_)]{};
    uint32_t generation = 0;
    app::ui_contract::MediaSource source{};
    portENTER_CRITICAL(&context_mux_);
    generation = selected_generation_;
    source = selected_source_;
    std::snprintf(artist, sizeof(artist), "%s", current_artist_);
    std::snprintf(title, sizeof(title), "%s", current_title_);
    portEXIT_CRITICAL(&context_mux_);
    if (artist[0] && title[0]) {
        enqueue(artist, title, generation, source, true);
        return;
    }
    Request request{};
    request.serial = latest_serial_.fetch_add(1, std::memory_order_acq_rel) + 1;
    request.generation = generation;
    request.source = source;
    request.reset_cache = true;
    request.refresh_only = true;
    xQueueOverwrite(queue_, &request);
}

void AlbumArtworkService::eventObserver(const app::UiEvent& event,
                                        void* context) {
    if (context) static_cast<AlbumArtworkService*>(context)->observe(event);
}

void AlbumArtworkService::observe(const app::UiEvent& event) {
    if (event.kind == app::UiEventKind::SourceChanged) {
        select(event);
    } else if (event.kind == app::UiEventKind::MetadataChanged) {
        if (event.text_id == app::TextId::NoTrackInfo ||
            (!event.text[0] && !event.secondary_text[0])) {
            clearMetadata(event.generation);
        } else {
            requestMetadata(event);
        }
    }
}

void AlbumArtworkService::select(const app::UiEvent& event) {
    latest_serial_.fetch_add(1, std::memory_order_acq_rel);
    detail_visible_.store(false, std::memory_order_release);
    portENTER_CRITICAL(&context_mux_);
    selected_generation_ = event.generation;
    selected_source_ = event.media_source;
    fallback_station_[0] = '\0';
    current_artist_[0] = '\0';
    current_title_[0] = '\0';
    if (event.media_source == app::ui_contract::MediaSource::Web &&
        event.text_id == app::TextId::None && event.text[0]) {
        const char* name = event.text[0] == '.' ? event.text + 1 : event.text;
        std::snprintf(fallback_station_, sizeof(fallback_station_), "%s", name);
    }
    portEXIT_CRITICAL(&context_mux_);
}

void AlbumArtworkService::clearMetadata(uint32_t generation) {
    bool selected = false;
    portENTER_CRITICAL(&context_mux_);
    selected = generation == selected_generation_;
    if (selected) {
        current_artist_[0] = '\0';
        current_title_[0] = '\0';
    }
    portEXIT_CRITICAL(&context_mux_);
    if (!selected) return;
    latest_serial_.fetch_add(1, std::memory_order_acq_rel);
    restoreFallback(generation);
}

bool AlbumArtworkService::requestMetadata(const app::UiEvent& event) {
    char artist[sizeof(event.text)]{};
    char title[sizeof(event.text)]{};
    if (event.metadata_structured) {
        std::snprintf(artist, sizeof(artist), "%s", event.text);
        std::snprintf(title, sizeof(title), "%s", event.secondary_text);
    } else {
        const char* separator = std::strstr(event.text, " - ");
        if (!separator) { clearMetadata(event.generation); return false; }
        const size_t artist_length = std::min<size_t>(
            static_cast<size_t>(separator - event.text), sizeof(artist) - 1);
        std::memcpy(artist, event.text, artist_length);
        artist[artist_length] = '\0';
        std::snprintf(title, sizeof(title), "%s", separator + 3);
    }
    char* trimmed_artist = trim(artist);
    char* trimmed_title = trim(title);
    if (!trimmed_artist[0] || !trimmed_title[0]) { clearMetadata(event.generation); return false; }

    app::ui_contract::MediaSource source{};
    char station[sizeof(fallback_station_)]{};
    portENTER_CRITICAL(&context_mux_);
    const bool selected = event.generation == selected_generation_;
    source = selected_source_;
    std::memcpy(station, fallback_station_, sizeof(station));
    portEXIT_CRITICAL(&context_mux_);
    if (!selected) return false;
    if (source == app::ui_contract::MediaSource::Web &&
        (sameRadioLabel(trimmed_artist, "reklam") ||
         sameRadioLabel(trimmed_artist, station))) {
        // Invalidate pending covers and forget the lookup on color changes.
        // The metadata event itself still goes to the display and WebUI.
        clearMetadata(event.generation);
        return false;
    }

    portENTER_CRITICAL(&context_mux_);
    if (event.generation != selected_generation_) {
        portEXIT_CRITICAL(&context_mux_);
        return false;
    }
    std::snprintf(current_artist_, sizeof(current_artist_), "%s",
                  trimmed_artist);
    std::snprintf(current_title_, sizeof(current_title_), "%s",
                  trimmed_title);
    portEXIT_CRITICAL(&context_mux_);

    // Never leave the previous track's cover on screen while a new lookup is
    // pending or fails. Web falls back to its station logo; local/BT uses the
    // normal placeholder until a verified cover arrives.
    web_revision_.store(0, std::memory_order_release);
    restoreFallback(event.generation);
    return enqueue(trimmed_artist, trimmed_title, event.generation, source);
}

bool AlbumArtworkService::enqueue(const char* artist, const char* title,
                                  uint32_t generation,
                                  app::ui_contract::MediaSource source,
                                  bool reset_cache) {
    if (!queue_) return false;
    char normalized_artist[96]{};
    char normalized_title[96]{};
    normalizeText(artist, normalized_artist, sizeof(normalized_artist));
    normalizeText(title, normalized_title, sizeof(normalized_title));
    if (!normalized_artist[0] || !normalized_title[0]) return false;
    Request request{};
    request.serial = latest_serial_.fetch_add(1, std::memory_order_acq_rel) + 1;
    request.generation = generation;
    request.source = source;
    request.identity = metadataIdentity(normalized_artist, normalized_title);
    request.reset_cache = reset_cache;
    std::snprintf(request.artist, sizeof(request.artist), "%s", artist);
    std::snprintf(request.title, sizeof(request.title), "%s", title);
    ESP_LOGI(kTag, "album cover lookup queued: '%s' - '%s'",
             request.artist, request.title);
    return xQueueOverwrite(queue_, &request) == pdTRUE;
}

void AlbumArtworkService::taskEntry(void* context) {
    static_cast<AlbumArtworkService*>(context)->taskLoop();
}

void AlbumArtworkService::taskLoop() {
    Request request{};
    while (xQueueReceive(queue_, &request, portMAX_DELAY) == pdTRUE) {
        // Coalesce metadata chatter and give the audio producer time to refill
        // after the first decoder frames of a new track.
        Request newer{};
        while (xQueueReceive(queue_, &newer,
                             pdMS_TO_TICKS(kRequestDebounceUs / 1000)) == pdTRUE) {
            request = newer;
        }
        if (!current(request)) continue;
        if (request.reset_cache) clearCache();
        if (request.refresh_only) continue;
#if !defined(FUSIONBEAT_DISPLAY_SSD1322)
        if (CacheEntry* cached = cachedFrame(request.identity)) {
            publishWebCover(request, urls_[cached - cache_]);
            publishDetail(request, cached->frame);
            publish(request, cached->frame);
            continue;
        }
#endif
        if (wifi_.reducedMode()) continue;
        if (negativeCached(request.identity)) {
            ESP_LOGI(kTag, "album lookup suppressed by negative cache");
            continue;
        }
        if (!waitForNetworkWindow(request)) {
            if (current(request))
                ESP_LOGI(kTag, "album lookup deferred: audio/network reserve busy");
            continue;
        }
        char cover_url[kCoverUrlSize]{};
        if (!resolveCoverUrl(request, cover_url, sizeof(cover_url))) {
            if (current(request))
                rememberNegative(request.identity, kNoMatchCacheUs);
            continue;
        }
#if defined(FUSIONBEAT_DISPLAY_SSD1322)
        // The OLED has no cover view. The browser fetches the image directly.
        publishWebCover(request, cover_url);
#else
        if (!current(request) || !waitForNetworkWindow(request)) continue;
        ArtworkFrame* frame = downloadAndDecode(request, cover_url);
        if (!frame) {
            if (current(request))
                rememberNegative(request.identity, kTransientFailureCacheUs);
            continue;
        }
        if (!current(request)) {
            releaseArtworkFrame(frame);
            continue;
        }
        cacheFrame(request.identity, frame, cover_url);
        publishWebCover(request, cover_url);
        publishDetail(request, frame);
        publish(request, frame);
#endif
    }
    task_ = nullptr;
    vTaskDeleteWithCaps(nullptr);
}

bool AlbumArtworkService::waitForNetworkWindow(const Request& request) const {
    const int64_t deadline = esp_timer_get_time() + kNetworkWindowUs;
    do {
        if (!current(request)) return false;
        const size_t free_internal = heap_caps_get_free_size(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        const size_t largest_internal = heap_caps_get_largest_free_block(
            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        bool audio_ready = true;
        if (request.source == app::ui_contract::MediaSource::Web) {
            const audio::RadioStream* radio =
                radio_.load(std::memory_order_acquire);
            audio_ready = radio && (!radio->active() ||
                (output_.pcmFillPercent() >= 75 &&
                 radio->networkBufferedBytes() >= kWebCompressedReserve));
        } else if (request.source != app::ui_contract::MediaSource::Bluetooth &&
                   output_.audioActive()) {
            audio_ready = output_.pcmFillPercent() >= 55;
        }
        if (wifi_.connected() && std::time(nullptr) >= 1609459200 &&
            audio_ready && free_internal >= kMinimumInternalHeap &&
            largest_internal >= kMinimumInternalBlock)
            return true;
        vTaskDelay(pdMS_TO_TICKS(500));
    } while (esp_timer_get_time() < deadline);
    return false;
}

bool AlbumArtworkService::resolveCoverUrl(const Request& request, char* url,
                                          size_t capacity) const {
    DeezerMatch best{};
    auto search = [&](const char* query_artist, const char* query_title,
                      const char* reason) {
        char query[200];
        std::snprintf(query, sizeof(query), "%s %s", query_artist, query_title);
        char encoded[600];
        if (!urlEncode(query, encoded, sizeof(encoded))) return false;
        char endpoint[768];
        std::snprintf(endpoint, sizeof(endpoint), "%s?q=%s&limit=5",
                      kSearchEndpoint, encoded);
        Download response{};
        if (!fetch(endpoint, kMaximumJsonBytes, response)) return false;
        cJSON* root = cJSON_ParseWithLength(
            reinterpret_cast<const char*>(response.data), response.size);
        heap_caps_free(response.data);
        if (!root) {
            ESP_LOGW(kTag, "Deezer %s response is not valid JSON", reason);
            return false;
        }
        const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
        const int count = cJSON_IsArray(data) ? cJSON_GetArraySize(data) : 0;
        best.result_count = count;
        char expected_artist[96]{};
        char expected_title[96]{};
        normalizeText(query_artist, expected_artist, sizeof(expected_artist));
        normalizeText(query_title, expected_title, sizeof(expected_title));
        for (int index = 0; index < count; ++index) {
            const cJSON* track = cJSON_GetArrayItem(data, index);
            const cJSON* title = cJSON_GetObjectItemCaseSensitive(
                track, "title_short");
            if (!cJSON_IsString(title))
                title = cJSON_GetObjectItemCaseSensitive(track, "title");
            const cJSON* artist_object =
                cJSON_GetObjectItemCaseSensitive(track, "artist");
            const cJSON* artist = cJSON_GetObjectItemCaseSensitive(
                artist_object, "name");
            const cJSON* album = cJSON_GetObjectItemCaseSensitive(track, "album");
            const cJSON* cover = cJSON_GetObjectItemCaseSensitive(
                album, "cover_medium");
            const cJSON* rank = cJSON_GetObjectItemCaseSensitive(track, "rank");
            if (!cJSON_IsString(title) || !cJSON_IsString(artist) ||
                !cJSON_IsString(cover) ||
                std::strncmp(cover->valuestring, "https://", 8) != 0)
                continue;
            char candidate_artist[96]{};
            char candidate_title[96]{};
            normalizeText(artist->valuestring, candidate_artist,
                          sizeof(candidate_artist));
            normalizeText(title->valuestring, candidate_title,
                          sizeof(candidate_title));
            const int score = textScore(expected_artist, candidate_artist, 50) +
                textScore(expected_title, candidate_title, 70) -
                versionPenalty(expected_title, candidate_title);
            const double candidate_rank = cJSON_IsNumber(rank)
                ? rank->valuedouble : 0;
            if (score > best.score ||
                (score == best.score && candidate_rank > best.rank)) {
                best.score = score;
                best.rank = candidate_rank;
                std::snprintf(best.cover, sizeof(best.cover), "%s",
                              cover->valuestring);
                std::snprintf(best.artist, sizeof(best.artist), "%s",
                              artist->valuestring);
                std::snprintf(best.title, sizeof(best.title), "%s",
                              title->valuestring);
            }
        }
        ESP_LOGI(kTag, "Deezer %s: '%s' - '%s' (%d result(s), best=%d)",
                 reason, query_artist, query_title, count, best.score);
        cJSON_Delete(root);
        return true;
    };

    const bool deezer_reached =
        search(request.artist, request.title, "exact query");
    if (!deezer_reached) {
        ESP_LOGW(kTag, "Deezer lookup unavailable; trying safe fallbacks");
    }

    char clean_artist[sizeof(request.artist)]{};
    char clean_title[sizeof(request.title)]{};
    const bool artist_changed = stripBracketedSegments(
        request.artist, clean_artist, sizeof(clean_artist));
    const bool title_changed = stripBracketedSegments(
        request.title, clean_title, sizeof(clean_title));
    const char* fallback_artist = artist_changed ? clean_artist : request.artist;
    const char* fallback_title = title_changed ? clean_title : request.title;
    if (best.score < kMinimumMatchScore &&
        (artist_changed || title_changed)) {
        ESP_LOGI(kTag, "Deezer bracket fallback: '%s' - '%s'",
                 fallback_artist, fallback_title);
        search(fallback_artist, fallback_title, "bracket fallback");
    }

    char apostrophe_artist[sizeof(request.artist)]{};
    char apostrophe_title[sizeof(request.title)]{};
    const bool artist_apostrophe_changed = stripApostropheMarks(
        fallback_artist, apostrophe_artist, sizeof(apostrophe_artist));
    const bool title_apostrophe_changed = stripApostropheMarks(
        fallback_title, apostrophe_title, sizeof(apostrophe_title));
    const char* clean_query_artist = artist_apostrophe_changed
        ? apostrophe_artist : fallback_artist;
    const char* clean_query_title = title_apostrophe_changed
        ? apostrophe_title : fallback_title;
    if (best.score < kMinimumMatchScore &&
        (artist_apostrophe_changed || title_apostrophe_changed)) {
        ESP_LOGI(kTag, "Deezer apostrophe fallback: '%s' - '%s'",
                 clean_query_artist, clean_query_title);
        search(clean_query_artist, clean_query_title, "apostrophe fallback");
    }

    char primary_artist[sizeof(request.artist)]{};
    if (best.score < kMinimumMatchScore &&
        primaryArtistQuery(clean_query_artist, primary_artist,
                           sizeof(primary_artist))) {
        ESP_LOGI(kTag, "Deezer primary-artist fallback: '%s'",
                 primary_artist);
        search(primary_artist, clean_query_title, "primary-artist fallback");
    }

    auto acceptDeezer = [&]() {
        if (!best.cover[0] || best.score < kMinimumMatchScore) return false;
        if (!makeDeezerPngUrl(best.cover, kArtworkDetailDimension, url, capacity)) {
            if (std::strlen(best.cover) >= capacity) return false;
            std::snprintf(url, capacity, "%s", best.cover);
        }
        ESP_LOGI(kTag, "Deezer match score=%d: '%s' - '%s'", best.score,
                 best.artist, best.title);
        return true;
    };
    if (acceptDeezer()) return true;
    if (resolveMusicBrainzCoverUrl(clean_query_artist, clean_query_title, url, capacity))
        return true;
    if (request.source != app::ui_contract::MediaSource::Bluetooth || !current(request))
        return false;

    // Keep AVRCP metadata intact. Only the alternate lookup uses the video title.
    char video[sizeof(request.title)]{};
    std::snprintf(video, sizeof(video), "%s", request.title);
    char* cut = nullptr;
    size_t separator_bytes = 0;
    for (const char* separator : {" - ", " \u2013 ", " \u2014 "}) {
        char* match = std::strstr(video, separator);
        if (match && (!cut || match < cut)) {
            cut = match;
            separator_bytes = std::strlen(separator);
        }
    }
    if (!cut) return false;
    *cut = 0;
    char* video_artist = trim(video);
    char* video_title = trim(cut + separator_bytes);
    cleanVideoLookupTitle(video_title);
    video_title = trim(video_title);
    if (!*video_artist || !*video_title) return false;
    best = {};
    search(video_artist, video_title, "Bluetooth video title");
    if (acceptDeezer()) return true;
    return current(request) && resolveMusicBrainzCoverUrl(video_artist, video_title, url, capacity);
}

bool AlbumArtworkService::evictOldestCover() {
    CacheEntry* oldest = nullptr;
    for (auto& entry : cache_) {
        if (entry.frame && (!oldest || entry.last_used < oldest->last_used))
            oldest = &entry;
    }
    if (!oldest) return false;
    ESP_LOGI(kTag, "album cache evicted for decode headroom: %016llx",
             static_cast<unsigned long long>(oldest->identity));
    releaseArtworkFrame(oldest->frame);
    *oldest = {};
    return true;
}

void AlbumArtworkService::ensureDecodeHeadroom() {
    // The UI and web views receive their own copies, so a cached frame can be
    // released here without touching the cover currently on screen.
    while (heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) <
               kCoverDecodeHeadroomBytes &&
           evictOldestCover()) {
    }
    ESP_LOGI(kTag, "album decode headroom: PSRAM largest=%u free=%u",
             static_cast<unsigned>(heap_caps_get_largest_free_block(
                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)),
             static_cast<unsigned>(heap_caps_get_free_size(
                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
}

ArtworkFrame* AlbumArtworkService::downloadAndDecode(
    const Request& request, const char* url) {
    ensureDecodeHeadroom();
    Download response{};
    if (!fetch(url, kMaximumImageBytes, response, &latest_serial_, request.serial)) return nullptr;
    const unsigned dimension = kArtworkDetailDimension;
    static constexpr uint8_t png_signature[] =
        {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    const bool png = response.size >= sizeof(png_signature) &&
        std::memcmp(response.data, png_signature, sizeof(png_signature)) == 0;
    auto decode = [&](bool* out_of_memory) {
        return png
            ? decodePng(response.data, response.size, latest_serial_,
                        request.serial, dimension, out_of_memory)
            : decodeJpeg(response.data, response.size, latest_serial_,
                         request.serial, dimension, out_of_memory);
    };
    bool out_of_memory = false;
    ArtworkFrame* frame = decode(&out_of_memory);
    if (!frame && out_of_memory && current(request) && evictOldestCover()) {
        // Fragmentation can defeat the largest-block check; retry the already
        // downloaded image once with the whole cover cache released.
        while (evictOldestCover()) {
        }
        ESP_LOGW(kTag, "album decode retry after cache release: PSRAM largest=%u",
                 static_cast<unsigned>(heap_caps_get_largest_free_block(
                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)));
        frame = decode(nullptr);
    }
    heap_caps_free(response.data);
    return frame;
}

uint32_t AlbumArtworkService::webCoverRevision() const {
    const auto revision = web_revision_.load(std::memory_order_acquire);
    return revision == latest_serial_.load(std::memory_order_acquire) ? revision : 0;
}

void AlbumArtworkService::publishWebCover(const Request& request, const char* url) {
    portENTER_CRITICAL(&context_mux_);
    if (current(request)) {
        std::snprintf(urls_[kCacheEntries], kCoverUrlSize, "%s", url);
        web_revision_.store(request.serial, std::memory_order_release);
    }
    portEXIT_CRITICAL(&context_mux_);
}

bool AlbumArtworkService::copyWebCoverUrl(uint32_t revision, char (&url)[kCoverUrlSize]) const {
    portENTER_CRITICAL(&context_mux_);
    const bool available = revision && revision == webCoverRevision();
    if (available) std::memcpy(url, urls_[kCacheEntries], sizeof(url));
    portEXIT_CRITICAL(&context_mux_);
    return available;
}

AlbumArtworkService::CacheEntry* AlbumArtworkService::cachedFrame(uint64_t identity) {
    for (auto& entry : cache_) {
        if (entry.frame && entry.identity == identity) {
            entry.last_used = ++cache_clock_;
            ESP_LOGI(kTag, "album cache hit: %016llx",
                     static_cast<unsigned long long>(identity));
            return &entry;
        }
    }
    return nullptr;
}

void AlbumArtworkService::cacheFrame(uint64_t identity, ArtworkFrame* frame, const char* url) {
    size_t target = 0;
    for (size_t index = 0; index < kCacheEntries; ++index) {
        if (!cache_[index].frame) {
            target = index;
            break;
        }
        if (cache_[index].last_used < cache_[target].last_used) target = index;
    }
    releaseArtworkFrame(cache_[target].frame);
    auto& entry = cache_[target];
    entry.identity = identity;
    entry.frame = frame;
    entry.last_used = ++cache_clock_;
    std::snprintf(urls_[target], kCoverUrlSize, "%s", url);
}

bool AlbumArtworkService::negativeCached(uint64_t identity) const {
    const int64_t now = esp_timer_get_time();
    for (const auto& entry : negative_) {
        if (entry.identity == identity && entry.expires_us > now) return true;
    }
    return false;
}

void AlbumArtworkService::rememberNegative(uint64_t identity,
                                           int64_t duration_us) {
    size_t target = 0;
    for (size_t index = 0; index < kNegativeEntries; ++index) {
        if (!negative_[index].identity ||
            negative_[index].expires_us <= esp_timer_get_time()) {
            target = index;
            break;
        }
        if (negative_[index].expires_us < negative_[target].expires_us)
            target = index;
    }
    negative_[target] = {identity, esp_timer_get_time() + duration_us};
}

void AlbumArtworkService::clearCache() {
    for (auto& entry : cache_) {
        releaseArtworkFrame(entry.frame);
        entry = {};
    }
    cache_clock_ = 0;
}

bool AlbumArtworkService::publish(const Request& request,
                                  ArtworkFrame* source) const {
    if (!source || !current(request)) return false;
    ArtworkFrame* delivered = resizeFrame(source, kArtworkDimension,
                                          latest_serial_, request.serial);
    if (!delivered) return false;
    app::UiEvent event{};
    event.kind = app::UiEventKind::CoverChanged;
    event.generation = request.generation;
    event.artwork_handle = reinterpret_cast<uintptr_t>(delivered);
    if (app::post_ui(event)) return true;
    releaseArtworkFrame(delivered);
    return false;
}

bool AlbumArtworkService::publishDetail(const Request& request,
                                        ArtworkFrame* source) const {
    if (!source || !current(request)) return false;
    auto* delivered = static_cast<ArtworkFrame*>(heap_caps_malloc(
        frameBytes(source), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!delivered) return false;
    std::memcpy(delivered, source, frameBytes(source));
    app::UiEvent event{};
    event.kind = app::UiEventKind::CoverDetailChanged;
    event.generation = request.generation;
    event.artwork_handle = reinterpret_cast<uintptr_t>(delivered);
    if (app::post_ui(event)) return true;
    releaseArtworkFrame(delivered);
    return false;
}

void AlbumArtworkService::restoreFallback(uint32_t generation) const {
    char station[96]{};
    app::ui_contract::MediaSource source{};
    bool selected = false;
    portENTER_CRITICAL(&context_mux_);
    selected = generation == selected_generation_;
    source = selected_source_;
    std::snprintf(station, sizeof(station), "%s", fallback_station_);
    portEXIT_CRITICAL(&context_mux_);
    if (!selected) return;
    fallback_.request(source == app::ui_contract::MediaSource::Web && station[0]
                          ? station : nullptr,
                      generation);
}

} // namespace media
