#include "app/clock_regions.h"
#include "ui/screenshot.h"
#include "net/playlist_web.h"
#include "hal/battery_monitor.h"
#include "media/album_artwork.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
#include <algorithm>
#include <cmath>
#include <cerrno>
#include <dirent.h>
#include <sys/stat.h>

#include "app/playback_state.h"
#include "app/country_codes.h"
#include "app/event_bus.h"
#include "app/time_zone.h"
#include "audio/bluetooth_output_trim.h"
#include "audio/bluetooth_player.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "hal/hardware_config.h"
#include "hal/display_profile.h"
#include "hal/xpt2046_touch.h"
#include "net/edge_storage.h"
#include "net/playlist_format.h"
#include "net/playlist_editor_page.h"
#include "net/player_page.h"
#include "net/settings_page.h"
#include "net/web_favicon.h"
#include "net/web_i18n.h"
#include "net/wifi_import_script.h"
#include "net/wifi_setup_page.h"

namespace {
constexpr char kTag[] = "fusionbeat_web";
constexpr char kPlaylist[] = "/edgefs/data/fusionbeat_playlist.csv";
constexpr char kLegacyPlaylist[] = "/edgefs/data/playlist.csv";
constexpr char kTemporary[] = "/edgefs/data/fusionbeat_playlist.csv.tmp";
constexpr char kStationLogoDirectory[] = "/edgefs/data/images/stations";
constexpr char kLegacyStationLogoDirectory[] = "/edgefs/images/stations";
constexpr size_t kMaximumStationLogo = 256 * 1024;
constexpr size_t kMaximumBody = 256 * 1024;
constexpr size_t kMaximumRows = 512;
constexpr size_t kFilesystemWriteReserve = 64 * 1024;
constexpr size_t kMaximumRemoteProfile = 32 * 1024;

const char* touchCalibrationPhaseCode(hal::TouchCalibrationPhase phase) {
    switch (phase) {
    case hal::TouchCalibrationPhase::Running: return "running";
    case hal::TouchCalibrationPhase::Calibrated: return "calibrated";
    case hal::TouchCalibrationPhase::Failed: return "failed";
    case hal::TouchCalibrationPhase::Default: return "default";
    }
    return "default";
}

bool remoteProtocol(const char* name, hal::IrProtocol& protocol) {
    if (!name) return false;
    if (std::strcmp(name, "NEC") == 0) protocol = hal::IrProtocol::Nec;
    else if (std::strcmp(name, "NEC_EXT") == 0) protocol = hal::IrProtocol::NecExtended;
    else if (std::strcmp(name, "RAW") == 0) protocol = hal::IrProtocol::RawHash;
    else return false;
    return true;
}

bool hasFilesystemWriteCapacity(size_t temporary_bytes) {
    size_t total = 0;
    size_t used = 0;
    if (esp_littlefs_info("spiffs", &total, &used) != ESP_OK || used > total)
        return false;
    const size_t free = total - used;
    return temporary_bytes <= free &&
           free - temporary_bytes >= kFilesystemWriteReserve;
}

bool validateRow(char* line, size_t length, size_t& stations,
                 bool& playlist_schema_seen, uint64_t* favorite_identities,
                 size_t& favorite_count, app::LoudnessProfile* gain_profiles,
                 size_t& gain_profile_count) {
    if (!length) return true;
    if (line[0] == '#') {
        if (length > 512) return false;
        for (size_t i = 1; i < length; ++i) {
            if (static_cast<unsigned char>(line[i]) < 0x20 && line[i] != '\t') return false;
        }
        if (std::strcmp(line, net::kFusionBeatPlaylistSchema) == 0) {
            if (stations) return false; // The schema marker must be a header.
            playlist_schema_seen = true;
        }
        return true;
    }
    char* columns[16]{};
    size_t fields = 1;
    columns[0] = line;
    for (size_t i = 0; i < length; ++i) {
        if (line[i] == '\t') {
            if (fields >= 16) return false;
            line[i] = '\0';
            columns[fields++] = line + i + 1;
        } else if (static_cast<unsigned char>(line[i]) < 0x20) {
            return false;
        }
    }
    if (!playlist_schema_seen || fields < 3 || !columns[0][0] ||
        !columns[1][0]) return false;
    const size_t name_length = std::strlen(columns[0]);
    const size_t url_length = std::strlen(columns[1]);
    const char* host = nullptr;
    if (std::strncmp(columns[1], "http://", 7) == 0) host = columns[1] + 7;
    else if (std::strncmp(columns[1], "https://", 8) == 0) host = columns[1] + 8;
    if (name_length >= 96 || url_length >= 256 || !host ||
        !*host || *host == '/' || *host == ':' || std::strchr(columns[1], ' ')) return false;
    if (std::strcmp(columns[2], "0") != 0 &&
        std::strcmp(columns[2], "1") != 0) return false;
    if (fields > 3 && (!app::validEqualizerGenre(columns[3]) ||
                       std::strlen(columns[3]) >= net::Station::kGenreCapacity))
        return false;
    if (fields > 4) {
        const char* id = columns[4];
        if (!net::validMetadataSource(id, std::strlen(id))) return false;
    }
    if (fields > 5 && columns[5][0]) {
        char* end = nullptr;
        const float parsed = std::strtof(columns[5], &end);
        const long tenths = std::lround(parsed * 10.0f);
        if (end == columns[5] || *end != '\0' || tenths < -150 || tenths > 60 ||
            gain_profile_count >= app::LoudnessProfileStore::kMaximumProfiles) return false;
        gain_profiles[gain_profile_count++] = {
            app::ui_contract::MediaSource::Web,
            app::playbackIdentity(columns[1]), static_cast<int16_t>(tenths)};
    }
    for (size_t i = 6; i < fields; ++i) {
        if (std::strlen(columns[i]) > 64) return false;
    }
    if (columns[2][0] == '1') {
        const uint64_t identity = app::playbackIdentity(columns[1]);
        bool duplicate = false;
        for (size_t index = 0; index < favorite_count; ++index) {
            if (favorite_identities[index] == identity) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) {
            if (favorite_count >= app::FavoritesStore::kMaximumFavorites) return false;
            favorite_identities[favorite_count++] = identity;
        }
    }
    return ++stations <= kMaximumRows;
}

esp_err_t sendLine(httpd_req_t* request, const char* text, size_t length) {
    if (length && httpd_resp_send_chunk(request, text, length) != ESP_OK) {
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(request, "\n", 1);
}

size_t splitColumns(char* line, char** columns, size_t capacity) {
    if (!line || !columns || !capacity) return 0;
    size_t fields = 1;
    columns[0] = line;
    for (char* cursor = line; *cursor; ++cursor) {
        if (*cursor != '\t') continue;
        if (fields >= capacity) return 0;
        *cursor = '\0';
        columns[fields++] = cursor + 1;
    }
    return fields;
}

esp_err_t sendExportPlaylist(httpd_req_t* request, FILE* file,
                             app::FavoritesStore& favorites,
                             app::LoudnessProfileStore& loudness_profiles) {
    esp_err_t result = sendLine(request, net::kFusionBeatPlaylistSchema,
                                std::strlen(net::kFusionBeatPlaylistSchema));
    char line[1024];
    char output[1152];
    bool source_gain_schema = false;
    while (result == ESP_OK && file && std::fgets(line, sizeof(line), file)) {
        size_t length = std::strlen(line);
        if (length && line[length - 1] != '\n' && !std::feof(file)) {
            int character;
            do { character = std::fgetc(file); } while (character != '\n' && character != EOF);
            continue;
        }
        while (length && (line[length - 1] == '\r' || line[length - 1] == '\n')) {
            line[--length] = '\0';
        }
        char* text = line;
        if (length >= 3 && std::memcmp(text, "\xEF\xBB\xBF", 3) == 0) {
            text += 3;
            length -= 3;
        }
        if (!length) continue;
        if (std::strcmp(text, net::kFusionBeatPlaylistSchema) == 0) {
            source_gain_schema = true;
            continue;
        }
        if (std::strcmp(text, net::kFusionBeatPlaylistSchemaV2) == 0) continue;
        if (*text == '#') {
            result = sendLine(request, text, std::strlen(text));
            continue;
        }

        char* columns[16]{};
        const size_t fields = splitColumns(text, columns, std::size(columns));
        if (fields < 2) {
            result = sendLine(request, text, std::strlen(text));
            continue;
        }
        const uint64_t identity = app::playbackIdentity(columns[1]);
        const bool favorite = favorites.contains(
            app::ui_contract::MediaSource::Web,
            identity);
        int16_t gain_tenths = 0;
        const bool learned_gain = loudness_profiles.lookup(
            app::ui_contract::MediaSource::Web, identity, gain_tenths);
        char gain_text[16]{};
        if (learned_gain) {
            std::snprintf(gain_text, sizeof(gain_text), "%+.1f",
                          static_cast<double>(gain_tenths) / 10.0);
        }
        // V2 had no gain column. Preserve any older extension fields by
        // inserting the V3 field before them instead of reinterpreting one.
        const size_t output_fields = source_gain_schema
            ? std::max<size_t>(fields, 6)
            : std::max<size_t>(fields + (fields > 5 ? 1 : 0), 6);
        size_t used = 0;
        bool fits = true;
        for (size_t field = 0; field < output_fields; ++field) {
            if (field && used < sizeof(output)) output[used++] = '\t';
            const char* value = "";
            if (field == 2) value = favorite ? "1" : "0";
            else if (field == 5) value = gain_text;
            else if (!source_gain_schema && field > 5)
                value = field - 1 < fields ? columns[field - 1] : "";
            else value = field < fields ? columns[field] : "";
            const size_t value_length = std::strlen(value);
            if (used + value_length >= sizeof(output)) {
                fits = false;
                break;
            }
            std::memcpy(output + used, value, value_length);
            used += value_length;
        }
        if (fits) result = sendLine(request, output, used);
    }
    if (file && std::ferror(file)) result = ESP_FAIL;
    return result;
}

void noCache(httpd_req_t* request) {
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
}

bool validStationLogoName(const char* name) {
    if (!name || !name[0] || std::strlen(name) > 48) return false;
    if (std::strcmp(name, "map.csv") == 0) return true;
    const size_t length = std::strlen(name);
    if (length < 5 || std::strcmp(name + length - 4, ".png") != 0) return false;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(name); *p; ++p) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || *p == '_' || *p == '-' || *p == '.') continue;
        return false;
    }
    return true;
}

bool protectedLegacyStationImage(const char* name) {
    return std::strcmp(name, "plmodeweb.png") == 0 ||
           std::strcmp(name, "plmodesd.png") == 0 ||
           std::strcmp(name, "plmodedlna.png") == 0 ||
           std::strcmp(name, "plmodebt.png") == 0;
}

bool ensureStationLogoDirectory() {
    constexpr const char* paths[] = {
        "/edgefs/data", "/edgefs/data/images", kStationLogoDirectory};
    for (const char* path : paths) {
        if (mkdir(path, 0755) != 0 && errno != EEXIST) return false;
    }
    return true;
}

// Keep the escaping rules identical for individual values and batched responses.
esp_err_t appendJsonString(char* escaped, size_t capacity, size_t& used, const char* value) {
    if (capacity - used < 2) return ESP_ERR_INVALID_SIZE;
    escaped[used++] = '"';
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(value); *p; ++p) {
        if (used + 7 >= capacity) return ESP_ERR_INVALID_SIZE;
        if (*p == '"' || *p == '\\') {
            escaped[used++] = '\\';
            escaped[used++] = *p;
        } else if (*p < 0x20) {
            used += std::snprintf(escaped + used, capacity - used, "\\u%04x", *p);
        } else {
            escaped[used++] = *p;
        }
    }
    escaped[used++] = '"';
    return ESP_OK;
}

esp_err_t sendJsonString(httpd_req_t* request, const char* value) {
    char escaped[512];
    size_t used = 0;
    const auto err = appendJsonString(escaped, sizeof escaped, used, value);
    return err == ESP_OK ? httpd_resp_send_chunk(request, escaped, used) : err;
}
// The 404 handler has no per-route user_ctx. A plain pointer is used instead
// of httpd's global_user_ctx, which httpd_stop() would free().
std::atomic<net::PlaylistWeb*> not_found_owner{nullptr};

} // namespace

