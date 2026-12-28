#pragma once

#include <atomic>
#include <cstdint>

#include "app/favorites_store.h"
#include "app/alarm_store.h"
#include "app/loudness_profile_store.h"
#include "app/model.h"
#include "app/namedays.h"
#include "esp_http_server.h"
#include "input/remote_control.h"
#include "media/playlist_name_index.h"
#include "net/device_settings.h"
#include "net/station_catalog.h"
#include "net/saved_wifi.h"
#include "net/dlna_service.h"
#include "net/mqtt_settings.h"
#include "net/mqtt_service.h"

namespace hal { class BatteryMonitor; }
namespace media { class AlbumArtworkService; }
namespace audio { class BluetoothPlayer; }

namespace net {

class PlaylistWeb final {
public:
    PlaylistWeb(const StationCatalog& catalog, const media::PlaylistNameIndex& playlist_names,
                media::AlbumArtworkService& artwork, SavedWifi& wifi, hal::BatteryMonitor& battery, DeviceSettings& settings,
                const app::LocalizationRegistry& languages,
                app::NamedayRegistry& namedays, input::RemoteControl& remote,
                app::FavoritesStore& favorites,
                app::LoudnessProfileStore& loudness_profiles,
                app::AlarmStore& alarms, DlnaService& dlna,
                MqttSettings& mqtt_settings, MqttService* mqtt_service,
                const media::PlaylistNameIndex* sd_playlist_names,
                audio::BluetoothPlayer* bluetooth)
        : artwork_(artwork), catalog_(catalog), playlist_names_(playlist_names), wifi_(wifi), battery_(battery), settings_(settings), languages_(languages),
          namedays_(namedays), remote_(remote), favorites_(favorites), loudness_profiles_(loudness_profiles),
          alarms_(alarms), dlna_(dlna), mqtt_settings_(mqtt_settings),
          mqtt_service_(mqtt_service), sd_playlist_names_(sd_playlist_names),
          bluetooth_(bluetooth) {}
    ~PlaylistWeb();
    bool begin();
    void stop();
    bool logAddress() const;
    void updatePlayerState(uint16_t station_number, bool playing, bool ready) {
        station_number_.store(station_number, std::memory_order_release);
        playing_.store(playing, std::memory_order_release);
        ready_.store(ready, std::memory_order_release);
    }
    void updateVolumeState(uint8_t volume_percent, bool muted) {
        volume_percent_.store(volume_percent, std::memory_order_release);
        muted_.store(muted, std::memory_order_release);
    }
    void updatePlaylistState(uint16_t station_count, bool ready) {
        station_count_.store(station_count, std::memory_order_release);
        ready_.store(ready, std::memory_order_release);
        ++playlist_revision_;
    }
    void updateStationManagerState(bool active) {
        station_manager_active_.store(active, std::memory_order_release);
    }
    void updateFirmwareUpdateState(bool active, bool ready) {
        firmware_update_active_.store(active, std::memory_order_release);
        firmware_update_ready_.store(active && ready, std::memory_order_release);
    }
    void updateLanguageInstallState(bool active, bool ready) {
        language_install_active_.store(active, std::memory_order_release);
        language_install_ready_.store(active && ready, std::memory_order_release);
    }

private:
    media::AlbumArtworkService& artwork_;
    struct PlayerSnapshot {
        uint32_t generation = 0;
        app::Playback playback = app::Playback::Stopped;
        app::ui_contract::MediaSource source = app::ui_contract::MediaSource::Web;
        app::ui_contract::AudioOutput output = kDefaultAudioOutput;
        app::ui_contract::RepeatMode repeat = app::ui_contract::RepeatMode::Off;
        uint16_t station_number = 0;
        uint16_t station_total = 0;
        uint32_t position_ms = 0;
        uint32_t duration_ms = 0;
        uint32_t sample_rate_hz = 0;
        uint32_t bitrate_bps = 0;
        uint8_t channels = 0;
        uint8_t bits_per_sample = 0;
        uint8_t pcm_percent = 0;
        uint8_t volume_percent = 100;
        int16_t wifi_rssi_dbm = 0;
        bool wifi_connected = false;
        bool muted = false;
        bool shuffle = false;
        bool favorite = false;
        bool standby = false;
        char station_name[96]{};
        char artist[96]{};
        char title[96]{};
        char codec[20]{};
        char wifi_ssid[33]{};
        char wifi_ip[16]{};
    };

