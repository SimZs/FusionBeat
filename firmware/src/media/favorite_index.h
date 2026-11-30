#pragma once

#include <cstddef>
#include <cstdint>

#include "app/ui_contract.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace media {

struct FavoriteReference {
    app::ui_contract::MediaSource source = app::ui_contract::MediaSource::Web;
    uint16_t playlist_index = 0;
};

// Resolved, UI-facing favorite references. Replacing the snapshot is a short
// mutex-protected copy; rendering never reads NVS, URLs or SD paths.
class FavoriteIndex final {
public:
    static constexpr size_t kCapacity = 96;

    FavoriteIndex();
    ~FavoriteIndex();
    FavoriteIndex(const FavoriteIndex&) = delete;
    FavoriteIndex& operator=(const FavoriteIndex&) = delete;

    bool replace(const FavoriteReference* entries, size_t count);
    bool set(app::ui_contract::MediaSource source, uint16_t playlist_index,
             bool favorite);
    size_t count(app::ui_contract::MediaSource source) const;
    bool reference(app::ui_contract::MediaSource source, size_t ordinal,
                   FavoriteReference& output) const;
    bool contains(app::ui_contract::MediaSource source,
                  uint16_t playlist_index) const;
    bool ordinal(app::ui_contract::MediaSource source, uint16_t playlist_index,
                 size_t& output) const;

private:
    mutable SemaphoreHandle_t mutex_ = nullptr;
    FavoriteReference entries_[kCapacity]{};
    size_t count_ = 0;
};

} // namespace media
