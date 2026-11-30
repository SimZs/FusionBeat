#include "app/favorites_store.h"

#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs_flash.h"

namespace {
constexpr char kTag[] = "fusionbeat_favorites";
constexpr char kNamespace[] = "fb_favorites";
constexpr char kStateKey[] = "items";
constexpr char kWebCsvRevisionKey[] = "web_csv_rev";
constexpr uint32_t kMagic = 0x46424656; // FBFV
constexpr uint16_t kSchema = 1;

struct __attribute__((packed)) StoredFavorite {
    uint8_t source = 0;
    uint8_t reserved[7]{};
    uint64_t identity = 0;
};

struct __attribute__((packed)) StoredFavorites {
    uint32_t magic = kMagic;
    uint16_t schema = kSchema;
    uint16_t count = 0;
    StoredFavorite entries[app::FavoritesStore::kMaximumFavorites]{};
};

bool supportedSource(uint8_t value) {
    using app::ui_contract::MediaSource;
    return value == static_cast<uint8_t>(MediaSource::Web) ||
           value == static_cast<uint8_t>(MediaSource::Sd) ||
           value == static_cast<uint8_t>(MediaSource::Dlna);
}
} // namespace

namespace app {

FavoritesStore::~FavoritesStore() {
    if (handle_) nvs_close(handle_);
    if (mutex_) vSemaphoreDelete(mutex_);
}

esp_err_t FavoritesStore::begin() {
    if (handle_) return ESP_OK;
    if (!mutex_) mutex_ = xSemaphoreCreateMutexStatic(&mutex_storage_);
    if (!mutex_) return ESP_ERR_NO_MEM;
    const esp_err_t init = nvs_flash_init();
    if (init != ESP_OK) return init;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle_);
    if (result != ESP_OK) return result;

    StoredFavorites stored{};
    size_t size = sizeof(stored);
    result = nvs_get_blob(handle_, kStateKey, &stored, &size);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(kTag, "no saved favorites");
    } else {
        if (result != ESP_OK) return result;
        if (size != sizeof(stored) || stored.magic != kMagic ||
            stored.schema != kSchema || stored.count > kMaximumFavorites) {
            ESP_LOGW(kTag, "saved favorites are incompatible; empty set active");
        } else {
            for (size_t index = 0; index < stored.count; ++index) {
                const StoredFavorite& source = stored.entries[index];
                if (!source.identity || !supportedSource(source.source)) {
                    ESP_LOGW(kTag, "saved favorites contain an invalid entry; empty set active");
                    count_ = 0;
                    break;
                }
                entries_[count_++] = {
                    static_cast<ui_contract::MediaSource>(source.source), source.identity};
            }
        }
    }

    result = nvs_get_u64(handle_, kWebCsvRevisionKey, &web_csv_revision_);
    if (result == ESP_ERR_NVS_NOT_FOUND) web_csv_revision_ = 0;
    else if (result != ESP_OK) return result;
    ESP_LOGI(kTag, "loaded %u favorite(s), web CSV revision=%016llx",
             static_cast<unsigned>(count_),
             static_cast<unsigned long long>(web_csv_revision_));
    return ESP_OK;
}

size_t FavoritesStore::findUnlocked(ui_contract::MediaSource source,
                                    uint64_t identity) const {
    for (size_t index = 0; index < count_; ++index) {
        if (entries_[index].source == source &&
            entries_[index].identity == identity) return index;
    }
    return count_;
}

bool FavoritesStore::contains(ui_contract::MediaSource source,
                              uint64_t identity) const {
    if (!mutex_ || !identity) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool found = findUnlocked(source, identity) < count_;
    xSemaphoreGive(mutex_);
    return found;
}

bool FavoritesStore::persistSnapshotUnlocked(const FavoriteKey* entries,
                                             size_t count,
                                             uint64_t web_csv_revision) const {
    if (!handle_ || (!entries && count) || count > kMaximumFavorites) return false;
    auto* stored = static_cast<StoredFavorites*>(
        heap_caps_calloc(1, sizeof(StoredFavorites), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!stored) {
        ESP_LOGE(kTag, "not enough PSRAM for favorite save snapshot");
        return false;
    }
    stored->magic = kMagic;
    stored->schema = kSchema;
    stored->count = static_cast<uint16_t>(count);
    for (size_t index = 0; index < count; ++index) {
        stored->entries[index].source = static_cast<uint8_t>(entries[index].source);
        stored->entries[index].identity = entries[index].identity;
    }
    esp_err_t result = nvs_set_blob(handle_, kStateKey, stored, sizeof(*stored));
    if (result == ESP_OK) {
        result = nvs_set_u64(handle_, kWebCsvRevisionKey, web_csv_revision);
    }
    if (result == ESP_OK) result = nvs_commit(handle_);
    heap_caps_free(stored);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "favorite save failed: %s", esp_err_to_name(result));
        return false;
    }
    return true;
}

