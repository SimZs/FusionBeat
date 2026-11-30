#pragma once

#include <cstddef>
#include <cstdint>

#include "app/ui_contract.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

namespace app {

struct FavoriteKey {
    ui_contract::MediaSource source = ui_contract::MediaSource::Web;
    uint64_t identity = 0;
};

// Small persistent set of stable media identities. Names and playlist indexes
// deliberately stay out of NVS; they are resolved against the current catalogs
// after every boot/scan, so harmless playlist reordering does not lose favorites.
class FavoritesStore final {
public:
    static constexpr size_t kMaximumFavorites = 96;

    FavoritesStore() = default;
    ~FavoritesStore();
    FavoritesStore(const FavoritesStore&) = delete;
    FavoritesStore& operator=(const FavoritesStore&) = delete;

    esp_err_t begin();
    bool contains(ui_contract::MediaSource source, uint64_t identity) const;
    bool toggle(ui_contract::MediaSource source, uint64_t identity,
                bool& favorite_now);
    // Replaces only Web favorites when a new versioned FusionBeat CSV is
    // imported. The file revision prevents a stale CSV from overwriting newer
    // display-side changes on every boot.
    bool syncWebPlaylist(uint64_t revision, const uint64_t* identities,
                         size_t count);
    size_t count() const;
    bool ready() const { return handle_ != 0; }

private:
    bool persistSnapshotUnlocked(const FavoriteKey* entries, size_t count,
                                 uint64_t web_csv_revision) const;
    size_t findUnlocked(ui_contract::MediaSource source,
                        uint64_t identity) const;

    nvs_handle_t handle_ = 0;
    mutable StaticSemaphore_t mutex_storage_{};
    mutable SemaphoreHandle_t mutex_ = nullptr;
    FavoriteKey entries_[kMaximumFavorites]{};
    size_t count_ = 0;
    uint64_t web_csv_revision_ = 0;
};

} // namespace app
