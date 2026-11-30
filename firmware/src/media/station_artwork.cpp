#include "media/station_artwork.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <strings.h>

#include "app/event_bus.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "hal/display_profile.h"
#include "hal/image_color_profile.h"
#include "lvgl.h"
#include "net/edge_storage.h"

extern "C" unsigned lodepng_decode32(unsigned char** out, unsigned* width,
                                      unsigned* height,
                                      const unsigned char* input,
                                      size_t input_size);
extern "C" const char* lodepng_error_text(unsigned code);

namespace {

constexpr char kTag[] = "fusionbeat_artwork";
constexpr char kDirectory[] = "/edgefs/data/images/stations";
constexpr char kMapPath[] = "/edgefs/data/images/stations/map.csv";
constexpr size_t kMaximumEntries = 512;
constexpr size_t kMaximumFileBytes = 256 * 1024;
constexpr unsigned kMaximumSourceDimension = 256;
constexpr unsigned kArtworkDimension = 136;
constexpr uint32_t kWorkerStackBytes = 7168;
constexpr UBaseType_t kWorkerPriority = 1;
constexpr BaseType_t kWorkerCore = 0;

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

bool validPngName(const char* name) {
    if (!name || !name[0]) return false;
    const size_t length = std::strlen(name);
    if (length < 5 || length > 48 || std::strcmp(name + length - 4, ".png") != 0)
        return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' || *p == '.') continue;
        return false;
    }
    return true;
}

bool isRemoteUrl(const char* value) {
    return value && (std::strncmp(value, "http://", 7) == 0 ||
                     std::strncmp(value, "https://", 8) == 0);
}

bool parseMapLine(char* line, media::StationArtworkService::MapEntry& entry) {
    char* name = trim(line);
    if (static_cast<unsigned char>(name[0]) == 0xef &&
        static_cast<unsigned char>(name[1]) == 0xbb &&
        static_cast<unsigned char>(name[2]) == 0xbf) name += 3;
    if (!name[0] || name[0] == '#') return false;
    char* second = std::strchr(name, '\t');
    if (!second) return false;
    *second++ = '\0';
    char* third = std::strchr(second, '\t');
    if (third) *third++ = '\0';
    name = trim(name);
    second = trim(second);
    char* filename = third ? trim(third) : (isRemoteUrl(second) ? nullptr : second);
    if (name[0] == '.') name = trim(name + 1);
    if (!name[0] || !filename || !validPngName(filename) ||
        std::strlen(name) >= sizeof(entry.station_name)) return false;
    std::snprintf(entry.station_name, sizeof(entry.station_name), "%s", name);
    std::snprintf(entry.filename, sizeof(entry.filename), "%s", filename);
    return true;
}

uint32_t bigEndian32(const uint8_t* value) {
    return (static_cast<uint32_t>(value[0]) << 24) |
           (static_cast<uint32_t>(value[1]) << 16) |
           (static_cast<uint32_t>(value[2]) << 8) |
           static_cast<uint32_t>(value[3]);
}

} // namespace