namespace net {

PlaylistWeb::~PlaylistWeb() {
    stop();
}

void PlaylistWeb::stop() {
    if (!server_) return;
    app::remove_ui_event_observer(observeUiEvent, this);
    httpd_stop(server_);
    PlaylistWeb* owner = this;
    not_found_owner.compare_exchange_strong(owner, nullptr);
    server_ = nullptr;
}

void PlaylistWeb::observeUiEvent(const app::UiEvent& event, void* context) {
    if (context) static_cast<PlaylistWeb*>(context)->foldUiEvent(event);
}

void PlaylistWeb::foldUiEvent(const app::UiEvent& event) {
    taskENTER_CRITICAL(&player_mux_);
    PlayerSnapshot& state = player_snapshot_;
    switch (event.kind) {
    case app::UiEventKind::SourceChanged:
        state.generation = event.generation;
        state.source = event.media_source;
        state.playback = event.playback;
        playing_.store(event.playback == app::Playback::Playing,
                       std::memory_order_release);
        state.station_number = event.station_number;
        state.station_total = event.station_total;
        std::snprintf(state.station_name, sizeof(state.station_name), "%s",
                      event.text[0] == '.' ? event.text + 1 : event.text);
        state.artist[0] = '\0';
        state.title[0] = '\0';
        state.position_ms = 0;
        state.duration_ms = 0;
        break;
    case app::UiEventKind::MediaSourceChanged:
        state.source = event.media_source;
        break;
    case app::UiEventKind::PlaybackChanged:
        state.playback = event.playback;
        playing_.store(event.playback == app::Playback::Playing,
                       std::memory_order_release);
        break;
    case app::UiEventKind::PlaybackProgress:
        if (!event.generation || event.generation == state.generation) {
            state.position_ms = event.position_ms;
            state.duration_ms = event.duration_ms;
        }
        break;
    case app::UiEventKind::StationNameChanged:
        if ((!event.generation || event.generation == state.generation) &&
            event.text[0]) {
            std::snprintf(state.station_name, sizeof(state.station_name), "%s",
                          event.text);
        }
        break;
    case app::UiEventKind::MetadataChanged:
        if (!event.generation || event.generation == state.generation) {
            state.artist[0] = '\0';
            state.title[0] = '\0';
            if (event.text_id == app::TextId::None) {
                if (event.metadata_structured) {
                    std::snprintf(state.artist, sizeof(state.artist), "%s",
                                  event.text);
                    std::snprintf(state.title, sizeof(state.title), "%s",
                                  event.secondary_text);
                } else {
                    const char* separator = std::strstr(event.text, " - ");
                    if (separator) {
                        const size_t length = std::min<size_t>(
                            separator - event.text, sizeof(state.artist) - 1);
                        std::memcpy(state.artist, event.text, length);
                        state.artist[length] = '\0';
                        std::snprintf(state.title, sizeof(state.title), "%s",
                                      separator + 3);
                    } else {
                        std::snprintf(state.title, sizeof(state.title), "%s",
                                      event.text);
                    }
                }
            }
        }
        break;
    case app::UiEventKind::AudioFormatChanged:
        if (!event.generation || event.generation == state.generation) {
            state.sample_rate_hz = event.sample_rate_hz;
            state.bitrate_bps = event.bitrate_bps;
            state.channels = event.channels;
            state.bits_per_sample = event.bits_per_sample;
            std::snprintf(state.codec, sizeof(state.codec), "%s", event.text);
        }
        break;
    case app::UiEventKind::TelemetryChanged:
        state.pcm_percent = event.pcm_percent;
        state.wifi_connected = event.wifi_connected;
        state.wifi_rssi_dbm = event.wifi_rssi_dbm;
        std::snprintf(state.wifi_ssid, sizeof(state.wifi_ssid), "%s", event.text);
        std::snprintf(state.wifi_ip, sizeof(state.wifi_ip), "%s",
                      event.secondary_text);
        break;
    case app::UiEventKind::VolumeChanged:
        state.volume_percent = event.volume_percent;
        state.muted = event.muted;
        break;
    case app::UiEventKind::QueueModeChanged:
        if (event.media_source == state.source) {
            state.shuffle = event.shuffle;
            state.repeat = event.repeat_mode;
        }
        break;
    case app::UiEventKind::FavoritesChanged:
        state.favorite = event.favorite;
        break;
    case app::UiEventKind::AudioOutputChanged:
        state.output = event.audio_output;
        break;
    case app::UiEventKind::StandbyChanged:
        state.standby = event.standby;
        break;
    case app::UiEventKind::WeatherChanged:
        weather_settings_busy_.store(event.weather.settings_busy,
                                     std::memory_order_release);
        break;
    default:
        break;
    }
    taskEXIT_CRITICAL(&player_mux_);
}

PlaylistWeb::PlayerSnapshot PlaylistWeb::playerSnapshot() const {
    taskENTER_CRITICAL(&player_mux_);
    const PlayerSnapshot result = player_snapshot_;
    taskEXIT_CRITICAL(&player_mux_);
    return result;
}

size_t PlaylistWeb::playerListCount(const PlayerSnapshot& state) const {
    if (state.source == app::ui_contract::MediaSource::Web)
        return playlist_names_.count();
    if (state.source == app::ui_contract::MediaSource::Sd && sd_playlist_names_)
        return sd_playlist_names_->count();
    if (state.source == app::ui_contract::MediaSource::Dlna)
        return dlna_.queueCount();
    return 0;
}

bool PlaylistWeb::begin() {
    if (server_) return true;
    if (mountEdgeStorage() != ESP_OK) return false;
    // A browser tab may stay open across a radio restart.
    playlist_revision_.store(esp_random());
    logo_revision_ = esp_random();
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 7168;
    config.max_uri_handlers = 44;
    config.max_open_sockets = 5; // Three are reserved internally; two browser connections.
    config.lru_purge_enable = true;
    if (httpd_start(&server_, &config) != ESP_OK) {
        ESP_LOGE(kTag, "playlist HTTP server could not start");
        return false;
    }
    if (!app::add_ui_event_observer(observeUiEvent, this)) {
        ESP_LOGE(kTag, "no UI observer slot available for WebUI state");
        httpd_stop(server_);
        server_ = nullptr;
        return false;
    }

    httpd_uri_t root{};
    root.uri = "/";
    root.method = HTTP_GET;
    root.handler = page;
    root.user_ctx = this;
    httpd_uri_t playlist_page{};
    playlist_page.uri = "/playlist";
    playlist_page.method = HTTP_GET;
    playlist_page.handler = playlistPage;
    playlist_page.user_ctx = this;
    httpd_uri_t settings_page{};
    settings_page.uri = "/settings";
    settings_page.method = HTTP_GET;
    settings_page.handler = settingsPage;
    settings_page.user_ctx = this;
    httpd_uri_t wifi_page{};
    wifi_page.uri = "/wifi";
    wifi_page.method = HTTP_GET;
    wifi_page.handler = wifiPage;
    wifi_page.user_ctx = this;
    httpd_uri_t favicon{};
    favicon.uri = "/favicon.png";
    favicon.method = HTTP_GET;
    favicon.handler = faviconImage;
    favicon.user_ctx = this;
    httpd_uri_t i18n_script{};
    i18n_script.uri = "/i18n.js";
    i18n_script.method = HTTP_GET;
    i18n_script.handler = i18nScript;
    i18n_script.user_ctx = this;
    httpd_uri_t i18n_read{};
    i18n_read.uri = "/api/i18n";
    i18n_read.method = HTTP_GET;
    i18n_read.handler = readI18n;
    i18n_read.user_ctx = this;
    httpd_uri_t i18n_state{};
    i18n_state.uri = "/api/i18n/state";
    i18n_state.method = HTTP_GET;
    i18n_state.handler = readI18nState;
    i18n_state.user_ctx = this;
    httpd_uri_t read{};
    read.uri = "/api/playlist";
    read.method = HTTP_GET;
    read.handler = readPlaylist;
    read.user_ctx = this;
    httpd_uri_t write{};
    write.uri = "/api/playlist";
    write.method = HTTP_POST;
    write.handler = writePlaylist;
    write.user_ctx = this;
    httpd_uri_t logo_read{};
    logo_read.uri = "/api/station-logo";
    logo_read.method = HTTP_GET;
    logo_read.handler = readStationLogo;
    logo_read.user_ctx = this;
    httpd_uri_t logo_write{};
    logo_write.uri = "/api/station-logo";
    logo_write.method = HTTP_POST;
    logo_write.handler = writeStationLogo;
    logo_write.user_ctx = this;
    httpd_uri_t logo_delete{};
    logo_delete.uri = "/api/station-logo";
    logo_delete.method = HTTP_DELETE;
    logo_delete.handler = deleteStationLogo;
    logo_delete.user_ctx = this;
    httpd_uri_t stations{};
    stations.uri = "/api/stations";
    stations.method = HTTP_GET;
    stations.handler = readStations;
    stations.user_ctx = this;
    httpd_uri_t player{};
    player.uri = "/api/player";
    player.method = HTTP_GET;
    player.handler = readPlayer;
    player.user_ctx = this;
    httpd_uri_t control{};
    control.uri = "/api/player";
    control.method = HTTP_POST;
    control.handler = controlPlayer;
    control.user_ctx = this;
    httpd_uri_t player_list{};
    player_list.uri = "/api/player/list";
    player_list.method = HTTP_GET;
    player_list.handler = readPlayerList;
    player_list.user_ctx = this;
    httpd_uri_t manager_control{};
    manager_control.uri = "/api/station-manager";
    manager_control.method = HTTP_POST;
    manager_control.handler = controlStationManager;
    manager_control.user_ctx = this;
    httpd_uri_t wifi_status{};
    wifi_status.uri = "/api/wifi";
    wifi_status.method = HTTP_GET;
    wifi_status.handler = readWifi;
    wifi_status.user_ctx = this;
    httpd_uri_t wifi_connect{};
    wifi_connect.uri = "/api/wifi";
    wifi_connect.method = HTTP_POST;
    wifi_connect.handler = connectWifi;
    wifi_connect.user_ctx = this;
    httpd_uri_t wifi_scan{};
    wifi_scan.uri = "/api/wifi/scan";
    wifi_scan.method = HTTP_POST;
    wifi_scan.handler = scanWifi;
    wifi_scan.user_ctx = this;
    httpd_uri_t wifi_import{};
    wifi_import.uri = "/api/wifi/import";
    wifi_import.method = HTTP_POST;
    wifi_import.handler = importWifi;
    wifi_import.user_ctx = this;
    httpd_uri_t wifi_script{};
    wifi_script.uri = "/wifi-import.js";
    wifi_script.method = HTTP_GET;
    wifi_script.handler = [](httpd_req_t* req) -> esp_err_t {
        noCache(req);
        httpd_resp_set_type(req, "application/javascript; charset=utf-8");
        return httpd_resp_send(req, kWifiImportScript, sizeof(kWifiImportScript) - 1);
    };
    httpd_uri_t wifi_forget{};
    wifi_forget.uri = "/api/wifi/forget";
    wifi_forget.method = HTTP_POST;
    wifi_forget.handler = forgetWifi;
    wifi_forget.user_ctx = this;
    httpd_uri_t settings_read{};
    settings_read.uri = "/api/settings";
    settings_read.method = HTTP_GET;
    settings_read.handler = readSettings;
    settings_read.user_ctx = this;
    httpd_uri_t settings_write{};
    settings_write.uri = "/api/settings";
    settings_write.method = HTTP_POST;
    settings_write.handler = writeSettings;
    settings_write.user_ctx = this;
    httpd_uri_t mqtt_read{};
    mqtt_read.uri = "/api/mqtt";
    mqtt_read.method = HTTP_GET;
    mqtt_read.handler = readMqtt;
    mqtt_read.user_ctx = this;
    httpd_uri_t mqtt_write{};
    mqtt_write.uri = "/api/mqtt";
    mqtt_write.method = HTTP_POST;
    mqtt_write.handler = writeMqtt;
    mqtt_write.user_ctx = this;
    httpd_uri_t language_install{};
    language_install.uri = "/api/languages";
    language_install.method = HTTP_POST;
    language_install.handler = installLanguage;
    language_install.user_ctx = this;
    httpd_uri_t language_template{};
    language_template.uri = "/api/languages";
    language_template.method = HTTP_GET;
    language_template.handler = languageTemplate;
    language_template.user_ctx = this;
    httpd_uri_t namedays_install{};
    namedays_install.uri = "/api/namedays";
    namedays_install.method = HTTP_POST;
    namedays_install.handler = installNamedays;
    namedays_install.user_ctx = this;
    httpd_uri_t namedays_remove{};
    namedays_remove.uri = "/api/namedays";
    namedays_remove.method = HTTP_DELETE;
    namedays_remove.handler = removeNamedays;
    namedays_remove.user_ctx = this;
    httpd_uri_t remote_read{};
    remote_read.uri = "/api/remote";
    remote_read.method = HTTP_GET;
    remote_read.handler = readRemote;
    remote_read.user_ctx = this;
    httpd_uri_t remote_write{};
    remote_write.uri = "/api/remote";
    remote_write.method = HTTP_POST;
    remote_write.handler = writeRemote;
    remote_write.user_ctx = this;
    httpd_uri_t bluetooth_read{};
    bluetooth_read.uri = "/api/bluetooth";
    bluetooth_read.method = HTTP_GET;
    bluetooth_read.handler = readBluetooth;
    bluetooth_read.user_ctx = this;
    httpd_uri_t bluetooth_write{};
    bluetooth_write.uri = "/api/bluetooth";
    bluetooth_write.method = HTTP_POST;
    bluetooth_write.handler = writeBluetooth;
    bluetooth_write.user_ctx = this;
    httpd_uri_t alarms_read{};
    alarms_read.uri = "/api/alarms";
    alarms_read.method = HTTP_GET;
    alarms_read.handler = readAlarms;
    alarms_read.user_ctx = this;
    httpd_uri_t alarms_write{};
    alarms_write.uri = "/api/alarms";
    alarms_write.method = HTTP_POST;
    alarms_write.handler = writeAlarms;
    alarms_write.user_ctx = this;
    httpd_uri_t dlna_read{};
    dlna_read.uri = "/api/dlna";
    dlna_read.method = HTTP_GET;
    dlna_read.handler = readDlna;
    dlna_read.user_ctx = this;
    httpd_uri_t dlna_write{};
    dlna_write.uri = "/api/dlna";
    dlna_write.method = HTTP_POST;
    dlna_write.handler = writeDlna;
    dlna_write.user_ctx = this;
    httpd_uri_t ota_upload{};
    ota_upload.uri = "/api/ota";
    ota_upload.method = HTTP_POST;
    ota_upload.handler = uploadOta;
    ota_upload.user_ctx = this;
    httpd_uri_t screenshot{};
    screenshot.uri = "/api/screenshot";
    screenshot.method = HTTP_POST;
    screenshot.handler = ui::shot::serve;
    if (httpd_register_uri_handler(server_, &screenshot) != ESP_OK ||
        httpd_register_uri_handler(server_, &root) != ESP_OK ||
        httpd_register_uri_handler(server_, &playlist_page) != ESP_OK ||
        httpd_register_uri_handler(server_, &settings_page) != ESP_OK ||
        httpd_register_uri_handler(server_, &wifi_page) != ESP_OK ||
        httpd_register_uri_handler(server_, &favicon) != ESP_OK ||
        httpd_register_uri_handler(server_, &i18n_script) != ESP_OK ||
        httpd_register_uri_handler(server_, &i18n_read) != ESP_OK ||
        httpd_register_uri_handler(server_, &i18n_state) != ESP_OK ||
        httpd_register_uri_handler(server_, &read) != ESP_OK ||
        httpd_register_uri_handler(server_, &write) != ESP_OK ||
        httpd_register_uri_handler(server_, &logo_read) != ESP_OK ||
        httpd_register_uri_handler(server_, &logo_write) != ESP_OK ||
        httpd_register_uri_handler(server_, &logo_delete) != ESP_OK ||
        httpd_register_uri_handler(server_, &stations) != ESP_OK ||
        httpd_register_uri_handler(server_, &player) != ESP_OK ||
        httpd_register_uri_handler(server_, &control) != ESP_OK ||
        httpd_register_uri_handler(server_, &player_list) != ESP_OK ||
        httpd_register_uri_handler(server_, &manager_control) != ESP_OK ||
        httpd_register_uri_handler(server_, &wifi_status) != ESP_OK ||
        httpd_register_uri_handler(server_, &wifi_connect) != ESP_OK ||
        httpd_register_uri_handler(server_, &wifi_scan) != ESP_OK ||
        httpd_register_uri_handler(server_, &wifi_import) != ESP_OK ||
        httpd_register_uri_handler(server_, &wifi_script) != ESP_OK ||
        httpd_register_uri_handler(server_, &wifi_forget) != ESP_OK ||
        httpd_register_uri_handler(server_, &settings_read) != ESP_OK ||
        httpd_register_uri_handler(server_, &settings_write) != ESP_OK ||
        httpd_register_uri_handler(server_, &mqtt_read) != ESP_OK ||
        httpd_register_uri_handler(server_, &mqtt_write) != ESP_OK ||
        httpd_register_uri_handler(server_, &language_template) != ESP_OK ||
        httpd_register_uri_handler(server_, &language_install) != ESP_OK ||
        httpd_register_uri_handler(server_, &namedays_install) != ESP_OK ||
        httpd_register_uri_handler(server_, &namedays_remove) != ESP_OK ||
        httpd_register_uri_handler(server_, &remote_read) != ESP_OK ||
        httpd_register_uri_handler(server_, &remote_write) != ESP_OK ||
        httpd_register_uri_handler(server_, &bluetooth_read) != ESP_OK ||
        httpd_register_uri_handler(server_, &bluetooth_write) != ESP_OK ||
        httpd_register_uri_handler(server_, &alarms_read) != ESP_OK ||
        httpd_register_uri_handler(server_, &alarms_write) != ESP_OK ||
        httpd_register_uri_handler(server_, &dlna_read) != ESP_OK ||
        httpd_register_uri_handler(server_, &dlna_write) != ESP_OK ||
        httpd_register_uri_handler(server_, &ota_upload) != ESP_OK) {
        ESP_LOGE(kTag, "playlist HTTP route registration failed");
        app::remove_ui_event_observer(observeUiEvent, this);
        httpd_stop(server_);
        server_ = nullptr;
        return false;
    }
    // Captive portal: phones probe e.g. /generate_204 or /hotspot-detect.html.
    // Uses the error-handler slot, not one of the max_uri_handlers routes.
    not_found_owner.store(this);
    if (httpd_register_err_handler(server_, HTTPD_404_NOT_FOUND, notFound) != ESP_OK)
        ESP_LOGW(kTag, "captive portal redirect unavailable");
    ESP_LOGI(kTag, "playlist editor listening on port 80");
    return true;
}

esp_err_t PlaylistWeb::readRemote(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const input::RemoteSnapshot snapshot = self->remote_.snapshot();
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    char header[192];
    const input::RemoteActionInfo* learning =
        input::RemoteControl::actionInfo(snapshot.learning_action);
    const int header_size = std::snprintf(
        header, sizeof(header),
        "{\"schema\":1,\"enabled\":%s,\"revision\":%lu,\"learning\":%s,"
        "\"learningAction\":\"%s\",\"learningSlot\":%u,\"last\":",
        snapshot.enabled ? "true" : "false",
        static_cast<unsigned long>(snapshot.revision),
        snapshot.learning ? "true" : "false",
        snapshot.learning && learning ? learning->key : "",
        static_cast<unsigned>(snapshot.learning_slot));
    if (header_size <= 0 || static_cast<size_t>(header_size) >= sizeof(header) ||
        httpd_resp_send_chunk(request, header, header_size) != ESP_OK) return ESP_FAIL;
    if (!snapshot.last_valid) {
        if (httpd_resp_sendstr_chunk(request, "null") != ESP_OK) return ESP_FAIL;
    } else {
        char last[160];
        const int size = std::snprintf(
            last, sizeof(last),
            "{\"protocol\":\"%s\",\"code\":\"0x%016llX\",\"repeat\":%s,\"symbols\":%u}",
            hal::irProtocolName(snapshot.last.protocol),
            static_cast<unsigned long long>(snapshot.last.code),
            snapshot.last.repeat ? "true" : "false",
            static_cast<unsigned>(snapshot.last.symbol_count));
        if (size <= 0 || static_cast<size_t>(size) >= sizeof(last) ||
            httpd_resp_send_chunk(request, last, size) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, ",\"actions\":[") != ESP_OK) return ESP_FAIL;
    const auto& actions = input::RemoteControl::actions();
    for (size_t action_index = 0; action_index < actions.size(); ++action_index) {
        if (action_index && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
        if (httpd_resp_sendstr_chunk(request, "{\"key\":") != ESP_OK ||
            sendJsonString(request, actions[action_index].key) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"label\":") != ESP_OK ||
            sendJsonString(request, actions[action_index].label_hu) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"labelEn\":") != ESP_OK ||
            sendJsonString(request, actions[action_index].label_en) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"slots\":[") != ESP_OK) return ESP_FAIL;
        for (size_t slot = 0; slot < app::kRemoteCodeSlots; ++slot) {
            if (slot && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
            const input::RemoteBinding& binding = snapshot.bindings[action_index][slot];
            if (binding.protocol == hal::IrProtocol::None) {
                if (httpd_resp_sendstr_chunk(request, "null") != ESP_OK) return ESP_FAIL;
                continue;
            }
            char value[112];
            const int size = std::snprintf(
                value, sizeof(value), "{\"protocol\":\"%s\",\"code\":\"0x%016llX\"}",
                hal::irProtocolName(binding.protocol),
                static_cast<unsigned long long>(binding.code));
            if (size <= 0 || static_cast<size_t>(size) >= sizeof(value) ||
                httpd_resp_send_chunk(request, value, size) != ESP_OK) return ESP_FAIL;
        }
        if (httpd_resp_sendstr_chunk(request, "]}") != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "]}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::writeRemote(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Remote", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "Remote-control header required");
    }
    if (!request->content_len || request->content_len > kMaximumRemoteProfile) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid remote-control request");
    }
    char* body = static_cast<char*>(heap_caps_malloc(
        request->content_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Not enough memory for remote profile");
    }
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, body + used, request->content_len - used);
        if (received <= 0) {
            heap_caps_free(body);
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                       "Remote-control request interrupted");
        }
        used += static_cast<size_t>(received);
    }
    body[used] = '\0';
    if (std::strlen(body) != used) {
        heap_caps_free(body);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid remote-control request");
    }
    if (std::strcmp(body, "cancel") == 0) {
        self->remote_.cancelLearning();
        heap_caps_free(body);
        noCache(request);
        return httpd_resp_sendstr(request, "IR learning cancelled");
    }
    if (body[0] == '{') {
        cJSON* root = cJSON_ParseWithLength(body, used);
        heap_caps_free(body);
        const cJSON* schema = root ? cJSON_GetObjectItemCaseSensitive(root, "schema") : nullptr;
        const cJSON* actions = root ? cJSON_GetObjectItemCaseSensitive(root, "actions") : nullptr;
        if (!cJSON_IsObject(root) || !cJSON_IsNumber(schema) || schema->valueint != 1 ||
            !cJSON_IsArray(actions) ||
            cJSON_GetArraySize(actions) != static_cast<int>(app::kRemoteActionCount)) {
            cJSON_Delete(root);
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid or incomplete FusionBeat IR profile");
        }
        std::array<std::array<input::RemoteBinding, app::kRemoteCodeSlots>,
                   app::kRemoteActionCount> mappings{};
        std::array<bool, app::kRemoteActionCount> seen{};
        bool valid = true;
        const int action_count = cJSON_GetArraySize(actions);
        for (int index = 0; valid && index < action_count; ++index) {
            const cJSON* item = cJSON_GetArrayItem(actions, index);
            const cJSON* key = cJSON_GetObjectItemCaseSensitive(item, "key");
            const cJSON* slots = cJSON_GetObjectItemCaseSensitive(item, "slots");
            app::RemoteAction action{};
            valid = cJSON_IsObject(item) && cJSON_IsString(key) &&
                    cJSON_IsArray(slots) &&
                    cJSON_GetArraySize(slots) == static_cast<int>(app::kRemoteCodeSlots) &&
                    input::RemoteControl::findAction(key->valuestring, action);
            if (!valid) break;
            const size_t action_index = static_cast<size_t>(action);
            if (action_index >= mappings.size() || seen[action_index]) {
                valid = false;
                break;
            }
            seen[action_index] = true;
            for (size_t slot = 0; valid && slot < app::kRemoteCodeSlots; ++slot) {
                const cJSON* binding = cJSON_GetArrayItem(slots, static_cast<int>(slot));
                if (cJSON_IsNull(binding)) continue;
                const cJSON* protocol_name =
                    cJSON_GetObjectItemCaseSensitive(binding, "protocol");
                const cJSON* code_text = cJSON_GetObjectItemCaseSensitive(binding, "code");
                hal::IrProtocol protocol = hal::IrProtocol::None;
                char* code_end = nullptr;
                const uint64_t code = cJSON_IsString(code_text)
                    ? std::strtoull(code_text->valuestring, &code_end, 0) : 0;
                valid = cJSON_IsObject(binding) && cJSON_IsString(protocol_name) &&
                        remoteProtocol(protocol_name->valuestring, protocol) && code &&
                        code_end && *code_end == '\0';
                if (valid) mappings[action_index][slot] = {protocol, code};
            }
        }
        if (valid) {
            for (bool present : seen) valid = valid && present;
        }
        if (!valid) {
            cJSON_Delete(root);
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "IR profile contains an invalid action or code");
        }
        const bool saved = self->remote_.replaceMappings(mappings);
        cJSON_Delete(root);
        if (!saved) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                                "Could not save IR profile");
        noCache(request);
        return httpd_resp_sendstr(request, "Complete IR profile saved");
    }
    char* key = std::strchr(body, '\n');
    if (!key) {
        heap_caps_free(body);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Missing remote action");
    }
    *key++ = '\0';
    char* slot_text = std::strchr(key, '\n');
    if (!slot_text) {
        heap_caps_free(body);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Missing remote slot");
    }
    *slot_text++ = '\0';
    if (std::strchr(slot_text, '\n')) {
        heap_caps_free(body);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid remote slot");
    }
    app::RemoteAction action{};
    if (!input::RemoteControl::findAction(key, action)) {
        heap_caps_free(body);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Unknown remote action");
    }
    char* slot_end = nullptr;
    const long slot = std::strtol(slot_text, &slot_end, 10);
    if (!slot_end || *slot_end || slot < 0 ||
        slot >= static_cast<long>(app::kRemoteCodeSlots)) {
        heap_caps_free(body);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid remote slot");
    }
    bool ok = false;
    const bool legacy_learning = std::strcmp(body, "learn") == 0;
    if (legacy_learning) {
        ok = self->remote_.startLearning(action, static_cast<uint8_t>(slot));
        if (ok) httpd_resp_set_status(request, "202 Accepted");
    } else if (std::strcmp(body, "clear") == 0) {
        ok = self->remote_.clear(action, static_cast<uint8_t>(slot));
    } else {
        heap_caps_free(body);
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Unknown remote command");
    }
    heap_caps_free(body);
    if (!ok) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                         "Remote-control operation failed");
    noCache(request);
    return httpd_resp_sendstr(request,
        legacy_learning ? "Learning armed" : "Mapping cleared");
}