    static void observeUiEvent(const app::UiEvent& event, void* context);
    void foldUiEvent(const app::UiEvent& event);
    PlayerSnapshot playerSnapshot() const;
    size_t playerListCount(const PlayerSnapshot& state) const;
    static esp_err_t page(httpd_req_t* request);
    static esp_err_t playlistPage(httpd_req_t* request);
    static esp_err_t settingsPage(httpd_req_t* request);
    static esp_err_t wifiPage(httpd_req_t* request);
    // 404 handler: redirects captive-portal probes to the setup page while the
    // provisioning AP is active; otherwise the stock ESP-IDF 404 response.
    static esp_err_t notFound(httpd_req_t* request, httpd_err_code_t error);
    static esp_err_t faviconImage(httpd_req_t* request);
    static esp_err_t i18nScript(httpd_req_t* request);
    static esp_err_t readI18n(httpd_req_t* request);
    static esp_err_t readI18nState(httpd_req_t* request);
    static esp_err_t readPlaylist(httpd_req_t* request);
    static esp_err_t writePlaylist(httpd_req_t* request);
    static esp_err_t readStationLogo(httpd_req_t* request);
    static esp_err_t writeStationLogo(httpd_req_t* request);
    static esp_err_t deleteStationLogo(httpd_req_t* request);
    static esp_err_t readStations(httpd_req_t* request);
    static esp_err_t readPlayer(httpd_req_t* request);
    static esp_err_t readPlayerList(httpd_req_t* request);
    static esp_err_t controlPlayer(httpd_req_t* request);
    static esp_err_t controlStationManager(httpd_req_t* request);
    static esp_err_t readWifi(httpd_req_t* request);
    static esp_err_t connectWifi(httpd_req_t* request);
    static esp_err_t scanWifi(httpd_req_t* request);
    static esp_err_t importWifi(httpd_req_t* request);
    static esp_err_t forgetWifi(httpd_req_t* request);
    static esp_err_t readSettings(httpd_req_t* request);
    static esp_err_t writeSettings(httpd_req_t* request);
    static esp_err_t readMqtt(httpd_req_t* request);
    static esp_err_t writeMqtt(httpd_req_t* request);
    static esp_err_t languageTemplate(httpd_req_t* request);
    static esp_err_t installLanguage(httpd_req_t* request);
    static esp_err_t readNamedays(httpd_req_t* request);
    static esp_err_t installNamedays(httpd_req_t* request);
    static esp_err_t removeNamedays(httpd_req_t* request);
    static esp_err_t readRemote(httpd_req_t* request);
    static esp_err_t writeRemote(httpd_req_t* request);
    static esp_err_t readBluetooth(httpd_req_t* request);
    static esp_err_t writeBluetooth(httpd_req_t* request);
    static esp_err_t readAlarms(httpd_req_t* request);
    static esp_err_t writeAlarms(httpd_req_t* request);
    static esp_err_t readDlna(httpd_req_t* request);
    static esp_err_t writeDlna(httpd_req_t* request);
    static esp_err_t uploadOta(httpd_req_t* request);
    const StationCatalog& catalog_;
    const media::PlaylistNameIndex& playlist_names_;
    SavedWifi& wifi_;
    hal::BatteryMonitor& battery_;
    DeviceSettings& settings_;
    const app::LocalizationRegistry& languages_;
    app::NamedayRegistry& namedays_;
    input::RemoteControl& remote_;
    app::FavoritesStore& favorites_;
    app::LoudnessProfileStore& loudness_profiles_;
    app::AlarmStore& alarms_;
    DlnaService& dlna_;
    MqttSettings& mqtt_settings_;
    MqttService* mqtt_service_ = nullptr;
    const media::PlaylistNameIndex* sd_playlist_names_ = nullptr;
    audio::BluetoothPlayer* bluetooth_ = nullptr;
    mutable portMUX_TYPE player_mux_ = portMUX_INITIALIZER_UNLOCKED;
    PlayerSnapshot player_snapshot_{};
    std::atomic<uint16_t> station_number_{0};
    std::atomic<uint16_t> station_count_{0};
    std::atomic<bool> playing_{false};
    std::atomic<bool> ready_{false};
    std::atomic<uint8_t> volume_percent_{100};
    std::atomic<bool> muted_{false};
    std::atomic<bool> station_manager_active_{false};
    std::atomic<uint32_t> playlist_revision_{0};
    uint32_t logo_revision_ = 0; // Only accessed by HTTP handlers once the server starts.
    std::atomic<bool> firmware_update_active_{false};
    std::atomic<bool> firmware_update_ready_{false};
    std::atomic<bool> language_install_active_{false};
    std::atomic<bool> language_install_ready_{false};
    std::atomic<bool> weather_settings_busy_{false};
    httpd_handle_t server_ = nullptr;
};

} // namespace net
