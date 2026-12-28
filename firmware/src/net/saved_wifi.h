#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "app/localization.h"
#include "net/captive_dns.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"

namespace net {

struct WifiNetwork {
    char ssid[33]{};
    int8_t rssi = 0;
    bool secure = false;
    bool saved = false;
};

struct WifiSavedNetwork {
    char ssid[33]{};
    bool own = false; // false: inherited from Edge's read-only wifi.csv.
};

enum class WifiImportResult : uint8_t { Ok, Invalid, Busy, Full, StorageError };
enum class WifiForgetResult : uint8_t { Ok, NotFound, Busy, StorageError };

struct WifiSnapshot {
    bool connected = false;
    bool ap_active = false;
    bool connecting = false;
    bool boot_complete = false;
    uint32_t revision = 0;
    uint8_t count = 0;
    uint8_t saved_count = 0;
    char ap_ssid[33]{};
    char ap_password[17]{}; // Empty for the temporary open provisioning AP.
    app::TextId message_id = app::TextId::WifiStarting;
    char message_detail[40]{};
    WifiNetwork networks[12]{};
    WifiSavedNetwork saved[8]{};
};

// Reads Edge's wifi.csv but saves new credentials separately.
class SavedWifi final {
public:
    esp_err_t begin();
    bool connect(const std::atomic<bool>& wanted);
    bool connected() const;
    bool submit(const char* ssid, const char* password);
    bool submitSaved(const char* ssid);
    void requestReducedMode(); // AP list action, on the UI task.
    bool reducedMode() const { return reduced_mode_.load(); }
    void completeBoot();
    // Normalized UTF-8 TSV from the browser. The buffer is modified in place.
    WifiImportResult importNetworks(char* rows, size_t& added);
    WifiForgetResult forget(const char* ssid);
    void cancelPending();
    void disconnectForPending(); // Main app task, after playback has stopped.
    WifiSnapshot snapshot() const;
    void scanIfDue(bool force = false); // App/radio task only; never an HTTP handler.
    // Diagnostics only: these never change connection behaviour.
    int8_t stationRssi() const; // 0 while not associated.
    uint32_t disconnectCount() const {
        return disconnect_count_.load(std::memory_order_relaxed);
    }
    uint32_t beaconTimeoutCount() const {
        return beacon_timeout_count_.load(std::memory_order_relaxed);
    }
    uint8_t lastDisconnectReason() const {
        return last_disconnect_reason_.load(std::memory_order_relaxed);
    }

private:
    struct Credential {
        char ssid[33]{};
        char password[65]{};
        bool own = false;
    };

    static void eventHandler(void* arg, esp_event_base_t base, int32_t id, void* data);
    void loadCredentials(const char* path, bool own);
    // Scan results belong to a single connection pass, never to saved credentials.
    struct AccessPoint {
        uint8_t bssid[6]{};
        uint8_t channel = 0;
        int8_t rssi = -127;
    };
    struct AccessPoints {
        AccessPoint best{}, second{};
        void consider(const AccessPoint& ap);
    };
    bool tryCredential(const Credential& credential, const std::atomic<bool>& wanted,
                       bool fallback = false, const AccessPoints* targets = nullptr);
    bool tryAccessPoint(const Credential& credential, const std::atomic<bool>& wanted,
                        bool fallback, const AccessPoint* target, int64_t deadline, bool& weak);
    bool saveCredential(const Credential& credential);
    bool persistCredentials(const Credential* credentials, size_t count,
                            const char (*forgotten)[33], size_t forgotten_count);
    esp_err_t startAp();
    void stopAp();
    void startCaptiveDns(); // Provisioning AP only; see CaptiveDns.
    bool takePending(Credential& credential);
    void publishScan(uint16_t count);
    size_t rankedCredentialOrder(size_t* order, size_t capacity, size_t& visible_count, AccessPoints* targets);
    void setMessage(app::TextId message, bool connecting, const char* detail = nullptr);

    EventGroupHandle_t events_ = nullptr;
    esp_netif_t* ap_netif_ = nullptr;
    CaptiveDns captive_dns_{};
    SemaphoreHandle_t mutex_ = nullptr;
    Credential credentials_[8]{};
    char forgotten_[32][33]{};
    Credential pending_{};
    WifiSnapshot snapshot_{};
    size_t count_ = 0;
    size_t forgotten_count_ = 0;
    bool attempt_active_ = false; // Protected by mutex_; prevents forgetting a connection in progress.
    std::atomic<int64_t> next_scan_us_{0};
    int64_t last_saved_attempt_us_ = 0;
    bool pending_valid_ = false;
    std::atomic<bool> scanning_{false};
    std::atomic<bool> reduced_mode_{false};
    std::atomic<bool> ready_{false};
    std::atomic<uint32_t> disconnect_count_{0};
    std::atomic<uint32_t> beacon_timeout_count_{0};
    std::atomic<uint8_t> last_disconnect_reason_{0};
};

} // namespace net
