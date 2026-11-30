#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "app/localization.h"
#include "esp_err.h"
#include "esp_event.h"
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
    WifiForgetResult forget(const char* ssid);
    void cancelPending();
    void disconnectForPending(); // Main app task, after playback has stopped.
    WifiSnapshot snapshot() const;
    void scanIfDue(bool force = false); // App/radio task only; never an HTTP handler.

private:
    struct Credential {
        char ssid[33]{};
        char password[65]{};
        bool own = false;
    };

    static void eventHandler(void* arg, esp_event_base_t base, int32_t id, void* data);
    void loadCredentials(const char* path, bool own);
    bool tryCredential(const Credential& credential, const std::atomic<bool>& wanted);
    bool saveCredential(const Credential& credential);
    bool persistCredentials(const Credential* credentials, size_t count,
                            const char (*forgotten)[33], size_t forgotten_count);
    esp_err_t startAp();
    void stopAp();
    bool takePending(Credential& credential);
    size_t rankedCredentialOrder(size_t* order, size_t capacity);
    void setMessage(app::TextId message, bool connecting, const char* detail = nullptr);

    EventGroupHandle_t events_ = nullptr;
    SemaphoreHandle_t mutex_ = nullptr;
    Credential credentials_[8]{};
    char forgotten_[32][33]{};
    Credential pending_{};
    WifiSnapshot snapshot_{};
    size_t count_ = 0;
    size_t forgotten_count_ = 0;
    bool attempt_active_ = false; // Protected by mutex_; prevents forgetting a connection in progress.
    std::atomic<int64_t> last_scan_us_{0};
    int64_t last_saved_attempt_us_ = 0;
    bool pending_valid_ = false;
    std::atomic<bool> scanning_{false};
    std::atomic<bool> reduced_mode_{false};
    std::atomic<bool> ready_{false};
};

} // namespace net
