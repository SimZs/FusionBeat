#include "app/playback_state.h"

#include <cstddef>
#include <cstring>

#include "esp_log.h"
#include "nvs_flash.h"

namespace {
constexpr char kTag[] = "fusionbeat_resume";
constexpr char kNamespace[] = "fb_playback";
constexpr char kStateKey[] = "state";
constexpr uint32_t kMagic = 0x46525053; // FRPS
constexpr uint16_t kSchema = 3;

struct __attribute__((packed)) StoredState {
    uint32_t magic = kMagic;
    uint16_t schema = kSchema;
    uint16_t size = sizeof(StoredState);
    uint8_t source = 0;
    uint8_t sd_shuffle = 0;
    uint8_t sd_repeat = 0;
    // This byte was reserved in schema 1. Reusing it keeps every existing
    // station/SD resume record compatible; older firmware records read as
    // stopped because their reserved byte is zero.
    uint8_t playback_active = 0;
    uint16_t web_index = 0;
    uint16_t sd_index = 0;
    uint64_t web_identity = 0;
    uint64_t sd_identity = 0;
    uint32_t sd_position_ms = 0;
    uint16_t dlna_index = 0;
    uint8_t dlna_shuffle = 0;
    uint8_t dlna_repeat = 0;
    uint32_t dlna_position_ms = 0;
};

constexpr size_t kSchema1Size = offsetof(StoredState, dlna_index);
constexpr size_t kSchema2Size = offsetof(StoredState, dlna_position_ms);

bool sameState(const app::PlaybackResumeState& left,
               const app::PlaybackResumeState& right) {
    return left.source == right.source &&
           left.playback_active == right.playback_active &&
           left.web_index == right.web_index &&
           left.web_identity == right.web_identity &&
           left.sd_index == right.sd_index &&
           left.sd_identity == right.sd_identity &&
           left.sd_position_ms == right.sd_position_ms &&
           left.sd_shuffle == right.sd_shuffle &&
           left.sd_repeat == right.sd_repeat &&
           left.dlna_index == right.dlna_index &&
           left.dlna_position_ms == right.dlna_position_ms &&
           left.dlna_shuffle == right.dlna_shuffle &&
           left.dlna_repeat == right.dlna_repeat;
}

bool validSource(uint8_t value) {
    return value < static_cast<uint8_t>(app::ui_contract::MediaSource::Count);
}

bool validRepeat(uint8_t value) {
    return value <= static_cast<uint8_t>(app::ui_contract::RepeatMode::One);
}
} // namespace

