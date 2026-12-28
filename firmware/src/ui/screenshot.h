#pragma once

#include <atomic>
#include <cstdlib>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "hal/hardware_config.h"

namespace ui::shot {
// Only the UI task touches LVGL. HTTP owns the buffer exclusively while sending.
// Short pulls let the normal server process other requests between slices.
enum class State { Idle, Requested, Drawing, Ready, Sending, Rejected };
inline std::atomic<State> state{State::Idle};
inline constexpr size_t bytes = board::kWidth * board::kHeight * 2;
inline uint8_t* frame = nullptr;
inline char owner[33]{};
inline int64_t requested_us = 0;
inline std::atomic<uint32_t> published_ms{0};
inline size_t offset = 0;
inline uint8_t flags = 0;
inline bool drawing = false;
inline int rows = 0;
inline bool failed = false;

inline void release() {
    heap_caps_free(frame);
    frame = nullptr;
    state.store(State::Idle);
}

inline void copy(int x, int y, int width, int height, const uint8_t* pixels) {
    // A full screen invalidation must produce contiguous, full-width strips.
    if (failed || x || width != board::kWidth || y != rows || height <= 0 ||
        height > board::kHeight - rows) {
        failed = true;
        return;
    }
    std::memcpy(frame + rows * width * 2, pixels, width * height * 2);
    rows += height;
}

template<class Refresh>
inline void service(bool blocked, bool low_audio, uint8_t format, Refresh refresh) {
    State s = state.load();
    if (s == State::Idle || s == State::Sending || s == State::Drawing) return;
    const auto now = esp_timer_get_time();
    if (s == State::Ready || s == State::Rejected) {
        if (uint32_t(now / 1000) - published_ms.load() > 8000 &&
            state.compare_exchange_strong(s, State::Drawing)) release();
        return;
    }
    if (low_audio && !blocked && now - requested_us < 1500000) return;
    if (!state.compare_exchange_strong(s, State::Drawing)) return;
    constexpr uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (!blocked && !low_audio && now - requested_us < 2500000 &&
        heap_caps_get_free_size(caps) >= bytes + 512 * 1024 &&
        heap_caps_get_largest_free_block(caps) >= bytes)
        frame = static_cast<uint8_t*>(heap_caps_malloc(bytes, caps));
    rows = 0;
    failed = !frame;
    if (frame) {
        flags = format;
        drawing = true;
        refresh();
        drawing = false;
    }
    const bool ok = !failed && rows == board::kHeight;
    ESP_LOGI("screenshot", "ok=%d rows=%d capture_us=%lld psram_free=%u dma_free=%u",
             ok, rows, (long long)(esp_timer_get_time() - now),
             unsigned(heap_caps_get_free_size(caps)), unsigned(heap_caps_get_free_size(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)));
    published_ms.store(uint32_t(esp_timer_get_time() / 1000));
    state.store(ok ? State::Ready : State::Rejected);
}

inline esp_err_t serve(httpd_req_t* req) {
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    auto reply = [req](const char* status) {
        httpd_resp_set_status(req, status);
        return httpd_resp_send(req, nullptr, 0);
    };
    // A custom request header disallows simple cross-origin requests.
    char token[33]{}, pos[12]{};
    if (req->content_len || httpd_req_get_hdr_value_str(req,"X-FB-Shot",token,sizeof token) != ESP_OK ||
        std::strlen(token) != 32 || std::strspn(token,"0123456789abcdef") != 32 ||
        httpd_req_get_hdr_value_str(req,"X-FB-Offset",pos,sizeof pos) != ESP_OK ||
        !pos[0] || std::strspn(pos,"0123456789") != std::strlen(pos))
        return reply("400 Bad Request");
    const auto wanted = strtoul(pos,nullptr,10);
    // Handlers are serialized by the one HTTP server. Only this handler writes owner.
    State s = state.load();
    if (s == State::Idle) {
        if (wanted || !std::strcmp(token,owner)) return reply("410 Gone");
        const auto now = esp_timer_get_time();
        if (requested_us && now - requested_us < 3000000) return reply("429 Too Many Requests");
        std::memcpy(owner,token,sizeof owner);
        requested_us = now;
        offset = 0;
        state.store(State::Requested);
        return reply("202 Accepted");
    }
    if (std::strcmp(owner,token) || offset != wanted) return reply("409 Conflict");
    if (s == State::Requested || s == State::Drawing) return reply("202 Accepted");
    if (s == State::Sending || !state.compare_exchange_strong(s,State::Sending))
        return reply("409 Conflict");
    if (s == State::Rejected) {
        release();
        return reply("503 Service Unavailable");
    }
    char info[32];
    snprintf(info,sizeof info,"%d,%d,%u",board::kWidth,board::kHeight,unsigned(flags));
    httpd_resp_set_hdr(req,"X-FB-Frame",info);
    httpd_resp_set_type(req,"application/octet-stream");
    const size_t count = std::min<size_t>(24576,bytes-offset);
    const auto result = httpd_resp_send(req,reinterpret_cast<const char*>(frame+offset),count);
    offset += count;
    if (result != ESP_OK || offset == bytes) release();
    else state.store(State::Ready);
    return result;
}
} // namespace ui::shot
