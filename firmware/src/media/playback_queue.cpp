#include "media/playback_queue.h"

#include <limits>

#include "esp_heap_caps.h"
#include "esp_random.h"

namespace media {

PlaybackQueue::~PlaybackQueue() { releaseOrder(); }

void PlaybackQueue::releaseOrder() {
    heap_caps_free(order_);
    order_ = nullptr;
    cursor_ = 0;
}

bool PlaybackQueue::rebuildShuffle(size_t first) {
    releaseOrder();
    if (!count_) return true;
    if (count_ > std::numeric_limits<uint16_t>::max() || first >= count_) return false;
    order_ = static_cast<uint16_t*>(heap_caps_malloc(
        count_ * sizeof(uint16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!order_) return false;

    order_[0] = static_cast<uint16_t>(first);
    size_t output = 1;
    for (size_t item = 0; item < count_; ++item) {
        if (item != first) order_[output++] = static_cast<uint16_t>(item);
    }
    // Keep the current item first and shuffle the unplayed tail in place.
    for (size_t i = count_ - 1; i > 1; --i) {
        const size_t j = 1 + esp_random() % i;
        const uint16_t temporary = order_[i];
        order_[i] = order_[j];
        order_[j] = temporary;
    }
    cursor_ = 0;
    current_ = first;
    return true;
}

bool PlaybackQueue::configure(size_t count, size_t current) {
    if (count > std::numeric_limits<uint16_t>::max()) return false;
    count_ = count;
    current_ = count_ ? (current < count_ ? current : 0) : 0;
    releaseOrder();
    return !shuffle_ || rebuildShuffle(current_);
}

bool PlaybackQueue::setShuffle(bool enabled) {
    if (enabled == shuffle_) return true;
    if (!enabled) {
        shuffle_ = false;
        releaseOrder();
        return true;
    }
    shuffle_ = true;
    if (rebuildShuffle(current_)) return true;
    shuffle_ = false;
    return false;
}

bool PlaybackQueue::select(size_t index) {
    if (index >= count_) return false;
    current_ = index;
    return !shuffle_ || rebuildShuffle(index);
}

bool PlaybackQueue::next(app::ui_contract::RepeatMode repeat, bool automatic,
                         size_t& index) {
    if (!count_) return false;
    if (automatic && repeat == app::ui_contract::RepeatMode::One) {
        index = current_;
        return true;
    }
    if (!shuffle_) {
        if (current_ + 1 < count_) ++current_;
        else if (repeat == app::ui_contract::RepeatMode::All) current_ = 0;
        else return false;
        index = current_;
        return true;
    }
    if (!order_ && !rebuildShuffle(current_)) return false;
    if (cursor_ + 1 < count_) {
        current_ = order_[++cursor_];
    } else {
        if (repeat != app::ui_contract::RepeatMode::All) return false;
        if (!rebuildShuffle(current_)) return false;
        if (count_ > 1) current_ = order_[++cursor_];
    }
    index = current_;
    return true;
}

bool PlaybackQueue::previous(app::ui_contract::RepeatMode repeat, size_t& index) {
    if (!count_) return false;
    if (!shuffle_) {
        if (current_ > 0) --current_;
        else if (repeat == app::ui_contract::RepeatMode::All) current_ = count_ - 1;
        else return false;
        index = current_;
        return true;
    }
    if (!order_ && !rebuildShuffle(current_)) return false;
    if (cursor_ > 0) --cursor_;
    else if (repeat == app::ui_contract::RepeatMode::All) cursor_ = count_ - 1;
    else return false;
    current_ = order_[cursor_];
    index = current_;
    return true;
}

} // namespace media