namespace app {

uint64_t playbackIdentity(const char* text) {
    if (!text || !*text) return 0;
    uint64_t hash = 14695981039346656037ULL;
    while (*text) {
        hash ^= static_cast<uint8_t>(*text++);
        hash *= 1099511628211ULL;
    }
    return hash;
}

PlaybackStateStore::~PlaybackStateStore() {
    if (handle_) nvs_close(handle_);
}

esp_err_t PlaybackStateStore::begin() {
    if (handle_) return ESP_OK;
    const esp_err_t init = nvs_flash_init();
    if (init != ESP_OK) {
        ESP_LOGE(kTag, "NVS init failed (not erased): %s", esp_err_to_name(init));
        return init;
    }
    esp_err_t result = nvs_open(kNamespace, NVS_READWRITE, &handle_);
    if (result != ESP_OK) return result;

    StoredState stored{};
    size_t size = sizeof(stored);
    result = nvs_get_blob(handle_, kStateKey, &stored, &size);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGI(kTag, "no saved playback state; defaults active");
        return ESP_OK;
    }
    if (result != ESP_OK) return result;
    const bool current_schema = size == sizeof(stored) &&
        stored.schema == kSchema && stored.size == sizeof(stored);
    const bool schema2 = size == kSchema2Size && stored.schema == 2 &&
        stored.size == kSchema2Size;
    const bool schema1 = size == kSchema1Size && stored.schema == 1 &&
        stored.size == kSchema1Size;
    if ((!current_schema && !schema2 && !schema1) || stored.magic != kMagic ||
        !validSource(stored.source) || !validRepeat(stored.sd_repeat)) {
        ESP_LOGW(kTag, "saved playback state is incompatible; defaults active");
        return ESP_OK;
    }
    state_.source = static_cast<ui_contract::MediaSource>(stored.source);
    state_.playback_active = stored.playback_active != 0;
    state_.web_index = stored.web_index;
    state_.web_identity = stored.web_identity;
    state_.sd_index = stored.sd_index;
    state_.sd_identity = stored.sd_identity;
    state_.sd_position_ms = stored.sd_position_ms;
    state_.sd_shuffle = stored.sd_shuffle != 0;
    state_.sd_repeat = static_cast<ui_contract::RepeatMode>(stored.sd_repeat);
    if ((current_schema || schema2) && validRepeat(stored.dlna_repeat)) {
        state_.dlna_index = stored.dlna_index;
        state_.dlna_shuffle = stored.dlna_shuffle != 0;
        state_.dlna_repeat = static_cast<ui_contract::RepeatMode>(
            stored.dlna_repeat);
    }
    if (current_schema) state_.dlna_position_ms = stored.dlna_position_ms;
    ESP_LOGI(kTag,
             "loaded source=%u playing=%u web=%u sd=%u position=%lu ms "
             "dlna=%u dlna_position=%lu ms shuffle=%u repeat=%u",
             static_cast<unsigned>(stored.source),
             static_cast<unsigned>(stored.playback_active != 0),
             static_cast<unsigned>(stored.web_index + 1),
             static_cast<unsigned>(stored.sd_index + 1),
             static_cast<unsigned long>(stored.sd_position_ms),
             static_cast<unsigned>(state_.dlna_index + 1),
             static_cast<unsigned long>(state_.dlna_position_ms),
             static_cast<unsigned>(stored.sd_shuffle),
             static_cast<unsigned>(stored.sd_repeat));
    return ESP_OK;
}

bool PlaybackStateStore::save(PlaybackResumeState state) {
    // The offline session can bookmark SD tracks without replacing the
    // station or DLNA session that should resume when Wi-Fi returns.
    if (preserve_network_resume_) {
        state.source = state_.source;
        state.playback_active = state_.playback_active;
    }
    if (!handle_) return false;
    if (sameState(state_, state)) return true;
    StoredState stored{};
    stored.source = static_cast<uint8_t>(state.source);
    stored.playback_active = state.playback_active ? 1 : 0;
    stored.sd_shuffle = state.sd_shuffle ? 1 : 0;
    stored.sd_repeat = static_cast<uint8_t>(state.sd_repeat);
    stored.web_index = state.web_index;
    stored.sd_index = state.sd_index;
    stored.web_identity = state.web_identity;
    stored.sd_identity = state.sd_identity;
    stored.sd_position_ms = state.sd_position_ms;
    stored.dlna_index = state.dlna_index;
    stored.dlna_position_ms = state.dlna_position_ms;
    stored.dlna_shuffle = state.dlna_shuffle ? 1 : 0;
    stored.dlna_repeat = static_cast<uint8_t>(state.dlna_repeat);
    esp_err_t result = nvs_set_blob(handle_, kStateKey, &stored, sizeof(stored));
    if (result == ESP_OK) result = nvs_commit(handle_);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "playback state save failed: %s", esp_err_to_name(result));
        return false;
    }
    state_ = state;
    ESP_LOGI(kTag,
             "saved source=%u playing=%u web=%u sd=%u position=%lu ms "
             "dlna=%u dlna_position=%lu ms shuffle=%u repeat=%u",
             static_cast<unsigned>(state.source),
             static_cast<unsigned>(state.playback_active),
             static_cast<unsigned>(state.web_index + 1),
             static_cast<unsigned>(state.sd_index + 1),
             static_cast<unsigned long>(state.sd_position_ms),
             static_cast<unsigned>(state.dlna_index + 1),
             static_cast<unsigned long>(state.dlna_position_ms),
             static_cast<unsigned>(state.sd_shuffle),
             static_cast<unsigned>(state.sd_repeat));
    return true;
}

} // namespace app
