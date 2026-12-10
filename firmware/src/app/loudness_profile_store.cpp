#include "app/loudness_profile_store.h"

#include <algorithm>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nvs_flash.h"

namespace {
constexpr char kTag[] = "fusionbeat_gain";
constexpr char kNamespace[] = "fb_gain";
constexpr char kStateKey[] = "profiles";
constexpr char kWebCsvRevisionKey[] = "web_csv_rev";
constexpr uint32_t kMagic = 0x46424750; // FBGP
constexpr uint16_t kSchema = 1;

struct __attribute__((packed)) StoredProfile {
    uint8_t source = 0;
    uint8_t reserved0 = 0;
    int16_t gain_tenths_db = 0;
    uint8_t reserved1[4]{};
    uint64_t identity = 0;
};

struct __attribute__((packed)) StoredHeader {
    uint32_t magic = kMagic;
    uint16_t schema = kSchema;
    uint16_t count = 0;
};

bool supportedSource(uint8_t value) {
    using app::ui_contract::MediaSource;
    return value == static_cast<uint8_t>(MediaSource::Web) ||
           value == static_cast<uint8_t>(MediaSource::Sd) ||
           value == static_cast<uint8_t>(MediaSource::Dlna);
}

bool validGain(int16_t value) {
    return value >= app::LoudnessProfileStore::kMinimumGainTenthsDb &&
           value <= app::LoudnessProfileStore::kMaximumGainTenthsDb;
}
} // namespace

