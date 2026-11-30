#pragma once

#include <cstdint>

#include "app/ui_contract.h"
#include "esp_err.h"
#include "nvs.h"

namespace app {

// Small, versioned resume record.  It deliberately contains only controller
// state; playlists and media stay in their existing stores.
struct PlaybackResumeState {
    ui_contract::MediaSource source = ui_contract::MediaSource::Web;
    bool playback_active = false;
    uint16_t web_index = 0;
    uint64_t web_identity = 0;
    uint16_t sd_index = 0;
    uint64_t sd_identity = 0;
    uint32_t sd_position_ms = 0;
    bool sd_shuffle = false;
    ui_contract::RepeatMode sd_repeat = ui_contract::RepeatMode::Off;
    uint16_t dlna_index = 0;
    uint32_t dlna_position_ms = 0;
    bool dlna_shuffle = false;
    ui_contract::RepeatMode dlna_repeat = ui_contract::RepeatMode::Off;
};

class PlaybackStateStore final {
public:
    PlaybackStateStore() = default;
    ~PlaybackStateStore();
    PlaybackStateStore(const PlaybackStateStore&) = delete;
    PlaybackStateStore& operator=(const PlaybackStateStore&) = delete;

    esp_err_t begin();
    const PlaybackResumeState& state() const { return state_; }
    bool save(PlaybackResumeState state);
    void preserveNetworkResume() { preserve_network_resume_ = ui_contract::requiresNetwork(state_.source); }
    bool ready() const { return handle_ != 0; }

private:
    bool preserve_network_resume_ = false;
    nvs_handle_t handle_ = 0;
    PlaybackResumeState state_{};
};

// Stable identity used to survive harmless playlist/card reordering without
// storing long URLs or paths in the NVS record.
uint64_t playbackIdentity(const char* text);

} // namespace app
