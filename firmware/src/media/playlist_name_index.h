#pragma once

#include <cstddef>
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace media {

// Immutable, compact playlist-name snapshot stored in PSRAM.  A replacement
// is built off to the side and swapped under a short mutex, so the LVGL task
// can copy visible names without ever touching LittleFS or the SD card.
class PlaylistNameIndex final {
public:
    struct Builder {
        uint32_t* offsets = nullptr;
        char* text = nullptr;
        size_t count = 0;
        size_t offset_capacity = 0;
        size_t text_size = 0;
        size_t text_capacity = 0;
    };

    PlaylistNameIndex();
    ~PlaylistNameIndex();
    PlaylistNameIndex(const PlaylistNameIndex&) = delete;
    PlaylistNameIndex& operator=(const PlaylistNameIndex&) = delete;

    bool beginBuild(Builder& builder) const;
    bool append(Builder& builder, const char* name) const;
    bool commit(Builder& builder);
    void discard(Builder& builder) const;
    void clear();

    size_t count() const;
    bool copyName(size_t index, char* output, size_t capacity) const;

private:
    mutable SemaphoreHandle_t mutex_ = nullptr;
    uint32_t* offsets_ = nullptr;
    char* text_ = nullptr;
    size_t count_ = 0;
};

} // namespace media
