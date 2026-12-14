#include "net/captive_dns.h"

#include <cerrno>
#include <cstring>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/idf_additions.h"
#include "lwip/sockets.h"

namespace {
constexpr char kTag[] = "captive_dns";
constexpr uint16_t kDnsPort = 53;
constexpr size_t kPacketSize = 512; // Classic UDP DNS limit; larger queries are ignored.
constexpr size_t kHeaderSize = 12;
constexpr size_t kAnswerSize = 16;  // Name pointer, type, class, TTL, length, IPv4.
constexpr uint32_t kStackBytes = 4096;
constexpr UBaseType_t kPriority = 2;
constexpr int kReceiveTimeoutMs = 250;
constexpr TickType_t kStopWait = pdMS_TO_TICKS(2000);

uint16_t read16(const uint8_t* data) {
    return static_cast<uint16_t>((data[0] << 8) | data[1]);
}

void write16(uint8_t* data, uint16_t value) {
    data[0] = static_cast<uint8_t>(value >> 8);
    data[1] = static_cast<uint8_t>(value & 0xff);
}

// Turns a standard single-question query into an answer in place. Returns
// the response length, or 0 when the packet must be ignored.
size_t buildResponse(uint8_t* packet, size_t length, uint32_t address) {
    if (length < kHeaderSize) return 0;
    const uint16_t flags = read16(packet + 2);
    if ((flags & 0x8000) != 0 || ((flags >> 11) & 0x0f) != 0) return 0; // Responses / non-QUERY.
    if (read16(packet + 4) != 1) return 0;                               // Exactly one question.
    size_t offset = kHeaderSize;
    while (true) {
        if (offset >= length) return 0;
        const uint8_t label = packet[offset];
        if (label == 0) {
            ++offset;
            break;
        }
        if ((label & 0xc0) != 0) return 0; // No compression inside a query name.
        offset += 1 + label;
    }
    if (offset - kHeaderSize > 255 || offset + 4 > length) return 0;
    const uint16_t type = read16(packet + offset);
    const uint16_t klass = read16(packet + offset + 2);
    offset += 4; // End of the question; EDNS and other records are dropped.
    const bool answer = (type == 1 || type == 255) && (klass & 0x7fff) == 1;
    if (answer && offset + kAnswerSize > kPacketSize) return 0;
    // QR=1, AA=1, keep RD, NOERROR. AAAA and other types get an empty answer.
    write16(packet + 2, static_cast<uint16_t>(0x8400 | (flags & 0x0100)));
    write16(packet + 6, answer ? 1 : 0);
    write16(packet + 8, 0);
    write16(packet + 10, 0);
    if (!answer) return offset;
    uint8_t* record = packet + offset;
    write16(record, 0xc00c);    // Pointer to the question name.
    write16(record + 2, 1);     // A
    write16(record + 4, 1);     // IN
    write16(record + 6, 0);     // TTL high word
    write16(record + 8, 0);     // Do not cache portal addresses after setup.
    write16(record + 10, 4);
    std::memcpy(record + 12, &address, 4); // Already in network byte order.
    return offset + kAnswerSize;
}
} // namespace

namespace net {

bool CaptiveDns::start(uint32_t ap_address) {
    if (task_) return true;
    if (ap_address == 0) return false;
    if (!finished_) finished_ = xSemaphoreCreateBinary();
    if (!finished_) return false;
    xSemaphoreTake(finished_, 0);
    address_ = ap_address;
    stop_requested_.store(false, std::memory_order_release);
    // Stack in PSRAM: internal RAM is reserved for Wi-Fi/TLS.
    if (xTaskCreatePinnedToCoreWithCaps(taskEntry, "captive_dns", kStackBytes, this,
                                        kPriority, &task_, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        task_ = nullptr;
        ESP_LOGW(kTag, "captive DNS task could not start; setup page stays at http://192.168.4.1/");
        return false;
    }
    return true;
}

void CaptiveDns::stop() {
    if (!task_) return;
    stop_requested_.store(true, std::memory_order_release);
    if (xSemaphoreTake(finished_, kStopWait) != pdTRUE) {
        // Should not happen (the socket has a receive timeout). Keep the
        // handle so a second instance can never be created; the task still
        // exits on its own once its socket call returns.
        ESP_LOGW(kTag, "captive DNS task did not stop in time");
        return;
    }
    vTaskDeleteWithCaps(task_);
    task_ = nullptr;
    ESP_LOGI(kTag, "captive DNS stopped");
}

void CaptiveDns::taskEntry(void* arg) {
    static_cast<CaptiveDns*>(arg)->run();
    // stop() deletes this task and frees its PSRAM stack.
    vTaskSuspend(nullptr);
}

void CaptiveDns::run() {
    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGW(kTag, "socket failed: errno %d", errno);
        xSemaphoreGive(finished_);
        return;
    }
    timeval timeout{};
    timeout.tv_sec = 0;
    timeout.tv_usec = kReceiveTimeoutMs * 1000;
    if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) != 0) {
        ESP_LOGW(kTag, "socket timeout configuration failed: errno %d", errno);
        close(sock);
        xSemaphoreGive(finished_);
        return;
    }
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(kDnsPort);
    local.sin_addr.s_addr = address_; // AP address only, never INADDR_ANY.
    if (bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) != 0) {
        ESP_LOGW(kTag, "bind to AP port 53 failed: errno %d", errno);
        close(sock);
        xSemaphoreGive(finished_);
        return;
    }
    ESP_LOGI(kTag, "captive DNS listening on AP port 53");
    uint8_t packet[kPacketSize];
    while (!stop_requested_.load(std::memory_order_acquire)) {
        sockaddr_in peer{};
        socklen_t peer_length = sizeof(peer);
        const int received = recvfrom(sock, packet, sizeof(packet), 0,
                                      reinterpret_cast<sockaddr*>(&peer), &peer_length);
        if (received <= 0) {
            // EAGAIN is the normal receive timeout; back off on anything else.
            if (received < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
                vTaskDelay(pdMS_TO_TICKS(kReceiveTimeoutMs));
            continue; // Re-check the stop flag.
        }
        const size_t reply = buildResponse(packet, static_cast<size_t>(received), address_);
        if (reply == 0) continue;
        sendto(sock, packet, reply, 0, reinterpret_cast<sockaddr*>(&peer), peer_length);
    }
    close(sock);
    xSemaphoreGive(finished_);
}

} // namespace net
