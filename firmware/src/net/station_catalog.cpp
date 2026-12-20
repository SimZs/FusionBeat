#include "net/station_catalog.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cmath>
#include <utility>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "app/equalizer.h"
#include "net/edge_storage.h"
#include "net/playlist_format.h"

bool net::validMetadataSource(const char* value, size_t length) {
    if (!length) return true;
    if (length >= sizeof(Station::metadata_source)) return false;
    const size_t start = length >= 8 && !std::memcmp(value,"https://",8) ? 8 :
                         length >= 7 && !std::memcmp(value,"http://",7) ? 7 : 0;
    if (!start) return length <= 9 && std::strspn(value,"0123456789") == length;
    if (length == start || std::strchr("/:?#",value[start])) return false;
    bool authority = true;
    for (size_t i=start; i<length; ++i) {
        const unsigned char c=value[i];
        if (c=='/' || c=='?') authority=false;
        if (c<=32 || c>=127 || c=='#' || c=='\\' || (authority && c=='@')) return false;
    }
    return true;
}

namespace {
constexpr char kTag[] = "fusionbeat_playlist";
constexpr char kPath[] = "/edgefs/data/fusionbeat_playlist.csv";
constexpr char kLegacyPath[] = "/edgefs/data/playlist.csv";
constexpr size_t kMaxStations = 512;

bool nextStation(FILE* file, net::Station& station, bool favorite_schema,
                 bool gain_schema) {
    char line[1024];
    while (std::fgets(line, sizeof(line), file)) {
        const size_t length = std::strlen(line);
        if (length && line[length - 1] != '\n' && !std::feof(file)) {
            int character;
            do { character = std::fgetc(file); } while (character != '\n' && character != EOF);
            continue; // Do not interpret a truncated playlist row.
        }
        char* name = line;
        if (length >= 3 && std::memcmp(name, "\xEF\xBB\xBF", 3) == 0) name += 3;
        if (*name == '#' || *name == '\r' || *name == '\n') continue;
        char* first_tab = std::strchr(name, '\t');
        if (!first_tab) continue;
        *first_tab++ = '\0';
        char* end_url = std::strchr(first_tab, '\t');
        char* third_field = end_url ? end_url + 1 : nullptr;
        if (!end_url) end_url = std::strpbrk(first_tab, "\r\n");
        if (end_url) *end_url = '\0';
        const size_t name_length = std::strlen(name);
        const size_t url_length = std::strlen(first_tab);
        if (name_length == 0 || name_length >= sizeof(station.name) ||
            url_length == 0 || url_length >= sizeof(station.url)) continue;
        if (std::strncmp(first_tab, "http://", 7) != 0 &&
            std::strncmp(first_tab, "https://", 8) != 0) continue;
        std::memcpy(station.name, name, name_length + 1);
        std::memcpy(station.url, first_tab, url_length + 1);
        station.genre[0] = '\0';
        station.metadata_source[0] = '\0';
        station.favorite = false;
        station.learned_gain_valid = false;
        station.learned_gain_tenths_db = 0;
        // FusionBeat V2 columns: name, URL, favorite (0/1), genre,
        // MyOnlineRadio ID. The same third column remains ignored for EDGE and
        // unversioned playlists, where it used to contain OVOL.
        if (third_field) {
            char* fourth_field = std::strchr(third_field, '\t');
            const size_t third_length = std::strcspn(third_field, "\t\r\n");
            station.favorite = favorite_schema && third_length == 1 &&
                               third_field[0] == '1';
            char* fifth_field = fourth_field ? std::strchr(fourth_field + 1, '\t') : nullptr;
            if (fourth_field) {
                const char* genre = fourth_field + 1;
                const size_t genre_length = std::strcspn(genre, "\t\r\n");
                if (genre_length > 0 && genre_length < sizeof(station.genre)) {
                    char value[sizeof(station.genre)]{};
                    std::memcpy(value, genre, genre_length);
                    if (app::validEqualizerGenre(value)) {
                        std::memcpy(station.genre, value, genre_length + 1);
                    }
                }
            }
            if (fifth_field) {
                const char* id = fifth_field + 1;
                const size_t id_length = std::strcspn(id, "\t\r\n");
                if (net::validMetadataSource(id, id_length)) {
                    std::memcpy(station.metadata_source, id, id_length);
                    station.metadata_source[id_length] = '\0';
                }
                char* sixth_field = std::strchr(fifth_field + 1, '\t');
                if (gain_schema && sixth_field) {
                    const char* gain = sixth_field + 1;
                    const size_t gain_length = std::strcspn(gain, "\t\r\n");
                    if (gain_length > 0 && gain_length < 16) {
                        char value[16]{};
                        std::memcpy(value, gain, gain_length);
                        char* end = nullptr;
                        const float parsed = std::strtof(value, &end);
                        const long tenths = std::lround(parsed * 10.0f);
                        if (end != value && *end == '\0' && tenths >= -150 && tenths <= 60) {
                            station.learned_gain_valid = true;
                            station.learned_gain_tenths_db = static_cast<int16_t>(tenths);
                        }
                    }
                }
            }
        }
        return true;
    }
    return false;
}
} // namespace

