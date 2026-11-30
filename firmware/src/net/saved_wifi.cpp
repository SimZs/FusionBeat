#include "net/saved_wifi.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_attr.h"
#include "esp_system.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "net/edge_storage.h"

namespace {
// If provisioning reopens after audio startup, reboot once so all producers
// and network services start in the same state as an offline cold start.
constexpr uint32_t kReducedBootRequest = 0x4642524d;
RTC_NOINIT_ATTR volatile uint32_t next_boot_request;

constexpr char kTag[] = "fusionbeat_wifi";
constexpr char kOwnFile[] = "/edgefs/data/fusionbeat_wifi.csv";
constexpr char kTempFile[] = "/edgefs/data/fusionbeat_wifi.csv.tmp";
constexpr char kEdgeFile[] = "/edgefs/data/wifi.csv";
constexpr EventBits_t kConnected = BIT0;
constexpr EventBits_t kDisconnected = BIT1;
// AP records are comparatively large. Keeping 20-32 of them on app_main's
// stack exhausted the remaining boot stack during the new ranking scan. Both
// scan paths are serialized by SavedWifi::scanning_, so one static scratch
// buffer is sufficient.
wifi_ap_record_t wifi_scan_records[32]{};

bool validCredential(const char* ssid, const char* password) {
    if (!ssid || !password) return false;
    const size_t name = std::strlen(ssid);
    const size_t secret = std::strlen(password);
    if (name == 0 || name > 32 || (secret != 0 && (secret < 8 || secret > 63))) return false;
    for (const char* p = ssid; *p; ++p) if (*p == '\t' || *p == '\r' || *p == '\n') return false;
    for (const char* p = password; *p; ++p) if (*p == '\t' || *p == '\r' || *p == '\n') return false;
    return true;
}

bool validSsid(const char* ssid) {
    if (!ssid) return false;
    const size_t length = std::strlen(ssid);
    if (!length || length > 32) return false;
    for (const char* p = ssid; *p; ++p) {
        if (static_cast<unsigned char>(*p) < 0x20) return false;
    }
    return true;
}
} // namespace

namespace net {

void SavedWifi::eventHandler(void* arg, esp_event_base_t base, int32_t id, void*) {
    auto* self = static_cast<SavedWifi*>(arg);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(self->events_, kConnected);
        xEventGroupSetBits(self->events_, kDisconnected);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupClearBits(self->events_, kDisconnected);
        xEventGroupSetBits(self->events_, kConnected);
    }
}

void SavedWifi::loadCredentials(const char* path, bool own) {
    FILE* file = std::fopen(path, "r");
    if (!file) return;
    char line[160];
    while (std::fgets(line, sizeof(line), file)) {
        char* start = line;
        if (std::strlen(start) >= 3 && std::memcmp(start, "\xEF\xBB\xBF", 3) == 0) start += 3;
        char* end = std::strpbrk(start, "\r\n");
        if (end) *end = '\0';
        if (own && std::strncmp(start, "#forget\t", 8) == 0) {
            const char* ssid = start + 8;
            if (validSsid(ssid) && forgotten_count_ < 32) {
                bool known = false;
                for (size_t i = 0; i < forgotten_count_; ++i) {
                    if (std::strcmp(forgotten_[i], ssid) == 0) known = true;
                }
                if (!known) std::snprintf(forgotten_[forgotten_count_++], 33, "%s", ssid);
            }
            continue;
        }
        if (*start == '\0' || *start == '#') continue;
        char* separator = std::strchr(start, '\t');
        if (separator) *separator++ = '\0';
        const char* password = separator ? separator : "";
        if (!validCredential(start, password)) continue;
        bool ignored = false;
        for (size_t i = 0; i < forgotten_count_; ++i) {
            if (std::strcmp(forgotten_[i], start) == 0) ignored = true;
        }
        if (ignored) continue;
        size_t index = 0;
        while (index < count_ && std::strcmp(credentials_[index].ssid, start) != 0) ++index;
        if (index == count_) {
            if (count_ == 8) continue;
            ++count_;
        } else if (!own && credentials_[index].own) {
            continue; // FusionBeat's explicit choice wins over an older Edge entry.
        }
        std::snprintf(credentials_[index].ssid, sizeof(Credential::ssid), "%s", start);
        std::snprintf(credentials_[index].password, sizeof(Credential::password), "%s", password);
        credentials_[index].own = own;
    }
    std::fclose(file);
    // The FusionBeat file is written credentials first, then tombstones. Remove any
    // credential shadowed by a tombstone, including hand-edited files.
    if (own) {
        for (size_t i = 0; i < count_;) {
            bool ignored = false;
            for (size_t j = 0; j < forgotten_count_; ++j) {
                if (std::strcmp(credentials_[i].ssid, forgotten_[j]) == 0) ignored = true;
            }
            if (ignored) {
                for (size_t j = i + 1; j < count_; ++j) credentials_[j - 1] = credentials_[j];
                --count_;
                credentials_[count_] = {};
            } else ++i;
        }
    }
}

