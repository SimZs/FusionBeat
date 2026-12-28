#include "net/dlna_protocol.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace {

bool equalNoCase(char left, char right) {
    return std::tolower(static_cast<unsigned char>(left)) ==
        std::tolower(static_cast<unsigned char>(right));
}

const char* findNoCase(const char* begin, const char* end,
                       const char* needle) {
    if (!begin || !end || begin >= end || !needle || !*needle) return nullptr;
    const size_t needle_length = std::strlen(needle);
    if (needle_length > static_cast<size_t>(end - begin)) return nullptr;
    for (const char* candidate = begin;
         candidate + needle_length <= end; ++candidate) {
        size_t index = 0;
        while (index < needle_length &&
               equalNoCase(candidate[index], needle[index])) ++index;
        if (index == needle_length) return candidate;
    }
    return nullptr;
}

void trimRange(const char*& begin, const char*& end) {
    while (begin < end && std::isspace(static_cast<unsigned char>(*begin))) ++begin;
    while (end > begin &&
           std::isspace(static_cast<unsigned char>(end[-1]))) --end;
}

template <size_t Capacity>
bool copyRange(char (&destination)[Capacity], const char* begin,
               const char* end) {
    if (!begin || !end || end < begin) return false;
    trimRange(begin, end);
    const size_t length = static_cast<size_t>(end - begin);
    if (!length || length >= Capacity) return false;
    std::memcpy(destination, begin, length);
    destination[length] = '\0';
    return true;
}

bool copyRange(char* destination, size_t capacity, const char* begin,
               const char* end) {
    if (!destination || !capacity || !begin || !end || end < begin) return false;
    trimRange(begin, end);
    const size_t length = static_cast<size_t>(end - begin);
    if (length >= capacity) return false;
    std::memcpy(destination, begin, length);
    destination[length] = '\0';
    return true;
}

bool extractHeader(const char* begin, const char* end, const char* name,
                   char* destination, size_t capacity) {
    const size_t name_length = std::strlen(name);
    const char* line = begin;
    while (line < end) {
        const char* line_end = static_cast<const char*>(
            std::memchr(line, '\n', static_cast<size_t>(end - line)));
        if (!line_end) line_end = end;
        const char* content_end = line_end;
        if (content_end > line && content_end[-1] == '\r') --content_end;
        if (static_cast<size_t>(content_end - line) > name_length + 1) {
            size_t matched = 0;
            while (matched < name_length &&
                   equalNoCase(line[matched], name[matched])) ++matched;
            if (matched == name_length && line[matched] == ':') {
                return copyRange(destination, capacity, line + matched + 1,
                                 content_end);
            }
        }
        line = line_end < end ? line_end + 1 : end;
    }
    return false;
}

bool extractElement(const char* begin, const char* end, const char* tag,
                    const char*& content_begin, const char*& content_end) {
    char opening[64]{};
    char closing[64]{};
    if (std::snprintf(opening, sizeof(opening), "<%s", tag) <= 0 ||
        std::snprintf(closing, sizeof(closing), "</%s>", tag) <= 0) return false;
    const char* open = findNoCase(begin, end, opening);
    if (!open) return false;
    const char* open_end = static_cast<const char*>(
        std::memchr(open, '>', static_cast<size_t>(end - open)));
    if (!open_end) return false;
    const char* close = findNoCase(open_end + 1, end, closing);
    if (!close) return false;
    content_begin = open_end + 1;
    content_end = close;
    return true;
}

bool extractElementAnyPrefix(const char* begin, const char* end,
                             const char* local_name,
                             const char*& content_begin,
                             const char*& content_end) {
    char exact_open[64]{};
    char exact_close[64]{};
    std::snprintf(exact_open, sizeof(exact_open), "<%s", local_name);
    std::snprintf(exact_close, sizeof(exact_close), "</%s>", local_name);
    const char* candidate = begin;
    while (candidate < end) {
        candidate = static_cast<const char*>(
            std::memchr(candidate, '<', static_cast<size_t>(end - candidate)));
        if (!candidate) return false;
        if (candidate + 1 < end && candidate[1] != '/') {
            const char* name = candidate + 1;
            const char* name_end = name;
            while (name_end < end && *name_end != '>' && *name_end != ' ' &&
                   *name_end != '\t' && *name_end != '/') ++name_end;
            const char* local = name;
            for (const char* p = name; p < name_end; ++p) {
                if (*p == ':') local = p + 1;
            }
            const size_t local_length = static_cast<size_t>(name_end - local);
            if (local_length == std::strlen(local_name) &&
                findNoCase(local, name_end, local_name) == local) {
                const char* open_end = static_cast<const char*>(
                    std::memchr(name_end, '>', static_cast<size_t>(end - name_end)));
                if (!open_end) return false;
                char closing[80]{};
                const size_t qualified_length = static_cast<size_t>(name_end - name);
                if (qualified_length + 4 >= sizeof(closing)) return false;
                closing[0] = '<';
                closing[1] = '/';
                std::memcpy(closing + 2, name, qualified_length);
                closing[2 + qualified_length] = '>';
                closing[3 + qualified_length] = '\0';
                const char* close = findNoCase(open_end + 1, end, closing);
                if (!close) return false;
                content_begin = open_end + 1;
                content_end = close;
                return true;
            }
        }
        ++candidate;
    }
    return false;
}

