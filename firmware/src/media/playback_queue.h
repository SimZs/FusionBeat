#pragma once

#include <cstddef>
#include <cstdint>

#include "app/ui_contract.h"

namespace media {

// Allocation-bounded queue navigator shared by local and future DLNA sources.
// Its optional shuffle order lives in PSRAM and requires at most 128 KiB for
// the SD catalog's UINT16_MAX tracks.
class PlaybackQueue final {
public:
    PlaybackQueue() = default;
    ~PlaybackQueue();
    PlaybackQueue(const PlaybackQueue&) = delete;
    PlaybackQueue& operator=(const PlaybackQueue&) = delete;

    bool configure(size_t count, size_t current = 0);
    bool setShuffle(bool enabled);
    bool select(size_t index);
    bool next(app::ui_contract::RepeatMode repeat, bool automatic, size_t& index);
    bool previous(app::ui_contract::RepeatMode repeat, size_t& index);

    bool shuffle() const { return shuffle_; }
    size_t count() const { return count_; }
    size_t current() const { return current_; }

private:
    bool rebuildShuffle(size_t first);
    void releaseOrder();

    uint16_t* order_ = nullptr;
    size_t count_ = 0;
    size_t current_ = 0;
    size_t cursor_ = 0;
    bool shuffle_ = false;
};

} // namespace media
