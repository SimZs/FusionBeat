#include "net/station_metadata.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "cJSON.h"
#include "esp_timer.h"

namespace {
constexpr char kTag[] = "fusionbeat_meta";
constexpr char kEndpoint[] = "https://myonlineradio.hu/get-radio-list-songs";
constexpr char kSiteReferer[] = "https://myonlineradio.hu/";
constexpr size_t kMaximumResponse = 24 * 1024;
constexpr int64_t kDeadlineUs = 7 * 1000000LL;

const char* skipSpace(const char* cursor) {
    while (*cursor && std::isspace(static_cast<unsigned char>(*cursor))) ++cursor;
    return cursor;
}

int hexDigit(char digit) {
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
    if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
    return -1;
}

bool readHex4(const char*& cursor, uint32_t& value) {
    value = 0;
    for (int i = 0; i < 4; ++i) {
        if (!*cursor) return false;
        const int digit = hexDigit(*cursor++);
        if (digit < 0) return false;
        value = (value << 4) | static_cast<uint32_t>(digit);
    }
    return true;
}

bool appendUtf8(char* destination, size_t capacity, size_t& used, uint32_t codepoint) {
    uint8_t bytes[4];
    size_t count = 0;
    if (codepoint < 0x80) {
        bytes[count++] = static_cast<uint8_t>(codepoint);
    } else if (codepoint < 0x800) {
        bytes[count++] = static_cast<uint8_t>(0xc0 | (codepoint >> 6));
        bytes[count++] = static_cast<uint8_t>(0x80 | (codepoint & 0x3f));
    } else if (codepoint >= 0xd800 && codepoint <= 0xdfff) {
        return false;
    } else if (codepoint < 0x10000) {
        bytes[count++] = static_cast<uint8_t>(0xe0 | (codepoint >> 12));
        bytes[count++] = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3f));
        bytes[count++] = static_cast<uint8_t>(0x80 | (codepoint & 0x3f));
    } else if (codepoint <= 0x10ffff) {
        bytes[count++] = static_cast<uint8_t>(0xf0 | (codepoint >> 18));
        bytes[count++] = static_cast<uint8_t>(0x80 | ((codepoint >> 12) & 0x3f));
        bytes[count++] = static_cast<uint8_t>(0x80 | ((codepoint >> 6) & 0x3f));
        bytes[count++] = static_cast<uint8_t>(0x80 | (codepoint & 0x3f));
    } else {
        return false;
    }
    if (used + count >= capacity) return false;
    for (size_t i = 0; i < count; ++i) destination[used++] = static_cast<char>(bytes[i]);
    destination[used] = '\0';
    return true;
}

bool parseTitle(const char* body, const char* id, char* title, size_t capacity) {
    if (!body || !id || !title || capacity < 2) return false;
    title[0] = '\0';
    char key[12];
    std::snprintf(key, sizeof(key), "\"%s\"", id);
    const char* object = body;
    while ((object = std::strstr(object, key)) != nullptr) {
        const char* after_key = skipSpace(object + std::strlen(key));
        if (*after_key == ':') {
            object = skipSpace(after_key + 1);
            if (*object == '{') break;
        }
        ++object;
    }
    if (!object) return false;
    const char* end = std::strchr(object, '}');
    const char* field = std::strstr(object, "\"title\"");
    if (!end || !field || field >= end) return false;
    const char* cursor = skipSpace(field + 7);
    if (*cursor++ != ':') return false;
    cursor = skipSpace(cursor);
    if (*cursor++ != '"') return false;
    size_t used = 0;
    while (*cursor && cursor < end) {
        if (*cursor == '"') return used > 0;
        if (*cursor != '\\') {
            const auto first = static_cast<uint8_t>(*cursor);
            size_t count = first < 0x80 ? 1 : (first & 0xe0) == 0xc0 ? 2 :
                           (first & 0xf0) == 0xe0 ? 3 : (first & 0xf8) == 0xf0 ? 4 : 0;
            if (!count || cursor + count > end || used + count >= capacity) return used > 0;
            if (first < 0x20) {
                title[used++] = ' ';
                ++cursor;
            } else {
                for (size_t i = 1; i < count; ++i) {
                    if ((static_cast<uint8_t>(cursor[i]) & 0xc0) != 0x80) return false;
                }
                std::memcpy(title + used, cursor, count);
                used += count;
                cursor += count;
            }
            title[used] = '\0';
            continue;
        }
        ++cursor;
        const char escaped = *cursor++;
        if (!escaped) return false;
        if (escaped == 'u') {
            uint32_t codepoint = 0;
            if (!readHex4(cursor, codepoint)) return false;
            if (codepoint >= 0xd800 && codepoint <= 0xdbff) {
                if (cursor[0] != '\\' || cursor[1] != 'u') return false;
                cursor += 2;
                uint32_t low = 0;
                if (!readHex4(cursor, low) || low < 0xdc00 || low > 0xdfff) return false;
                codepoint = 0x10000 + ((codepoint - 0xd800) << 10) + (low - 0xdc00);
            }
            if (!appendUtf8(title, capacity, used, codepoint)) return used > 0;
        } else {
            const char mapped = escaped == 'n' || escaped == 'r' || escaped == 't'
                ? ' ' : escaped;
            if (used + 1 >= capacity) return used > 0;
            title[used++] = mapped;
            title[used] = '\0';
        }
    }
    return false;
}