bool extractAttribute(const char* tag_begin, const char* tag_end,
                      const char* attribute, char* destination,
                      size_t capacity) {
    if (!tag_begin || !tag_end || tag_end <= tag_begin) return false;
    const char* found = findNoCase(tag_begin, tag_end, attribute);
    while (found) {
        const char* p = found + std::strlen(attribute);
        while (p < tag_end && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (p < tag_end && *p == '=') {
            ++p;
            while (p < tag_end && std::isspace(static_cast<unsigned char>(*p))) ++p;
            if (p < tag_end && (*p == '\'' || *p == '"')) {
                const char quote = *p++;
                const char* value_end = static_cast<const char*>(
                    std::memchr(p, quote, static_cast<size_t>(tag_end - p)));
                if (value_end)
                    return copyRange(destination, capacity, p, value_end);
            }
        }
        found = findNoCase(found + 1, tag_end, attribute);
    }
    return false;
}

void replaceEntity(char* text, const char* entity, const char* replacement) {
    if (!text || !*text) return;
    const size_t entity_length = std::strlen(entity);
    const size_t replacement_length = std::strlen(replacement);
    char* found = std::strstr(text, entity);
    while (found) {
        const size_t tail_length = std::strlen(found + entity_length);
        if (replacement_length != entity_length) {
            std::memmove(found + replacement_length, found + entity_length,
                         tail_length + 1);
        }
        std::memcpy(found, replacement, replacement_length);
        found = std::strstr(found + replacement_length, entity);
    }
}

void decodeXmlEntities(char* text) {
    // Decode &amp; last so nested escaped DIDL remains one decoding pass here.
    replaceEntity(text, "&lt;", "<");
    replaceEntity(text, "&gt;", ">");
    replaceEntity(text, "&quot;", "\"");
    replaceEntity(text, "&apos;", "'");
    replaceEntity(text, "&#39;", "'");
    replaceEntity(text, "&amp;", "&");
}

void xmlEscape(const char* source, char* destination, size_t capacity) {
    if (!destination || !capacity) return;
    size_t used = 0;
    for (const char* p = source ? source : ""; *p && used + 1 < capacity; ++p) {
        const char* escaped = nullptr;
        switch (*p) {
        case '&': escaped = "&amp;"; break;
        case '<': escaped = "&lt;"; break;
        case '>': escaped = "&gt;"; break;
        case '\'': escaped = "&apos;"; break;
        case '"': escaped = "&quot;"; break;
        default: destination[used++] = *p; continue;
        }
        const size_t length = std::strlen(escaped);
        if (used + length >= capacity) break;
        std::memcpy(destination + used, escaped, length);
        used += length;
    }
    destination[used] = '\0';
}

bool parseOrigin(const char* url, char* origin, size_t capacity,
                 const char** path) {
    const char* scheme = url ? std::strstr(url, "://") : nullptr;
    if (!scheme) return false;
    const char* first_path = std::strchr(scheme + 3, '/');
    const char* end = first_path ? first_path : url + std::strlen(url);
    if (!copyRange(origin, capacity, url, end)) return false;
    if (path) *path = first_path;
    return true;
}

bool resolveUrl(const char* base, const char* value, char* destination,
                size_t capacity) {
    if (!base || !value || !destination || !capacity) return false;
    if (std::strstr(value, "://")) {
        const int written = std::snprintf(destination, capacity, "%s", value);
        return written > 0 && static_cast<size_t>(written) < capacity;
    }
    char origin[192]{};
    const char* base_path = nullptr;
    if (!parseOrigin(base, origin, sizeof(origin), &base_path)) return false;
    int written = 0;
    if (*value == '/') {
        written = std::snprintf(destination, capacity, "%s%s", origin, value);
    } else {
        char directory[net::dlna::kUrlCapacity]{};
        std::snprintf(directory, sizeof(directory), "%s", base);
        char* query = std::strchr(directory, '?');
        if (query) *query = '\0';
        char* slash = std::strrchr(directory, '/');
        if (!slash || slash < std::strstr(directory, "://") + 3) {
            written = std::snprintf(destination, capacity, "%s/%s", origin, value);
        } else {
            slash[1] = '\0';
            written = std::snprintf(destination, capacity, "%s%s", directory,
                                    value);
        }
    }
    return written > 0 && static_cast<size_t>(written) < capacity;
}

uint32_t parseUnsignedElement(const char* begin, const char* end,
                              const char* name) {
    const char* value_begin = nullptr;
    const char* value_end = nullptr;
    if (!extractElementAnyPrefix(begin, end, name, value_begin, value_end)) return 0;
    char value[24]{};
    if (!copyRange(value, sizeof(value), value_begin, value_end)) return 0;
    unsigned long parsed = 0;
    return std::sscanf(value, "%lu", &parsed) == 1
        ? static_cast<uint32_t>(parsed) : 0;
}

uint32_t parseDurationMs(const char* duration) {
    if (!duration || !*duration) return 0;
    unsigned hours = 0;
    unsigned minutes = 0;
    double seconds = 0;
    if (std::sscanf(duration, "%u:%u:%lf", &hours, &minutes, &seconds) != 3)
        return 0;
    const double total = (static_cast<double>(hours) * 3600.0 +
                          static_cast<double>(minutes) * 60.0 + seconds) * 1000.0;
    if (total <= 0 || total > 4294967295.0) return 0;
    return static_cast<uint32_t>(total + 0.5);
}

template <size_t Capacity>
void extractText(const char* begin, const char* end, const char* name,
                 char (&destination)[Capacity]) {
    const char* value_begin = nullptr;
    const char* value_end = nullptr;
    if (extractElementAnyPrefix(begin, end, name, value_begin, value_end) &&
        copyRange(destination, value_begin, value_end)) {
        decodeXmlEntities(destination);
    }
}

} // namespace