esp_err_t SavedWifi::begin() {
    if (ready_.load(std::memory_order_acquire)) return ESP_OK;
    reduced_mode_.store(esp_reset_reason() == ESP_RST_SW &&
                        next_boot_request == kReducedBootRequest);
    next_boot_request = 0;
    if (mountEdgeStorage() != ESP_OK) return ESP_FAIL;
    loadCredentials(kOwnFile, true);
    loadCredentials(kEdgeFile, false);
    ESP_LOGI(kTag, "loaded %u saved Wi-Fi network(s), credentials not logged",
             static_cast<unsigned>(count_));
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "NVS init failed: %s (NVS was not erased)", esp_err_to_name(err));
        return err;
    }
    events_ = xEventGroupCreate();
    mutex_ = xSemaphoreCreateMutex();
    if (!events_ || !mutex_) return ESP_ERR_NO_MEM;
    err = esp_netif_init();
    if (err != ESP_OK) return err;
    err = esp_event_loop_create_default();
    if (err != ESP_OK) return err;
    if (!esp_netif_create_default_wifi_sta() || !esp_netif_create_default_wifi_ap()) return ESP_ERR_NO_MEM;
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&cfg);
    if (err != ESP_OK) return err;
    err = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, eventHandler, this);
    if (err != ESP_OK) return err;
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, eventHandler, this);
    if (err != ESP_OK) return err;

    uint8_t mac[6]{};
    err = esp_wifi_get_mac(WIFI_IF_STA, mac);
    if (err != ESP_OK) return err;
    std::snprintf(snapshot_.ap_ssid, sizeof(snapshot_.ap_ssid), "FusionBeat-%02X%02X%02X",
                  mac[3], mac[4], mac[5]);
    // Provisioning is deliberately friction-free: this temporary AP carries
    // no user data and is disabled as soon as a saved Wi-Fi connection is
    // stable. Keeping it open also avoids entering a generated key on the
    // small touch keyboard during first installation.
    snapshot_.ap_password[0] = '\0';
    snapshot_.message_id = app::TextId::WifiSearchingSaved;

    wifi_config_t ap{};
    std::snprintf(reinterpret_cast<char*>(ap.ap.ssid), sizeof(ap.ap.ssid), "%s", snapshot_.ap_ssid);
    ap.ap.ssid_len = std::strlen(snapshot_.ap_ssid);
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM); // Never change Edge's NVS settings.
    if (err == ESP_OK) err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) err = esp_wifi_set_config(WIFI_IF_AP, &ap);
    if (err == ESP_OK) err = esp_wifi_start();
    if (err == ESP_OK) err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) return err;
    snapshot_.ap_active = true;
    ready_.store(true, std::memory_order_release);
    if (count_ != 0) stopAp();
    else setMessage(app::TextId::WifiSelectNetwork, false);
    if (count_ == 0) ESP_LOGI(kTag, "setup open AP %s at http://192.168.4.1/",
                              snapshot_.ap_ssid);
    return ESP_OK;
}

bool SavedWifi::connected() const {
    return !reducedMode() && ready_.load(std::memory_order_acquire) && (xEventGroupGetBits(events_) & kConnected);
}