bool PlaylistWeb::logAddress() const {
    if (!server_) return false;
    esp_netif_ip_info_t ip{};
    esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK) {
        ESP_LOGI(kTag, "playlist editor: http://" IPSTR "/", IP2STR(&ip.ip));
        return true;
    }
    return false;
}

esp_err_t PlaylistWeb::faviconImage(httpd_req_t* request) {
    httpd_resp_set_type(request, "image/png");
    httpd_resp_set_hdr(request, "Cache-Control", "public, max-age=86400");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    return httpd_resp_send(request, kWebFavicon, kWebFaviconEnd - kWebFavicon);
}

esp_err_t PlaylistWeb::page(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const WifiSnapshot wifi = self->wifi_.snapshot();
    noCache(request);
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    if (wifi.ap_active && !wifi.connected) {
        httpd_resp_set_hdr(request, "Content-Security-Policy",
                           "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:");
        return httpd_resp_send(request, kWifiSetupPage, sizeof(kWifiSetupPage) - 1);
    }
    httpd_resp_set_hdr(request, "Content-Security-Policy",
                       "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data: https:");
    return httpd_resp_send(request, kPlayerPage, sizeof(kPlayerPage) - 1);
}

esp_err_t PlaylistWeb::notFound(httpd_req_t* request, httpd_err_code_t error) {
    PlaylistWeb* self = not_found_owner.load();
    if (self) {
        const WifiSnapshot wifi = self->wifi_.snapshot();
        // Only the provisioning AP is online before the station has an IP.
        // The HTTP listener is dual-stack, even for an IPv4 AP client.
        if (wifi.ap_active && !wifi.connected && !wifi.boot_complete &&
            (request->method == HTTP_GET || request->method == HTTP_HEAD)) {
            ESP_LOGI(kTag, "captive portal redirect");
            noCache(request);
            httpd_resp_set_status(request, "302 Found");
            httpd_resp_set_hdr(request, "Location", "http://192.168.4.1/");
            return httpd_resp_send(request, nullptr, 0);
        }
    }
    // Identical to ESP-IDF's default when no 404 handler is registered:
    // send the stock error page and close the socket.
    httpd_resp_send_err(request, error, nullptr);
    return ESP_FAIL;
}

esp_err_t PlaylistWeb::playlistPage(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    if (self->playerSnapshot().source ==
        app::ui_contract::MediaSource::Dlna) {
        noCache(request);
        httpd_resp_set_status(request, "303 See Other");
        httpd_resp_set_hdr(request, "Location", "/");
        return httpd_resp_sendstr(
            request, "DLNA source active; playlist editor disabled");
    }
    noCache(request);
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
                       "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:; media-src http: https:");
    return httpd_resp_send(request, kPlaylistEditorPage,
                           sizeof(kPlaylistEditorPage) - 1);
}

esp_err_t PlaylistWeb::settingsPage(httpd_req_t* request) {
    noCache(request);
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
                       "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:");
    return httpd_resp_send(request, kSettingsPage, sizeof(kSettingsPage) - 1);
}

esp_err_t PlaylistWeb::wifiPage(httpd_req_t* request) {
    noCache(request);
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Content-Security-Policy",
                       "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src 'self' data:");
    return httpd_resp_send(request, kWifiSetupPage, sizeof(kWifiSetupPage) - 1);
}

esp_err_t PlaylistWeb::i18nScript(httpd_req_t* request) {
    noCache(request);
    httpd_resp_set_type(request, "application/javascript; charset=utf-8");
    return httpd_resp_send(request, kWebI18nScript,
                           sizeof(kWebI18nScript) - 1);
}

esp_err_t PlaylistWeb::readI18nState(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const app::LanguageIndex index = self->settings_.languageIndex();
    const app::LanguageInfo* language = self->languages_.at(index);
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    if (httpd_resp_sendstr_chunk(request,
            index == app::kEnglishLanguage
                ? "{\"slot\":\"english\",\"code\":"
                : "{\"slot\":\"user\",\"code\":") != ESP_OK ||
        sendJsonString(request, language ? language->code : "en") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, "}") != ESP_OK) {
        return ESP_FAIL;
    }
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::readI18n(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const app::LanguageIndex selected_index = self->settings_.languageIndex();
    const app::LanguageInfo* selected = self->languages_.at(selected_index);
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    if (httpd_resp_sendstr_chunk(request,
            selected_index == app::kEnglishLanguage
                ? "{\"slot\":\"english\",\"code\":"
                : "{\"slot\":\"user\",\"code\":") != ESP_OK ||
        sendJsonString(request, selected ? selected->code : "en") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"name\":") != ESP_OK ||
        sendJsonString(request, selected ? selected->name : "English") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"country\":") != ESP_OK ||
        sendJsonString(request, selected ? selected->country : "GB") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"languages\":[") != ESP_OK) {
        return ESP_FAIL;
    }
    for (size_t i = 0; i < self->languages_.count(); ++i) {
        const auto index = static_cast<app::LanguageIndex>(i);
        const app::LanguageInfo* language = self->languages_.at(index);
        if (!language) continue;
        if (i && httpd_resp_sendstr_chunk(request, ",") != ESP_OK)
            return ESP_FAIL;
        if (httpd_resp_sendstr_chunk(request,
                index == app::kEnglishLanguage
                    ? "{\"slot\":\"english\",\"code\":"
                    : "{\"slot\":\"user\",\"code\":") != ESP_OK ||
            sendJsonString(request, language->code) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"name\":") != ESP_OK ||
            sendJsonString(request, language->name) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"country\":") != ESP_OK ||
            sendJsonString(request, language->country) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, "}") != ESP_OK) {
            return ESP_FAIL;
        }
    }
    if (httpd_resp_sendstr_chunk(request, "],\"dictionary\":{") != ESP_OK)
        return ESP_FAIL;
    // Thousands of tiny HTTP chunks can starve the decoder during a settings load.
    // Allocate only for the duration of this response, never from the DMA heap.
    constexpr size_t capacity = 4096;
    auto* batch = static_cast<char*>(heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!batch) return ESP_ERR_NO_MEM;
    esp_err_t result = ESP_OK;
    size_t used = 0;
    constexpr size_t text_count = static_cast<size_t>(app::TextId::Count);
    for (size_t i = 0; i < text_count; ++i) {
        const auto id = static_cast<app::TextId>(i);
        // Retry an entry in an empty buffer if escaping does not fit.
        const auto append = [&]() {
            if (capacity - used < 4) return false;
            if (i) batch[used++] = ',';
            if (appendJsonString(batch, capacity, used,
                    app::builtinText(app::BuiltinLanguage::Hungarian, id)) != ESP_OK) return false;
            batch[used++] = ':';
            return appendJsonString(batch, capacity, used,
                    self->languages_.text(selected_index, id)) == ESP_OK;
        };
        const size_t complete = used;
        if (append()) continue;
        if (!complete || httpd_resp_send_chunk(request, batch, complete) != ESP_OK) {
            result = ESP_FAIL;
            break;
        }
        used = 0;
        if (!append()) { result = ESP_ERR_INVALID_SIZE; break; }
    }
    if (result == ESP_OK && used) result = httpd_resp_send_chunk(request, batch, used);
    heap_caps_free(batch);
    if (result != ESP_OK) return result;
    if (httpd_resp_sendstr_chunk(request, "}}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::readSettings(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const DeviceSettingsSnapshot settings = self->settings_.snapshot();
    const app::NamedayInfo namedays = self->namedays_.snapshot();
    const app::LanguageInfo* selected_language = self->languages_.at(settings.language_index);
    const char* language_code = selected_language ? selected_language->code : "hu";
    const char* theme_code = settings.theme == app::ThemeMode::Light ? "light" : "dark";
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    char prefix[80];
    const int prefix_length = std::snprintf(
        prefix, sizeof(prefix), "{\"revision\":%lu,\"language\":",
        static_cast<unsigned long>(settings.revision));
    if (prefix_length <= 0 || static_cast<size_t>(prefix_length) >= sizeof(prefix) ||
        httpd_resp_send_chunk(request, prefix, prefix_length) != ESP_OK ||
        sendJsonString(request, language_code) != ESP_OK ||
        httpd_resp_sendstr_chunk(request,
            settings.language_index == app::kEnglishLanguage
                ? ",\"languageSlot\":\"english\""
                : ",\"languageSlot\":\"user\"") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"theme\":") != ESP_OK ||
        sendJsonString(request, theme_code) != ESP_OK ||
        httpd_resp_sendstr_chunk(request,
            settings.automatic_theme
                ? ",\"themeAutomatic\":true"
                : ",\"themeAutomatic\":false") != ESP_OK ||
        httpd_resp_sendstr_chunk(request,
            settings.automatic_brightness
                ? ",\"brightnessAutomatic\":true"
                : ",\"brightnessAutomatic\":false") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"powerButtonAction\":") != ESP_OK ||
        sendJsonString(request,
                       powerButtonActionCode(settings.power_button_action)) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"ntpServer\":") != ESP_OK ||
        sendJsonString(request, settings.ntp_server) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"timeZone\":") != ESP_OK ||
        sendJsonString(request, settings.time_zone) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"clockFormat\":") != ESP_OK ||
        sendJsonString(request, clockFormatCode(settings.clock_format)) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"display\":") != ESP_OK) return ESP_FAIL;
    const hal::TouchCalibrationStatus touch_calibration =
        hal::Xpt2046Touch::calibrationStatus();
    char display_json[720]{};
    const int display_json_length = std::snprintf(
        display_json, sizeof(display_json),
        "{\"brightness\":%u,\"dimBrightness\":%u,\"currentBrightness\":%u,\"dimTimeout\":%u,\"screensaverTimeout\":%u,\"screensaverIdleOnly\":%s,\"screensaverMove\":%s,\"screensaverFont\":%u,\"rotation180\":%s,\"inverted\":%s},"
        "\"batteryAdc\":%s,\"touchCalibration\":{\"available\":%s,\"stored\":%s,\"active\":%s,\"phase\":\"%s\",\"step\":%u,\"total\":%u,\"maximumError\":%.1f},"
        "\"equalizer\":{\"preset\":%u,\"bands\":[%d,%d,%d,%d,%d],"
        "\"customBands\":[%d,%d,%d,%d,%d]},\"ledStrip\":",
        static_cast<unsigned>(settings.display_brightness_percent),
        static_cast<unsigned>(settings.display_dim_percent),
        static_cast<unsigned>(hal::currentDisplayBrightness()),
        static_cast<unsigned>(settings.display_dim_timeout_seconds),
        static_cast<unsigned>(settings.screensaver_timeout_seconds),
        settings.screensaver_idle_only ? "true" : "false",
        settings.screensaver_move ? "true" : "false",
        static_cast<unsigned>(settings.screensaver_font),
        settings.display_rotation_180 ? "true" : "false",
        settings.display_inverted ? "true" : "false",
        FUSIONBEAT_HAS_BATTERY_ADC ? "true" : "false",
        touch_calibration.available ? "true" : "false",
        touch_calibration.stored ? "true" : "false",
        touch_calibration.active ? "true" : "false",
        touchCalibrationPhaseCode(touch_calibration.phase),
        static_cast<unsigned>(touch_calibration.step),
        static_cast<unsigned>(touch_calibration.total),
        static_cast<double>(touch_calibration.maximum_error_tenths) / 10.0,
        static_cast<unsigned>(settings.equalizer.preset),
        settings.equalizer.bands_db[0], settings.equalizer.bands_db[1],
        settings.equalizer.bands_db[2], settings.equalizer.bands_db[3],
        settings.equalizer.bands_db[4],
        settings.equalizer.custom_bands_db[0],
        settings.equalizer.custom_bands_db[1],
        settings.equalizer.custom_bands_db[2],
        settings.equalizer.custom_bands_db[3],
        settings.equalizer.custom_bands_db[4]);
    if (display_json_length <= 0 ||
        static_cast<size_t>(display_json_length) >= sizeof(display_json) ||
        httpd_resp_send_chunk(request, display_json, display_json_length) != ESP_OK)
        return ESP_FAIL;
    char led_json[192]{};
    const int led_json_length = std::snprintf(
        led_json, sizeof(led_json),
        "{\"available\":%s,\"enabled\":%s,\"screensaver\":%s,\"effect\":%u,\"brightness\":%u,\"count\":%u,\"maxCount\":%u}",
        board::kHasLedStrip ? "true" : "false",
        settings.led_strip.enabled ? "true" : "false",
        settings.led_strip.screensaver_enabled ? "true" : "false",
        static_cast<unsigned>(settings.led_strip.effect),
        static_cast<unsigned>(settings.led_strip.brightness_percent),
        static_cast<unsigned>(settings.led_strip.led_count),
#if FUSIONBEAT_HAS_LED_STRIP
        static_cast<unsigned>(board::kLedStripMaxCount));
#else
        0U);
