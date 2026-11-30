#include "esp_heap_caps.h"
#include "lvgl.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace {

constexpr uint32_t kLvglHeapCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

} // namespace

extern "C" {

void lv_mem_init(void) {
    // ESP-IDF registers the external RAM heap before app_main starts.
}

void lv_mem_deinit(void) {
    // Allocations are individually owned by LVGL and released with lv_free().
}

lv_mem_pool_t lv_mem_add_pool(void*, size_t) {
    return nullptr;
}

void lv_mem_remove_pool(lv_mem_pool_t) {
}

void* lv_malloc_core(size_t size) {
    return size == 0 ? nullptr : heap_caps_malloc(size, kLvglHeapCaps);
}

void* lv_realloc_core(void* pointer, size_t new_size) {
    return heap_caps_realloc(pointer, new_size, kLvglHeapCaps);
}

void lv_free_core(void* pointer) {
    heap_caps_free(pointer);
}

void lv_mem_monitor_core(lv_mem_monitor_t* monitor) {
    if (!monitor) return;

    multi_heap_info_t info{};
    heap_caps_get_info(&info, kLvglHeapCaps);
    std::memset(monitor, 0, sizeof(*monitor));
    monitor->total_size = info.total_allocated_bytes + info.total_free_bytes;
    monitor->free_cnt = info.free_blocks;
    monitor->free_size = info.total_free_bytes;
    monitor->free_biggest_size = info.largest_free_block;
    monitor->used_cnt = info.allocated_blocks;
    monitor->max_used = monitor->total_size > info.minimum_free_bytes
        ? monitor->total_size - info.minimum_free_bytes : 0;
    if (monitor->total_size != 0) {
        monitor->used_pct = static_cast<uint8_t>(
            std::min<size_t>(100, 100 * info.total_allocated_bytes / monitor->total_size));
    }
    if (monitor->free_size != 0) {
        monitor->frag_pct = static_cast<uint8_t>(100 -
            std::min<size_t>(100, 100 * monitor->free_biggest_size / monitor->free_size));
    }
}

lv_result_t lv_mem_test_core(void) {
    return heap_caps_check_integrity(kLvglHeapCaps, true)
        ? LV_RESULT_OK : LV_RESULT_INVALID;
}

} // extern "C"