WifiSnapshot SavedWifi::snapshot() const {
    WifiSnapshot result{};
    if (!ready_.load(std::memory_order_acquire)) return result;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    result = snapshot_;
    result.saved_count = static_cast<uint8_t>(count_);
    for (size_t i = 0; i < count_; ++i) {
        std::snprintf(result.saved[i].ssid, sizeof(result.saved[i].ssid), "%s", credentials_[i].ssid);
        result.saved[i].own = credentials_[i].own;
    }
    xSemaphoreGive(mutex_);
    result.connected = connected();
    return result;
}

void SavedWifi::setMessage(app::TextId message, bool connecting, const char* detail) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    snapshot_.message_id = message;
    std::snprintf(snapshot_.message_detail, sizeof(snapshot_.message_detail), "%s",
                  detail ? detail : "");
    snapshot_.connecting = connecting;
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
}

bool SavedWifi::submit(const char* ssid, const char* password) {
    if (reducedMode() || !ready_.load(std::memory_order_acquire) || !validCredential(ssid, password)) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    size_t index = 0;
    while (index < count_ && std::strcmp(credentials_[index].ssid, ssid) != 0) ++index;
    if (index == count_ && count_ == 8) {
        xSemaphoreGive(mutex_);
        return false;
    }
    std::snprintf(pending_.ssid, sizeof(pending_.ssid), "%s", ssid);
    std::snprintf(pending_.password, sizeof(pending_.password), "%s", password);
    pending_.own = true;
    pending_valid_ = true;
    snapshot_.message_id = app::TextId::WifiConnectingToFormat;
    std::snprintf(snapshot_.message_detail, sizeof(snapshot_.message_detail), "%s", ssid);
    snapshot_.connecting = true;
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
    return true;
}

bool SavedWifi::submitSaved(const char* ssid) {
    if (reducedMode()) return false;
    if (!ready_.load(std::memory_order_acquire) || !validSsid(ssid)) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    size_t index = 0;
    while (index < count_ && std::strcmp(credentials_[index].ssid, ssid) != 0) ++index;
    if (index == count_) {
        xSemaphoreGive(mutex_);
        return false;
    }
    pending_ = credentials_[index];
    pending_valid_ = true;
    snapshot_.message_id = app::TextId::WifiConnectingToFormat;
    std::snprintf(snapshot_.message_detail, sizeof(snapshot_.message_detail), "%s", ssid);
    snapshot_.connecting = true;
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
    ESP_LOGI(kTag, "queued saved Wi-Fi SSID %s without asking for its password", ssid);
    return true;
}

void SavedWifi::requestReducedMode() {
    if (!ready_.load()) return;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool allowed = snapshot_.ap_active && !connected() && !reducedMode();
    const bool restart = allowed && snapshot_.boot_complete;
    if (allowed) reduced_mode_.store(true);
    xSemaphoreGive(mutex_);
    if (restart) {
        next_boot_request = kReducedBootRequest;
        esp_restart();
    }
}

void SavedWifi::completeBoot() {
    if (!ready_.load()) return;
    if (reducedMode()) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_stop());
    } else if (!connected()) {
        return;
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (!snapshot_.boot_complete) {
        snapshot_.boot_complete = true;
        if (reducedMode()) {
            snapshot_.ap_active = false;
            snapshot_.connecting = false;
            pending_ = {};
            pending_valid_ = false;
            snapshot_.message_id = app::TextId::ReducedMode;
            snapshot_.message_detail[0] = '\0';
        }
        ++snapshot_.revision;
    }
    xSemaphoreGive(mutex_);
}