namespace net::dlna {

bool parseSsdpResponse(const char* response, size_t length,
                       SsdpResponse& output) {
    output = {};
    if (!response || !length) return false;
    const char* end = response + length;
    if (!extractHeader(response, end, "LOCATION", output.location,
                       sizeof(output.location))) return false;
    extractHeader(response, end, "USN", output.usn, sizeof(output.usn));
    return std::strstr(output.location, "://") != nullptr;
}

bool parseDeviceDescription(const char* xml, size_t length,
                            const char* description_url,
                            DeviceDescription& output) {
    output = {};
    if (!xml || !length || !description_url) return false;
    const char* end = xml + length;
    const char* value_begin = nullptr;
    const char* value_end = nullptr;
    if (extractElementAnyPrefix(xml, end, "friendlyName", value_begin,
                                value_end)) {
        copyRange(output.friendly_name, value_begin, value_end);
        decodeXmlEntities(output.friendly_name);
    }
    if (extractElementAnyPrefix(xml, end, "UDN", value_begin, value_end)) {
        copyRange(output.udn, value_begin, value_end);
    }

    char url_base[kUrlCapacity]{};
    if (extractElementAnyPrefix(xml, end, "URLBase", value_begin, value_end)) {
        copyRange(url_base, value_begin, value_end);
    }
    const char* resolution_base = url_base[0] ? url_base : description_url;

    const char* search = xml;
    while (search < end) {
        const char* service_open = findNoCase(search, end, "<service");
        if (!service_open) break;
        const char* service_open_end = static_cast<const char*>(
            std::memchr(service_open, '>', static_cast<size_t>(end - service_open)));
        if (!service_open_end) break;
        const char* service_close = findNoCase(service_open_end + 1, end,
                                               "</service>");
        if (!service_close) break;
        const char* type_begin = nullptr;
        const char* type_end = nullptr;
        if (extractElementAnyPrefix(service_open_end + 1, service_close,
                                    "serviceType", type_begin, type_end) &&
            findNoCase(type_begin, type_end,
                       "urn:schemas-upnp-org:service:ContentDirectory:") != nullptr) {
            const char* control_begin = nullptr;
            const char* control_end = nullptr;
            char control[kUrlCapacity]{};
            if (extractElementAnyPrefix(service_open_end + 1, service_close,
                                        "controlURL", control_begin,
                                        control_end) &&
                copyRange(control, control_begin, control_end)) {
                decodeXmlEntities(control);
                if (!resolveUrl(resolution_base, control, output.control_url,
                                sizeof(output.control_url))) return false;
                if (!output.friendly_name[0])
                    std::snprintf(output.friendly_name,
                                  sizeof(output.friendly_name), "DLNA MediaServer");
                return true;
            }
        }
        search = service_close + std::strlen("</service>");
    }
    return false;
}

size_t buildBrowseRequest(const char* object_id, uint32_t starting_index,
                          uint32_t requested_count, char* destination,
                          size_t capacity, bool all_fields) {
    if (!object_id || !*object_id || !destination || !capacity) return 0;
    char escaped_id[kObjectIdCapacity * 6]{};
    xmlEscape(object_id, escaped_id, sizeof(escaped_id));
    const int written = std::snprintf(
        destination, capacity,
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
        "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
        "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
        "<s:Body><u:Browse xmlns:u=\"urn:schemas-upnp-org:service:ContentDirectory:1\">"
        "<ObjectID>%s</ObjectID><BrowseFlag>BrowseDirectChildren</BrowseFlag>"
        "<Filter>%s</Filter><StartingIndex>%lu</StartingIndex>"
        "<RequestedCount>%lu</RequestedCount><SortCriteria></SortCriteria>"
        "</u:Browse></s:Body></s:Envelope>",
        escaped_id, all_fields ? "*" :
            "dc:title,upnp:class,upnp:album,upnp:artist,upnp:albumArtURI,"
            "res,res@protocolInfo,res@duration,@childCount",
        static_cast<unsigned long>(starting_index),
        static_cast<unsigned long>(requested_count));
    return written > 0 && static_cast<size_t>(written) < capacity
        ? static_cast<size_t>(written) : 0;
}

bool parseBrowseResponse(const char* soap, size_t length, char* scratch,
                         size_t scratch_capacity, BrowseEntry* entries,
                         size_t entry_capacity, BrowseSummary& summary) {
    summary = {};
    if (!soap || !length || !scratch || scratch_capacity < 2 ||
        !entries || !entry_capacity) return false;
    const char* end = soap + length;
    summary.number_returned = parseUnsignedElement(soap, end, "NumberReturned");
    summary.total_matches = parseUnsignedElement(soap, end, "TotalMatches");

    const char* result_begin = nullptr;
    const char* result_end = nullptr;
    if (!extractElementAnyPrefix(soap, end, "Result", result_begin, result_end))
        return false;
    if (result_end - result_begin >= 12 &&
        std::memcmp(result_begin, "<![CDATA[", 9) == 0 &&
        std::memcmp(result_end - 3, "]]>", 3) == 0) {
        result_begin += 9;
        result_end -= 3;
    }
    if (!copyRange(scratch, scratch_capacity, result_begin, result_end)) return false;
    decodeXmlEntities(scratch);

    const char* didl = scratch;
    const char* didl_end = scratch + std::strlen(scratch);
    const char* cursor = didl;
    uint32_t scanned = 0;
    while (cursor < didl_end) {
        const char* container = findNoCase(cursor, didl_end, "<container");
        const char* item = findNoCase(cursor, didl_end, "<item");
        const bool is_container = container && (!item || container < item);
        const char* open = is_container ? container : item;
        if (!open) break;
        const char* opening_end = static_cast<const char*>(
            std::memchr(open, '>', static_cast<size_t>(didl_end - open)));
        if (!opening_end) break;
        const char* close_text = is_container ? "</container>" : "</item>";
        const char* close = findNoCase(opening_end + 1, didl_end, close_text);
        if (!close) break;
        const char* block_end = close + std::strlen(close_text);
        if (summary.count >= entry_capacity) {
            summary.truncated = true;
            cursor = block_end;
            continue;
        }

        ++scanned;
        BrowseEntry& entry = entries[summary.count];
        entry = {};
        entry.kind = is_container ? EntryKind::Container : EntryKind::AudioItem;
        extractAttribute(open, opening_end, "id", entry.object_id,
                         sizeof(entry.object_id));
        extractAttribute(open, opening_end, "parentID", entry.parent_id,
                         sizeof(entry.parent_id));
        extractText(opening_end + 1, close, "title", entry.title);

        char media_class[128]{};
        extractText(opening_end + 1, close, "class", media_class);
        auto has_class = [&](const char* token) {
            return findNoCase(media_class, media_class + std::strlen(media_class), token) != nullptr;
        };
        if (is_container) {
            char children[24]{};
            extractAttribute(open, opening_end, "childCount", children, sizeof(children));
            if (std::strcmp(children, "0") != 0 && !has_class("photoAlbum") &&
                !has_class("videoAlbum") && !has_class("videoGenre")) {
                entry.can_play = has_class("musicAlbum") || has_class("musicArtist") ||
                                 has_class("musicGenre");
                entry.inspect_children = !entry.can_play;
            }
        } else {
            if (has_class("imageItem") || has_class("videoItem") || has_class("textItem")) {
                cursor = block_end;
                continue;
            }
            extractText(opening_end + 1, close, "artist", entry.artist);
            extractText(opening_end + 1, close, "album", entry.album);
            extractText(opening_end + 1, close, "albumArtURI",
                        entry.album_art_url);

            const char* resource_cursor = opening_end + 1;
            const char* fallback_open = nullptr;
            const char* fallback_open_end = nullptr;
            const char* fallback_close = nullptr;
            while (resource_cursor < close) {
                const char* resource_open = findNoCase(resource_cursor, close, "<res");
                if (!resource_open) break;
                const char* resource_open_end = static_cast<const char*>(
                    std::memchr(resource_open, '>',
                                static_cast<size_t>(close - resource_open)));
                if (!resource_open_end) break;
                const char* resource_close = findNoCase(resource_open_end + 1,
                                                         close, "</res>");
                if (!resource_close) break;
                char protocol[192]{};
                extractAttribute(resource_open, resource_open_end,
                                 "protocolInfo", protocol, sizeof(protocol));
                const auto* start = resource_open_end + 1;
                const auto* end_protocol = protocol + std::strlen(protocol);
                const auto* audio = findNoCase(protocol, end_protocol, ":audio/");
                const bool generic = !protocol[0] || findNoCase(protocol, end_protocol,
                    ":application/octet-stream:") || findNoCase(protocol, end_protocol, ":*:");
                const bool http = findNoCase(start, resource_close, "http://") == start ||
                                  findNoCase(start, resource_close, "https://") == start;
                if (http && generic && !fallback_open && (has_class("audioItem") ||
                        findNoCase(start, resource_close, ".mp3") ||
                        findNoCase(start, resource_close, ".flac") ||
                        findNoCase(start, resource_close, ".wav") ||
                        findNoCase(start, resource_close, ".aac"))) {
                    fallback_open = resource_open;
                    fallback_open_end = resource_open_end;
                    fallback_close = resource_close;
                }
                if (http && ((audio && !findNoCase(audio, end_protocol, "audio/L16") &&
                        !findNoCase(audio, end_protocol, "audio/x-ms-wma") &&
                        !findNoCase(audio, end_protocol, "audio/vnd.dolby")) ||
                        findNoCase(protocol, end_protocol, ":application/ogg:"))) {
                    fallback_open = resource_open;
                    fallback_open_end = resource_open_end;
                    fallback_close = resource_close;
                    break;
                }
                resource_cursor = resource_close + std::strlen("</res>");
            }
            if (fallback_open) {
                copyRange(entry.resource_url, sizeof(entry.resource_url),
                          fallback_open_end + 1, fallback_close);
                decodeXmlEntities(entry.resource_url);
                char duration[32]{};
                extractAttribute(fallback_open, fallback_open_end, "duration",
                                 duration, sizeof(duration));
                entry.duration_ms = parseDurationMs(duration);
                char protocol[192]{};
                extractAttribute(fallback_open, fallback_open_end,
                                 "protocolInfo", protocol, sizeof(protocol));
                const char* mime_begin = std::strchr(protocol, ':');
                mime_begin = mime_begin ? std::strchr(mime_begin + 1, ':') : nullptr;
                if (mime_begin) {
                    ++mime_begin;
                    const char* mime_end = std::strchr(mime_begin, ':');
                    if (!mime_end) mime_end = protocol + std::strlen(protocol);
                    copyRange(entry.mime_type, sizeof(entry.mime_type),
                              mime_begin, mime_end);
                }
            }
            entry.can_play = entry.resource_url[0] != 0;
            // Image-only and malformed UPnP items are not playable audio.
            if (!entry.resource_url[0]) {
                cursor = block_end;
                continue;
            }
        }
        ++summary.count;
        cursor = block_end;
    }
    if (!summary.number_returned)
        summary.number_returned = scanned;
    if (!summary.total_matches)
        summary.total_matches = summary.number_returned;
    return true;
}

} // namespace net::dlna