// Some Icecast relays re-encode UTF-8 bytes as Latin-1. Only collapse
// complete double-encoded two-byte characters, leaving native accents alone.
void repairRelayText(char* text) {
    auto* out = reinterpret_cast<unsigned char*>(text);
    auto* in = out;
    while (*in) {
        if (in[0] == 0xc3 && in[1] >= 0x82 && in[1] <= 0x9f &&
            in[2] == 0xc2 && in[3] >= 0x80 && in[3] <= 0xbf) {
            *out++ = in[1] + 0x40;
            *out++ = in[3];
            in += 4;
        } else {
            *out++ = *in++;
        }
    }
    *out = 0;
}

// Bound nesting before invoking the recursive JSON parser on a remote document.
bool parseIcecast(const char* body, const net::ExternalMetadataSource& source,
                  char* title, size_t capacity) {
    bool quoted=false;
    int depth=0;
    for (const char* p=body; *p; ++p) {
        if (quoted && *p=='\\' && p[1]) { ++p; continue; }
        if (*p=='"') quoted=!quoted;
        if (quoted) continue;
        if ((*p=='{' || *p=='[') && ++depth>8) return false;
        if ((*p=='}' || *p==']') && --depth<0) return false;
    }
    if (quoted || depth) return false;
    auto get = cJSON_GetObjectItemCaseSensitive;
    cJSON* root=cJSON_ParseWithOpts(body,nullptr,true);
    if (!root) return false;
    auto parse = [&]() {
        auto* item=get(get(root,"icestats"),"source");
        if (cJSON_IsArray(item)) {
            const char* mount=std::strstr(source.id,"?mount=");
            if (!mount) mount=std::strstr(source.id,"&mount=");
            const char* scheme=std::strstr(source.stream_url,"://");
            mount=mount ? mount+7 : scheme ? std::strchr(scheme+3,'/') : nullptr;
            if (!mount || *mount!='/') return false;
            const size_t n=std::strcspn(mount,"?&#");
            cJSON* match=nullptr;
            cJSON* entry=nullptr;
            cJSON_ArrayForEach(entry,item) {
                const char* url=cJSON_GetStringValue(get(entry,"listenurl"));
                const char* sep=url ? std::strstr(url,"://") : nullptr;
                const char* path=sep ? std::strchr(sep+3,'/') : nullptr;
                if (path && std::strcspn(path,"?#")==n && !std::strncmp(path,mount,n)) {
                    if (match) return false;
                    match=entry;
                }
            }
            item=match;
        }
        auto trim=[](char* s) {
            if (!s) return s;
            repairRelayText(s);
            while (*s && static_cast<unsigned char>(*s)<=32) ++s;
            char* end=s+std::strlen(s);
            while (end>s && static_cast<unsigned char>(end[-1])<=32) *--end=0;
            for (char* p=s; *p; ++p) if (static_cast<unsigned char>(*p)<32) *p=' ';
            return s;
        };
        char* track=cJSON_GetStringValue(get(item,"title"));
        if (!track) return false;
        if (auto* suffix=std::strstr(track,">> ")) {
            if (suffix==track || suffix[-1]==' ') *suffix=0;
        }
        track=trim(track);
        if (!*track) return true;
        const char* artist=trim(cJSON_GetStringValue(get(item,"artist")));
        int len=artist && *artist ? std::snprintf(title,capacity,"%s - %s",artist,track)
                                  : std::snprintf(title,capacity,"%s",track);
        if (len>=static_cast<int>(capacity)) {
            size_t i=capacity-1;
            while (i && (static_cast<unsigned char>(title[i-1])&0xc0)==0x80) --i;
            if (i) {
                unsigned char lead=title[i-1];
                size_t width=lead<0x80 ? 1 : lead<0xe0 ? 2 : lead<0xf0 ? 3 : 4;
                if (capacity-i < width) title[i-1]=0;
            }
        }
        return len>0;
    };
    const bool ok=parse();
    cJSON_Delete(root);
    return ok;
}
} // namespace