WifiForgetResult SavedWifi::forget(const char* ssid) {
    if (!ready_.load(std::memory_order_acquire) || !validSsid(ssid)) return WifiForgetResult::NotFound;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (pending_valid_ || snapshot_.connecting || attempt_active_) {
        xSemaphoreGive(mutex_);
        return WifiForgetResult::Busy;
    }
    size_t index = 0;
    while (index < count_ && std::strcmp(credentials_[index].ssid, ssid) != 0) ++index;
    if (index == count_) {
        xSemaphoreGive(mutex_);
        return WifiForgetResult::NotFound;
    }
    if (forgotten_count_ == 32) {
        xSemaphoreGive(mutex_);
        return WifiForgetResult::StorageError;
    }
    Credential updated[8]{};
    size_t updated_count = 0;
    for (size_t i = 0; i < count_; ++i) if (i != index) updated[updated_count++] = credentials_[i];
    char ignored[32][33]{};
    std::memcpy(ignored, forgotten_, sizeof(ignored));
    std::snprintf(ignored[forgotten_count_], sizeof(ignored[0]), "%s", ssid);
    if (!persistCredentials(updated, updated_count, ignored, forgotten_count_ + 1)) {
        xSemaphoreGive(mutex_);
        return WifiForgetResult::StorageError;
    }
    std::memcpy(credentials_, updated, sizeof(credentials_));
    count_ = updated_count;
    std::memcpy(forgotten_, ignored, sizeof(forgotten_));
    ++forgotten_count_;
    snapshot_.message_id = app::TextId::WifiForgottenReboot;
    snapshot_.message_detail[0] = '\0';
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
    ESP_LOGI(kTag, "forgot Wi-Fi SSID %s (Edge file unchanged)", ssid);
    return WifiForgetResult::Ok;
}

void SavedWifi::cancelPending() {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    std::memset(&pending_, 0, sizeof(pending_));
    pending_valid_ = false;
    snapshot_.connecting = false;
    snapshot_.message_id = app::TextId::WifiRequestQueueFailed;
    snapshot_.message_detail[0] = '\0';
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
}

void SavedWifi::disconnectForPending() {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool pending = pending_valid_;
    xSemaphoreGive(mutex_);
    if (pending) esp_wifi_disconnect();
}

bool SavedWifi::takePending(Credential& credential) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool available = pending_valid_;
    if (available) {
        credential = pending_;
        std::memset(&pending_, 0, sizeof(pending_));
        pending_valid_ = false;
    }
    xSemaphoreGive(mutex_);
    return available;
}

esp_err_t SavedWifi::startAp() {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool active = snapshot_.ap_active;
    xSemaphoreGive(mutex_);
    if (active) return ESP_OK;
    const esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        snapshot_.ap_active = true;
        ++snapshot_.revision;
        xSemaphoreGive(mutex_);
        ESP_LOGI(kTag, "setup open AP %s at http://192.168.4.1/",
                 snapshot_.ap_ssid);
    }
    return err;
}

void SavedWifi::stopAp() {
    if (!snapshot().ap_active) return;
    if (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK) return;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    snapshot_.ap_active = false;
    snapshot_.count = 0;
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
}

void SavedWifi::scanIfDue(bool force) {
    if (reducedMode() || !ready_.load(std::memory_order_acquire) || (!force && (!snapshot().ap_active || connected()))) return;
    if (snapshot().connecting) return;
    const int64_t now = esp_timer_get_time();
    const int64_t previous_scan = last_scan_us_.load(std::memory_order_acquire);
    if (!force && previous_scan != 0 && now - previous_scan < 15000000) return;
    bool expected = false;
    if (!scanning_.compare_exchange_strong(expected, true)) return;
    last_scan_us_.store(now, std::memory_order_release);
    wifi_scan_config_t scan{};
    scan.show_hidden = true;
    const esp_err_t scan_start = esp_wifi_scan_start(&scan, true);
    if (scan_start != ESP_OK) {
        ESP_LOGW(kTag, "nearby Wi-Fi scan failed to start: %s",
                 esp_err_to_name(scan_start));
        scanning_ = false;
        return;
    }
    uint16_t count = 20;
    const esp_err_t scan_results =
        esp_wifi_scan_get_ap_records(&count, wifi_scan_records);
    if (scan_results != ESP_OK) {
        ESP_LOGW(kTag, "nearby Wi-Fi scan results unavailable: %s",
                 esp_err_to_name(scan_results));
        scanning_ = false;
        return;
    }
    ESP_LOGI(kTag, "nearby Wi-Fi scan returned %u access point(s)",
             static_cast<unsigned>(count));
    std::sort(wifi_scan_records, wifi_scan_records + count, [](const auto& a, const auto& b) {
        return a.rssi > b.rssi;
    });
    xSemaphoreTake(mutex_, portMAX_DELAY);
    snapshot_.count = 0;
    for (uint16_t i = 0; i < count && snapshot_.count < 12; ++i) {
        const char* ssid = reinterpret_cast<const char*>(wifi_scan_records[i].ssid);
        const size_t ssid_length = strnlen(ssid, sizeof(wifi_scan_records[i].ssid));
        if (!ssid_length || ssid_length > 32) continue; // Hidden SSIDs can be entered manually.
        bool duplicate = false;
        for (uint8_t j = 0; j < snapshot_.count; ++j) {
            if (std::strcmp(snapshot_.networks[j].ssid, ssid) == 0) duplicate = true;
        }
        if (duplicate) continue;
        WifiNetwork& item = snapshot_.networks[snapshot_.count++];
        std::memcpy(item.ssid, ssid, ssid_length);
        item.ssid[ssid_length] = '\0';
        item.rssi = wifi_scan_records[i].rssi;
        item.secure = wifi_scan_records[i].authmode != WIFI_AUTH_OPEN;
        for (size_t saved = 0; saved < count_; ++saved) {
            if (std::strcmp(credentials_[saved].ssid, item.ssid) == 0) {
                item.saved = true;
                break;
            }
        }
    }
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
    scanning_ = false;
}

