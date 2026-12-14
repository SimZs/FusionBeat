#pragma once

#include <atomic>
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace net {

// Minimal DNS responder for the open provisioning AP only. It binds to the
// AP address (192.168.4.1:53), never to INADDR_ANY, so station-side DNS and
// every other socket are untouched. Every A query is answered with the AP
// address so phones detect a captive network and open the setup page.
// SavedWifi starts it together with the AP and stops it with the AP; the AP
// itself only exists inside the boot gate, before any audio service starts.
class CaptiveDns final {
public:
    bool start(uint32_t ap_address); // lwIP byte order (esp_ip4_addr_t::addr).
    void stop();
    bool running() const { return task_ != nullptr; }

private:
    static void taskEntry(void* arg);
    void run();

    std::atomic<bool> stop_requested_{false};
    TaskHandle_t task_ = nullptr;
    SemaphoreHandle_t finished_ = nullptr;
    uint32_t address_ = 0;
};

} // namespace net