#endif
    if (led_json_length <= 0 || static_cast<size_t>(led_json_length) >= sizeof(led_json) ||
        httpd_resp_send_chunk(request, led_json, led_json_length) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"weather\":{\"busy\":") != ESP_OK ||
        httpd_resp_sendstr_chunk(
            request,
            self->weather_settings_busy_.load(std::memory_order_acquire)
                ? "true" : "false") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"configured\":") != ESP_OK ||
        httpd_resp_sendstr_chunk(request,
            settings.weather_configured ? "true" : "false") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"query\":") != ESP_OK ||
        sendJsonString(request, settings.weather_query) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"countryCode\":") != ESP_OK ||
        sendJsonString(request, settings.weather_country_code) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"units\":") != ESP_OK ||
        sendJsonString(request, app::ui_contract::weatherUnitsCode(settings.weather_units)) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"effectiveUnits\":") != ESP_OK ||
        sendJsonString(request, app::ui_contract::weatherUnitsCode(app::ui_contract::effectiveUnits(
            settings.weather_units, settings.weather_country_code[0]
                ? app::ui_contract::countryUnits(settings.weather_country_code)
                : settings.weather_region))) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"location\":") != ESP_OK ||
        sendJsonString(request, settings.weather_location) != ESP_OK) return ESP_FAIL;
    char weather_tail[160];
    const int weather_tail_length = std::snprintf(
        weather_tail, sizeof(weather_tail),
        ",\"latitude\":%.6f,\"longitude\":%.6f,\"timeZone\":",
        static_cast<double>(settings.weather_latitude_e6) / 1000000.0,
        static_cast<double>(settings.weather_longitude_e6) / 1000000.0);
    if (weather_tail_length <= 0 ||
        static_cast<size_t>(weather_tail_length) >= sizeof(weather_tail) ||
        httpd_resp_send_chunk(request, weather_tail, weather_tail_length) != ESP_OK ||
        sendJsonString(request, settings.weather_time_zone) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, "},\"namedays\":{\"available\":") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, namedays.available ? "true" : "false") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, settings.namedays_enabled
            ? ",\"enabled\":true,\"code\":"
            : ",\"enabled\":false,\"code\":") != ESP_OK ||
        sendJsonString(request, namedays.code) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"name\":") != ESP_OK ||
        sendJsonString(request, namedays.name) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, "},\"clockTts\":") != ESP_OK) {
        return ESP_FAIL;
    }
    char tts_json[192]{};
    const int tts_json_length = std::snprintf(
        tts_json, sizeof(tts_json),
        "{\"enabled\":%s,\"intervalMinutes\":%u,\"quietEnabled\":%s,\"quietFrom\":%u,\"quietTo\":%u}",
        settings.clock_tts.enabled ? "true" : "false",
        static_cast<unsigned>(settings.clock_tts.interval_minutes),
        settings.clock_tts.quiet_hours_enabled ? "true" : "false",
        static_cast<unsigned>(settings.clock_tts.quiet_from_minutes),
        static_cast<unsigned>(settings.clock_tts.quiet_to_minutes));
    if (tts_json_length <= 0 ||
        static_cast<size_t>(tts_json_length) >= sizeof(tts_json) ||
        httpd_resp_send_chunk(request, tts_json, tts_json_length) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"timeZoneRegions\":[") != ESP_OK) return ESP_FAIL;
    for (auto id : app::kClockRegions) {
        if (sendJsonString(request, self->languages_.text(settings.language_index, id)) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "\"UTC\"],\"timeZones\":[") != ESP_OK) return ESP_FAIL;
    // Batch the generated ASCII-only city list using the existing response buffer.
    const auto zone_now = time(nullptr);
    tm zone_utc{};
    gmtime_r(&zone_now, &zone_utc);
    size_t zone_used = 0;
    for (size_t i = 0; i < app::timeZoneCount(); ++i) {
        const auto& zone = app::kTimeZones[i];
        if (sizeof(display_json) - zone_used < 128) {
            if (httpd_resp_send_chunk(request, display_json, zone_used) != ESP_OK) return ESP_FAIL;
            zone_used = 0;
        }
        char label[48];
        app::zoneLabel(label, zone, zone_utc);
        const int n = std::snprintf(display_json + zone_used, sizeof(display_json) - zone_used,
            "%s{\"id\":\"%s\",\"name\":\"%s\",\"region\":%u}", i ? "," : "",
            zone.id, label, static_cast<unsigned>(zone.region));
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(display_json) - zone_used) return ESP_FAIL;
        zone_used += n;
    }
    if (zone_used && httpd_resp_send_chunk(request, display_json, zone_used) != ESP_OK) return ESP_FAIL;
    if (httpd_resp_sendstr_chunk(request, "],\"about\":{") != ESP_OK)
        return ESP_FAIL;
    const esp_app_desc_t* app_description = esp_app_get_description();
    if (httpd_resp_sendstr_chunk(request, "\"project\":") != ESP_OK ||
        sendJsonString(request, app_description ? app_description->project_name : "FusionBeat") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"version\":") != ESP_OK ||
        sendJsonString(request, app_description ? app_description->version : "unknown") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"buildDate\":") != ESP_OK ||
        sendJsonString(request, app_description ? app_description->date : "") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"buildTime\":") != ESP_OK ||
        sendJsonString(request, app_description ? app_description->time : "") != ESP_OK ||
        httpd_resp_sendstr_chunk(request, "},\"languages\":[") != ESP_OK)
        return ESP_FAIL;
    for (size_t i = 0; i < self->languages_.count(); ++i) {
        const app::LanguageInfo* language =
            self->languages_.at(static_cast<app::LanguageIndex>(i));
        if (!language) continue;
        if (i && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
        if (httpd_resp_sendstr_chunk(request,
                i == app::kEnglishLanguage
                    ? "{\"slot\":\"english\",\"code\":"
                    : "{\"slot\":\"user\",\"code\":") != ESP_OK ||
            sendJsonString(request, language->code) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"name\":") != ESP_OK ||
            sendJsonString(request, language->name) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"country\":") != ESP_OK ||
            sendJsonString(request, language->country) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, language->builtin
                ? ",\"builtin\":true}" : ",\"builtin\":false}") != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "]}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::readMqtt(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const MqttSettingsSnapshot settings = self->mqtt_settings_.snapshot();
    const MqttRuntimeSnapshot runtime = self->mqtt_service_
        ? self->mqtt_service_->snapshot() : MqttRuntimeSnapshot{};
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    char prefix[224]{};
    const int prefix_length = std::snprintf(
        prefix, sizeof(prefix),
        "{\"enabled\":%s,\"discovery\":%s,\"port\":%u,"
        "\"passwordSet\":%s,\"connected\":%s,\"networkMatched\":%s,"
        "\"lastError\":%d,\"host\":",
        settings.enabled ? "true" : "false",
        settings.discovery_enabled ? "true" : "false",
        static_cast<unsigned>(settings.port), settings.password[0] ? "true" : "false",
        runtime.connected ? "true" : "false",
        runtime.network_matched ? "true" : "false", runtime.last_error);
    if (prefix_length <= 0 || static_cast<size_t>(prefix_length) >= sizeof(prefix) ||
        httpd_resp_send_chunk(request, prefix, prefix_length) != ESP_OK ||
        sendJsonString(request, settings.host) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"username\":") != ESP_OK ||
        sendJsonString(request, settings.username) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"rootTopic\":") != ESP_OK ||
        sendJsonString(request, settings.root_topic) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"wifiSsid\":") != ESP_OK ||
        sendJsonString(request, settings.wifi_ssid) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"currentWifiSsid\":") != ESP_OK ||
        sendJsonString(request, runtime.current_wifi_ssid) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"activeRootTopic\":") != ESP_OK ||
        sendJsonString(request, runtime.root_topic) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"deviceId\":") != ESP_OK ||
        sendJsonString(request, runtime.device_id) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, "}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::writeMqtt(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Mqtt", marker,
                                    sizeof(marker)) != ESP_OK ||
        std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "MQTT header required");
    }
    if (!request->content_len || request->content_len >= 512) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid MQTT settings");
    }
    char body[512]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(
            request, body + used, request->content_len - used);
        if (received <= 0)
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                       "MQTT request interrupted");
        used += static_cast<size_t>(received);
    }
    if (std::strlen(body) != used)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid MQTT settings");

    char* values[8]{};
    values[0] = body;
    for (size_t index = 1; index < std::size(values); ++index) {
        values[index] = std::strchr(values[index - 1], '\n');
        if (!values[index])
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Incomplete MQTT settings");
        *values[index]++ = '\0';
    }
    if (std::strchr(values[7], '\n'))
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid MQTT settings");

    MqttSettingsSnapshot settings = self->mqtt_settings_.snapshot();
    if ((std::strcmp(values[0], "0") && std::strcmp(values[0], "1")) ||
        (std::strcmp(values[1], "0") && std::strcmp(values[1], "1"))) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid MQTT switches");
    }
    char* port_end = nullptr;
    const long port = std::strtol(values[3], &port_end, 10);
    if (!port_end || *port_end || port < 1 || port > UINT16_MAX)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid MQTT port");
    settings.enabled = std::strcmp(values[0], "1") == 0;
    settings.discovery_enabled = std::strcmp(values[1], "1") == 0;
    settings.port = static_cast<uint16_t>(port);
    std::snprintf(settings.host, sizeof(settings.host), "%s", values[2]);
    std::snprintf(settings.username, sizeof(settings.username), "%s", values[4]);
    if (values[5][0]) {
        if (std::strcmp(values[5], "__clear__") == 0) settings.password[0] = '\0';
        else std::snprintf(settings.password, sizeof(settings.password), "%s", values[5]);
    }
    std::snprintf(settings.root_topic, sizeof(settings.root_topic), "%s", values[6]);
    std::snprintf(settings.wifi_ssid, sizeof(settings.wifi_ssid), "%s", values[7]);
    if (!self->mqtt_settings_.set(settings))
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "MQTT settings could not be saved");
    if (self->mqtt_service_) self->mqtt_service_->settingsChanged();
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(request, "MQTT settings saved");
}

#if FUSIONBEAT_HAS_BATTERY_ADC
static esp_err_t batterySettings(httpd_req_t* request, hal::BatteryMonitor& battery,
                                 const char* value) {
    if (std::strcmp(value, "read") != 0) {
        const bool reset = std::strcmp(value, "reset") == 0;
        unsigned mv = 0;
        if (!reset) {
            if (std::strlen(value) != 4 || std::strspn(value, "0123456789") != 4)
                return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid millivolts");
            mv = static_cast<unsigned>(std::strtoul(value, nullptr, 10));
        }
        const auto result = battery.setCalibration(mv, reset);
        if (result == ESP_ERR_INVALID_STATE)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "No fresh ADC sample");
        if (result == ESP_ERR_INVALID_ARG)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid calibration");
        if (result != ESP_OK)
            return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Calibration not saved");
    }
    const auto reading = battery.reading();
    char json[96];
    std::snprintf(json, sizeof(json), "{\"mv\":%u,\"gain\":%lu}",
                  static_cast<unsigned>(reading.voltage_mv),
                  static_cast<unsigned long>(battery.gainPpm()));
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, json);
}
#endif

esp_err_t PlaylistWeb::writeSettings(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Settings", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Settings header required");
    }
    if (request->content_len == 0 || request->content_len > 191) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid setting");
    }
    char body[192]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, body + used, request->content_len - used);
        if (received <= 0) {
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                       "Settings request interrupted");
        }
        used += static_cast<size_t>(received);
    }
    if (std::strlen(body) != used) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid setting");
    }
    app::Command command{};
    const char* response = nullptr;
    constexpr char language_prefix[] = "language=";
    constexpr char theme_prefix[] = "theme=";
    constexpr char theme_automatic_prefix[] = "theme_auto=";
    constexpr char brightness_automatic_prefix[] = "brightness_auto=";
    constexpr char namedays_prefix[] = "namedays=";
    constexpr char clock_tts_prefix[] = "tts=";
    constexpr char clock_tts_test[] = "tts_test=1";
    constexpr char clock_prefix[] = "clock=";
    constexpr char weather_prefix[] = "weather=";
    constexpr char led_prefix[] = "led=";
    constexpr char display_prefix[] = "display=";
    constexpr char current_brightness_prefix[] = "current_brightness=";
    constexpr char rotation_prefix[] = "rotation=";
    constexpr char inversion_prefix[] = "invert=";
    constexpr char touch_calibration_prefix[] = "touch_calibration=";
    constexpr char power_action_prefix[] = "power_action=";
    constexpr char equalizer_prefix[] = "equalizer=";
    const char* language_code = std::strncmp(body, language_prefix,
        sizeof(language_prefix) - 1) == 0 ? body + sizeof(language_prefix) - 1 : body;
    if (std::strncmp(body, "battery=", 8) == 0) {
#if FUSIONBEAT_HAS_BATTERY_ADC
        return batterySettings(request, self->battery_, body + 8);
#else
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Battery ADC disabled");
#endif
    }
    if (std::strcmp(body, "restart=1") == 0) {
        if (self->firmware_update_active_.load(std::memory_order_acquire) ||
            self->language_install_active_.load(std::memory_order_acquire)) {
            httpd_resp_set_status(request, "409 Conflict");
            return httpd_resp_sendstr(request, "Installation in progress");
        }
        command.kind = app::CommandKind::Restart;
        response = "Restart queued";
    } else if (std::strcmp(body, clock_tts_test) == 0) {
        command.kind = app::CommandKind::TestClockTts;
        response = "Clock TTS test queued";
    } else if (std::strncmp(body, clock_tts_prefix,
                            sizeof(clock_tts_prefix) - 1) == 0) {
        char* values[5]{};
        values[0] = body + sizeof(clock_tts_prefix) - 1;
        for (size_t index = 1; index < std::size(values); ++index) {
            values[index] = std::strchr(values[index - 1], '\n');
            if (!values[index]) {
                return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                           "Incomplete clock TTS setting");
            }
            *values[index]++ = '\0';
        }
        if (std::strchr(values[4], '\n')) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid clock TTS setting");
        }
        char* interval_end = nullptr;
        char* from_end = nullptr;
        char* to_end = nullptr;
        const long interval = std::strtol(values[1], &interval_end, 10);
        const long quiet_from = std::strtol(values[3], &from_end, 10);
        const long quiet_to = std::strtol(values[4], &to_end, 10);
        command.kind = app::CommandKind::SetClockTtsSettings;
        command.clock_tts.enabled = std::strcmp(values[0], "1") == 0;
        command.clock_tts.interval_minutes = static_cast<uint16_t>(interval);
        command.clock_tts.quiet_hours_enabled =
            std::strcmp(values[2], "1") == 0;
        command.clock_tts.quiet_from_minutes =
            static_cast<uint16_t>(quiet_from);
        command.clock_tts.quiet_to_minutes =
            static_cast<uint16_t>(quiet_to);
        if ((std::strcmp(values[0], "0") && std::strcmp(values[0], "1")) ||
            (std::strcmp(values[2], "0") && std::strcmp(values[2], "1")) ||
            !interval_end || *interval_end || !from_end || *from_end ||
            !to_end || *to_end || interval < 1 || interval > 1440 ||
            quiet_from < 0 || quiet_from >= 1440 ||
            quiet_to < 0 || quiet_to >= 1440 ||
            !validClockTtsSettings(command.clock_tts)) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid clock TTS setting");
        }
        response = "Clock TTS settings queued";
    } else if (std::strncmp(body, rotation_prefix,
                            sizeof(rotation_prefix) - 1) == 0) {
        const char* enabled = body + sizeof(rotation_prefix) - 1;
        if (std::strcmp(enabled, "0") && std::strcmp(enabled, "1")) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid display rotation setting");
        }
        command.kind = app::CommandKind::SetDisplayRotation;
        command.enabled = std::strcmp(enabled, "1") == 0;
        response = "Display rotation queued";
    } else if (std::strncmp(body, inversion_prefix,
                            sizeof(inversion_prefix) - 1) == 0) {
        const char* enabled = body + sizeof(inversion_prefix) - 1;
        if (std::strcmp(enabled, "0") && std::strcmp(enabled, "1")) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid display inversion setting");
        }
        command.kind = app::CommandKind::SetDisplayInversion;
        command.enabled = std::strcmp(enabled, "1") == 0;
        response = "Display inversion queued";
    } else if (std::strncmp(body, touch_calibration_prefix,
                            sizeof(touch_calibration_prefix) - 1) == 0) {
        const char* action = body + sizeof(touch_calibration_prefix) - 1;
        if (!hal::Xpt2046Touch::calibrationStatus().available) {
            httpd_resp_set_status(request, "409 Conflict");
            return httpd_resp_sendstr(request,
                                      "Touch calibration is unavailable");
        }
        if (std::strcmp(action, "start") == 0) {
            command.kind = app::CommandKind::StartTouchCalibration;
            response = "Touch calibration queued";
        } else if (std::strcmp(action, "reset") == 0) {
            command.kind = app::CommandKind::ResetTouchCalibration;
            response = "Touch calibration reset queued";
        } else {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid touch calibration action");
        }
    } else if (std::strncmp(body, power_action_prefix,
                            sizeof(power_action_prefix) - 1) == 0) {
        const char* value = body + sizeof(power_action_prefix) - 1;
        if (!parsePowerButtonAction(value, command.power_button_action)) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid power button action");
        }
        command.kind = app::CommandKind::SetPowerButtonAction;
        response = "Power button action queued";
    } else if (std::strncmp(body, current_brightness_prefix,
                            sizeof(current_brightness_prefix) - 1) == 0) {
        const char* value =
            body + sizeof(current_brightness_prefix) - 1;
        char* end = nullptr;
        const long brightness = std::strtol(value, &end, 10);
        if (!end || *end || brightness < 1 || brightness > 100) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid current brightness");
        }
        command.kind = app::CommandKind::SetCurrentDisplayBrightness;
        command.display_brightness_percent =
            static_cast<uint8_t>(brightness);
        response = "Current display brightness queued";
    } else if (std::strncmp(body, display_prefix,
                            sizeof(display_prefix) - 1) == 0) {
        char* values[4]{};
        values[0] = body + sizeof(display_prefix) - 1;
        for (size_t index = 1; index < std::size(values); ++index) {
            values[index] = std::strchr(values[index - 1], '\n');
            if (!values[index])
                return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                           "Incomplete display setting");
            *values[index]++ = '\0';
        }
        if (char* flags = std::strchr(values[3], '\n')) {
            *flags++ = '\0';
            const size_t size = std::strlen(flags);
            if ((size != 3 && size != 5) ||
                (size == 5 && (flags[3] != '\n' || flags[4] < '0' || flags[4] > '2')) ||
                flags[1] != '\n' ||
                (flags[0] != '0' && flags[0] != '1') ||
                (flags[2] != '0' && flags[2] != '1'))
                return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                           "Invalid screensaver settings");
            command.screensaver_idle_only = flags[0] == '1';
            command.screensaver_move = flags[2] == '1';
            command.screensaver_font = size == 5 ? static_cast<uint8_t>(flags[4] - '0')
                                                  : self->settings_.snapshot().screensaver_font;
        } else {
            // Older WebUI clients send only the four display values.
            const auto previous = self->settings_.snapshot();
            command.screensaver_idle_only = previous.screensaver_idle_only;
            command.screensaver_move = previous.screensaver_move;
            command.screensaver_font = previous.screensaver_font;
        }
        const long brightness = std::strtol(values[0], nullptr, 10);
        const long dim = std::strtol(values[1], nullptr, 10);
        const long dim_timeout = std::strtol(values[2], nullptr, 10);
        const long screensaver = std::strtol(values[3], nullptr, 10);
        if (brightness < 0 || brightness > 100 || dim < 0 || dim > 100 ||
            dim_timeout < 0 || dim_timeout > UINT16_MAX ||
            screensaver < 0 || screensaver > UINT16_MAX ||
            !validDisplaySettings(brightness, dim, dim_timeout, screensaver)) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid display setting");
        }
        command.kind = app::CommandKind::SetDisplaySettings;
        command.display_brightness_percent = static_cast<uint8_t>(brightness);
        command.display_dim_percent = static_cast<uint8_t>(dim);
        command.display_dim_timeout_seconds = static_cast<uint16_t>(dim_timeout);
        command.screensaver_timeout_seconds = static_cast<uint16_t>(screensaver);
        response = "Display settings queued";
    } else if (std::strncmp(body, equalizer_prefix,
                            sizeof(equalizer_prefix) - 1) == 0) {
        char* values[11]{};
        values[0] = body + sizeof(equalizer_prefix) - 1;
        size_t value_count = 1;
        while (value_count < std::size(values)) {
            char* separator = std::strchr(values[value_count - 1], '\n');
            if (!separator) break;
            *separator = '\0';
            values[value_count++] = separator + 1;
        }
        if ((value_count != 6 && value_count != 11) ||
            std::strchr(values[value_count - 1], '\n'))
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid equalizer setting");
        const long preset = std::strtol(values[0], nullptr, 10);
        command.kind = app::CommandKind::SetEqualizer;
        command.equalizer = self->settings_.snapshot().equalizer;
        command.equalizer.preset = static_cast<app::EqualizerPreset>(preset);
        for (size_t band = 0; band < app::kEqualizerBandCount; ++band) {
            const long gain = std::strtol(values[band + 1], nullptr, 10);
            if (gain < -12 || gain > 12)
                return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                           "Invalid equalizer gain");
            command.equalizer.bands_db[band] = static_cast<int8_t>(gain);
        }
        if (value_count == 11) {
            for (size_t band = 0; band < app::kEqualizerBandCount; ++band) {
                const long gain = std::strtol(values[band + 6], nullptr, 10);
                if (gain < -12 || gain > 12)
                    return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                               "Invalid custom equalizer gain");
                command.equalizer.custom_bands_db[band] =
                    static_cast<int8_t>(gain);
            }
        } else if (command.equalizer.preset == app::EqualizerPreset::Custom) {
            for (size_t band = 0; band < app::kEqualizerBandCount; ++band)
                command.equalizer.custom_bands_db[band] =
                    command.equalizer.bands_db[band];
        }
        if (preset < 0 || preset >= static_cast<long>(app::EqualizerPreset::Count) ||
            !app::validEqualizerSettings(command.equalizer))
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid equalizer setting");
        response = "Equalizer settings queued";
    } else if (std::strncmp(body, led_prefix, sizeof(led_prefix) - 1) == 0) {
        char* values[5]{};
        values[0] = body + sizeof(led_prefix) - 1;
        for (size_t index = 1; index < std::size(values); ++index) {
            values[index] = std::strchr(values[index - 1], '\n');
            if (!values[index]) {
                return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                           "Incomplete LED setting");
            }
            *values[index]++ = '\0';
        }
        if (std::strchr(values[4], '\n')) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid LED setting");
        }
        command.kind = app::CommandKind::SetLedStripSettings;
        command.led_strip.enabled = std::strcmp(values[0], "1") == 0;
        command.led_strip.screensaver_enabled = std::strcmp(values[1], "1") == 0;
        const long effect = std::strtol(values[2], nullptr, 10);
        const long brightness = std::strtol(values[3], nullptr, 10);
        const long count = std::strtol(values[4], nullptr, 10);
        command.led_strip.effect = static_cast<app::LedStripEffect>(effect);
        command.led_strip.brightness_percent = static_cast<uint8_t>(brightness);
        command.led_strip.led_count = static_cast<uint16_t>(count);
        if ((std::strcmp(values[0], "0") && std::strcmp(values[0], "1")) ||
            (std::strcmp(values[1], "0") && std::strcmp(values[1], "1")) ||
            effect < 0 || effect >= static_cast<long>(app::LedStripEffect::Count) ||
            brightness < 0 || brightness > 100 || count < 1 || count > UINT16_MAX ||
            !validLedStripSettings(command.led_strip)) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid LED setting");
        }
        response = "LED settings queued";
    } else if (std::strncmp(body, "weather_units=", 14) == 0) {
        const char* units = body + 14;
        using app::ui_contract::WeatherUnits;
        if (std::strcmp(units, "auto") == 0) command.weather_units = WeatherUnits::Automatic;
        else if (std::strcmp(units, "metric") == 0) command.weather_units = WeatherUnits::Metric;
        else if (std::strcmp(units, "us") == 0) command.weather_units = WeatherUnits::US;
        else if (std::strcmp(units, "ru") == 0) command.weather_units = WeatherUnits::RU;
        else return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid weather units");
        command.kind = app::CommandKind::SetWeatherUnits;
        response = "Weather units queued";
    } else if (std::strncmp(body, weather_prefix, sizeof(weather_prefix) - 1) == 0) {
        char* country_code = body + sizeof(weather_prefix) - 1;
        char* location = std::strchr(country_code, '\n');
        if (location) {
            *location++ = '\0';
        } else {
            location = country_code;
            country_code = body + used;
            *country_code = '\0';
        }
        if (!app::validWeatherCountryCode(country_code) ||
            !validWeatherQuery(location) || std::strchr(location, '\n')) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid weather location");
        }
        command.kind = app::CommandKind::SetWeatherLocation;
        std::snprintf(command.weather_country_code,
                      sizeof(command.weather_country_code), "%s", country_code);
        std::snprintf(command.weather_location,
                      sizeof(command.weather_location), "%s", location);
        response = "Weather location lookup queued";
    } else if (std::strncmp(body, clock_prefix, sizeof(clock_prefix) - 1) == 0) {
        char* server = body + sizeof(clock_prefix) - 1;
        char* zone = std::strchr(server, '\n');
        if (!zone) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                               "Missing time zone");
        *zone++ = '\0';
        char* format = std::strchr(zone, '\n');
        if (!format) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                                 "Missing clock format");
        *format++ = '\0';
        if (std::strchr(format, '\n') || !validNtpServer(server) ||
            !app::findTimeZone(zone) || !parseClockFormat(format, command.clock_format)) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid clock setting");
        }
        command.kind = app::CommandKind::SetClockSettings;
        std::snprintf(command.ntp_server, sizeof(command.ntp_server), "%s", server);
        std::snprintf(command.time_zone, sizeof(command.time_zone), "%s", zone);
        response = "Clock settings queued";
    } else if (std::strncmp(body, theme_automatic_prefix,
                            sizeof(theme_automatic_prefix) - 1) == 0) {
        const char* enabled = body + sizeof(theme_automatic_prefix) - 1;
        if (std::strcmp(enabled, "0") && std::strcmp(enabled, "1")) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid automatic theme setting");
        }
        command.kind = app::CommandKind::SetAutomaticTheme;
        command.enabled = std::strcmp(enabled, "1") == 0;
        response = "Automatic theme change queued";
    } else if (std::strncmp(body, brightness_automatic_prefix,
                            sizeof(brightness_automatic_prefix) - 1) == 0) {
        const char* enabled = body + sizeof(brightness_automatic_prefix) - 1;
        if (std::strcmp(enabled, "0") && std::strcmp(enabled, "1")) {
            return httpd_resp_send_err(
                request, HTTPD_400_BAD_REQUEST,
                "Invalid automatic brightness setting");
        }
        command.kind = app::CommandKind::SetAutomaticBrightness;
        command.enabled = std::strcmp(enabled, "1") == 0;
        response = "Automatic brightness change queued";
    } else if (std::strncmp(body, namedays_prefix,
                            sizeof(namedays_prefix) - 1) == 0) {
        const char* enabled = body + sizeof(namedays_prefix) - 1;
        if (std::strcmp(enabled, "0") && std::strcmp(enabled, "1")) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Invalid name-day setting");
        }
        if (std::strcmp(enabled, "1") == 0 &&
            !self->namedays_.snapshot().available) {
            httpd_resp_set_status(request, "409 Conflict");
            return httpd_resp_sendstr(request,
                                      "No valid name-day calendar installed");
        }
        command.kind = app::CommandKind::SetNamedaysEnabled;
        command.enabled = std::strcmp(enabled, "1") == 0;
        response = "Name-day setting queued";
    } else if (std::strncmp(body, theme_prefix, sizeof(theme_prefix) - 1) == 0) {
        const char* theme_code = body + sizeof(theme_prefix) - 1;
        command.kind = app::CommandKind::SetTheme;
        if (std::strcmp(theme_code, "dark") == 0) command.theme = app::ThemeMode::Dark;
        else if (std::strcmp(theme_code, "light") == 0) command.theme = app::ThemeMode::Light;
        else return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown theme");
        response = "Theme change queued";
    } else {
        app::LanguageIndex language_index{};
        if (std::strcmp(language_code, "english") == 0) {
            language_index = app::kEnglishLanguage;
        } else if (std::strcmp(language_code, "user") == 0) {
            language_index = app::kUserLanguage;
        } else if (!self->languages_.find(language_code, language_index)) {
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Language is not installed");
        }
        command.kind = app::CommandKind::SetLanguage;
        command.language_index = language_index;
        response = "Language change queued";
    }
    if (!app::post_command(command)) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Settings queue is full");
    }
    noCache(request);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, response);
}