size_t SavedWifi::rankedCredentialOrder(size_t* order, size_t capacity) {
    if (!order || capacity == 0) return 0;
    char ssids[8][33]{};
    size_t candidate_count = 0;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    candidate_count = std::min(count_, capacity);
    for (size_t i = 0; i < candidate_count; ++i) {
        order[i] = i;
        std::snprintf(ssids[i], sizeof(ssids[i]), "%s", credentials_[i].ssid);
    }
    xSemaphoreGive(mutex_);
    if (candidate_count == 0) return 0;

    bool expected = false;
    if (!scanning_.compare_exchange_strong(expected, true)) return candidate_count;
    int16_t strongest_rssi[8]{};
    bool visible[8]{};
    std::fill(strongest_rssi, strongest_rssi + 8, static_cast<int16_t>(-32768));
    wifi_scan_config_t scan{};
    scan.show_hidden = true;
    ESP_LOGI(kTag, "ranking saved Wi-Fi networks, stack_hwm=%u",
             static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
    const esp_err_t start_result = esp_wifi_scan_start(&scan, true);
    if (start_result == ESP_OK) {
        uint16_t record_count = 32;
        if (esp_wifi_scan_get_ap_records(&record_count, wifi_scan_records) == ESP_OK) {
            for (uint16_t record = 0; record < record_count; ++record) {
                const char* found = reinterpret_cast<const char*>(wifi_scan_records[record].ssid);
                for (size_t saved = 0; saved < candidate_count; ++saved) {
                    if (std::strcmp(ssids[saved], found) == 0 &&
                        (!visible[saved] ||
                         wifi_scan_records[record].rssi > strongest_rssi[saved])) {
                        visible[saved] = true;
                        strongest_rssi[saved] = wifi_scan_records[record].rssi;
                    }
                }
            }
            // Offer local playback immediately when away from saved networks.
            // Hidden SSIDs can still connect while the AP list is displayed.
            if (std::none_of(visible, visible + candidate_count, [](bool seen) { return seen; }))
                startAp();
            std::stable_sort(order, order + candidate_count,
                             [&](size_t left, size_t right) {
                if (visible[left] != visible[right]) return visible[left];
                if (visible[left] && strongest_rssi[left] != strongest_rssi[right]) {
                    return strongest_rssi[left] > strongest_rssi[right];
                }
                return left < right;
            });
            for (size_t position = 0; position < candidate_count; ++position) {
                const size_t index = order[position];
                if (visible[index]) {
                    ESP_LOGI(kTag, "saved Wi-Fi candidate %u: %s (%d dBm)",
                             static_cast<unsigned>(position + 1), ssids[index],
                             strongest_rssi[index]);
                } else {
                    ESP_LOGI(kTag, "saved Wi-Fi fallback %u: %s (hidden/not visible)",
                             static_cast<unsigned>(position + 1), ssids[index]);
                }
            }
        } else {
            ESP_LOGW(kTag, "saved Wi-Fi ranking scan results unavailable");
        }
    } else {
        ESP_LOGW(kTag, "saved Wi-Fi ranking scan failed: %s", esp_err_to_name(start_result));
    }
    scanning_.store(false, std::memory_order_release);
    return candidate_count;
}

bool SavedWifi::tryCredential(const Credential& credential, const std::atomic<bool>& wanted) {
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(100));
    xEventGroupClearBits(events_, kConnected | kDisconnected);
    wifi_config_t wifi{};
    std::memcpy(wifi.sta.ssid, credential.ssid, std::strlen(credential.ssid));
    std::memcpy(wifi.sta.password, credential.password, std::strlen(credential.password));
    wifi.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wifi.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    if (esp_wifi_set_config(WIFI_IF_STA, &wifi) != ESP_OK || esp_wifi_connect() != ESP_OK) return false;
    ESP_LOGI(kTag, "trying SSID %s", credential.ssid);
    const int64_t deadline = esp_timer_get_time() + 30000000;
    int64_t next_reconnect_us = 0;
    bool reconnect_needed = false;
    while (esp_timer_get_time() < deadline) {
        if (reducedMode() || !wanted.load(std::memory_order_acquire)) {
            esp_wifi_disconnect();
            return false;
        }
        const EventBits_t bits = xEventGroupWaitBits(events_, kConnected | kDisconnected,
                                                     pdFALSE, pdFALSE, pdMS_TO_TICKS(500));
        if (bits & kConnected) {
            // GOT_IP is necessary but a weak association can still collapse
            // immediately. Keep the boot gate closed until it survives briefly.
            vTaskDelay(pdMS_TO_TICKS(1500));
            wifi_ap_record_t access_point{};
            if (connected() && esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
                ESP_LOGI(kTag,
                         "connected to %s, RSSI=%d dBm channel=%u BSSID=%02X:%02X:%02X:%02X:%02X:%02X",
                         credential.ssid, access_point.rssi,
                         static_cast<unsigned>(access_point.primary),
                         access_point.bssid[0], access_point.bssid[1], access_point.bssid[2],
                         access_point.bssid[3], access_point.bssid[4], access_point.bssid[5]);
                return true;
            }
        }
        if (bits & kDisconnected) {
            xEventGroupClearBits(events_, kDisconnected);
            reconnect_needed = true;
        }
        const int64_t now = esp_timer_get_time();
        if (reconnect_needed && now >= next_reconnect_us) {
            const esp_err_t retry = esp_wifi_connect();
            if (retry != ESP_OK) {
                ESP_LOGW(kTag, "retrying %s failed to start: %s", credential.ssid,
                         esp_err_to_name(retry));
            } else {
                reconnect_needed = false;
            }
            next_reconnect_us = now + 1500000;
        }
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool interrupted = pending_valid_;
        xSemaphoreGive(mutex_);
        if (interrupted) return false;
    }
    return false;
}