namespace media {

void releaseArtworkFrame(ArtworkFrame* frame) { heap_caps_free(frame); }

uint32_t artworkFrameChecksum(const ArtworkFrame* frame) {
    if (!frame) return 0;
    uint32_t checksum = 2166136261u;
    for (uint32_t index = 0; index < frame->data_size; ++index) {
        checksum ^= frame->pixels[index];
        checksum *= 16777619u;
    }
    return checksum;
}

StationArtworkService::~StationArtworkService() {
    if (task_) vTaskDelete(task_);
    if (queue_ && queue_set_) xQueueRemoveFromSet(queue_, queue_set_);
    if (thumbnail_queue_ && queue_set_)
        xQueueRemoveFromSet(thumbnail_queue_, queue_set_);
    if (queue_) vQueueDelete(queue_);
    if (thumbnail_queue_) vQueueDelete(thumbnail_queue_);
    if (queue_set_) vQueueDelete(queue_set_);
    clearCache();
    heap_caps_free(map_);
}

bool StationArtworkService::begin() {
    if (queue_) return true;
    queue_ = xQueueCreate(1, sizeof(Request));
    thumbnail_queue_ = xQueueCreate(1, sizeof(Request));
    queue_set_ = xQueueCreateSet(2);
    const bool main_queue_added = queue_ && queue_set_ &&
                                  xQueueAddToSet(queue_, queue_set_) == pdPASS;
    const bool thumbnail_queue_added = main_queue_added && thumbnail_queue_ &&
        xQueueAddToSet(thumbnail_queue_, queue_set_) == pdPASS;
    if (!queue_ || !thumbnail_queue_ || !queue_set_ ||
        !main_queue_added || !thumbnail_queue_added) {
        if (thumbnail_queue_added)
            xQueueRemoveFromSet(thumbnail_queue_, queue_set_);
        if (main_queue_added) xQueueRemoveFromSet(queue_, queue_set_);
        if (queue_) vQueueDelete(queue_);
        if (thumbnail_queue_) vQueueDelete(thumbnail_queue_);
        if (queue_set_) vQueueDelete(queue_set_);
        queue_ = nullptr;
        thumbnail_queue_ = nullptr;
        queue_set_ = nullptr;
        return false;
    }
    if (xTaskCreatePinnedToCore(taskEntry, "station_art", kWorkerStackBytes, this,
                                kWorkerPriority, &task_, kWorkerCore) != pdPASS) {
        xQueueRemoveFromSet(queue_, queue_set_);
        xQueueRemoveFromSet(thumbnail_queue_, queue_set_);
        vQueueDelete(queue_);
        vQueueDelete(thumbnail_queue_);
        vQueueDelete(queue_set_);
        queue_ = nullptr;
        thumbnail_queue_ = nullptr;
        queue_set_ = nullptr;
        return false;
    }
    return true;
}

bool StationArtworkService::reloadAndRequest(const char* station_name,
                                             uint32_t generation) {
    // A subsequent station change can overwrite the one-slot request queue.
    map_reload_pending_.store(true);
    return request(station_name, generation);
}

bool StationArtworkService::request(const char* station_name,
                                    uint32_t generation) {
    if (!queue_) return false;
    Request request{};
    request.serial = latest_serial_.fetch_add(1, std::memory_order_acq_rel) + 1;
    request.generation = generation;
    request.dimension = kArtworkDimension;
    if (station_name) {
        while (*station_name && std::isspace(static_cast<unsigned char>(*station_name)))
            ++station_name;
        if (*station_name == '.') ++station_name;
        std::snprintf(request.station_name, sizeof(request.station_name), "%s",
                      station_name);
        char* normalized = trim(request.station_name);
        if (normalized != request.station_name) {
            std::memmove(request.station_name, normalized,
                         std::strlen(normalized) + 1);
        }
    }
    return xQueueOverwrite(queue_, &request) == pdTRUE;
}

bool StationArtworkService::requestThumbnail(const char* station_name,
                                             uint32_t generation,
                                             uint8_t item_index,
                                             uint16_t station_index,
                                             uint16_t dimension) {
    if (!thumbnail_queue_ || !dimension || dimension > kArtworkDimension) return false;
    Request request{};
    request.serial = latest_thumbnail_serial_.fetch_add(
        1, std::memory_order_acq_rel) + 1;
    request.generation = generation;
    request.thumbnail = true;
    request.item_index = item_index;
    request.station_index = station_index;
    request.dimension = dimension;
    if (station_name) {
        while (*station_name && std::isspace(static_cast<unsigned char>(*station_name)))
            ++station_name;
        if (*station_name == '.') ++station_name;
        std::snprintf(request.station_name, sizeof(request.station_name), "%s",
                      station_name);
        char* normalized = trim(request.station_name);
        if (normalized != request.station_name) {
            std::memmove(request.station_name, normalized,
                         std::strlen(normalized) + 1);
        }
    }
    return xQueueOverwrite(thumbnail_queue_, &request) == pdTRUE;
}

bool StationArtworkService::requestIsCurrent(const Request& request) const {
    return request.serial == (request.thumbnail
        ? latest_thumbnail_serial_.load(std::memory_order_acquire)
        : latest_serial_.load(std::memory_order_acquire));
}

void StationArtworkService::taskEntry(void* context) {
    static_cast<StationArtworkService*>(context)->taskLoop();
}

void StationArtworkService::taskLoop() {
    Request request{};
    while (true) {
        QueueSetMemberHandle_t ready = xQueueSelectFromSet(queue_set_, portMAX_DELAY);
        if (!ready || xQueueReceive(ready, &request, 0) != pdTRUE) continue;
        if (map_reload_pending_.exchange(false)) {
            if (loadMap()) ++map_revision_;
            else map_reload_pending_.store(true);
        }
        if (!requestIsCurrent(request)) continue;
        const char* filename = findFilename(request.station_name);
        if (!filename) {
            publish(request, nullptr);
            continue;
        }
        ArtworkFrame* frame = cachedFrame(filename, request.dimension);
        if (!frame) {
            frame = decodePng(filename, request.dimension);
            if (frame) cacheFrame(filename, request.dimension, frame);
        }
        if (!requestIsCurrent(request)) continue;
        publish(request, frame);
    }
    task_ = nullptr;
    vTaskDelete(nullptr);
}

bool StationArtworkService::loadMap() {
    clearCache();
    heap_caps_free(map_);
    map_ = nullptr;
    map_count_ = 0;
    if (net::mountEdgeStorage() != ESP_OK) return false;
    FILE* file = std::fopen(kMapPath, "r");
    if (!file) {
        ESP_LOGI(kTag, "station-logo map is not installed");
        return true;
    }
    auto* entries = static_cast<MapEntry*>(heap_caps_calloc(
        kMaximumEntries, sizeof(MapEntry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!entries) {
        std::fclose(file);
        ESP_LOGE(kTag, "not enough PSRAM for station-logo map");
        return false;
    }
    char line[768];
    while (map_count_ < kMaximumEntries && std::fgets(line, sizeof(line), file)) {
        const size_t length = std::strlen(line);
        if (length && line[length - 1] != '\n' && !std::feof(file)) {
            int character;
            do { character = std::fgetc(file); }
            while (character != '\n' && character != EOF);
            continue;
        }
        MapEntry parsed{};
        if (parseMapLine(line, parsed)) entries[map_count_++] = parsed;
    }
    std::fclose(file);
    if (map_count_) {
        auto* exact = static_cast<MapEntry*>(heap_caps_realloc(
            entries, map_count_ * sizeof(MapEntry),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        map_ = exact ? exact : entries;
    } else {
        heap_caps_free(entries);
    }
    ESP_LOGI(kTag, "station-logo map loaded: %u local image(s)",
             static_cast<unsigned>(map_count_));
    return true;
}

const char* StationArtworkService::findFilename(const char* station_name) const {
    if (!station_name || !station_name[0]) return nullptr;
    for (size_t index = 0; index < map_count_; ++index) {
        if (std::strcmp(map_[index].station_name, station_name) == 0)
            return map_[index].filename;
    }
    // An ASCII-only case difference should not make an otherwise valid map
    // unusable; non-ASCII UTF-8 names retain exact byte matching above.
    for (size_t index = 0; index < map_count_; ++index) {
        if (strcasecmp(map_[index].station_name, station_name) == 0)
            return map_[index].filename;
    }
    return nullptr;
}

ArtworkFrame* StationArtworkService::decodePng(const char* filename,
                                               uint16_t dimension) const {
    if (!dimension) return nullptr;
    char path[160];
    std::snprintf(path, sizeof(path), "%s/%s", kDirectory, filename);
    FILE* file = std::fopen(path, "rb");
    if (!file) {
        ESP_LOGW(kTag, "station logo missing: %s", filename);
        return nullptr;
    }
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return nullptr;
    }
    const long measured = std::ftell(file);
    if (measured < 24 || measured > static_cast<long>(kMaximumFileBytes) ||
        std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        ESP_LOGW(kTag, "station logo has invalid size: %s", filename);
        return nullptr;
    }
    const size_t input_size = static_cast<size_t>(measured);
    auto* input = static_cast<uint8_t*>(heap_caps_malloc(
        input_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!input || std::fread(input, 1, input_size, file) != input_size) {
        std::fclose(file);
        heap_caps_free(input);
        return nullptr;
    }
    std::fclose(file);
    static constexpr uint8_t signature[] =
        {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    const unsigned header_width = bigEndian32(input + 16);
    const unsigned header_height = bigEndian32(input + 20);
    if (std::memcmp(input, signature, sizeof(signature)) != 0 ||
        header_width == 0 || header_height == 0 ||
        header_width > kMaximumSourceDimension ||
        header_height > kMaximumSourceDimension) {
        ESP_LOGW(kTag, "station logo dimensions rejected: %s (%ux%u)",
                 filename, header_width, header_height);
        heap_caps_free(input);
        return nullptr;
    }

    unsigned char* decoded_handle = nullptr;
    unsigned width = 0;
    unsigned height = 0;
    const unsigned error = lodepng_decode32(&decoded_handle, &width, &height,
                                             input, input_size);
    heap_caps_free(input);
    auto* decoded = reinterpret_cast<lv_draw_buf_t*>(decoded_handle);
    if (error || !decoded || !decoded->data || width != header_width ||
        height != header_height ||
        decoded->header.cf != LV_COLOR_FORMAT_ARGB8888 ||
        decoded->header.w != width || decoded->header.h != height ||
        decoded->header.stride < width * 4u ||
        decoded->data_size < decoded->header.stride * height) {
        ESP_LOGW(kTag, "station logo decode failed: %s (%u: %s)", filename,
                 error, lodepng_error_text(error));
        if (decoded) lv_draw_buf_destroy(decoded);
        return nullptr;
    }
    const uint8_t* rgba = decoded->data;

    // Fill the available artwork square even when Station Manager generated
    // the compact 80 x 80 source PNG.  Non-square images retain their aspect
    // ratio and are centered by the UI.
    unsigned output_width = dimension;
    unsigned output_height = dimension;
    if (width > height) {
        output_height = std::max(1u, static_cast<unsigned>(
            static_cast<uint64_t>(height) * dimension / width));
    } else if (height > width) {
        output_width = std::max(1u, static_cast<unsigned>(
            static_cast<uint64_t>(width) * dimension / height));
    }
    const size_t pixel_count = static_cast<size_t>(output_width) * output_height;
    const size_t payload_size = pixel_count * 4;
    auto* frame = static_cast<ArtworkFrame*>(heap_caps_malloc(
        offsetof(ArtworkFrame, pixels) + payload_size,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!frame) {
        lv_draw_buf_destroy(decoded);
        return nullptr;
    }
    frame->width = static_cast<uint16_t>(output_width);
    frame->height = static_cast<uint16_t>(output_height);
    frame->stride = static_cast<uint16_t>(output_width * 4);
    frame->data_size = static_cast<uint32_t>(payload_size);
    for (unsigned y = 0; y < output_height; ++y) {
        const uint32_t source_y_fp = output_height > 1 && height > 1
            ? static_cast<uint32_t>(static_cast<uint64_t>(y) *
                  (height - 1u) * 256u / (output_height - 1u))
            : 0;
        const unsigned source_y = source_y_fp >> 8;
        const unsigned source_y_next = std::min(source_y + 1u, height - 1u);
        const uint32_t y_fraction = source_y_fp & 0xffu;
        for (unsigned x = 0; x < output_width; ++x) {
            const uint32_t source_x_fp = output_width > 1 && width > 1
                ? static_cast<uint32_t>(static_cast<uint64_t>(x) *
                      (width - 1u) * 256u / (output_width - 1u))
                : 0;
            const unsigned source_x = source_x_fp >> 8;
            const unsigned source_x_next = std::min(source_x + 1u, width - 1u);
            const uint32_t x_fraction = source_x_fp & 0xffu;
            const uint32_t weights[4] = {
                (256u - x_fraction) * (256u - y_fraction),
                x_fraction * (256u - y_fraction),
                (256u - x_fraction) * y_fraction,
                x_fraction * y_fraction,
            };
            const size_t sources[4] = {
                static_cast<size_t>(source_y) * decoded->header.stride +
                    static_cast<size_t>(source_x) * 4,
                static_cast<size_t>(source_y) * decoded->header.stride +
                    static_cast<size_t>(source_x_next) * 4,
                static_cast<size_t>(source_y_next) * decoded->header.stride +
                    static_cast<size_t>(source_x) * 4,
                static_cast<size_t>(source_y_next) * decoded->header.stride +
                    static_cast<size_t>(source_x_next) * 4,
            };
            uint64_t weighted_alpha = 0;
            uint64_t weighted_red = 0;
            uint64_t weighted_green = 0;
            uint64_t weighted_blue = 0;
            for (size_t sample = 0; sample < 4; ++sample) {
                const uint32_t alpha = rgba[sources[sample] + 3];
                const uint64_t alpha_weight =
                    static_cast<uint64_t>(alpha) * weights[sample];
                weighted_alpha += alpha_weight;
                weighted_red += static_cast<uint64_t>(
                    rgba[sources[sample]]) * alpha_weight;
                weighted_green += static_cast<uint64_t>(
                    rgba[sources[sample] + 1]) * alpha_weight;
                weighted_blue += static_cast<uint64_t>(
                    rgba[sources[sample] + 2]) * alpha_weight;
            }
            const uint8_t alpha = static_cast<uint8_t>(
                (weighted_alpha + 32768u) >> 16);
            const uint8_t red = weighted_alpha
                ? static_cast<uint8_t>((weighted_red + weighted_alpha / 2u) /
                                       weighted_alpha)
                : 0;
            const uint8_t green = weighted_alpha
                ? static_cast<uint8_t>((weighted_green + weighted_alpha / 2u) /
                                       weighted_alpha)
                : 0;
            const uint8_t blue = weighted_alpha
                ? static_cast<uint8_t>((weighted_blue + weighted_alpha / 2u) /
                                       weighted_alpha)
                : 0;
            const size_t destination = static_cast<size_t>(y) * output_width + x;
            hal::image_color_profile::writeStationArgb8888(
                frame->pixels + destination * 4U,
                red, green, blue, alpha, hal::displayInverted());
        }
    }
    lv_draw_buf_destroy(decoded);
    ESP_LOGI(kTag, "station logo decoded: %s %ux%u -> %ux%u (%u bytes) "
             "checksum=%08lx head=%02x%02x%02x%02x tail=%02x%02x%02x%02x",
             filename, width, height, output_width, output_height,
             static_cast<unsigned>(payload_size),
             static_cast<unsigned long>(artworkFrameChecksum(frame)),
             frame->pixels[0], frame->pixels[1], frame->pixels[2],
             frame->pixels[3], frame->pixels[payload_size - 4],
             frame->pixels[payload_size - 3], frame->pixels[payload_size - 2],
             frame->pixels[payload_size - 1]);
    return frame;
}

ArtworkFrame* StationArtworkService::cachedFrame(const char* filename,
                                                 uint16_t dimension) {
    for (auto& entry : cache_) {
        if (entry.frame && entry.dimension == dimension &&
            std::strcmp(entry.filename, filename) == 0) {
            entry.last_used = ++cache_clock_;
            ESP_LOGD(kTag, "station logo cache hit: %s", filename);
            return entry.frame;
        }
    }
    return nullptr;
}

void StationArtworkService::cacheFrame(const char* filename,
                                       uint16_t dimension,
                                       ArtworkFrame* frame) {
    size_t target = 0;
    for (size_t index = 0; index < kCacheEntries; ++index) {
        if (!cache_[index].frame) {
            target = index;
            break;
        }
        if (cache_[index].last_used < cache_[target].last_used) target = index;
    }
    releaseArtworkFrame(cache_[target].frame);
    cache_[target] = {};
    std::snprintf(cache_[target].filename, sizeof(cache_[target].filename),
                  "%s", filename);
    cache_[target].dimension = dimension;
    cache_[target].frame = frame;
    cache_[target].last_used = ++cache_clock_;
}

void StationArtworkService::clearCache() {
    for (auto& entry : cache_) {
        releaseArtworkFrame(entry.frame);
        entry = {};
    }
    cache_clock_ = 0;
}

bool StationArtworkService::publish(const Request& request,
                                    ArtworkFrame* source) const {
    if (!requestIsCurrent(request)) return false;
    ArtworkFrame* delivered = nullptr;
    if (source) {
        delivered = static_cast<ArtworkFrame*>(heap_caps_malloc(
            frameBytes(source), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!delivered) return false;
        std::memcpy(delivered, source, frameBytes(source));
    }
    app::UiEvent event{};
    event.kind = request.thumbnail
        ? app::UiEventKind::FavoriteArtworkChanged
        : app::UiEventKind::CoverChanged;
    event.generation = request.generation;
    event.item_index = request.item_index;
    event.station_index = request.station_index;
    event.artwork_handle = reinterpret_cast<uintptr_t>(delivered);
    if (app::post_ui(event)) return true;
    releaseArtworkFrame(delivered);
    return false;
}

} // namespace media