esp_err_t PlaylistWeb::installLanguage(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Language", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "Language package header required");
    }
    if (!request->content_len || request->content_len > app::kMaximumLanguagePackageBytes) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Language package must be 1-98304 bytes");
    }
    if (self->station_manager_active_.load(std::memory_order_acquire) ||
        self->firmware_update_active_.load(std::memory_order_acquire) ||
        self->language_install_active_.load(std::memory_order_acquire)) {
        httpd_resp_set_status(request, "409 Conflict");
        return httpd_resp_sendstr(request,
                                  "Another maintenance operation is active");
    }
    char* body = static_cast<char*>(heap_caps_malloc(request->content_len + 1,
                                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) body = static_cast<char*>(std::malloc(request->content_len + 1));
    if (!body) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                           "Not enough memory for language package");
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, body + used, request->content_len - used);
        if (received <= 0) {
            std::free(body);
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                       "Language package upload interrupted");
        }
        used += static_cast<size_t>(received);
    }
    body[used] = '\0';

    app::Command session{};
    session.kind = app::CommandKind::LanguageInstallSession;
    session.enabled = true;
    if (!app::post_command(session)) {
        std::free(body);
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Player busy");
    }
    for (size_t attempt = 0; attempt < 200 &&
         !self->language_install_ready_.load(std::memory_order_acquire);
         ++attempt) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!self->language_install_active_.load(std::memory_order_acquire) ||
        !self->language_install_ready_.load(std::memory_order_acquire)) {
        session.enabled = false;
        app::post_command(session);
        std::free(body);
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(
            request, "Audio path did not stop safely for language install");
    }
    // Let LVGL present the maintenance overlay before parsing the large JSON
    // document and committing it atomically to LittleFS.
    vTaskDelay(pdMS_TO_TICKS(200));

    char code[app::kLanguageCodeCapacity]{};
    char error[128]{};
    const app::LanguagePackageResult result = self->languages_.installPackage(
        body, used, code, sizeof(code), error, sizeof(error));
    std::free(body);
    if (result != app::LanguagePackageResult::Ok) {
        session.enabled = false;
        app::post_command(session);
        if (result == app::LanguagePackageResult::CapacityReached) {
            httpd_resp_set_status(request, "409 Conflict");
            return httpd_resp_sendstr(request, error);
        }
        if (result == app::LanguagePackageResult::StorageError) {
            return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, error);
        }
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, error);
    }
    noCache(request);
    httpd_resp_set_status(request, "201 Created");
    char response[96];
    std::snprintf(response, sizeof(response),
                  "Language %s installed; FusionBeat is restarting", code);
    const esp_err_t sent = httpd_resp_sendstr(request, response);
    // Keep the maintenance overlay and the audio path quiescent until reset.
    // The saved SmartStart state was deliberately not changed by this session,
    // so the player resumes its previous intent after boot in the new language.
    vTaskDelay(pdMS_TO_TICKS(700));
    esp_restart();
    return sent;
}

esp_err_t PlaylistWeb::languageTemplate(httpd_req_t* request) {
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    httpd_resp_set_hdr(request, "Content-Disposition",
                       "attachment; filename=FusionBeat-language-template.json");
    if (httpd_resp_sendstr_chunk(request,
            "{\n  \"schema\": 1,\n  \"code\": \"xx\",\n  \"name\": \"Language name\",\n  \"country\": \"XX\",\n  \"translations\": {\n") != ESP_OK) {
        return ESP_FAIL;
    }
    constexpr size_t text_count = static_cast<size_t>(app::TextId::Count);
    for (size_t i = 0; i < text_count; ++i) {
        if (httpd_resp_sendstr_chunk(request, "    ") != ESP_OK ||
            sendJsonString(request, app::textTag(static_cast<app::TextId>(i))) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ": ") != ESP_OK ||
            sendJsonString(request, app::builtinText(app::BuiltinLanguage::English,
                                                     static_cast<app::TextId>(i))) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, i + 1 < text_count ? ",\n" : "\n") != ESP_OK) {
            return ESP_FAIL;
        }
    }
    if (httpd_resp_sendstr_chunk(request, "  }\n}\n") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::installNamedays(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Namedays", marker,
                                    sizeof(marker)) != ESP_OK ||
        std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "Name-day package header required");
    }
    if (!request->content_len ||
        request->content_len > app::kMaximumNamedayPackageBytes) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Name-day package must be 1-32768 bytes");
    }
    char* body = static_cast<char*>(heap_caps_malloc(
        request->content_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) body = static_cast<char*>(std::malloc(request->content_len + 1));
    if (!body) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Not enough memory for name-day package");
    }
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(
            request, body + used, request->content_len - used);
        if (received <= 0) {
            std::free(body);
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                       "Name-day upload interrupted");
        }
        used += static_cast<size_t>(received);
    }
    body[used] = '\0';
    const bool was_available = self->namedays_.snapshot().available;
    char error[160]{};
    const app::NamedayPackageResult result = self->namedays_.installPackage(
        body, used, error, sizeof(error));
    std::free(body);
    if (result != app::NamedayPackageResult::Ok) {
        if (result == app::NamedayPackageResult::StorageError) {
            return httpd_resp_send_err(request,
                                       HTTPD_500_INTERNAL_SERVER_ERROR, error);
        }
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, error);
    }
    if (!was_available) self->settings_.setNamedaysEnabled(true);
    const app::NamedayInfo info = self->namedays_.snapshot();
    app::UiEvent event{};
    event.kind = app::UiEventKind::NamedaysChanged;
    event.namedays_available = info.available;
    event.namedays_enabled = self->settings_.snapshot().namedays_enabled;
    std::snprintf(event.text, sizeof(event.text), "%s", info.name);
    app::post_ui(event);
    noCache(request);
    httpd_resp_set_status(request, "201 Created");
    char response[128]{};
    std::snprintf(response, sizeof(response),
                  "Name-day calendar %s installed and active", info.name);
    return httpd_resp_sendstr(request, response);
}

esp_err_t PlaylistWeb::removeNamedays(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Namedays", marker,
                                    sizeof(marker)) != ESP_OK ||
        std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "Name-day package header required");
    }
    char error[160]{};
    const app::NamedayPackageResult result =
        self->namedays_.removePackage(error, sizeof(error));
    if (result != app::NamedayPackageResult::Ok) {
        if (result == app::NamedayPackageResult::StorageError) {
            return httpd_resp_send_err(request,
                                       HTTPD_500_INTERNAL_SERVER_ERROR, error);
        }
        return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND, error);
    }
    self->settings_.setNamedaysEnabled(false);
    app::UiEvent event{};
    event.kind = app::UiEventKind::NamedaysChanged;
    event.namedays_available = false;
    event.namedays_enabled = false;
    app::post_ui(event);
    noCache(request);
    return httpd_resp_sendstr(request, "Name-day calendar removed");
}

esp_err_t PlaylistWeb::readWifi(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const WifiSnapshot wifi = self->wifi_.snapshot();
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    char header[120];
    const int length = std::snprintf(header, sizeof(header),
        "{\"connected\":%s,\"ap\":%s,\"connecting\":%s,\"message\":",
        wifi.connected ? "true" : "false", wifi.ap_active ? "true" : "false",
        wifi.connecting ? "true" : "false");
    char localized_message[128];
    if (wifi.message_detail[0]) {
        std::snprintf(localized_message, sizeof(localized_message),
                      app::builtinText(app::BuiltinLanguage::Hungarian, wifi.message_id),
                      wifi.message_detail);
    } else {
        std::snprintf(localized_message, sizeof(localized_message), "%s",
                      app::builtinText(app::BuiltinLanguage::Hungarian, wifi.message_id));
    }
    if (httpd_resp_send_chunk(request, header, length) != ESP_OK ||
        sendJsonString(request, localized_message) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"ssid\":") != ESP_OK) return ESP_FAIL;
    wifi_ap_record_t access_point{};
    char current_ssid[33]{};
    if (wifi.connected && esp_wifi_sta_get_ap_info(&access_point) == ESP_OK) {
        std::memcpy(current_ssid, access_point.ssid, sizeof(access_point.ssid));
    }
    if (sendJsonString(request, current_ssid) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"networks\":[") != ESP_OK) return ESP_FAIL;
    for (uint8_t i = 0; i < wifi.count; ++i) {
        if (i && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
        if (httpd_resp_sendstr_chunk(request, "{\"ssid\":") != ESP_OK ||
            sendJsonString(request, wifi.networks[i].ssid) != ESP_OK) return ESP_FAIL;
        char suffix[64];
        const int size = std::snprintf(suffix, sizeof(suffix), ",\"rssi\":%d,\"secure\":%s}",
                                       wifi.networks[i].rssi,
                                       wifi.networks[i].secure ? "true" : "false");
        if (httpd_resp_send_chunk(request, suffix, size) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "],\"saved\":[") != ESP_OK) return ESP_FAIL;
    for (uint8_t i = 0; i < wifi.saved_count; ++i) {
        if (i && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
        if (httpd_resp_sendstr_chunk(request, "{\"ssid\":") != ESP_OK ||
            sendJsonString(request, wifi.saved[i].ssid) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, wifi.saved[i].own
                ? ",\"source\":\"FusionBeat\"}" : ",\"source\":\"Edge\"}") != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "]}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::connectWifi(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const bool was_connected = self->wifi_.snapshot().connected;
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Wifi", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Wi-Fi setup header required");
    }
    if (request->content_len == 0 || request->content_len > 97) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi request");
    }
    char body[98]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, body + used, request->content_len - used);
        if (received <= 0) return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                                       "Wi-Fi request interrupted");
        used += static_cast<size_t>(received);
    }
    if (std::strlen(body) != used) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "NUL in Wi-Fi request");
    }
    char* password = std::strchr(body, '\n');
    if (!password) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Missing password field");
    *password++ = '\0';
    if (!self->wifi_.submit(body, password)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid SSID/password or eight saved networks already exist");
    }
    if (was_connected && !app::post_command({app::CommandKind::WifiReconfigure})) {
        self->wifi_.cancelPending();
        std::memset(body, 0, sizeof(body));
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Wi-Fi switch queue is full");
    }
    std::memset(body, 0, sizeof(body));
    noCache(request);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Connection queued");
}