bool SavedWifi::persistCredentials(const Credential* credentials, size_t count,
                                   const char (*forgotten)[33], size_t forgotten_count) {
    FILE* file = std::fopen(kTempFile, "wb");
    if (!file) return false;
    bool okay = true;
    for (size_t i = 0; i < count; ++i) {
        if (!credentials[i].own) continue;
        if (std::fprintf(file, "%s\t%s\n", credentials[i].ssid,
                         credentials[i].password) < 0) okay = false;
    }
    for (size_t i = 0; i < forgotten_count; ++i) {
        if (std::fprintf(file, "#forget\t%s\n", forgotten[i]) < 0) okay = false;
    }
    if (okay && std::fflush(file) != 0) okay = false;
    if (std::fclose(file) != 0) okay = false;
    if (!okay || std::rename(kTempFile, kOwnFile) != 0) {
        std::remove(kTempFile);
        return false;
    }
    return true;
}

bool SavedWifi::saveCredential(const Credential& credential) {
    if (mountEdgeStorage() != ESP_OK) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    size_t index = 0;
    while (index < count_ && std::strcmp(credentials_[index].ssid, credential.ssid) != 0) ++index;
    if (index == count_ && count_ == 8) {
        xSemaphoreGive(mutex_);
        return false;
    }
    Credential updated[8]{};
    std::memcpy(updated, credentials_, sizeof(updated));
    updated[index] = credential;
    updated[index].own = true;
    const size_t updated_count = index == count_ ? count_ + 1 : count_;
    char ignored[32][33]{};
    size_t ignored_count = 0;
    for (size_t i = 0; i < forgotten_count_; ++i) {
        if (std::strcmp(forgotten_[i], credential.ssid) != 0) {
            std::snprintf(ignored[ignored_count++], sizeof(ignored[0]), "%s", forgotten_[i]);
        }
    }
    const bool saved = persistCredentials(updated, updated_count, ignored, ignored_count);
    if (saved) {
        std::memcpy(credentials_, updated, sizeof(credentials_));
        count_ = updated_count;
        std::memcpy(forgotten_, ignored, sizeof(forgotten_));
        forgotten_count_ = ignored_count;
        ++snapshot_.revision;
    }
    xSemaphoreGive(mutex_);
    if (!saved) return false;
    ESP_LOGI(kTag, "saved Wi-Fi SSID %s in FusionBeat file", credential.ssid);
    return true;
}