namespace net {

StationCatalog::StationCatalog() { mutex_ = xSemaphoreCreateMutex(); }

StationCatalog::~StationCatalog() {
    heap_caps_free(entries_);
    if (mutex_) vSemaphoreDelete(mutex_);
}

bool StationCatalog::copyAt(size_t index, Station& station) const {
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    const size_t count = count_.load(std::memory_order_relaxed);
    const bool found = index < count && entries_;
    if (found) station = entries_[index];
    xSemaphoreGive(mutex_);
    return found;
}

bool StationCatalog::replaceWith(StationCatalog& staged) {
    if (this == &staged || !mutex_ || !staged.mutex_) return false;
    if (xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    if (xSemaphoreTake(staged.mutex_, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(mutex_);
        return false;
    }
    std::swap(entries_, staged.entries_);
    const size_t own_count = count_.load(std::memory_order_relaxed);
    count_.store(staged.count_.load(std::memory_order_relaxed),
                 std::memory_order_release);
    staged.count_.store(own_count, std::memory_order_release);
    std::swap(favorite_schema_, staged.favorite_schema_);
    std::swap(gain_schema_, staged.gain_schema_);
    std::swap(playlist_revision_, staged.playlist_revision_);
    xSemaphoreGive(staged.mutex_);
    xSemaphoreGive(mutex_);
    return true;
}

bool StationCatalog::load() {
    if (mountEdgeStorage() != ESP_OK) return false;
    const char* source = kPath;
    FILE* file = std::fopen(source, "r");
    if (!file) {
        source = kLegacyPath;
        file = std::fopen(source, "r");
    }
    if (!file) {
        ESP_LOGE(kTag, "no FusionBeat or legacy playlist on LittleFS");
        return false;
    }
    PlaylistFileInfo file_info{};
    const bool inspected = inspectPlaylistFile(source, file_info);
    const bool favorite_schema = inspected && source == kPath && file_info.favorite_schema;
    const bool gain_schema = inspected && source == kPath && file_info.gain_schema;
    const uint64_t playlist_revision = inspected ? file_info.revision : 0;
    Station station{};
    size_t count = 0;
    while (count < kMaxStations &&
           nextStation(file, station, favorite_schema, gain_schema)) ++count;
    if (count == 0) {
        ESP_LOGE(kTag, "playlist has no usable HTTP/HTTPS rows");
        std::fclose(file);
        return false;
    }
    auto* entries = static_cast<Station*>(heap_caps_malloc(count * sizeof(Station), MALLOC_CAP_SPIRAM));
    if (!entries) {
        ESP_LOGE(kTag, "not enough PSRAM for %u playlist rows", static_cast<unsigned>(count));
        std::fclose(file);
        return false;
    }
    std::rewind(file);
    size_t loaded = 0;
    while (loaded < count &&
           nextStation(file, entries[loaded], favorite_schema, gain_schema)) ++loaded;
    std::fclose(file);
    if (loaded != count) {
        ESP_LOGE(kTag, "playlist changed during loading");
        heap_caps_free(entries);
        return false;
    }
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) {
        heap_caps_free(entries);
        return false;
    }
    Station* old_entries = entries_;
    entries_ = entries;
    favorite_schema_ = favorite_schema;
    gain_schema_ = gain_schema;
    playlist_revision_ = playlist_revision;
    count_.store(loaded, std::memory_order_release);
    xSemaphoreGive(mutex_);
    heap_caps_free(old_entries);
    ESP_LOGI(kTag, "loaded %u station(s) from %s; favorite schema=%u gain schema=%u",
             static_cast<unsigned>(loaded), source,
             static_cast<unsigned>(favorite_schema_),
             static_cast<unsigned>(gain_schema_));
    return true;
}

} // namespace net