esp_err_t PlaylistWeb::scanWifi(httpd_req_t* request) {
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Wifi", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Wi-Fi setup header required");
    }
    if (!app::post_command({app::CommandKind::ScanWifi})) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Scan queue is full");
    }
    noCache(request);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Scan queued");
}

esp_err_t PlaylistWeb::importWifi(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    noCache(request);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Wifi", marker, sizeof(marker)) != ESP_OK ||
        std::strcmp(marker, "1") != 0)
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Wi-Fi setup header required");
    constexpr size_t limit = 8 * (32 + 1 + 63 + 1) - 1;
    const size_t size = request->content_len;
    if (!size || size > limit) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi data");
    auto* data = static_cast<char*>(heap_caps_malloc(size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!data) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Not enough memory");
    size_t used = 0, added = 0;
    while (used < size) {
        const int n = httpd_req_recv(request, data + used, size - used);
        if (n <= 0) break;
        used += static_cast<size_t>(n);
    }
    data[used] = 0;
    auto result = WifiImportResult::Invalid;
    if (used == size && std::strlen(data) == size)
        result = self->wifi_.importNetworks(data, added);
    std::memset(data, 0, size + 1);
    heap_caps_free(data);
    if (used != size) return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "Incomplete import");
    if (result == WifiImportResult::Invalid)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi data");
    if (result == WifiImportResult::StorageError)
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save networks");
    if (result == WifiImportResult::Busy || result == WifiImportResult::Full) {
        httpd_resp_set_status(request, "409 Conflict");
        return httpd_resp_sendstr(request, result == WifiImportResult::Busy ? "busy" : "full");
    }
    char response[24]{};
    std::snprintf(response, sizeof(response), "{\"added\":%u}", static_cast<unsigned>(added));
    httpd_resp_set_type(request, "application/json");
    return httpd_resp_sendstr(request, response);
}

esp_err_t PlaylistWeb::forgetWifi(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Wifi", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Wi-Fi setup header required");
    }
    if (request->content_len == 0 || request->content_len > 32) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid SSID");
    }
    char ssid[33]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, ssid + used, request->content_len - used);
        if (received <= 0) return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                                       "Wi-Fi request interrupted");
        used += static_cast<size_t>(received);
    }
    if (std::strlen(ssid) != used) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid SSID");
    const WifiForgetResult result = self->wifi_.forget(ssid);
    std::memset(ssid, 0, sizeof(ssid));
    if (result == WifiForgetResult::NotFound) {
        return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND, "Saved network not found");
    }
    if (result == WifiForgetResult::Busy) {
        httpd_resp_set_status(request, "409 Conflict");
        return httpd_resp_sendstr(request, "Wi-Fi connection in progress; try again shortly");
    }
    if (result == WifiForgetResult::StorageError) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Could not save Wi-Fi settings");
    }
    noCache(request);
    return httpd_resp_sendstr(request, "Network forgotten; reboot to test AP if still connected");
}

esp_err_t PlaylistWeb::readPlaylist(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    noCache(request);
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    FILE* file = std::fopen(kPlaylist, "rb");
    if (!file) file = std::fopen(kLegacyPlaylist, "rb");
    esp_err_t result = sendExportPlaylist(request, file, self->favorites_,
                                          self->loudness_profiles_);
    if (file) std::fclose(file);
    if (result == ESP_OK) result = httpd_resp_send_chunk(request, nullptr, 0);
    return result;
}

esp_err_t PlaylistWeb::readStations(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    noCache(request);
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    char chunk[1024];
    size_t used = 0;
    char station_name[96];
    const size_t station_count = self->playlist_names_.count();
    for (size_t index = 0; index < station_count; ++index) {
        if (!self->playlist_names_.copyName(index, station_name,
                                            sizeof(station_name))) continue;
        char line[112];
        const int length = std::snprintf(line, sizeof(line), "%u\t%s\n",
                                         static_cast<unsigned>(index + 1), station_name);
        if (length <= 0 || static_cast<size_t>(length) >= sizeof(line)) continue;
        if (used + static_cast<size_t>(length) > sizeof(chunk)) {
            const esp_err_t sent = httpd_resp_send_chunk(request, chunk, used);
            if (sent != ESP_OK) return sent;
            used = 0;
        }
        std::memcpy(chunk + used, line, static_cast<size_t>(length));
        used += static_cast<size_t>(length);
    }
    if (used && httpd_resp_send_chunk(request, chunk, used) != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::readPlayer(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    if (httpd_req_get_url_query_len(request)) {
        char query[48], value[16];
        if (httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK &&
            httpd_query_key_value(query, "cover", value, sizeof(value)) == ESP_OK) {
            char url[media::AlbumArtworkService::kCoverUrlSize];
            noCache(request);
            if (!self->artwork_.copyWebCoverUrl(std::strtoul(value, nullptr, 10), url) ||
                std::strncmp(url, "https://", 8) || std::strpbrk(url, "\r\n"))
                return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND, "Cover unavailable");
            httpd_resp_set_status(request, "302 Found");
            httpd_resp_set_hdr(request, "Location", url);
            return httpd_resp_send(request, nullptr, 0);
        }
    }
    PlayerSnapshot state = self->playerSnapshot();
    // The controller's compatibility updates arrive even before the first
    // complete UI event set, so keep these scalar values authoritative.
    if (!state.generation) {
        state.station_number = self->station_number_.load(std::memory_order_acquire);
    }
    // SourceChanged travels through the bounded UI event queue, while the
    // player list is read directly. If that event was coalesced under load,
    // station_total can be stale although playback and the list are healthy.
    state.station_total = static_cast<uint16_t>(std::min<size_t>(
        self->playerListCount(state), UINT16_MAX));
    state.volume_percent = self->volume_percent_.load(std::memory_order_acquire);
    state.muted = self->muted_.load(std::memory_order_acquire);
    const DeviceSettingsSnapshot device_settings = self->settings_.snapshot();
    const bool playing = self->playing_.load(std::memory_order_acquire);
    const char* source = state.source == app::ui_contract::MediaSource::Sd ? "sd" :
                         state.source == app::ui_contract::MediaSource::Dlna ? "dlna" :
                         state.source == app::ui_contract::MediaSource::Bluetooth ? "bluetooth" : "web";
    const char* output = state.output == app::ui_contract::AudioOutput::DacOnly ? "dac" :
                         state.output == app::ui_contract::AudioOutput::BluetoothOnly ? "bluetooth" : "both";
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    char prefix[768];
    const int prefix_size = std::snprintf(
                  prefix, sizeof(prefix),
                  "{\"ready\":%s,\"playing\":%s,\"paused\":%s,\"standby\":%s,"
                  "\"station\":%u,\"count\":%u,\"volume\":%u,\"muted\":%s,"
                  "\"shuffle\":%s,\"repeat\":%u,\"favorite\":%s,"
                  "\"source\":\"%s\",\"output\":\"%s\",\"hasBluetooth\":%s,"
                  "\"positionMs\":%lu,\"durationMs\":%lu,\"buffer\":%u,"
                  "\"sampleRate\":%lu,\"bitrate\":%lu,\"bits\":%u,\"channels\":%u,"
                  "\"wifiConnected\":%s,\"wifiRssi\":%d,\"station_manager\":%s,"
                  "\"coverRevision\":%lu,\"playlistRevision\":%lu,\"logoRevision\":%lu,"
                  "\"powerButtonAction\":\"%s\","
                  "\"stationName\":",
                  self->ready_.load(std::memory_order_acquire) ? "true" : "false",
                  playing ? "true" : "false",
                  state.playback == app::Playback::Paused ? "true" : "false",
                  state.standby ? "true" : "false",
                  static_cast<unsigned>(state.station_number),
                  static_cast<unsigned>(state.station_total),
                  static_cast<unsigned>(state.volume_percent),
                  state.muted ? "true" : "false",
                  state.shuffle ? "true" : "false",
                  static_cast<unsigned>(state.repeat),
                  state.favorite ? "true" : "false", source, output,
                  board::kHasBluetooth ? "true" : "false",
                  static_cast<unsigned long>(state.position_ms),
                  static_cast<unsigned long>(state.duration_ms),
                  static_cast<unsigned>(state.pcm_percent),
                  static_cast<unsigned long>(state.sample_rate_hz),
                  static_cast<unsigned long>(state.bitrate_bps),
                  static_cast<unsigned>(state.bits_per_sample),
                  static_cast<unsigned>(state.channels),
                  state.wifi_connected ? "true" : "false",
                  state.wifi_rssi_dbm,
                  self->station_manager_active_.load(std::memory_order_acquire) &&
                      app::station_manager_presented()
                      ? "true" : "false",
                  static_cast<unsigned long>(self->artwork_.webCoverRevision()),
                  static_cast<unsigned long>(self->playlist_revision_.load()),
                  static_cast<unsigned long>(self->logo_revision_),
                  powerButtonActionCode(device_settings.power_button_action));
    char logo_station[96]{};
    if (state.source == app::ui_contract::MediaSource::Web && state.station_number) {
        self->playlist_names_.copyName(state.station_number - 1, logo_station,
                                       sizeof(logo_station));
    }
    if (prefix_size <= 0 || static_cast<size_t>(prefix_size) >= sizeof(prefix) ||
        httpd_resp_send_chunk(request, prefix, prefix_size) != ESP_OK ||
        sendJsonString(request, state.station_name) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"logoStation\":") != ESP_OK ||
        sendJsonString(request, logo_station) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"artist\":") != ESP_OK ||
        sendJsonString(request, state.artist) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"title\":") != ESP_OK ||
        sendJsonString(request, state.title) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"codec\":") != ESP_OK ||
        sendJsonString(request, state.codec) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"wifiSsid\":") != ESP_OK ||
        sendJsonString(request, state.wifi_ssid) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"wifiIp\":") != ESP_OK ||
        sendJsonString(request, state.wifi_ip) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, "}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::readPlayerList(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const PlayerSnapshot state = self->playerSnapshot();
    size_t page = 1;
    size_t limit = 12;
    char query[96]{};
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) == ESP_OK) {
        char value[16]{};
        if (httpd_query_key_value(query, "page", value, sizeof(value)) == ESP_OK)
            page = std::max<size_t>(1, std::strtoul(value, nullptr, 10));
        if (httpd_query_key_value(query, "limit", value, sizeof(value)) == ESP_OK)
            limit = std::clamp<size_t>(std::strtoul(value, nullptr, 10), 1, 512);
    }
    const size_t count = self->playerListCount(state);
    const size_t pages = count ? (count + limit - 1) / limit : 1;
    page = std::min(page, pages);
    const size_t first = (page - 1) * limit;
    const size_t end = std::min(count, first + limit);

    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    char header[160];
    const int header_size = std::snprintf(
        header, sizeof(header),
        "{\"page\":%u,\"pages\":%u,\"limit\":%u,\"count\":%u,\"active\":%u,\"items\":[",
        static_cast<unsigned>(page), static_cast<unsigned>(pages),
        static_cast<unsigned>(limit), static_cast<unsigned>(count),
        static_cast<unsigned>(state.station_number));
    if (header_size <= 0 || static_cast<size_t>(header_size) >= sizeof(header) ||
        httpd_resp_send_chunk(request, header, header_size) != ESP_OK) return ESP_FAIL;
    char name[192]{};
    for (size_t index = first; index < end; ++index) {
        name[0] = '\0';
        char artist[128]{};
        uint32_t duration = 0;
        if (state.source == app::ui_contract::MediaSource::Web) {
            self->playlist_names_.copyName(index, name, sizeof(name));
        } else if (state.source == app::ui_contract::MediaSource::Sd &&
                   self->sd_playlist_names_) {
            self->sd_playlist_names_->copyName(index, name, sizeof(name));
        } else if (state.source == app::ui_contract::MediaSource::Dlna) {
            dlna::PlaybackTrack track{};
            if (self->dlna_.copyQueueTrack(index, track)) {
                std::snprintf(name, sizeof(name), "%s", track.title);
                std::snprintf(artist, sizeof(artist), "%s", track.artist);
                duration = track.duration_ms;
            }
        }
        if (index != first && httpd_resp_sendstr_chunk(request, ",") != ESP_OK)
            return ESP_FAIL;
        char item[96];
        const int item_size = std::snprintf(item, sizeof(item),
                                            "{\"number\":%u,\"durationMs\":%lu,\"name\":",
                                            static_cast<unsigned>(index + 1),
                                            static_cast<unsigned long>(duration));
        if (item_size <= 0 || static_cast<size_t>(item_size) >= sizeof(item) ||
            httpd_resp_send_chunk(request, item, item_size) != ESP_OK ||
            sendJsonString(request, name) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"artist\":") != ESP_OK ||
            sendJsonString(request, artist) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, "}") != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "]}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::controlPlayer(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Player", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Player header required");
    }
    if (request->content_len == 0 || request->content_len > 63) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid player command");
    }
    char action[64]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, action + used, request->content_len - used);
        if (received <= 0) {
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "Player command interrupted");
        }
        used += static_cast<size_t>(received);
    }
    if (!self->ready_.load(std::memory_order_acquire)) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Radio unavailable");
    }
    app::Command command{};
    if (std::strcmp(action, "toggle") == 0) command.kind = app::CommandKind::ToggleRadio;
    else if (std::strcmp(action, "prev") == 0) command.kind = app::CommandKind::PreviousStation;
    else if (std::strcmp(action, "next") == 0) command.kind = app::CommandKind::NextStation;
    else if (std::strcmp(action, "mute") == 0) command.kind = app::CommandKind::ToggleMute;
    else if (std::strcmp(action, "favorite") == 0) command.kind = app::CommandKind::ToggleFavorite;
    else if (std::strcmp(action, "shuffle") == 0) command.kind = app::CommandKind::ToggleShuffle;
    else if (std::strcmp(action, "repeat") == 0) command.kind = app::CommandKind::CycleRepeat;
    else if (std::strcmp(action, "power") == 0) command.kind = app::CommandKind::PowerButtonPressed;
    else if (std::strcmp(action, "standby") == 0) command.kind = app::CommandKind::ToggleStandby;
    else if (std::strncmp(action, "volume:", 7) == 0) {
        char* end = nullptr;
        const long volume = std::strtol(action + 7, &end, 10);
        if (!end || *end || volume < 0 || volume > 100)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid volume");
        command.kind = app::CommandKind::SetVolume;
        command.volume_percent = static_cast<uint8_t>(volume);
    } else if (std::strncmp(action, "seek:", 5) == 0) {
        char* end = nullptr;
        const unsigned long position = std::strtoul(action + 5, &end, 10);
        if (!end || *end)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid seek position");
        command.kind = app::CommandKind::SeekPlayback;
        command.position_ms = position;
    } else if (std::strncmp(action, "source:", 7) == 0) {
        command.kind = app::CommandKind::SetSource;
        const char* value = action + 7;
        if (std::strcmp(value, "web") == 0) command.media_source = app::ui_contract::MediaSource::Web;
        else if (std::strcmp(value, "sd") == 0) command.media_source = app::ui_contract::MediaSource::Sd;
        else if (std::strcmp(value, "dlna") == 0) command.media_source = app::ui_contract::MediaSource::Dlna;
        else if (std::strcmp(value, "bluetooth") == 0) command.media_source = app::ui_contract::MediaSource::Bluetooth;
        else return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid media source");
    } else if (std::strncmp(action, "output:", 7) == 0) {
        command.kind = app::CommandKind::SetAudioOutput;
        const char* value = action + 7;
        if (std::strcmp(value, "both") == 0) command.audio_output = app::ui_contract::AudioOutput::DacAndBluetooth;
        else if (std::strcmp(value, "dac") == 0) command.audio_output = app::ui_contract::AudioOutput::DacOnly;
        else if (std::strcmp(value, "bluetooth") == 0) command.audio_output = app::ui_contract::AudioOutput::BluetoothOnly;
        else return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid audio output");
        if (!board::kHasBluetooth && command.audio_output != app::ui_contract::AudioOutput::DacOnly)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Bluetooth output unavailable");
    } else if (std::strncmp(action, "play:", 5) == 0 && action[5] >= '0' && action[5] <= '9') {
        char* end = nullptr;
        const unsigned long number = std::strtoul(action + 5, &end, 10);
        const PlayerSnapshot state = self->playerSnapshot();
        const size_t available = self->playerListCount(state);
        if (!end || *end != '\0' || number == 0 ||
            number > available) {
            ESP_LOGW(kTag,
                     "player selection rejected: requested=%lu available=%u source=%u snapshot_total=%u",
                     number, static_cast<unsigned>(available),
                     static_cast<unsigned>(state.source),
                     static_cast<unsigned>(state.station_total));
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Station is not active");
        }
        command.kind = app::CommandKind::PlayStation;
        command.media_source = state.source;
        command.station_index = static_cast<uint16_t>(number - 1);
    } else {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown player command");
    }
    if (!app::post_command(command)) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Player busy");
    }
    noCache(request);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Queued");
}

esp_err_t PlaylistWeb::controlStationManager(httpd_req_t* request) {
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Manager", marker,
                                    sizeof(marker)) != ESP_OK ||
        std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "Station Manager header required");
    }
    if (request->content_len == 0 || request->content_len > 5) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Invalid Station Manager command");
    }
    char action[6]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(
            request, action + used, request->content_len - used);
        if (received <= 0) {
            return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT,
                                       "Station Manager command interrupted");
        }
        used += static_cast<size_t>(received);
    }
    app::Command command{};
    command.kind = app::CommandKind::StationManagerSession;
    if (std::strcmp(action, "begin") == 0) command.enabled = true;
    else if (std::strcmp(action, "end") == 0) command.enabled = false;
    else {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Unknown Station Manager command");
    }
    if (!app::post_command(command)) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Player busy");
    }
    noCache(request);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Queued");
}