bool SavedWifi::connect(const std::atomic<bool>& wanted) {
    if (reducedMode()) return false;
    if (!ready_.load(std::memory_order_acquire)) return false;
    if (connected()) return true;
    Credential candidate{};
    if (takePending(candidate)) {
        setMessage(app::TextId::WifiTestingSelected, true);
        const bool success = tryCredential(candidate, wanted);
        if (success) {
            const bool saved = saveCredential(candidate);
            if (!saved) ESP_LOGE(kTag, "connected to %s but FusionBeat credentials could not be saved",
                                 candidate.ssid);
            setMessage(saved ? app::TextId::WifiConnectedSaved
                             : app::TextId::WifiConnectedSaveFailed, false);
            std::memset(&candidate, 0, sizeof(candidate));
            // Let the AP browser receive the success status before removing its network.
            if (snapshot().ap_active) vTaskDelay(pdMS_TO_TICKS(4000));
            if (saved) {
                stopAp();
                return true;
            }
            // A non-persistent connection must not silently complete provisioning.
            esp_wifi_disconnect();
            setMessage(app::TextId::WifiSaveFailedRetry, false);
            last_saved_attempt_us_ = 0;
            return false;
        }
        std::memset(&candidate, 0, sizeof(candidate));
        setMessage(app::TextId::WifiConnectionFailedRetry, false);
        last_saved_attempt_us_ = 0; // Reconnect to a previously saved network immediately.
        startAp();
        return false;
    }
    const int64_t now = esp_timer_get_time();
    if (last_saved_attempt_us_ == 0 || now - last_saved_attempt_us_ >= 30000000) {
        setMessage(app::TextId::WifiSearchingSaved, true);
        size_t order[8]{};
        const size_t candidate_count = rankedCredentialOrder(order, 8);
        for (size_t position = 0; position < candidate_count; ++position) {
            if (reducedMode() || !wanted.load(std::memory_order_acquire)) return false;
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const bool interrupted = pending_valid_;
            Credential saved{};
            const size_t index = order[position];
            const bool available = index < count_;
            if (available && !interrupted) {
                saved = credentials_[index];
                attempt_active_ = true;
            }
            xSemaphoreGive(mutex_);
            if (interrupted) return false;
            if (!available) break;
            setMessage(app::TextId::WifiConnectingToFormat, true, saved.ssid);
            const bool success = tryCredential(saved, wanted);
            std::memset(&saved, 0, sizeof(saved));
            xSemaphoreTake(mutex_, portMAX_DELAY);
            attempt_active_ = false;
            xSemaphoreGive(mutex_);
            if (success) {
                setMessage(app::TextId::WifiConnectedSavedNetwork, false);
                stopAp();
                return true;
            }
        }
        last_saved_attempt_us_ = esp_timer_get_time();
        // No saved candidate succeeded (or this is a clean installation with
        // no candidates at all). Leave the transient "connecting" state
        // before starting the nearby scan; scanIfDue deliberately avoids
        // competing with a real connection attempt.
        setMessage(app::TextId::WifiSelectNetwork, false);
        startAp();
    }
    scanIfDue();
    return false;
}

} // namespace net
