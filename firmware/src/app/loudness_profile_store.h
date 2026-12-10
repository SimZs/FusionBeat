#pragma once

#include <cstddef>
#include <cstdint>

#include "app/ui_contract.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

namespace app {

struct LoudnessProfile {
    ui_contract::MediaSource source = ui_contract::MediaSource::Web;
    uint64_t identity = 0;
    int16_t gain_tenths_db = 0;
};

// Persistent, per-media starting gains learned by the loudness analyser. The
// limiter remains active after restoration; this is only the stream's initial
// gain, not a replacement for peak protection or continued measurement.
class LoudnessProfileStore final {
public:
    static constexpr size_t kMaximumProfiles = 256;
    static constexpr int16_t kMinimumGainTenthsDb = -150;
    static constexpr int16_t kMaximumGainTenthsDb = 60;

    LoudnessProfileStore() = default;
    ~LoudnessProfileStore();
    LoudnessProfileStore(const LoudnessProfileStore&) = delete;
    LoudnessProfileStore& operator=(const LoudnessProfileStore&) = delete;

    esp_err_t begin();
    bool lookup(ui_contract::MediaSource source, uint64_t identity,
                int16_t& gain_tenths_db) const;
    bool update(ui_contract::MediaSource source, uint64_t identity,
                int16_t gain_tenths_db);
    // Imports explicit Web profiles from a newly changed V3 CSV. Blank CSV
    // values are deliberately absent from this list and do not erase a value
    // learned at runtime.
    bool syncWebPlaylist(uint64_t revision, const LoudnessProfile* profiles,
                         size_t count);
    void flushPending();
    size_t count() const;
    bool ready() const { return handle_ != 0 && entries_ != nullptr; }

private:
    bool persistUnlocked(const LoudnessProfile* entries, size_t count,
                         uint64_t web_csv_revision) const;
    size_t findUnlocked(ui_contract::MediaSource source, uint64_t identity) const;

    nvs_handle_t handle_ = 0;
    mutable StaticSemaphore_t mutex_storage_{};
    mutable SemaphoreHandle_t mutex_ = nullptr;
    LoudnessProfile* entries_ = nullptr; // Fixed-capacity PSRAM allocation.
    bool pending_ = false;
    size_t count_ = 0;
    uint64_t web_csv_revision_ = 0;
};

} // namespace app