esp_err_t PlaylistWeb::readBluetooth(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    if (!self->bluetooth_) return httpd_resp_sendstr(request, "{\"available\":false}");
    audio::BluetoothSnapshot snapshot{};
    self->bluetooth_->copySnapshot(snapshot);
    const char* role = snapshot.module_role == audio::BluetoothModuleRole::Sink ? "sink" :
                       snapshot.module_role == audio::BluetoothModuleRole::Source ? "source" : "unknown";
    const bool connected = snapshot.connected_address[0] ||
        snapshot.state == audio::BluetoothPlaybackState::Connected ||
        snapshot.state == audio::BluetoothPlaybackState::Playing ||
        snapshot.state == audio::BluetoothPlaybackState::Paused;
    const bool source_output_playing =
        snapshot.module_role == audio::BluetoothModuleRole::Source &&
        snapshot.source_relay_active &&
        self->playing_.load(std::memory_order_acquire);
    const bool effective_playing =
        snapshot.state == audio::BluetoothPlaybackState::Playing ||
        source_output_playing;
    const char* playback_state = !connected ? "disconnected"
        : effective_playing ? "playing"
        : snapshot.module_role == audio::BluetoothModuleRole::Sink &&
              snapshot.state == audio::BluetoothPlaybackState::Paused
            ? "paused" : "connected";
    char header[512];
    const int header_size = std::snprintf(
        header, sizeof(header),
        "{\"outputTrimDb\":%d,\"available\":%s,\"role\":\"%s\",\"transitioning\":%s,"
        "\"settingsReady\":%s,\"busy\":%s,\"lastOk\":%s,"
        "\"settingsRevision\":%lu,\"scanning\":%s,"
        "\"discoverable\":%s,\"connected\":%s,\"sourceRelayActive\":%s,"
        "\"pcmDropped\":%lu,\"dacUnderruns\":%lu,\"dacWriteErrors\":%lu,"
        "\"playbackState\":\"%s\",\"rssiAvailable\":%s,"
        "\"rssi\":%d,\"batteryAvailable\":%s,\"battery\":%u,\"alias\":",
        audio::bluetoothOutputTrimDb.load(), snapshot.available ? "true" : "false", role,
        snapshot.role_transitioning ? "true" : "false",
        snapshot.settings_ready ? "true" : "false",
        snapshot.settings_busy ? "true" : "false",
        snapshot.settings_last_ok ? "true" : "false",
        static_cast<unsigned long>(snapshot.settings_revision),
        snapshot.scanning ? "true" : "false",
        snapshot.module_discoverable > 0 ? "true" : "false",
        connected ? "true" : "false",
        snapshot.source_relay_active ? "true" : "false",
        static_cast<unsigned long>(snapshot.pcm_dropped),
        static_cast<unsigned long>(snapshot.dac_underruns),
        static_cast<unsigned long>(snapshot.dac_write_errors),
        playback_state,
        snapshot.remote_rssi_available ? "true" : "false",
        snapshot.remote_rssi_dbm,
        snapshot.remote_battery_available ? "true" : "false",
        static_cast<unsigned>(snapshot.remote_battery_percent));
    if (header_size <= 0 || static_cast<size_t>(header_size) >= sizeof(header) ||
        httpd_resp_send_chunk(request, header, header_size) != ESP_OK ||
        sendJsonString(request, snapshot.module_name) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"connectedName\":") != ESP_OK ||
        sendJsonString(request, snapshot.source) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"connectedAddress\":") != ESP_OK ||
        sendJsonString(request, snapshot.connected_address) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"paired\":[") != ESP_OK) return ESP_FAIL;
    for (size_t index = 0; index < snapshot.paired_device_count; ++index) {
        if (index && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
        if (httpd_resp_sendstr_chunk(request, "{\"name\":") != ESP_OK ||
            sendJsonString(request, snapshot.paired_devices[index].name) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"address\":") != ESP_OK ||
            sendJsonString(request, snapshot.paired_devices[index].address) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, "}") != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "],\"scanned\":[") != ESP_OK) return ESP_FAIL;
    for (size_t index = 0; index < snapshot.scan_device_count; ++index) {
        if (index && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
        char item[64];
        const int item_size = std::snprintf(item, sizeof(item),
                                            "{\"rssi\":%d,\"name\":",
                                            snapshot.scan_devices[index].rssi_dbm);
        if (item_size <= 0 || static_cast<size_t>(item_size) >= sizeof(item) ||
            httpd_resp_send_chunk(request, item, item_size) != ESP_OK ||
            sendJsonString(request, snapshot.scan_devices[index].name) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"address\":") != ESP_OK ||
            sendJsonString(request, snapshot.scan_devices[index].address) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, "}") != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "]}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::writeBluetooth(httpd_req_t* request) {
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Bluetooth", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1"))
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Bluetooth header required");
    if (!request->content_len || request->content_len > 79)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid Bluetooth command");
    char body[80]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, body + used, request->content_len - used);
        if (received <= 0) return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "Bluetooth request interrupted");
        used += received;
    }
    if (std::strncmp(body, "trim:", 5) == 0) {
        char* end = nullptr;
        const long db = std::strtol(body + 5, &end, 10);
        if (end == body + 5 || end != body + used || !audio::validBtTrim(db))
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid Bluetooth output trim");
        audio::bluetoothOutputTrimDb.store(static_cast<int>(db));
        noCache(request);
        return httpd_resp_sendstr(request, "OK");
    }
    app::Command command{};
    if (std::strcmp(body, "refresh") == 0) command.kind = app::CommandKind::BluetoothRefreshSettings;
    else if (std::strcmp(body, "scan") == 0) command.kind = app::CommandKind::BluetoothScanDevices;
    else if (std::strcmp(body, "disconnect") == 0) command.kind = app::CommandKind::BluetoothDisconnectDevice;
    else if (std::strncmp(body, "connect:", 8) == 0) {
        command.kind = app::CommandKind::BluetoothConnectDevice;
        std::snprintf(command.bluetooth_address, sizeof(command.bluetooth_address), "%s", body + 8);
    } else if (std::strncmp(body, "forget:", 7) == 0) {
        command.kind = app::CommandKind::BluetoothForgetDevice;
        std::snprintf(command.bluetooth_address, sizeof(command.bluetooth_address), "%s", body + 7);
    } else if (std::strncmp(body, "alias:", 6) == 0) {
        command.kind = app::CommandKind::BluetoothSetAlias;
        std::snprintf(command.bluetooth_alias, sizeof(command.bluetooth_alias), "%s", body + 6);
    } else if (std::strcmp(body, "discoverable:0") == 0 ||
               std::strcmp(body, "discoverable:1") == 0) {
        command.kind = app::CommandKind::BluetoothSetDiscoverable;
        command.enabled = body[13] == '1';
    } else return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown Bluetooth command");
    if (!app::post_command(command)) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Bluetooth busy");
    }
    noCache(request);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Queued");
}

esp_err_t PlaylistWeb::readAlarms(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    const app::AlarmStore::Snapshot alarms = self->alarms_.snapshot();
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    if (httpd_resp_sendstr_chunk(request, "{\"alarms\":[") != ESP_OK) return ESP_FAIL;
    for (size_t index = 0; index < alarms.size(); ++index) {
        if (index && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
        const app::AlarmConfig& alarm = alarms[index];
        char json[256];
        const int size = std::snprintf(
            json, sizeof(json),
            "{\"index\":%u,\"enabled\":%s,\"hour\":%u,\"minute\":%u,"
            "\"days\":%u,\"mediaMode\":%u,\"station\":%u,\"volume\":%u,"
            "\"fadeSeconds\":%u,\"snoozeMinutes\":%u,\"durationMinutes\":%u}",
            static_cast<unsigned>(index), alarm.enabled ? "true" : "false",
            alarm.hour, alarm.minute, alarm.days_mask,
            static_cast<unsigned>(alarm.media_mode), alarm.station_index,
            alarm.volume_percent, alarm.fade_seconds, alarm.snooze_minutes,
            alarm.duration_minutes);
        if (size <= 0 || static_cast<size_t>(size) >= sizeof(json) ||
            httpd_resp_send_chunk(request, json, size) != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "]}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::writeAlarms(httpd_req_t* request) {
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Alarm", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1"))
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Alarm header required");
    if (!request->content_len || request->content_len > 191)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid alarm");
    char body[192]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, body + used, request->content_len - used);
        if (received <= 0) return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "Alarm request interrupted");
        used += received;
    }
    char* values[11]{};
    values[0] = body;
    for (size_t index = 1; index < std::size(values); ++index) {
        values[index] = std::strchr(values[index - 1], '\n');
        if (!values[index]) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Incomplete alarm");
        *values[index]++ = '\0';
    }
    if (std::strchr(values[10], '\n')) return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid alarm");
    app::Command command{};
    command.kind = app::CommandKind::SetAlarm;
    command.alarm_index = static_cast<uint8_t>(std::strtoul(values[0], nullptr, 10));
    command.alarm.enabled = std::strcmp(values[1], "1") == 0;
    command.alarm.hour = static_cast<uint8_t>(std::strtoul(values[2], nullptr, 10));
    command.alarm.minute = static_cast<uint8_t>(std::strtoul(values[3], nullptr, 10));
    command.alarm.days_mask = static_cast<uint8_t>(std::strtoul(values[4], nullptr, 10));
    command.alarm.media_mode = static_cast<app::AlarmMediaMode>(std::strtoul(values[5], nullptr, 10));
    command.alarm.station_index = static_cast<uint16_t>(std::strtoul(values[6], nullptr, 10));
    command.alarm.volume_percent = static_cast<uint8_t>(std::strtoul(values[7], nullptr, 10));
    command.alarm.fade_seconds = static_cast<uint16_t>(std::strtoul(values[8], nullptr, 10));
    command.alarm.snooze_minutes = static_cast<uint8_t>(std::strtoul(values[9], nullptr, 10));
    command.alarm.duration_minutes = static_cast<uint16_t>(std::strtoul(values[10], nullptr, 10));
    if (command.alarm_index >= app::kAlarmCount || !app::validAlarmConfig(command.alarm))
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid alarm values");
    if (!app::post_command(command)) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Alarm service busy");
    }
    noCache(request);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Queued");
}

esp_err_t PlaylistWeb::readDlna(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    DlnaSnapshot snapshot{};
    DlnaBrowserSnapshot browser{};
    self->dlna_.copySnapshot(snapshot);
    self->dlna_.copyWebBrowser(browser);
    const bool web_browser_active = browser.object_id[0] ||
        browser.state == DlnaState::Browsing ||
        browser.state == DlnaState::Error;
    const DlnaState response_state = web_browser_active
        ? browser.state : snapshot.state;
    const uint32_t response_revision = snapshot.revision + browser.revision;
    const char* response_object_id = browser.object_id;
    noCache(request);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    char header[512];
    const int size = std::snprintf(header, sizeof(header),
        "{\"state\":%u,\"revision\":%lu,\"selected\":%u,"
        "\"objectId\":",
        static_cast<unsigned>(response_state),
        static_cast<unsigned long>(response_revision),
        snapshot.selected_server == UINT8_MAX ? 255U : snapshot.selected_server);
    if (size <= 0 || static_cast<size_t>(size) >= sizeof(header) ||
        httpd_resp_send_chunk(request, header, size) != ESP_OK ||
        sendJsonString(request, response_object_id) != ESP_OK) return ESP_FAIL;
    const int details_size = std::snprintf(
        header, sizeof(header),
        ",\"startingIndex\":%lu,\"totalMatches\":%lu,"
        "\"queueCount\":%u,\"queueSelected\":%u,"
        "\"queueRevision\":%lu,\"queueSaved\":%s,\"queueContext\":",
        static_cast<unsigned long>(browser.starting_index),
        static_cast<unsigned long>(browser.total_matches),
        static_cast<unsigned>(snapshot.queue_count),
        static_cast<unsigned>(snapshot.queue_selected),
        static_cast<unsigned long>(snapshot.queue_revision),
        snapshot.queue_saved ? "true" : "false");
    if (details_size <= 0 || static_cast<size_t>(details_size) >= sizeof(header) ||
        httpd_resp_send_chunk(request, header, details_size) != ESP_OK ||
        sendJsonString(request, snapshot.queue_context_title) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"error\":") != ESP_OK ||
        sendJsonString(request, web_browser_active
                                    ? browser.error : snapshot.error) != ESP_OK ||
        httpd_resp_sendstr_chunk(request, ",\"servers\":[") != ESP_OK) return ESP_FAIL;
    for (size_t index = 0; index < snapshot.server_count; ++index) {
        if (index && httpd_resp_sendstr_chunk(request, ",") != ESP_OK) return ESP_FAIL;
        if (httpd_resp_sendstr_chunk(request, "{\"name\":") != ESP_OK ||
            sendJsonString(request, snapshot.servers[index].name) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"address\":") != ESP_OK ||
            sendJsonString(request, snapshot.servers[index].address) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, "}") != ESP_OK) return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "],\"entries\":[") != ESP_OK)
        return ESP_FAIL;
    const size_t entry_count = browser.entry_count;
    for (size_t index = 0; index < entry_count; ++index) {
        DlnaEntrySummary entry{};
        if (!self->dlna_.copyWebEntry(index, entry)) continue;
        if (index && httpd_resp_sendstr_chunk(request, ",") != ESP_OK)
            return ESP_FAIL;
        if (httpd_resp_sendstr_chunk(request, "{\"kind\":") != ESP_OK ||
            sendJsonString(request,
                           entry.kind == dlna::EntryKind::Container
                               ? "container" : "audio") != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"objectId\":") != ESP_OK ||
            sendJsonString(request, entry.object_id) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"title\":") != ESP_OK ||
            sendJsonString(request, entry.title) != ESP_OK ||
            httpd_resp_sendstr_chunk(request, ",\"artist\":") != ESP_OK ||
            sendJsonString(request, entry.artist) != ESP_OK) return ESP_FAIL;
        const int duration_size = std::snprintf(
            header, sizeof(header), ",\"canPlay\":%s,\"durationMs\":%lu}",
            entry.can_play ? "true" : "false", static_cast<unsigned long>(entry.duration_ms));
        if (duration_size <= 0 ||
            static_cast<size_t>(duration_size) >= sizeof(header) ||
            httpd_resp_send_chunk(request, header, duration_size) != ESP_OK)
            return ESP_FAIL;
    }
    if (httpd_resp_sendstr_chunk(request, "]}") != ESP_OK) return ESP_FAIL;
    return httpd_resp_send_chunk(request, nullptr, 0);
}

esp_err_t PlaylistWeb::writeDlna(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-DLNA", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1"))
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "DLNA header required");
    if (!request->content_len || request->content_len > 511)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid DLNA command");
    char body[512]{};
    size_t used = 0;
    while (used < request->content_len) {
        const int received = httpd_req_recv(request, body + used, request->content_len - used);
        if (received <= 0) return httpd_resp_send_err(request, HTTPD_408_REQ_TIMEOUT, "DLNA request interrupted");
        used += received;
    }
    app::Command command{};
    if (std::strcmp(body, "discover") == 0) command.kind = app::CommandKind::DlnaDiscover;
    else if (std::strncmp(body, "select:", 7) == 0) {
        const unsigned long index = std::strtoul(body + 7, nullptr, 10);
        if (index >= DlnaService::kMaximumServers)
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Invalid DLNA server");
        command.kind = app::CommandKind::DlnaSelectServer;
        command.dlna_server_index = static_cast<uint8_t>(index);
    } else if (std::strncmp(body, "browse\n", 7) == 0) {
        char* object_id = body + 7;
        char* separator = std::strchr(object_id, '\n');
        if (!separator) return httpd_resp_send_err(
            request, HTTPD_400_BAD_REQUEST, "Invalid DLNA browse command");
        *separator++ = '\0';
        char* end = nullptr;
        const unsigned long starting_index = std::strtoul(separator, &end, 10);
        if (!object_id[0] || std::strlen(object_id) >=
                sizeof(command.dlna_object_id) || !end || *end ||
            starting_index > UINT32_MAX) {
            return httpd_resp_send_err(
                request, HTTPD_400_BAD_REQUEST, "Invalid DLNA browse values");
        }
        if (!self->dlna_.requestWebBrowse(
                object_id, static_cast<uint32_t>(starting_index))) {
            httpd_resp_set_status(request, "503 Service Unavailable");
            return httpd_resp_sendstr(request, "DLNA browser busy");
        }
        noCache(request);
        httpd_resp_set_status(request, "202 Accepted");
        return httpd_resp_sendstr(request, "Queued");
    } else if (std::strncmp(body, "queue\n", 6) == 0) {
        char* container_id = body + 6;
        char* selected_id = std::strchr(container_id, '\n');
        if (!selected_id) return httpd_resp_send_err(
            request, HTTPD_400_BAD_REQUEST, "Invalid DLNA queue command");
        *selected_id++ = '\0';
        char* context = std::strchr(selected_id, '\n');
        if (!context) return httpd_resp_send_err(
            request, HTTPD_400_BAD_REQUEST, "Invalid DLNA queue command");
        *context++ = '\0';
        // An empty selected id is the explicit "play this folder" form. The
        // DLNA worker then recursively flattens the media subtree and starts
        // its first playable item.
        if (!container_id[0] || !context[0] ||
            std::strlen(container_id) >= sizeof(command.dlna_object_id) ||
            std::strlen(selected_id) >=
                sizeof(command.dlna_selected_object_id) ||
            std::strlen(context) >= sizeof(command.dlna_context_title) ||
            std::strchr(context, '\n')) {
            return httpd_resp_send_err(
                request, HTTPD_400_BAD_REQUEST, "Invalid DLNA queue values");
        }
        command.kind = app::CommandKind::DlnaBuildQueue;
        std::snprintf(command.dlna_object_id,
                      sizeof(command.dlna_object_id), "%s", container_id);
        std::snprintf(command.dlna_selected_object_id,
                      sizeof(command.dlna_selected_object_id), "%s",
                      selected_id);
        std::snprintf(command.dlna_context_title,
                      sizeof(command.dlna_context_title), "%s", context);
    } else return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Unknown DLNA command");
    if (!app::post_command(command)) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "DLNA service busy");
    }
    noCache(request);
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Queued");
}