namespace app {

LoudnessProfileStore::~LoudnessProfileStore() {
    if (handle_) nvs_close(handle_);
    heap_caps_free(entries_);
    if (mutex_) vSemaphoreDelete(mutex_);
}

esp_err_t LoudnessProfileStore::begin() {
    if (ready()) return ESP_OK;
    if (!mutex_) mutex_ = xSemaphoreCreateMutexStatic(&mutex_storage_);
    if (!mutex_) return ESP_ERR_NO_MEM;
    if (!entries_) {
        entries_ = static_cast<LoudnessProfile*>(heap_caps_calloc(
            kMaximumProfiles, sizeof(LoudnessProfile),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!entries_) return ESP_ERR_NO_MEM;
    const esp_err_t init = nvs_flash_init();
    if (init != ESP_OK) return init;
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle_);
    if (result != ESP_OK) return result;

    size_t size = 0;
    result = nvs_get_blob(handle_, kStateKey, nullptr, &size);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(kTag, "no learned loudness profiles");
    } else if (result != ESP_OK) {
        return result;
    } else if (size < sizeof(StoredHeader) ||
               size > sizeof(StoredHeader) + kMaximumProfiles * sizeof(StoredProfile)) {
        ESP_LOGW(kTag, "saved loudness profiles have an invalid size; empty set active");
    } else {
        auto* blob = static_cast<uint8_t*>(heap_caps_malloc(
            size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!blob) return ESP_ERR_NO_MEM;
        result = nvs_get_blob(handle_, kStateKey, blob, &size);
        if (result == ESP_OK) {
            const auto* header = reinterpret_cast<const StoredHeader*>(blob);
            const size_t expected = sizeof(StoredHeader) +
                                    header->count * sizeof(StoredProfile);
            if (header->magic == kMagic && header->schema == kSchema &&
                header->count <= kMaximumProfiles && size == expected) {
                const auto* stored = reinterpret_cast<const StoredProfile*>(
                    blob + sizeof(StoredHeader));
                for (size_t index = 0; index < header->count; ++index) {
                    if (!stored[index].identity ||
                        !supportedSource(stored[index].source) ||
                        !validGain(stored[index].gain_tenths_db)) {
                        ESP_LOGW(kTag, "saved loudness profiles are invalid; empty set active");
                        count_ = 0;
                        break;
                    }
                    entries_[count_++] = {
                        static_cast<ui_contract::MediaSource>(stored[index].source),
                        stored[index].identity, stored[index].gain_tenths_db};
                }
            } else {
                ESP_LOGW(kTag, "saved loudness profiles are incompatible; empty set active");
            }
        }
        heap_caps_free(blob);
        if (result != ESP_OK) return result;
    }

    result = nvs_get_u64(handle_, kWebCsvRevisionKey, &web_csv_revision_);
    if (result == ESP_ERR_NVS_NOT_FOUND) web_csv_revision_ = 0;
    else if (result != ESP_OK) return result;
    ESP_LOGI(kTag, "loaded %u learned profile(s), web CSV revision=%016llx",
             static_cast<unsigned>(count_),
             static_cast<unsigned long long>(web_csv_revision_));
    return ESP_OK;
}

size_t LoudnessProfileStore::findUnlocked(ui_contract::MediaSource source,
                                          uint64_t identity) const {
    for (size_t index = 0; index < count_; ++index) {
        if (entries_[index].source == source && entries_[index].identity == identity)
            return index;
    }
    return count_;
}

bool LoudnessProfileStore::lookup(ui_contract::MediaSource source, uint64_t identity,
                                  int16_t& gain_tenths_db) const {
    if (!ready() || !identity) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const size_t index = findUnlocked(source, identity);
    if (index < count_) gain_tenths_db = entries_[index].gain_tenths_db;
    xSemaphoreGive(mutex_);
    return index < count_;
}

bool LoudnessProfileStore::persistUnlocked(const LoudnessProfile* entries, size_t count,
                                           uint64_t web_csv_revision) const {
    if (!handle_ || (!entries && count) || count > kMaximumProfiles) return false;
    const size_t size = sizeof(StoredHeader) + count * sizeof(StoredProfile);
    auto* blob = static_cast<uint8_t*>(heap_caps_calloc(
        1, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!blob) return false;
    auto* header = reinterpret_cast<StoredHeader*>(blob);
    // The blob is raw zeroed storage, so StoredHeader's C++ default member
    // initializers are never run. Write the on-disk signature explicitly.
    header->magic = kMagic;
    header->schema = kSchema;
    header->count = static_cast<uint16_t>(count);
    auto* stored = reinterpret_cast<StoredProfile*>(blob + sizeof(StoredHeader));
    for (size_t index = 0; index < count; ++index) {
        stored[index].source = static_cast<uint8_t>(entries[index].source);
        stored[index].gain_tenths_db = entries[index].gain_tenths_db;
        stored[index].identity = entries[index].identity;
    }
    esp_err_t result = nvs_set_blob(handle_, kStateKey, blob, size);
    if (result == ESP_OK)
        result = nvs_set_u64(handle_, kWebCsvRevisionKey, web_csv_revision);
    if (result == ESP_OK) result = nvs_commit(handle_);
    heap_caps_free(blob);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "loudness profile save failed: %s", esp_err_to_name(result));
        return false;
    }
    return true;
}

bool LoudnessProfileStore::update(ui_contract::MediaSource source, uint64_t identity,
                                  int16_t gain_tenths_db) {
    if (!ready() || !identity || !validGain(gain_tenths_db) ||
        !supportedSource(static_cast<uint8_t>(source))) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const size_t existing = findUnlocked(source, identity);
    const bool had_existing = existing < count_;
    if (had_existing && entries_[existing].gain_tenths_db == gain_tenths_db) {
        xSemaphoreGive(mutex_);
        return true;
    }
    if (!had_existing && count_ >= kMaximumProfiles) {
        xSemaphoreGive(mutex_);
        return false;
    }
    const size_t target = had_existing ? existing : count_++;
    entries_[target] = {source, identity, gain_tenths_db};
    pending_ = true;
    ESP_LOGI(kTag, "learned profile deferred: source=%u identity=%016llx gain=%+.1f dB",
             static_cast<unsigned>(source),
             static_cast<unsigned long long>(identity),
             static_cast<double>(gain_tenths_db) / 10.0);
    xSemaphoreGive(mutex_);
    return true;
}

void LoudnessProfileStore::flushPending() {
    if (!ready()) return;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (pending_ && persistUnlocked(entries_, count_, web_csv_revision_)) {
        pending_ = false;
        ESP_LOGI(kTag, "deferred loudness profiles committed");
    }
    xSemaphoreGive(mutex_);
}

bool LoudnessProfileStore::syncWebPlaylist(uint64_t revision,
                                           const LoudnessProfile* profiles,
                                           size_t count) {
    if (!ready() || !revision || (!profiles && count) || count > kMaximumProfiles)
        return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (revision == web_csv_revision_) {
        xSemaphoreGive(mutex_);
        return true;
    }
    auto* updated = static_cast<LoudnessProfile*>(heap_caps_malloc(
        kMaximumProfiles * sizeof(LoudnessProfile),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!updated) {
        xSemaphoreGive(mutex_);
        return false;
    }
    std::memcpy(updated, entries_, count_ * sizeof(LoudnessProfile));
    size_t updated_count = count_;
    bool valid = true;
    for (size_t index = 0; index < count && valid; ++index) {
        const LoudnessProfile& imported = profiles[index];
        if (imported.source != ui_contract::MediaSource::Web || !imported.identity ||
            !validGain(imported.gain_tenths_db)) {
            valid = false;
            break;
        }
        size_t target = updated_count;
        for (size_t existing = 0; existing < updated_count; ++existing) {
            if (updated[existing].source == imported.source &&
                updated[existing].identity == imported.identity) {
                target = existing;
                break;
            }
        }
        if (target == updated_count) {
            if (updated_count >= kMaximumProfiles) {
                valid = false;
                break;
            }
            ++updated_count;
        }
        updated[target] = imported;
    }
    const bool saved = valid && persistUnlocked(updated, updated_count, revision);
    if (saved) {
        std::memcpy(entries_, updated, updated_count * sizeof(LoudnessProfile));
        count_ = updated_count;
        web_csv_revision_ = revision;
        pending_ = false;
        ESP_LOGI(kTag, "Web loudness profiles synchronized from CSV: %u, revision=%016llx",
                 static_cast<unsigned>(count),
                 static_cast<unsigned long long>(revision));
    }
    heap_caps_free(updated);
    xSemaphoreGive(mutex_);
    return saved;
}

size_t LoudnessProfileStore::count() const {
    if (!ready()) return 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const size_t result = count_;
    xSemaphoreGive(mutex_);
    return result;
}

} // namespace app
