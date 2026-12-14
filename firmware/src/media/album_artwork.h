#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "app/model.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "media/station_artwork.h"

namespace audio {
class AudioOutput;
class RadioStream;
}

namespace net {
class SavedWifi;
}

namespace media {

// Resolves track metadata through Deezer, then falls back to MusicBrainz and
// the Cover Art Archive.  One detail-size image is downloaded and decoded in
// PSRAM; the low-priority worker derives the 136 x 136 player thumbnail from
// it.  Keeping both sizes avoids a second image request and lets the detail
// overlay open immediately.
class AlbumArtworkService final {
public:
    AlbumArtworkService(StationArtworkService& fallback,
                        audio::AudioOutput& output, net::SavedWifi& wifi)
        : fallback_(fallback), output_(output), wifi_(wifi) {}
    ~AlbumArtworkService();
    AlbumArtworkService(const AlbumArtworkService&) = delete;
    AlbumArtworkService& operator=(const AlbumArtworkService&) = delete;

    bool begin();
    uint32_t webCoverRevision() const;
    static constexpr size_t kCoverUrlSize = 384;
    bool copyWebCoverUrl(uint32_t revision, char (&url)[kCoverUrlSize]) const;
    // Retained for the UI contract.  Covers are now preloaded at detail size,
    // so opening the overlay never starts a second image download.
    void setDetailVisible(bool visible);
    void refreshColorProfile();
    void setRadioStream(const audio::RadioStream* radio) {
        radio_.store(radio, std::memory_order_release);
    }

private:
    struct Request {
        uint32_t serial = 0;
        uint32_t generation = 0;
        app::ui_contract::MediaSource source =
            app::ui_contract::MediaSource::Web;
        uint64_t identity = 0;
        bool reset_cache = false;
        bool refresh_only = false;
        char artist[96]{};
        char title[96]{};
    };

    struct CacheEntry {
        uint64_t identity = 0;
        ArtworkFrame* frame = nullptr;
        uint32_t last_used = 0;
    };

    struct NegativeEntry {
        uint64_t identity = 0;
        int64_t expires_us = 0;
    };

    static void taskEntry(void* context);
    static void eventObserver(const app::UiEvent& event, void* context);
    void taskLoop();
    void observe(const app::UiEvent& event);
    void select(const app::UiEvent& event);
    void clearMetadata(uint32_t generation);
    bool requestMetadata(const app::UiEvent& event);
    bool enqueue(const char* artist, const char* title, uint32_t generation,
                 app::ui_contract::MediaSource source,
                 bool reset_cache = false);
    bool waitForNetworkWindow(const Request& request) const;
    bool resolveCoverUrl(const Request& request, char* url,
                         size_t capacity) const;
    ArtworkFrame* downloadAndDecode(const Request& request, const char* url);
    bool evictOldestCover();
    void ensureDecodeHeadroom();
    CacheEntry* cachedFrame(uint64_t identity);
    void cacheFrame(uint64_t identity, ArtworkFrame* frame, const char* url);
    void publishWebCover(const Request& request, const char* url);
    bool negativeCached(uint64_t identity) const;
    void rememberNegative(uint64_t identity, int64_t duration_us);
    void clearCache();
    bool publish(const Request& request, ArtworkFrame* source) const;
    bool publishDetail(const Request& request, ArtworkFrame* source) const;
    void restoreFallback(uint32_t generation) const;
    bool current(const Request& request) const {
        return request.serial == latest_serial_.load(std::memory_order_acquire);
    }

    StationArtworkService& fallback_;
    audio::AudioOutput& output_;
    net::SavedWifi& wifi_;
    std::atomic<const audio::RadioStream*> radio_{nullptr};
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    std::atomic<uint32_t> latest_serial_{0};
    std::atomic<bool> detail_visible_{false};
    mutable portMUX_TYPE context_mux_ = portMUX_INITIALIZER_UNLOCKED;
    uint32_t selected_generation_ = 0;
    app::ui_contract::MediaSource selected_source_ =
        app::ui_contract::MediaSource::Web;
    char fallback_station_[96]{};
    char current_artist_[96]{};
    char current_title_[96]{};
    std::atomic<uint32_t> web_revision_{0};
    using CoverUrl = char[kCoverUrlSize];
    CoverUrl* urls_ = nullptr;
    uint32_t cache_clock_ = 0;
    static constexpr size_t kCacheEntries = 2;
    static constexpr size_t kNegativeEntries = 8;
    CacheEntry cache_[kCacheEntries]{};
    NegativeEntry negative_[kNegativeEntries]{};
};

} // namespace media