esp_err_t PlaylistWeb::uploadOta(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char marker[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-OTA", marker,
                                    sizeof(marker)) != ESP_OK || std::strcmp(marker, "1"))
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "OTA header required");
    const esp_partition_t* partition = esp_ota_get_next_update_partition(nullptr);
    if (!partition || !request->content_len || request->content_len > partition->size)
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST, "Firmware image has an invalid size");

    if (self->station_manager_active_.load(std::memory_order_acquire) ||
        self->firmware_update_active_.load(std::memory_order_acquire)) {
        httpd_resp_set_status(request, "409 Conflict");
        return httpd_resp_sendstr(request,
                                  "Another maintenance operation is active");
    }

    app::Command session{};
    session.kind = app::CommandKind::FirmwareUpdateSession;
    session.enabled = true;
    if (!app::post_command(session)) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request, "Player busy");
    }
    for (size_t attempt = 0; attempt < 200 &&
         !self->firmware_update_ready_.load(std::memory_order_acquire); ++attempt)
        vTaskDelay(pdMS_TO_TICKS(50));
    if (!self->firmware_update_active_.load(std::memory_order_acquire) ||
        !self->firmware_update_ready_.load(std::memory_order_acquire)) {
        session.enabled = false;
        app::post_command(session);
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(
            request, "Audio path did not stop safely for firmware update");
    }
    // Give LVGL a complete frame to present the dedicated update screen before
    // flash erase/write operations temporarily stall cache-backed drawing.
    vTaskDelay(pdMS_TO_TICKS(200));

    esp_ota_handle_t handle = 0;
    // Erase sectors incrementally instead of blocking both cores while the
    // complete multi-megabyte image range is erased up front.  The HTTP body
    // is written strictly in order, so sequential OTA is safe here and keeps
    // the update spinner responsive.
    esp_err_t result = esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES,
                                     &handle);
    auto* buffer = static_cast<uint8_t*>(heap_caps_malloc(4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!buffer && result == ESP_OK) result = ESP_ERR_NO_MEM;
    size_t received_total = 0;
    while (result == ESP_OK && received_total < request->content_len) {
        const size_t wanted = std::min<size_t>(4096, request->content_len - received_total);
        const int received = httpd_req_recv(request, reinterpret_cast<char*>(buffer), wanted);
        if (received <= 0) { result = ESP_FAIL; break; }
        result = esp_ota_write(handle, buffer, received);
        received_total += received;
        // Two RTOS ticks (20 ms on this target) explicitly give LVGL and CPU0
        // idle/watchdog time between sector erase/write operations.
        if (result == ESP_OK) vTaskDelay(2);
    }
    if (buffer) heap_caps_free(buffer);
    if (result == ESP_OK) result = esp_ota_end(handle);
    else if (handle) esp_ota_abort(handle);
    if (result == ESP_OK) result = esp_ota_set_boot_partition(partition);
    if (result != ESP_OK) {
        session.enabled = false;
        app::post_command(session);
        ESP_LOGE(kTag, "OTA update failed: %s", esp_err_to_name(result));
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, "Firmware validation or write failed");
    }
    ESP_LOGI(kTag, "OTA image accepted: %u bytes; rebooting",
             static_cast<unsigned>(received_total));
    noCache(request);
    httpd_resp_sendstr(request, "Firmware accepted; rebooting");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

esp_err_t PlaylistWeb::readStationLogo(httpd_req_t* request) {
    char query[96]{};
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Station-logo query required");
    }
    char list[8]{};
    if (httpd_query_key_value(query, "list", list, sizeof(list)) == ESP_OK &&
        (std::strcmp(list, "1") == 0 || std::strcmp(list, "legacy") == 0)) {
        const char* directory_path = std::strcmp(list, "legacy") == 0
            ? kLegacyStationLogoDirectory : kStationLogoDirectory;
        if (mountEdgeStorage() != ESP_OK) {
            return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                       "LittleFS unavailable");
        }
        DIR* directory = opendir(directory_path);
        noCache(request);
        httpd_resp_set_type(request, "text/tab-separated-values; charset=utf-8");
        esp_err_t result = ESP_OK;
        size_t total = 0;
        size_t used = 0;
        if (esp_littlefs_info("spiffs", &total, &used) == ESP_OK) {
            char storage[64];
            const int length = std::snprintf(
                storage, sizeof(storage), "#storage\t%u\t%u\n",
                static_cast<unsigned>(total), static_cast<unsigned>(used));
            if (length <= 0 || static_cast<size_t>(length) >= sizeof(storage))
                result = ESP_FAIL;
            else
                result = httpd_resp_send_chunk(request, storage, length);
        }
        if (!directory) {
            if (result == ESP_OK) result = httpd_resp_send_chunk(request, nullptr, 0);
            return result;
        }
        dirent* entry = nullptr;
        while (result == ESP_OK && (entry = readdir(directory)) != nullptr) {
            if (!validStationLogoName(entry->d_name)) continue;
            char path[160];
            std::snprintf(path, sizeof(path), "%s/%s", directory_path,
                          entry->d_name);
            struct stat info{};
            const unsigned file_size = stat(path, &info) == 0
                ? static_cast<unsigned>(info.st_size) : 0;
            char line[72];
            const int length = std::snprintf(line, sizeof(line), "%s\t%u\n",
                                             entry->d_name, file_size);
            if (length <= 0 || static_cast<size_t>(length) >= sizeof(line)) {
                result = ESP_FAIL;
                break;
            }
            result = httpd_resp_send_chunk(request, line, length);
        }
        closedir(directory);
        if (result == ESP_OK) result = httpd_resp_send_chunk(request, nullptr, 0);
        return result;
    }
    char name[49]{};
    if (httpd_query_key_value(query, "name", name, sizeof(name)) != ESP_OK ||
        !validStationLogoName(name)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Safe map.csv or PNG filename required");
    }
    char path[128];
    std::snprintf(path, sizeof(path), "%s/%s", kStationLogoDirectory, name);
    FILE* file = std::fopen(path, "rb");
    if (!file) return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND,
                                           "Station logo file not found");
    noCache(request);
    httpd_resp_set_type(request, std::strcmp(name, "map.csv") == 0
        ? "text/csv; charset=utf-8" : "image/png");
    char chunk[1024];
    esp_err_t result = ESP_OK;
    while (result == ESP_OK) {
        const size_t read = std::fread(chunk, 1, sizeof(chunk), file);
        if (read) result = httpd_resp_send_chunk(request, chunk, read);
        if (read < sizeof(chunk)) {
            if (std::ferror(file)) result = ESP_FAIL;
            break;
        }
    }
    std::fclose(file);
    if (result == ESP_OK) result = httpd_resp_send_chunk(request, nullptr, 0);
    return result;
}

esp_err_t PlaylistWeb::writeStationLogo(httpd_req_t* request) {
    char marker[4]{};
    char name[49]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Logo", marker,
                                    sizeof(marker)) != ESP_OK ||
        std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "Station-logo header required");
    }
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Filename", name,
                                    sizeof(name)) != ESP_OK ||
        !validStationLogoName(name)) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Safe map.csv or PNG filename required");
    }
    const bool is_map = std::strcmp(name, "map.csv") == 0;
    if ((!is_map && request->content_len == 0) ||
        request->content_len > kMaximumStationLogo) {
        return httpd_resp_send_err(request, HTTPD_413_CONTENT_TOO_LARGE,
                                   "Station-logo file must be at most 256 KiB");
    }
    if (mountEdgeStorage() != ESP_OK || !ensureStationLogoDirectory()) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Station-logo directory unavailable");
    }
    if (!hasFilesystemWriteCapacity(request->content_len)) {
        httpd_resp_set_status(request, "507 Insufficient Storage");
        return httpd_resp_sendstr(request,
            "Not enough LittleFS space while preserving the 64 KiB safety reserve");
    }
    char path[128];
    char temporary[132];
    std::snprintf(path, sizeof(path), "%s/%s", kStationLogoDirectory, name);
    std::snprintf(temporary, sizeof(temporary), "%s.tmp", path);
    FILE* file = std::fopen(temporary, "wb");
    if (!file) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                          "Cannot open temporary station-logo file");
    size_t remaining = request->content_len;
    char chunk[1024];
    bool write_ok = true;
    while (remaining) {
        const int received = httpd_req_recv(
            request, chunk, std::min(remaining, sizeof(chunk)));
        if (received <= 0) {
            write_ok = false;
            break;
        }
        if (std::fwrite(chunk, 1, static_cast<size_t>(received), file) !=
            static_cast<size_t>(received)) {
            write_ok = false;
            break;
        }
        remaining -= static_cast<size_t>(received);
    }
    if (std::fflush(file) != 0) write_ok = false;
    if (std::fclose(file) != 0) write_ok = false;
    if (!write_ok || remaining) {
        std::remove(temporary);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Station-logo upload interrupted");
    }
    if (!is_map) {
        static constexpr unsigned char kPngSignature[] =
            {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
        unsigned char signature[sizeof(kPngSignature)]{};
        file = std::fopen(temporary, "rb");
        const bool valid_png = file &&
            std::fread(signature, 1, sizeof(signature), file) == sizeof(signature) &&
            std::memcmp(signature, kPngSignature, sizeof(signature)) == 0;
        if (file) std::fclose(file);
        if (!valid_png) {
            std::remove(temporary);
            return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                       "Uploaded logo is not a PNG file");
        }
    }
    if (std::rename(temporary, path) != 0) {
        std::remove(temporary);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Station-logo replacement failed");
    }
    ESP_LOGI(kTag, "station-logo file saved: %s (%u bytes)", name,
             static_cast<unsigned>(request->content_len));
    if (is_map) {
        // Station Manager uploads the PNGs first and commits the map last.
        ++static_cast<PlaylistWeb*>(request->user_ctx)->logo_revision_;
        app::Command reload{};
        reload.kind = app::CommandKind::ReloadStationLogos;
        if (!app::post_command(reload)) {
            ESP_LOGW(kTag, "station-logo map saved but live reload queue is full");
        }
    }
    noCache(request);
    httpd_resp_set_status(request, "201 Created");
    return httpd_resp_sendstr(request, "Saved");
}

esp_err_t PlaylistWeb::deleteStationLogo(httpd_req_t* request) {
    char marker[4]{};
    char query[96]{};
    char name[49]{};
    char legacy[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Logo", marker,
                                    sizeof(marker)) != ESP_OK ||
        std::strcmp(marker, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "Station-logo header required");
    }
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "name", name, sizeof(name)) != ESP_OK ||
        !validStationLogoName(name) || std::strcmp(name, "map.csv") == 0) {
        return httpd_resp_send_err(request, HTTPD_400_BAD_REQUEST,
                                   "Safe PNG filename required");
    }
    const bool remove_legacy =
        httpd_query_key_value(query, "legacy", legacy, sizeof(legacy)) == ESP_OK &&
        std::strcmp(legacy, "1") == 0;
    if (remove_legacy && protectedLegacyStationImage(name)) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN,
                                   "Legacy source-mode image is protected");
    }
    char path[128];
    std::snprintf(path, sizeof(path), "%s/%s",
                  remove_legacy ? kLegacyStationLogoDirectory : kStationLogoDirectory,
                  name);
    if (std::remove(path) != 0) {
        if (errno == ENOENT) {
            return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND,
                                       "Station logo not found");
        }
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Station logo could not be removed");
    }
    ESP_LOGI(kTag, "%s station-logo file removed: %s",
             remove_legacy ? "legacy" : "unused", name);
    noCache(request);
    return httpd_resp_sendstr(request, "Removed");
}

esp_err_t PlaylistWeb::writePlaylist(httpd_req_t* request) {
    auto* self = static_cast<PlaylistWeb*>(request->user_ctx);
    char editor[4]{};
    if (httpd_req_get_hdr_value_str(request, "X-FusionBeat-Editor", editor,
                                    sizeof(editor)) != ESP_OK || std::strcmp(editor, "1") != 0) {
        return httpd_resp_send_err(request, HTTPD_403_FORBIDDEN, "Editor header required");
    }
    if (request->content_len == 0 || request->content_len > kMaximumBody) {
        return httpd_resp_send_err(request, HTTPD_413_CONTENT_TOO_LARGE,
                                   "Playlist must be 1-256 KiB");
    }
    if (mountEdgeStorage() != ESP_OK) {
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "LittleFS unavailable");
    }
    if (!hasFilesystemWriteCapacity(request->content_len)) {
        httpd_resp_set_status(request, "507 Insufficient Storage");
        return httpd_resp_sendstr(request,
            "Not enough LittleFS space while preserving the 64 KiB safety reserve");
    }
    FILE* file = std::fopen(kTemporary, "wb");
    if (!file) return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                          "Cannot open temporary playlist");
    auto* favorite_identities = static_cast<uint64_t*>(heap_caps_calloc(
        app::FavoritesStore::kMaximumFavorites, sizeof(uint64_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto* gain_profiles = static_cast<app::LoudnessProfile*>(heap_caps_calloc(
        app::LoudnessProfileStore::kMaximumProfiles, sizeof(app::LoudnessProfile),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!favorite_identities || !gain_profiles) {
        heap_caps_free(favorite_identities);
        heap_caps_free(gain_profiles);
        std::fclose(file);
        std::remove(kTemporary);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Not enough PSRAM to validate playlist");
    }
    auto fail = [&](httpd_err_code_t code, const char* message) {
        std::fclose(file);
        std::remove(kTemporary);
        heap_caps_free(favorite_identities);
        heap_caps_free(gain_profiles);
        return httpd_resp_send_err(request, code, message);
    };

    char chunk[512];
    char line[1024];
    size_t used = 0;
    size_t stations = 0;
    bool playlist_schema_seen = false;
    size_t favorite_count = 0;
    size_t gain_profile_count = 0;
    size_t remaining = request->content_len;
    while (remaining) {
        const int received = httpd_req_recv(request, chunk,
            remaining < sizeof(chunk) ? remaining : sizeof(chunk));
        if (received <= 0) return fail(HTTPD_408_REQ_TIMEOUT, "Playlist upload interrupted");
        remaining -= static_cast<size_t>(received);
        for (int i = 0; i < received; ++i) {
            const char c = chunk[i];
            if (c == '\0') return fail(HTTPD_400_BAD_REQUEST, "NUL in playlist");
            if (c == '\n') {
                if (used && line[used - 1] == '\r') --used;
                line[used] = '\0';
                if (!validateRow(line, used, stations, playlist_schema_seen,
                                 favorite_identities, favorite_count,
                                 gain_profiles, gain_profile_count)) {
                    return fail(HTTPD_400_BAD_REQUEST,
                                "Invalid FusionBeat V3 playlist row, favorite, gain, or capacity");
                }
                // Validation replaces tabs with NULs; restore the received row before writing.
                for (size_t j = 0; j < used; ++j) if (line[j] == '\0') line[j] = '\t';
                if (used && (std::fwrite(line, 1, used, file) != used ||
                             std::fputc('\n', file) == EOF)) {
                    return fail(HTTPD_500_INTERNAL_SERVER_ERROR, "LittleFS write failed");
                }
                used = 0;
            } else {
                if (used >= sizeof(line) - 1) {
                    return fail(HTTPD_400_BAD_REQUEST, "Playlist row too long");
                }
                line[used++] = c;
            }
        }
    }
    if (used) {
        if (line[used - 1] == '\r') --used;
        line[used] = '\0';
        if (!validateRow(line, used, stations, playlist_schema_seen,
                         favorite_identities, favorite_count,
                         gain_profiles, gain_profile_count)) {
            return fail(HTTPD_400_BAD_REQUEST,
                        "Invalid final FusionBeat V3 playlist row");
        }
        for (size_t j = 0; j < used; ++j) if (line[j] == '\0') line[j] = '\t';
        if (std::fwrite(line, 1, used, file) != used || std::fputc('\n', file) == EOF) {
            return fail(HTTPD_500_INTERNAL_SERVER_ERROR, "LittleFS write failed");
        }
    }
    if (!playlist_schema_seen || !stations) {
        return fail(HTTPD_400_BAD_REQUEST,
                    "Playlist needs the FusionBeat V3 header and at least one station");
    }
    if (std::fflush(file) != 0) return fail(HTTPD_500_INTERNAL_SERVER_ERROR, "LittleFS flush failed");
    if (std::fclose(file) != 0) {
        std::remove(kTemporary);
        heap_caps_free(favorite_identities);
        heap_caps_free(gain_profiles);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "LittleFS close failed");
    }
    file = nullptr;
    if (std::rename(kTemporary, kPlaylist) != 0) {
        std::remove(kTemporary);
        heap_caps_free(favorite_identities);
        heap_caps_free(gain_profiles);
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR,
                                   "Playlist replacement failed; original retained");
    }
    PlaylistFileInfo file_info{};
    if (!inspectPlaylistFile(kPlaylist, file_info) || !file_info.favorite_schema ||
        !file_info.gain_schema ||
        !self->favorites_.syncWebPlaylist(file_info.revision,
                                          favorite_identities,
                                          favorite_count) ||
        !self->loudness_profiles_.syncWebPlaylist(
            file_info.revision, gain_profiles, gain_profile_count)) {
        ESP_LOGE(kTag, "playlist saved, but favorite/gain import could not be committed");
        heap_caps_free(favorite_identities);
        heap_caps_free(gain_profiles);
        return httpd_resp_send_err(
            request, HTTPD_500_INTERNAL_SERVER_ERROR,
            "Playlist saved; favorite import pending until restart");
    }
    const bool reload_queued = app::post_command({app::CommandKind::ReloadWebPlaylist});
    ESP_LOGI(kTag,
             "playlist saved: %u stations, %u Web favorite(s), %u gain profile(s); hot reload=%s",
             static_cast<unsigned>(stations),
             static_cast<unsigned>(favorite_count),
             static_cast<unsigned>(gain_profile_count),
             reload_queued ? "queued" : "queue full");
    heap_caps_free(favorite_identities);
    heap_caps_free(gain_profiles);
    noCache(request);
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    if (!reload_queued) {
        httpd_resp_set_status(request, "503 Service Unavailable");
        return httpd_resp_sendstr(request,
            "Playlist saved, but live reload could not be queued; save again shortly");
    }
    httpd_resp_set_status(request, "202 Accepted");
    return httpd_resp_sendstr(request, "Saved; live reload queued");
}

} // namespace net
