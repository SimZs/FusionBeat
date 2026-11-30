#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

namespace media {

// Decoder-independent image exchanged between the artwork worker and the UI.
// Pixels use LVGL's native ARGB8888 byte layout (B, G, R, A).  Keeping the
// decoded artwork in this format deliberately avoids the RGB565A8 fast path:
// on ESP32-S3 it corrupts the separate alpha plane when the source lives in
// external PSRAM.  The PNG files on LittleFS remain compact palette images.
// Ownership is transferred through UiEvent::artwork_handle and released by
// releaseArtworkFrame().
struct ArtworkFrame {
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t stride = 0;
    uint32_t data_size = 0;
    uint8_t pixels[1];
};

void releaseArtworkFrame(ArtworkFrame* frame);
uint32_t artworkFrameChecksum(const ArtworkFrame* frame);

class StationArtworkService final {
public:
    StationArtworkService() = default;
    ~StationArtworkService();
    StationArtworkService(const StationArtworkService&) = delete;
    StationArtworkService& operator=(const StationArtworkService&) = delete;

    bool begin();
    bool request(const char* station_name, uint32_t generation);
    bool reloadAndRequest(const char* station_name, uint32_t generation);
    bool requestThumbnail(const char* station_name, uint32_t generation,
                          uint8_t item_index, uint16_t station_index,
                          uint16_t dimension);
    uint32_t mapRevision() const { return map_revision_.load(); }

    struct MapEntry {
        char station_name[96]{};
        char filename[49]{};
    };

private:
    struct Request {
        uint32_t serial = 0;
        uint32_t generation = 0;
        bool thumbnail = false;
        uint8_t item_index = 0;
        uint16_t station_index = 0;
        uint16_t dimension = 0;
        char station_name[96]{};
    };

    struct CacheEntry {
        char filename[49]{};
        uint16_t dimension = 0;
        ArtworkFrame* frame = nullptr;
        uint32_t last_used = 0;
    };

    static void taskEntry(void* context);
    void taskLoop();
    bool requestIsCurrent(const Request& request) const;
    bool loadMap();
    const char* findFilename(const char* station_name) const;
    ArtworkFrame* decodePng(const char* filename, uint16_t dimension) const;
    ArtworkFrame* cachedFrame(const char* filename, uint16_t dimension);
    void cacheFrame(const char* filename, uint16_t dimension,
                    ArtworkFrame* frame);
    void clearCache();
    bool publish(const Request& request, ArtworkFrame* source) const;

    QueueHandle_t queue_ = nullptr;
    QueueHandle_t thumbnail_queue_ = nullptr;
    QueueSetHandle_t queue_set_ = nullptr;
    TaskHandle_t task_ = nullptr;
    std::atomic<uint32_t> latest_serial_{0};
    std::atomic<uint32_t> latest_thumbnail_serial_{0};
    MapEntry* map_ = nullptr;
    size_t map_count_ = 0;
    std::atomic<bool> map_reload_pending_{true};
    std::atomic<uint32_t> map_revision_{0};
    uint32_t cache_clock_ = 0;
    static constexpr size_t kCacheEntries = 12;
    CacheEntry cache_[kCacheEntries]{};
};

} // namespace media
