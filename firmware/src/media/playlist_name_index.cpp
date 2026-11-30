#include "media/playlist_name_index.h"

#include <cstdio>
#include <cstring>
#include <limits>

#include "esp_heap_caps.h"

namespace {
constexpr size_t kInitialOffsetCapacity = 256;
constexpr size_t kInitialTextCapacity = 4096;

template <typename T>
bool growPsram(T*& pointer, size_t& capacity, size_t required,
               size_t initial_capacity) {
    if (required <= capacity) return true;
    size_t next = capacity ? capacity : initial_capacity;
    while (next < required) {
        if (next > std::numeric_limits<size_t>::max() / 2) return false;
        next *= 2;
    }
    auto* resized = static_cast<T*>(heap_caps_realloc(
        pointer, next * sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!resized) return false;
    pointer = resized;
    capacity = next;
    return true;
}
} // namespace

namespace media {

PlaylistNameIndex::PlaylistNameIndex() {
    mutex_ = xSemaphoreCreateMutex();
}

PlaylistNameIndex::~PlaylistNameIndex() {
    clear();
    if (mutex_) vSemaphoreDelete(mutex_);
}

bool PlaylistNameIndex::beginBuild(Builder& builder) const {
    discard(builder);
    return mutex_ != nullptr;
}

bool PlaylistNameIndex::append(Builder& builder, const char* name) const {
    if (!name || !name[0] || !mutex_) return false;
    const size_t length = std::strlen(name) + 1;
    if (builder.text_size > UINT32_MAX ||
        length > UINT32_MAX - builder.text_size) return false;
    if (!growPsram(builder.offsets, builder.offset_capacity, builder.count + 1,
                   kInitialOffsetCapacity) ||
        !growPsram(builder.text, builder.text_capacity,
                   builder.text_size + length, kInitialTextCapacity)) {
        return false;
    }
    builder.offsets[builder.count++] =
        static_cast<uint32_t>(builder.text_size);
    std::memcpy(builder.text + builder.text_size, name, length);
    builder.text_size += length;
    return true;
}

bool PlaylistNameIndex::commit(Builder& builder) {
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    uint32_t* old_offsets = offsets_;
    char* old_text = text_;
    offsets_ = builder.offsets;
    text_ = builder.text;
    count_ = builder.count;
    builder = {};
    xSemaphoreGive(mutex_);
    heap_caps_free(old_offsets);
    heap_caps_free(old_text);
    return true;
}

void PlaylistNameIndex::discard(Builder& builder) const {
    heap_caps_free(builder.offsets);
    heap_caps_free(builder.text);
    builder = {};
}

void PlaylistNameIndex::clear() {
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return;
    uint32_t* old_offsets = offsets_;
    char* old_text = text_;
    offsets_ = nullptr;
    text_ = nullptr;
    count_ = 0;
    xSemaphoreGive(mutex_);
    heap_caps_free(old_offsets);
    heap_caps_free(old_text);
}

size_t PlaylistNameIndex::count() const {
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return 0;
    const size_t result = count_;
    xSemaphoreGive(mutex_);
    return result;
}

bool PlaylistNameIndex::copyName(size_t index, char* output,
                                 size_t capacity) const {
    if (!output || capacity == 0) return false;
    output[0] = '\0';
    if (!mutex_ || xSemaphoreTake(mutex_, portMAX_DELAY) != pdTRUE) return false;
    bool success = false;
    if (index < count_ && offsets_ && text_) {
        std::snprintf(output, capacity, "%s", text_ + offsets_[index]);
        success = true;
    }
    xSemaphoreGive(mutex_);
    return success;
}

} // namespace media
