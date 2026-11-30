#include "media/favorite_index.h"

#include <algorithm>
#include <cstring>

namespace media {

FavoriteIndex::FavoriteIndex() { mutex_ = xSemaphoreCreateMutex(); }

FavoriteIndex::~FavoriteIndex() {
    if (mutex_) vSemaphoreDelete(mutex_);
}

bool FavoriteIndex::replace(const FavoriteReference* entries, size_t count) {
    if (!mutex_ || count > kCapacity || (count && !entries) ||
        xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    if (count) std::memcpy(entries_, entries, count * sizeof(entries_[0]));
    count_ = count;
    xSemaphoreGive(mutex_);
    return true;
}

bool FavoriteIndex::set(app::ui_contract::MediaSource source,
                        uint16_t playlist_index, bool favorite) {
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    size_t existing = count_;
    for (size_t index = 0; index < count_; ++index) {
        if (entries_[index].source == source &&
            entries_[index].playlist_index == playlist_index) {
            existing = index;
            break;
        }
    }
    if (favorite && existing == count_) {
        if (count_ >= kCapacity) {
            xSemaphoreGive(mutex_);
            return false;
        }
        size_t insertion = count_;
        for (size_t index = 0; index < count_; ++index) {
            if (static_cast<uint8_t>(entries_[index].source) >
                    static_cast<uint8_t>(source) ||
                (entries_[index].source == source &&
                 entries_[index].playlist_index > playlist_index)) {
                insertion = index;
                break;
            }
        }
        for (size_t index = count_; index > insertion; --index) {
            entries_[index] = entries_[index - 1];
        }
        entries_[insertion] = {source, playlist_index};
        ++count_;
    } else if (!favorite && existing < count_) {
        for (size_t index = existing + 1; index < count_; ++index) {
            entries_[index - 1] = entries_[index];
        }
        --count_;
    }
    xSemaphoreGive(mutex_);
    return true;
}

size_t FavoriteIndex::count(app::ui_contract::MediaSource source) const {
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return 0;
    size_t result = 0;
    for (size_t index = 0; index < count_; ++index) {
        if (entries_[index].source == source) ++result;
    }
    xSemaphoreGive(mutex_);
    return result;
}

bool FavoriteIndex::reference(app::ui_contract::MediaSource source,
                              size_t ordinal_value,
                              FavoriteReference& output) const {
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    size_t ordinal = 0;
    bool found = false;
    for (size_t index = 0; index < count_; ++index) {
        if (entries_[index].source != source) continue;
        if (ordinal++ == ordinal_value) {
            output = entries_[index];
            found = true;
            break;
        }
    }
    xSemaphoreGive(mutex_);
    return found;
}

bool FavoriteIndex::contains(app::ui_contract::MediaSource source,
                             uint16_t playlist_index) const {
    size_t ignored = 0;
    return ordinal(source, playlist_index, ignored);
}

bool FavoriteIndex::ordinal(app::ui_contract::MediaSource source,
                            uint16_t playlist_index, size_t& output) const {
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    size_t source_ordinal = 0;
    bool found = false;
    for (size_t index = 0; index < count_; ++index) {
        if (entries_[index].source != source) continue;
        if (entries_[index].playlist_index == playlist_index) {
            output = source_ordinal;
            found = true;
            break;
        }
        ++source_ordinal;
    }
    xSemaphoreGive(mutex_);
    return found;
}

} // namespace media
