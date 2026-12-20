#pragma once

#include <cstddef>
#include <cstdint>
#include <atomic>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace net {

struct Station {
    static constexpr size_t kGenreCapacity = 16;
    char name[96];
    char url[256];
    char genre[kGenreCapacity]; // Stable EQ genre code (for example Rock or Custom).
    char metadata_source[256]; // Empty: embedded. Otherwise MyOnlineRadio ID or Icecast status URL.
    bool favorite = false; // FusionBeat V2 third field; never read from legacy EDGE lists.
    bool learned_gain_valid = false;
    int16_t learned_gain_tenths_db = 0; // FusionBeat V3 sixth field.
};

bool validMetadataSource(const char* value, size_t length);

class StationCatalog final {
public:
    StationCatalog();
    ~StationCatalog();
    StationCatalog(const StationCatalog&) = delete;
    StationCatalog& operator=(const StationCatalog&) = delete;

    bool load();
    bool replaceWith(StationCatalog& staged);
    size_t count() const { return count_.load(std::memory_order_acquire); }
    // Controller-task-only view. Async workers must use copyAt(), so a hot
    // playlist replacement can never invalidate a pointer they still hold.
    const Station* at(size_t index) const {
        return index < count() ? &entries_[index] : nullptr;
    }
    bool copyAt(size_t index, Station& station) const;
    bool favoriteSchema() const { return favorite_schema_; }
    bool gainSchema() const { return gain_schema_; }
    uint64_t playlistRevision() const { return playlist_revision_; }

private:
    mutable SemaphoreHandle_t mutex_ = nullptr;
    Station* entries_ = nullptr; // Exact-sized allocation in PSRAM, never mutated after load.
    std::atomic<size_t> count_{0};
    bool favorite_schema_ = false;
    bool gain_schema_ = false;
    uint64_t playlist_revision_ = 0;
};

} // namespace net