namespace net {

ExternalMetadataSource externalMetadataSource(const Station& station) {
    if (station.metadata_source[0]=='h') return {station.metadata_source,nullptr,station.url};
    if (station.metadata_source[0]) return {station.metadata_source,kSiteReferer};
    return {};
}

bool fetchExternalMetadata(const ExternalMetadataSource& source, char* title, size_t capacity) {
    if (!source.id || !title || !capacity) return false;
    title[0] = '\0';
    auto* body = static_cast<char*>(heap_caps_malloc(kMaximumResponse + 1, MALLOC_CAP_SPIRAM));
    if (!body) return false;
    char url[128];
    std::snprintf(url, sizeof(url), "%s?_=%llu", kEndpoint,
                  static_cast<unsigned long long>(esp_timer_get_time() / 1000));
    esp_http_client_config_t config{};
    config.url = source.stream_url ? source.id : url;
    config.timeout_ms = 2500;
    config.buffer_size = 2048;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.disable_auto_redirect = true;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    bool success = false;
    if (client) {
        esp_http_client_set_header(client, "Accept", "application/json");
        esp_http_client_set_header(client, "Accept-Encoding", "identity");
        if (source.referer) {
            esp_http_client_set_header(client, "Referer", source.referer);
            esp_http_client_set_header(client, "X-Requested-With", "XMLHttpRequest");
        }
        const esp_err_t open_result = esp_http_client_open(client, 0);
        if (open_result == ESP_OK) {
            const int64_t length = esp_http_client_fetch_headers(client);
            const int status = esp_http_client_get_status_code(client);
            if (status == 200 && length >= 0 &&
                length <= static_cast<int64_t>(kMaximumResponse)) {
                size_t used = 0;
                const int64_t deadline = esp_timer_get_time() + kDeadlineUs;
                while (used < kMaximumResponse && esp_timer_get_time() < deadline) {
                    const int bytes = esp_http_client_read(client, body + used,
                        static_cast<int>(std::min<size_t>(1024, kMaximumResponse - used)));
                    if (bytes > 0) used += static_cast<size_t>(bytes);
                    else if (bytes == -ESP_ERR_HTTP_EAGAIN) continue;
                    else break;
                    if (length > 0 && used >= static_cast<size_t>(length)) break;
                }
                body[used] = '\0';
                const bool complete = used > 0 && esp_http_client_is_complete_data_received(client);
                success = complete && (source.stream_url ? parseIcecast(body, source, title, capacity)
                                                        : parseTitle(body, source.id, title, capacity));
                if (!success) {
                    ESP_LOGW(kTag, "metadata ID=%s response: bytes=%u complete=%d title=%d",
                             source.stream_url ? "Icecast" : source.id, static_cast<unsigned>(used), complete, title[0] != '\0');
                }
            } else {
                ESP_LOGW(kTag, "metadata HTTP %d, length=%lld", status,
                         static_cast<long long>(length));
            }
            esp_http_client_close(client);
        } else {
            ESP_LOGW(kTag, "metadata ID=%s HTTPS open failed: %s",
                     source.stream_url ? "Icecast" : source.id, esp_err_to_name(open_result));
        }
        esp_http_client_cleanup(client);
    } else {
        ESP_LOGW(kTag, "metadata ID=%s HTTP client allocation failed", source.stream_url ? "Icecast" : source.id);
    }
    heap_caps_free(body);
    return success;
}

} // namespace net