bool FavoritesStore::toggle(ui_contract::MediaSource source, uint64_t identity,
                            bool& favorite_now) {
    favorite_now = false;
    if (!handle_ || !mutex_ || !identity ||
        !supportedSource(static_cast<uint8_t>(source))) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    favorite_now = findUnlocked(source, identity) < count_;

    const size_t existing = findUnlocked(source, identity);
    if (existing < count_) {
        const FavoriteKey removed = entries_[existing];
        for (size_t index = existing + 1; index < count_; ++index) {
            entries_[index - 1] = entries_[index];
        }
        --count_;
        if (!persistSnapshotUnlocked(entries_, count_, web_csv_revision_)) {
            for (size_t index = count_; index > existing; --index) {
                entries_[index] = entries_[index - 1];
            }
            entries_[existing] = removed;
            ++count_;
            xSemaphoreGive(mutex_);
            return false;
        }
        favorite_now = false;
    } else {
        if (count_ >= kMaximumFavorites) {
            xSemaphoreGive(mutex_);
            return false;
        }
        entries_[count_++] = {source, identity};
        if (!persistSnapshotUnlocked(entries_, count_, web_csv_revision_)) {
            --count_;
            xSemaphoreGive(mutex_);
            return false;
        }
        favorite_now = true;
    }
    ESP_LOGI(kTag, "%s source=%u identity=%016llx total=%u",
             favorite_now ? "added" : "removed",
             static_cast<unsigned>(source),
             static_cast<unsigned long long>(identity),
             static_cast<unsigned>(count_));
    xSemaphoreGive(mutex_);
    return true;
}

bool FavoritesStore::syncWebPlaylist(uint64_t revision,
                                     const uint64_t* identities,
                                     size_t count) {
    if (!handle_ || !mutex_ || !revision || (!identities && count) ||
        count > kMaximumFavorites) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (revision == web_csv_revision_) {
        xSemaphoreGive(mutex_);
        return true;
    }

    auto* updated = static_cast<FavoriteKey*>(heap_caps_calloc(
        kMaximumFavorites, sizeof(FavoriteKey), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!updated) {
        xSemaphoreGive(mutex_);
        return false;
    }
    size_t updated_count = 0;
    for (size_t index = 0; index < count_; ++index) {
        if (entries_[index].source != ui_contract::MediaSource::Web) {
            updated[updated_count++] = entries_[index];
        }
    }
    bool valid = true;
    for (size_t index = 0; index < count && valid; ++index) {
        if (!identities[index]) continue;
        bool duplicate = false;
        for (size_t earlier = 0; earlier < updated_count; ++earlier) {
            if (updated[earlier].source == ui_contract::MediaSource::Web &&
                updated[earlier].identity == identities[index]) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            if (updated_count >= kMaximumFavorites) valid = false;
            else updated[updated_count++] = {
                ui_contract::MediaSource::Web, identities[index]};
        }
    }

    const bool saved = valid && persistSnapshotUnlocked(
        updated, updated_count, revision);
    if (saved) {
        std::memcpy(entries_, updated, updated_count * sizeof(FavoriteKey));
        count_ = updated_count;
        web_csv_revision_ = revision;
        ESP_LOGI(kTag, "Web favorites synchronized from CSV: %u, revision=%016llx",
                 static_cast<unsigned>(count),
                 static_cast<unsigned long long>(revision));
    } else {
        ESP_LOGE(kTag, "Web favorite CSV synchronization failed");
    }
    heap_caps_free(updated);
    xSemaphoreGive(mutex_);
    return saved;
}

size_t FavoritesStore::count() const {
    if (!mutex_) return 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const size_t result = count_;
    xSemaphoreGive(mutex_);
    return result;
}

} // namespace app
