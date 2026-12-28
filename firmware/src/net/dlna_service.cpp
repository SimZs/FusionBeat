#include "net/dlna_service.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>

#include "app/event_bus.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "net/edge_storage.h"
#include "net/saved_wifi.h"

namespace {

constexpr char kTag[] = "fusionbeat_dlna";
constexpr char kSsdpAddress[] = "239.255.255.250";
constexpr uint16_t kSsdpPort = 1900;
constexpr int64_t kDiscoveryWindowUs = 3500000;
constexpr size_t kMaximumDescriptionBytes = 64 * 1024;
constexpr size_t kMaximumSoapBytes = 64 * 1024;
constexpr uint32_t kWorkerStackBytes = 16 * 1024;
constexpr char kSearchRequest[] =
    "M-SEARCH * HTTP/1.1\r\n"
    "HOST: 239.255.255.250:1900\r\n"
    "MAN: \"ssdp:discover\"\r\n"
    "MX: 2\r\n"
    "ST: urn:schemas-upnp-org:device:MediaServer:1\r\n\r\n";
constexpr char kSoapAction[] =
    "\"urn:schemas-upnp-org:service:ContentDirectory:1#Browse\"";
constexpr uint32_t kCacheMagic = 0x4642444c; // FBDL
constexpr uint16_t kCacheSchema = 2;
constexpr uint16_t kLegacyCacheSchema = 1;

struct DlnaCacheServer {
    net::DlnaServerSummary summary{};
    char udn[net::dlna::kUdnCapacity]{};
    char description_url[net::dlna::kLocationCapacity]{};
    char control_url[net::dlna::kUrlCapacity]{};
};

struct DlnaCacheFile {
    uint32_t magic = kCacheMagic;
    uint16_t schema = kCacheSchema;
    uint16_t size = sizeof(DlnaCacheFile);
    uint32_t checksum = 0;
    char ssid[33]{};
    char selected_udn[net::dlna::kUdnCapacity]{};
    uint8_t server_count = 0;
    uint8_t selected_server = UINT8_MAX;
    uint8_t reserved[2]{};
    DlnaCacheServer servers[net::DlnaService::kMaximumServers]{};
    uint8_t queue_saved = 0;
    uint8_t queue_reserved[3]{};
    char queue_container_id[net::dlna::kObjectIdCapacity]{};
    char queue_selected_object_id[net::dlna::kObjectIdCapacity]{};
    char queue_context_title[96]{};
};

// Schema 2 only appends the compact queue reconstruction recipe.  Keeping the
// complete schema-1 prefix allows an existing per-SSID server cache to migrate
// without forcing the user to discover and select the NAS again.
constexpr size_t kLegacyCachePayloadSize =
    offsetof(DlnaCacheFile, queue_saved);
constexpr size_t kLegacyCacheSize =
    (kLegacyCachePayloadSize + alignof(DlnaCacheFile) - 1) &
    ~(alignof(DlnaCacheFile) - 1);

uint64_t stableHash(const char* text) {
    uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char* byte =
             reinterpret_cast<const unsigned char*>(text ? text : "");
         *byte; ++byte) {
        hash ^= *byte;
        hash *= 1099511628211ULL;
    }
    return hash;
}

void copyPlaybackTitle(const net::dlna::BrowseEntry& source,
                       char* destination, size_t capacity) {
    if (!destination || !capacity) return;
    std::snprintf(destination, capacity, "%s", source.title);

    // Synology commonly exposes a display title such as
    // "01 - One Vision/Queen - Live Magic".  Artist and album already have
    // their own DIDL fields, so keeping that suffix both looks untidy and
    // weakens the Deezer artwork match.
    char* suffix = std::strchr(destination, '/');
    if (suffix && source.artist[0] &&
        std::strstr(suffix + 1, source.artist)) {
        *suffix = '\0';
    }

    char* title = destination;
    while (std::isdigit(static_cast<unsigned char>(*title))) ++title;
    if (title != destination &&
        (*title == ' ' || *title == '-' || *title == '.' || *title == '_')) {
        while (*title == ' ' || *title == '-' || *title == '.' ||
               *title == '_') ++title;
        if (*title) std::memmove(destination, title, std::strlen(title) + 1);
    }
}

uint32_t cacheChecksum(const void* source, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(source);
    uint32_t hash = 2166136261U;
    for (size_t index = 0; index < size; ++index) {
        const bool checksum_byte = index >= offsetof(DlnaCacheFile, checksum) &&
            index < offsetof(DlnaCacheFile, checksum) + sizeof(uint32_t);
        hash ^= checksum_byte ? 0 : bytes[index];
        hash *= 16777619U;
    }
    return hash;
}

bool currentWifiSsid(char* output, size_t capacity) {
    if (!output || capacity < 2) return false;
    output[0] = '\0';
    wifi_ap_record_t access_point{};
    if (esp_wifi_sta_get_ap_info(&access_point) != ESP_OK) return false;
    const size_t length = strnlen(
        reinterpret_cast<const char*>(access_point.ssid),
        sizeof(access_point.ssid));
    if (!length || length >= capacity) return false;
    std::memcpy(output, access_point.ssid, length);
    output[length] = '\0';
    return true;
}

bool cachePath(const char* ssid, bool temporary, char* output,
               size_t capacity) {
    if (!ssid || !ssid[0] || !output || capacity < 48) return false;
    const int written = std::snprintf(
        output, capacity, "/edgefs/data/dlna_%016llx.bin%s",
        static_cast<unsigned long long>(stableHash(ssid)),
        temporary ? ".tmp" : "");
    return written > 0 && static_cast<size_t>(written) < capacity;
}

template <size_t Capacity>
bool terminated(const char (&text)[Capacity]) {
    return std::memchr(text, '\0', Capacity) != nullptr;
}

bool fetchHttp(const char* url, esp_http_client_method_t method,
               const char* body, size_t body_length, char* output,
               size_t capacity, size_t& used, bool* oversized = nullptr,
               bool probe = false, int* http_status = nullptr) {
    used = 0;
    if (!url || !*url || !output || capacity < 2) return false;
    esp_http_client_config_t config{};
    config.url = url;
    config.timeout_ms = probe ? 1200 : 8000;
    config.buffer_size = 2048;
    config.buffer_size_tx = 2048;
    config.disable_auto_redirect = false;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return false;
    esp_http_client_set_method(client, method);
    esp_http_client_set_header(client, "Accept-Encoding", "identity");
    if (method == HTTP_METHOD_POST) {
        esp_http_client_set_header(client, "Content-Type",
                                   "text/xml; charset=\"utf-8\"");
        esp_http_client_set_header(client, "SOAPACTION", kSoapAction);
        esp_http_client_set_post_field(client, body,
                                       static_cast<int>(body_length));
    }
    const esp_err_t opened = esp_http_client_open(
        client, method == HTTP_METHOD_POST ? static_cast<int>(body_length) : 0);
    bool okay = false;
    if (opened == ESP_OK) {
        bool payload_sent = true;
        if (method == HTTP_METHOD_POST && body && body_length) {
            size_t sent = 0;
            while (sent < body_length) {
                const int bytes = esp_http_client_write(
                    client, body + sent,
                    static_cast<int>(body_length - sent));
                if (bytes <= 0) {
                    payload_sent = false;
                    break;
                }
                sent += static_cast<size_t>(bytes);
            }
        }
        if (payload_sent) {
            const int64_t content_length = esp_http_client_fetch_headers(client);
            const int status = esp_http_client_get_status_code(client);
            if (http_status) *http_status = status;
            if (status >= 200 && status < 300 &&
                content_length < static_cast<int64_t>(capacity)) {
                const int bytes = esp_http_client_read_response(
                    client, output, static_cast<int>(capacity - 1));
                if (bytes > 0) {
                    used = static_cast<size_t>(bytes);
                    output[used] = '\0';
                    okay = esp_http_client_is_complete_data_received(client);
                    if (oversized && !okay && used == capacity - 1) *oversized = true;
                }
            } else {
                if (oversized && status >= 200 && status < 300 &&
                    content_length >= static_cast<int64_t>(capacity)) *oversized = true;
                ESP_LOGW(kTag, "HTTP %d from %s (length=%lld)", status, url,
                         static_cast<long long>(content_length));
            }
        } else {
            ESP_LOGW(kTag, "HTTP request body write failed for %s", url);
        }
        esp_http_client_close(client);
    } else {
        ESP_LOGW(kTag, "HTTP open failed for %s: %s", url,
                 esp_err_to_name(opened));
    }
    esp_http_client_cleanup(client);
    return okay;
}

void hostFromUrl(const char* url, char* output, size_t capacity) {
    if (!output || !capacity) return;
    output[0] = '\0';
    const char* begin = url ? std::strstr(url, "://") : nullptr;
    if (!begin) return;
    begin += 3;
    const char* end = std::strchr(begin, '/');
    if (!end) end = begin + std::strlen(begin);
    const size_t length = std::min(static_cast<size_t>(end - begin), capacity - 1);
    std::memcpy(output, begin, length);
    output[length] = '\0';
}

} // namespace

namespace net {

bool DlnaService::begin() {
    if (task_) return true;
    mutex_ = xSemaphoreCreateMutex();
    queue_ = xQueueCreate(6, sizeof(Request));
    servers_ = static_cast<ServerRecord*>(heap_caps_calloc(
        kMaximumServers, sizeof(ServerRecord),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    entries_ = static_cast<dlna::BrowseEntry*>(heap_caps_calloc(
        kPageSize, sizeof(dlna::BrowseEntry),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    web_entries_ = static_cast<dlna::BrowseEntry*>(heap_caps_calloc(
        kPageSize, sizeof(dlna::BrowseEntry),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!mutex_ || !queue_ || !servers_ || !entries_ || !web_entries_) {
        ESP_LOGE(kTag, "DLNA service allocation failed");
        return false;
    }
    if (xTaskCreatePinnedToCoreWithCaps(taskEntry, "dlna_worker",
                                        kWorkerStackBytes, this, 1, &task_, 0,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) !=
        pdPASS) {
        task_ = nullptr;
        ESP_LOGE(kTag, "DLNA worker creation failed");
        return false;
    }
    ESP_LOGI(kTag, "native SSDP/ContentDirectory service ready");
    return true;
}

bool DlnaService::requestRestore() {
    if (!queue_) return false;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool pending = cache_loaded_;
    xSemaphoreGive(mutex_);
    if (!pending) return true;
    Request request{};
    request.kind = RequestKind::Restore;
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

bool DlnaService::requestDiscovery() {
    if (!queue_) return false;
    Request request{};
    request.kind = RequestKind::Discover;
    xQueueReset(queue_); // A new scan supersedes stale browse work.
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

bool DlnaService::requestSelectServer(uint8_t index) {
    if (!queue_) return false;
    Request request{};
    request.kind = RequestKind::SelectServer;
    request.server_index = index;
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

bool DlnaService::requestBrowse(const char* object_id,
                                uint32_t starting_index) {
    if (!queue_ || !object_id || !*object_id ||
        std::strlen(object_id) >= sizeof(Request::object_id)) return false;
    Request request{};
    request.kind = RequestKind::Browse;
    request.starting_index = starting_index;
    std::snprintf(request.object_id, sizeof(request.object_id), "%s", object_id);
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

bool DlnaService::requestWebBrowse(const char* object_id,
                                   uint32_t starting_index) {
    if (!queue_ || !object_id || !*object_id ||
        std::strlen(object_id) >= sizeof(Request::object_id)) return false;
    Request request{};
    request.kind = RequestKind::Browse;
    request.starting_index = starting_index;
    request.web_browser = true;
    std::snprintf(request.object_id, sizeof(request.object_id), "%s", object_id);
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

bool DlnaService::requestBuildQueue(const char* container_id,
                                    const char* selected_object_id,
                                    const char* context_title) {
    if (!queue_ || !container_id || !container_id[0] ||
        !selected_object_id ||
        std::strlen(container_id) >= sizeof(Request::object_id) ||
        std::strlen(selected_object_id) >=
            sizeof(Request::selected_object_id) ||
        (context_title &&
         std::strlen(context_title) >= sizeof(Request::context_title))) return false;
    Request request{};
    request.kind = RequestKind::BuildQueue;
    std::snprintf(request.object_id, sizeof(request.object_id), "%s",
                  container_id);
    std::snprintf(request.selected_object_id,
                  sizeof(request.selected_object_id), "%s",
                  selected_object_id);
    std::snprintf(request.context_title, sizeof(request.context_title), "%s",
                  context_title && context_title[0] ? context_title : "DLNA");
    return xQueueSend(queue_, &request, 0) == pdTRUE;
}

bool DlnaService::copySnapshot(DlnaSnapshot& output) const {
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE)
        return false;
    output = snapshot_;
    xSemaphoreGive(mutex_);
    return true;
}

bool DlnaService::copyEntry(size_t index, DlnaEntrySummary& output) const {
    if (!mutex_ || !entries_ ||
        xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    const bool valid = index < snapshot_.entry_count;
    if (valid) {
        const dlna::BrowseEntry& source = entries_[index];
        output = {};
        output.kind = source.kind;
        output.can_play = source.can_play;
        output.duration_ms = source.duration_ms;
        std::snprintf(output.object_id, sizeof(output.object_id), "%s",
                      source.object_id);
        std::snprintf(output.title, sizeof(output.title), "%s", source.title);
        std::snprintf(output.artist, sizeof(output.artist), "%s", source.artist);
    }
    xSemaphoreGive(mutex_);
    return valid;
}

bool DlnaService::copyWebBrowser(DlnaBrowserSnapshot& output) const {
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE)
        return false;
    output = web_browser_;
    xSemaphoreGive(mutex_);
    return true;
}

bool DlnaService::copyWebEntry(size_t index, DlnaEntrySummary& output) const {
    if (!mutex_ || !web_entries_ ||
        xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    const bool valid = index < web_browser_.entry_count;
    if (valid) {
        const dlna::BrowseEntry& source = web_entries_[index];
        output = {};
        output.kind = source.kind;
        output.can_play = source.can_play;
        output.duration_ms = source.duration_ms;
        std::snprintf(output.object_id, sizeof(output.object_id), "%s",
                      source.object_id);
        std::snprintf(output.title, sizeof(output.title), "%s", source.title);
        std::snprintf(output.artist, sizeof(output.artist), "%s", source.artist);
    }
    xSemaphoreGive(mutex_);
    return valid;
}

bool DlnaService::copyPlayableEntry(size_t index,
                                    dlna::BrowseEntry& output) const {
    if (!mutex_ || !entries_ ||
        xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE) return false;
    const bool valid = index < snapshot_.entry_count &&
        entries_[index].kind == dlna::EntryKind::AudioItem &&
        entries_[index].resource_url[0];
    if (valid) output = entries_[index];
    xSemaphoreGive(mutex_);
    return valid;
}

bool DlnaService::copyQueueTrack(size_t index,
                                 dlna::PlaybackTrack& output) const {
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE)
        return false;
    const bool valid = queue_tracks_ && index < queue_count_;
    if (valid) output = queue_tracks_[index];
    xSemaphoreGive(mutex_);
    return valid;
}

size_t DlnaService::queueCount() const {
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE)
        return 0;
    const size_t result = queue_count_;
    xSemaphoreGive(mutex_);
    return result;
}

size_t DlnaService::queueSelected() const {
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE)
        return 0;
    const size_t result = queue_selected_;
    xSemaphoreGive(mutex_);
    return result;
}

uint32_t DlnaService::queueRevision() const {
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) != pdTRUE)
        return 0;
    const uint32_t result = queue_revision_;
    xSemaphoreGive(mutex_);
    return result;
}

void DlnaService::taskEntry(void* context) {
    static_cast<DlnaService*>(context)->run();
}

void DlnaService::run() {
    Request request{};
    while (xQueueReceive(queue_, &request, portMAX_DELAY) == pdTRUE) {
        // Unwind each stage before starting the next. In particular a stale
        // URL must never keep the restore frame alive throughout discovery.
        xSemaphoreTake(mutex_, portMAX_DELAY);
        const bool pending = cache_loaded_;
        const bool saved_queue = snapshot_.queue_saved;
        const bool validate = pending && (request.kind == RequestKind::Restore ||
            request.kind == RequestKind::Browse || request.kind == RequestKind::BuildQueue);
        if (validate || request.kind == RequestKind::Discover ||
            request.kind == RequestKind::SelectServer) cache_loaded_ = false;
        xSemaphoreGive(mutex_);

        bool ready = false;
        if (validate) {
            ready = restore();
            if (!ready && wifi_.connected()) ready = discover();
        }
        if (request.kind == RequestKind::Discover) ready = discover();
        if (ready && (request.kind == RequestKind::Restore ||
                      request.kind == RequestKind::Discover || (saved_queue &&
                      request.kind == RequestKind::Browse)))
            restoreQueueOrBrowseRoot();

        if (request.kind == RequestKind::SelectServer) {
            selectServer(request.server_index);
        } else if (request.kind == RequestKind::Browse && (!validate || ready)) {
            // The display may have queued a root browse while restore was running.
            // Keep the discovery error if its server disappeared in the meantime.
            xSemaphoreTake(mutex_, portMAX_DELAY);
            const bool selected = snapshot_.selected_server < snapshot_.server_count;
            xSemaphoreGive(mutex_);
            if (selected)
                browse(request.object_id, request.starting_index, request.web_browser);
        } else if (request.kind == RequestKind::BuildQueue) {
            if (validate && !ready) app::post_command({app::CommandKind::DlnaQueueFailed});
            else buildQueue(request.object_id, request.selected_object_id,
                            request.context_title, request.restoring);
        }
        ESP_LOGI(kTag, "worker request=%u stack_hwm=%u bytes stack=%u bytes",
                 static_cast<unsigned>(request.kind),
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                 static_cast<unsigned>(kWorkerStackBytes));
    }
}

void DlnaService::clearQueueLocked() {
    heap_caps_free(queue_tracks_);
    queue_tracks_ = nullptr;
    queue_count_ = 0;
    queue_selected_ = 0;
    ++queue_revision_;
    queue_container_id_[0] = '\0';
    queue_selected_object_id_[0] = '\0';
    queue_context_title_[0] = '\0';
    snapshot_.queue_count = 0;
    snapshot_.queue_selected = 0;
    snapshot_.queue_revision = queue_revision_;
    snapshot_.queue_saved = false;
    snapshot_.queue_context_title[0] = '\0';
}

void DlnaService::restoreQueueOrBrowseRoot() {
    char container_id[dlna::kObjectIdCapacity]{};
    char selected_object_id[dlna::kObjectIdCapacity]{};
    char context_title[96]{};
    xSemaphoreTake(mutex_, portMAX_DELAY);
    std::snprintf(container_id, sizeof(container_id), "%s",
                  queue_container_id_);
    std::snprintf(selected_object_id, sizeof(selected_object_id), "%s",
                  queue_selected_object_id_);
    std::snprintf(context_title, sizeof(context_title), "%s",
                  queue_context_title_);
    xSemaphoreGive(mutex_);
    if (container_id[0] && selected_object_id[0]) {
        ESP_LOGI(kTag, "rebuilding saved DLNA queue '%s'", context_title);
        buildQueue(container_id, selected_object_id,
                   context_title[0] ? context_title : "DLNA", true);
    } else {
        browse("0", 0);
    }
}

bool DlnaService::loadCache() {
    // Only app_main reads LittleFS. The PSRAM-stack worker does network work on demand.
    if (!queue_) return false;
    return loadCacheFile();
}

bool DlnaService::persistCache() {
    return persistCacheFile();
}

void DlnaService::requestCachePersist() {
    app::Command command{};
    command.kind = app::CommandKind::DlnaPersistCache;
    if (!app::post_command(command)) {
        ESP_LOGW(kTag, "DLNA cache persist command was dropped");
    }
}

void DlnaService::setState(DlnaState state, const char* error) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    snapshot_.state = state;
    std::snprintf(snapshot_.error, sizeof(snapshot_.error), "%s",
                  error ? error : "");
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
    publish();
}

void DlnaService::publish() {
    app::UiEvent event{};
    event.kind = app::UiEventKind::DlnaChanged;
    xSemaphoreTake(mutex_, portMAX_DELAY);
    event.generation = snapshot_.revision;
    event.item_count = snapshot_.server_count;
    event.item_index = snapshot_.selected_server;
    std::snprintf(event.text, sizeof(event.text), "%s", snapshot_.error);
    xSemaphoreGive(mutex_);
    app::post_ui(event);
}

bool DlnaService::fetchDescription(const char* location,
                                   ServerRecord& output) {
    auto* body = static_cast<char*>(heap_caps_malloc(
        kMaximumDescriptionBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!body) return false;
    size_t used = 0;
    const bool fetched = fetchHttp(location, HTTP_METHOD_GET, nullptr, 0, body,
                                   kMaximumDescriptionBytes + 1, used);
    dlna::DeviceDescription description{};
    const bool parsed = fetched && dlna::parseDeviceDescription(
        body, used, location, description);
    heap_caps_free(body);
    if (!parsed) return false;
    output = {};
    std::snprintf(output.summary.name, sizeof(output.summary.name), "%s",
                  description.friendly_name);
    hostFromUrl(location, output.summary.address,
                sizeof(output.summary.address));
    std::snprintf(output.udn, sizeof(output.udn), "%s", description.udn);
    std::snprintf(output.description_url, sizeof(output.description_url), "%s",
                  location);
    std::snprintf(output.control_url, sizeof(output.control_url), "%s",
                  description.control_url);
    return true;
}

bool DlnaService::loadCacheFile() {
    char ssid[33]{};
    char path[96]{};
    if (!currentWifiSsid(ssid, sizeof(ssid)) ||
        !cachePath(ssid, false, path, sizeof(path)) ||
        mountEdgeStorage() != ESP_OK) return false;
    FILE* file = std::fopen(path, "rb");
    if (!file) return false;
    auto* cache = static_cast<DlnaCacheFile*>(heap_caps_calloc(
        1, sizeof(DlnaCacheFile), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!cache) {
        std::fclose(file);
        return false;
    }
    const size_t read = std::fread(cache, 1, sizeof(*cache), file);
    const int trailing = std::fgetc(file);
    std::fclose(file);
    const uint32_t stored_checksum = cache->checksum;
    const bool current_schema = read == sizeof(*cache) &&
        cache->schema == kCacheSchema && cache->size == sizeof(*cache);
    const bool legacy_schema = read == kLegacyCacheSize &&
        cache->schema == kLegacyCacheSchema &&
        cache->size == kLegacyCacheSize;
    const bool valid = (current_schema || legacy_schema) && trailing == EOF &&
        cache->magic == kCacheMagic &&
        stored_checksum == cacheChecksum(cache, read) &&
        cache->server_count <= kMaximumServers &&
        terminated(cache->ssid) && std::strcmp(cache->ssid, ssid) == 0 &&
        terminated(cache->selected_udn);
    if (!valid) {
        ESP_LOGW(kTag, "ignored invalid DLNA cache for SSID %s", ssid);
        heap_caps_free(cache);
        return false;
    }
    for (size_t index = 0; index < cache->server_count; ++index) {
        const DlnaCacheServer& server = cache->servers[index];
        if (!terminated(server.summary.name) ||
            !terminated(server.summary.address) || !terminated(server.udn) ||
            !terminated(server.description_url) ||
            !terminated(server.control_url) || !server.summary.name[0] ||
            !server.control_url[0]) {
            ESP_LOGW(kTag, "ignored malformed DLNA cache record for SSID %s",
                     ssid);
            heap_caps_free(cache);
            return false;
        }
    }
    if (current_schema && cache->queue_saved &&
        (!terminated(cache->queue_container_id) ||
         !terminated(cache->queue_selected_object_id) ||
         !terminated(cache->queue_context_title) ||
         !cache->queue_container_id[0] ||
         !cache->queue_selected_object_id[0])) {
        ESP_LOGW(kTag, "ignored malformed saved DLNA queue for SSID %s", ssid);
        cache->queue_saved = 0;
    }

    xSemaphoreTake(mutex_, portMAX_DELAY);
    const uint32_t revision = snapshot_.revision + 1;
    const uint32_t web_revision = web_browser_.revision + 1;
    snapshot_ = {};
    snapshot_.state = DlnaState::Ready;
    snapshot_.selected_server = cache->selected_server < cache->server_count
        ? cache->selected_server : UINT8_MAX;
    snapshot_.server_count = cache->server_count;
    snapshot_.revision = revision;
    web_browser_ = {};
    web_browser_.revision = web_revision;
    std::memset(servers_, 0, sizeof(ServerRecord) * kMaximumServers);
    std::memset(entries_, 0, sizeof(dlna::BrowseEntry) * kPageSize);
    std::memset(web_entries_, 0, sizeof(dlna::BrowseEntry) * kPageSize);
    clearQueueLocked();
    for (size_t index = 0; index < cache->server_count; ++index) {
        const DlnaCacheServer& source = cache->servers[index];
        ServerRecord& target = servers_[index];
        target.summary = source.summary;
        std::snprintf(target.udn, sizeof(target.udn), "%s", source.udn);
        std::snprintf(target.description_url, sizeof(target.description_url),
                      "%s", source.description_url);
        std::snprintf(target.control_url, sizeof(target.control_url), "%s",
                      source.control_url);
        snapshot_.servers[index] = target.summary;
        if (cache->selected_udn[0] && target.udn[0] &&
            std::strcmp(cache->selected_udn, target.udn) == 0) {
            snapshot_.selected_server = static_cast<uint8_t>(index);
        }
    }
    cache_loaded_ = snapshot_.selected_server < snapshot_.server_count;
    if (current_schema && cache->queue_saved) {
        std::snprintf(queue_container_id_, sizeof(queue_container_id_), "%s",
                      cache->queue_container_id);
        std::snprintf(queue_selected_object_id_,
                      sizeof(queue_selected_object_id_), "%s",
                      cache->queue_selected_object_id);
        std::snprintf(queue_context_title_, sizeof(queue_context_title_), "%s",
                      cache->queue_context_title);
        snapshot_.queue_saved = true;
        std::snprintf(snapshot_.queue_context_title,
                      sizeof(snapshot_.queue_context_title), "%s",
                      queue_context_title_);
    }
    xSemaphoreGive(mutex_);
    ESP_LOGI(kTag, "restored %u cached server(s) for SSID %s, selected=%u",
             static_cast<unsigned>(cache->server_count), ssid,
             static_cast<unsigned>(snapshot_.selected_server));
    heap_caps_free(cache);
    publish();
    return true;
}

bool DlnaService::persistCacheFile() {
    char ssid[33]{};
    char path[96]{};
    char temporary_path[96]{};
    if (!currentWifiSsid(ssid, sizeof(ssid)) ||
        !cachePath(ssid, false, path, sizeof(path)) ||
        !cachePath(ssid, true, temporary_path, sizeof(temporary_path)) ||
        mountEdgeStorage() != ESP_OK) return false;
    auto* cache = static_cast<DlnaCacheFile*>(heap_caps_calloc(
        1, sizeof(DlnaCacheFile), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!cache) return false;
    cache->magic = kCacheMagic;
    cache->schema = kCacheSchema;
    cache->size = sizeof(*cache);
    std::snprintf(cache->ssid, sizeof(cache->ssid), "%s", ssid);
    xSemaphoreTake(mutex_, portMAX_DELAY);
    cache->server_count = snapshot_.server_count;
    if (snapshot_.selected_server < snapshot_.server_count) {
        cache->selected_server = snapshot_.selected_server;
        std::snprintf(cache->selected_udn, sizeof(cache->selected_udn), "%s",
                      servers_[snapshot_.selected_server].udn);
    }
    for (size_t index = 0; index < cache->server_count; ++index) {
        DlnaCacheServer& target = cache->servers[index];
        const ServerRecord& source = servers_[index];
        target.summary = source.summary;
        std::snprintf(target.udn, sizeof(target.udn), "%s", source.udn);
        std::snprintf(target.description_url, sizeof(target.description_url),
                      "%s", source.description_url);
        std::snprintf(target.control_url, sizeof(target.control_url), "%s",
                      source.control_url);
    }
    if (queue_container_id_[0] && queue_selected_object_id_[0]) {
        cache->queue_saved = 1;
        std::snprintf(cache->queue_container_id,
                      sizeof(cache->queue_container_id), "%s",
                      queue_container_id_);
        std::snprintf(cache->queue_selected_object_id,
                      sizeof(cache->queue_selected_object_id), "%s",
                      queue_selected_object_id_);
        std::snprintf(cache->queue_context_title,
                      sizeof(cache->queue_context_title), "%s",
                      queue_context_title_);
    }
    xSemaphoreGive(mutex_);
    cache->checksum = cacheChecksum(cache, sizeof(*cache));

    FILE* file = std::fopen(temporary_path, "wb");
    bool okay = file && std::fwrite(cache, 1, sizeof(*cache), file) ==
        sizeof(*cache);
    if (okay && std::fflush(file) != 0) okay = false;
    if (file && std::fclose(file) != 0) okay = false;
    if (!okay || std::rename(temporary_path, path) != 0) {
        std::remove(temporary_path);
        okay = false;
    }
    ESP_LOGI(kTag, "DLNA cache %s for SSID %s (%u server(s))",
             okay ? "saved" : "save failed", ssid,
             static_cast<unsigned>(cache->server_count));
    heap_caps_free(cache);
    return okay;
}

bool DlnaService::restore() {
    if (!wifi_.connected()) {
        setState(DlnaState::Idle);
        return false;
    }
    char location[dlna::kLocationCapacity]{};
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const uint8_t index = snapshot_.selected_server;
    if (index < snapshot_.server_count)
        std::snprintf(location, sizeof(location), "%s", servers_[index].description_url);
    xSemaphoreGive(mutex_);
    ServerRecord refreshed{};
    if (location[0] && fetchDescription(location, refreshed)) {
        xSemaphoreTake(mutex_, portMAX_DELAY);
        servers_[index] = refreshed;
        snapshot_.servers[index] = refreshed.summary;
        ++snapshot_.revision;
        xSemaphoreGive(mutex_);
        requestCachePersist();
        publish();
        return true;
    }
    ESP_LOGW(kTag, "cached DLNA endpoint is unavailable; rediscovering it");
    return false;
}

bool DlnaService::discover() {
    if (!wifi_.connected()) {
        setState(DlnaState::Error, "Wi-Fi is not connected");
        return false;
    }
    struct ScanBuffers {
        char locations[kMaximumServers][dlna::kLocationCapacity]{};
        char response[1536]{};
        dlna::SsdpResponse parsed{};
        ServerRecord server{};
    };
    auto release = [](ScanBuffers* p) { p->~ScanBuffers(); heap_caps_free(p); };
    void* memory = heap_caps_malloc(sizeof(ScanBuffers), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) {
        setState(DlnaState::Error, "Not enough PSRAM for SSDP");
        return false;
    }
    std::unique_ptr<ScanBuffers, decltype(release)> buffers(new (memory) ScanBuffers{}, release);
    char previously_selected_udn[dlna::kUdnCapacity]{};
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (snapshot_.selected_server < snapshot_.server_count) {
        std::snprintf(previously_selected_udn,
                      sizeof(previously_selected_udn), "%s",
                      servers_[snapshot_.selected_server].udn);
    }
    const uint32_t next_revision = snapshot_.revision + 1;
    const uint32_t next_web_revision = web_browser_.revision + 1;
    snapshot_ = {};
    snapshot_.state = DlnaState::Discovering;
    snapshot_.selected_server = UINT8_MAX;
    snapshot_.revision = next_revision;
    web_browser_ = {};
    web_browser_.state = DlnaState::Discovering;
    web_browser_.revision = next_web_revision;
    std::memset(servers_, 0, sizeof(ServerRecord) * kMaximumServers);
    std::memset(entries_, 0, sizeof(dlna::BrowseEntry) * kPageSize);
    std::memset(web_entries_, 0, sizeof(dlna::BrowseEntry) * kPageSize);
    xSemaphoreGive(mutex_);
    publish();

    int socket_handle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_handle < 0) {
        setState(DlnaState::Error, "SSDP socket creation failed");
        return false;
    }
    timeval timeout{};
    timeout.tv_sec = 0;
    timeout.tv_usec = 250000;
    setsockopt(socket_handle, SOL_SOCKET, SO_RCVTIMEO, &timeout,
               sizeof(timeout));
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(0);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(socket_handle, reinterpret_cast<sockaddr*>(&local),
             sizeof(local)) != 0) {
        close(socket_handle);
        setState(DlnaState::Error, "SSDP socket bind failed");
        return false;
    }
    sockaddr_in multicast{};
    multicast.sin_family = AF_INET;
    multicast.sin_port = htons(kSsdpPort);
    inet_pton(AF_INET, kSsdpAddress, &multicast.sin_addr);

    auto& locations = buffers->locations;
    size_t location_count = 0;
    const int64_t started = esp_timer_get_time();
    int64_t next_send = started;
    auto& response = buffers->response;
    while (esp_timer_get_time() - started < kDiscoveryWindowUs) {
        const int64_t now = esp_timer_get_time();
        if (now >= next_send) {
            sendto(socket_handle, kSearchRequest, std::strlen(kSearchRequest), 0,
                   reinterpret_cast<sockaddr*>(&multicast), sizeof(multicast));
            next_send = now + 1200000;
        }
        const int received = recvfrom(socket_handle, response,
                                      sizeof(response) - 1, 0, nullptr, nullptr);
        if (received <= 0) continue;
        response[received] = '\0';
        auto& parsed = buffers->parsed;
        parsed = {};
        if (!dlna::parseSsdpResponse(response, static_cast<size_t>(received),
                                     parsed)) continue;
        bool duplicate = false;
        for (size_t index = 0; index < location_count; ++index) {
            if (std::strcmp(locations[index], parsed.location) == 0) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate && location_count < kMaximumServers) {
            std::snprintf(locations[location_count],
                          sizeof(locations[location_count]), "%s",
                          parsed.location);
            ++location_count;
        }
    }
    close(socket_handle);

    for (size_t index = 0; index < location_count; ++index) {
        auto& server = buffers->server;
        if (!fetchDescription(locations[index], server)) {
            ESP_LOGW(kTag, "invalid MediaServer description: %s",
                     locations[index]);
            continue;
        }
        xSemaphoreTake(mutex_, portMAX_DELAY);
        bool duplicate = false;
        for (size_t existing = 0; existing < snapshot_.server_count; ++existing) {
            duplicate = server.udn[0] && servers_[existing].udn[0] &&
                std::strcmp(server.udn, servers_[existing].udn) == 0;
            if (duplicate) break;
        }
        if (!duplicate && snapshot_.server_count < kMaximumServers) {
            const size_t target = snapshot_.server_count++;
            servers_[target] = server;
            snapshot_.servers[target] = server.summary;
            if (previously_selected_udn[0] && server.udn[0] &&
                std::strcmp(previously_selected_udn, server.udn) == 0) {
                snapshot_.selected_server = static_cast<uint8_t>(target);
            }
            ++snapshot_.revision;
            ESP_LOGI(kTag, "MediaServer %u: %s (%s)",
                     static_cast<unsigned>(target), server.summary.name,
                     server.summary.address);
        }
        xSemaphoreGive(mutex_);
        publish();
    }
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool found = snapshot_.server_count != 0;
    const bool selected = snapshot_.selected_server < snapshot_.server_count;
    xSemaphoreGive(mutex_);
    if (!found) {
        setState(DlnaState::Error, "No DLNA MediaServer found");
        return false;
    }
    // A transient outage must not replace the saved selection with unrelated servers.
    if (selected || !previously_selected_udn[0]) requestCachePersist();
    if (!selected) setState(DlnaState::Ready);
    return selected;
}

void DlnaService::selectServer(uint8_t index) {
    xSemaphoreTake(mutex_, portMAX_DELAY);
    if (index >= snapshot_.server_count) {
        xSemaphoreGive(mutex_);
        setState(DlnaState::Error, "DLNA server is no longer available");
        return;
    }
    snapshot_.selected_server = index;
    snapshot_.entry_count = 0;
    snapshot_.starting_index = 0;
    snapshot_.total_matches = 0;
    std::snprintf(snapshot_.object_id, sizeof(snapshot_.object_id), "0");
    snapshot_.error[0] = '\0';
    const uint32_t next_web_revision = web_browser_.revision + 1;
    web_browser_ = {};
    web_browser_.revision = next_web_revision;
    std::memset(web_entries_, 0, sizeof(dlna::BrowseEntry) * kPageSize);
    clearQueueLocked();
    ++snapshot_.revision;
    xSemaphoreGive(mutex_);
    publish();
    requestCachePersist();
    browse("0", 0);
}

bool DlnaService::fetchBrowse(const ServerRecord& server,
                              const char* object_id,
                              uint32_t starting_index,
                              dlna::BrowseEntry* output,
                              dlna::BrowseSummary& summary, size_t limit) {
    char request[1152]{};
    summary = {};
    auto* response = static_cast<char*>(heap_caps_malloc(
        kMaximumSoapBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto* scratch = static_cast<char*>(heap_caps_malloc(
        kMaximumSoapBytes + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!response || !scratch) {
        heap_caps_free(response);
        heap_caps_free(scratch);
        return false;
    }
    // Keep logical pages aligned even when WMP supplies many resources per track.
    // NumberReturned includes filtered items. Only visible items occupy output.
    bool parsed = false;
    size_t batch = limit;
    bool all_fields = false;
    while (summary.number_returned < limit) {
        const uint32_t offset = starting_index + summary.number_returned;
        if (offset < starting_index) break;
        batch = std::min<size_t>(batch, limit - summary.number_returned);
        const size_t length = dlna::buildBrowseRequest(
            object_id, offset, batch, request, sizeof(request), all_fields);
        size_t used = 0;
        bool oversized = false;
        int status = 0;
        if (!length || !fetchHttp(server.control_url, HTTP_METHOD_POST,
                                  request, length, response,
                                  kMaximumSoapBytes + 1, used, &oversized, limit < kPageSize, &status)) {
            // Some older servers only support the wildcard Filter.
            if (!all_fields && (status == 400 || status == 500)) {
                all_fields = true;
                continue;
            }
            if (!oversized || batch == 1) break;
            batch /= 2;
            ESP_LOGI(kTag, "DLNA response too large, retrying %u entries at %lu",
                     static_cast<unsigned>(batch), static_cast<unsigned long>(offset));
            continue;
        }
        dlna::BrowseSummary part{};
        if (!dlna::parseBrowseResponse(response, used, scratch, kMaximumSoapBytes + 1,
                output + summary.count, batch, part) || part.truncated ||
                part.number_returned > batch || part.count > part.number_returned) break;
        summary.total_matches = part.total_matches;
        summary.number_returned += part.number_returned;
        summary.count += part.count;
        if (!part.number_returned || summary.number_returned == limit ||
            offset + part.number_returned >= part.total_matches) {
            parsed = true;
            break;
        }
    }
    heap_caps_free(response);
    heap_caps_free(scratch);
    return parsed;
}

void DlnaService::browse(const char* object_id, uint32_t starting_index,
                         bool web_browser) {
    ServerRecord server{};
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const uint8_t selected = snapshot_.selected_server;
    if (selected < snapshot_.server_count) server = servers_[selected];
    xSemaphoreGive(mutex_);
    auto set_browser_state = [&](DlnaState state, const char* error = nullptr) {
        if (!web_browser) {
            setState(state, error);
            return;
        }
        xSemaphoreTake(mutex_, portMAX_DELAY);
        web_browser_.state = state;
        std::snprintf(web_browser_.error, sizeof(web_browser_.error), "%s",
                      error ? error : "");
        ++web_browser_.revision;
        xSemaphoreGive(mutex_);
    };
    if (!server.control_url[0]) {
        set_browser_state(DlnaState::Error, "Select a DLNA server first");
        return;
    }
    set_browser_state(DlnaState::Browsing);
    auto* page = static_cast<dlna::BrowseEntry*>(heap_caps_calloc(
        kPageSize, sizeof(dlna::BrowseEntry),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!page) {
        set_browser_state(DlnaState::Error,
                          "Not enough PSRAM for DLNA browser");
        return;
    }
    dlna::BrowseSummary summary{};
    const bool okay = fetchBrowse(server, object_id, starting_index, page,
                                  summary);
    if (okay) {
        // A generic storage folder may contain only photos or videos. Check a
        // small sample, without recursively walking a NAS just to draw icons.
        const auto deadline = esp_timer_get_time() + 1500000;
        dlna::BrowseEntry* probe = nullptr;
        for (size_t i = 0; i < summary.count && std::strcmp(object_id, "0"); ++i) {
            auto& folder = page[i];
            if (!folder.inspect_children || !folder.object_id[0]) continue;
            if (esp_timer_get_time() >= deadline || uxQueueMessagesWaiting(queue_)) break;
            if (!probe) probe = static_cast<dlna::BrowseEntry*>(heap_caps_calloc(
                8, sizeof(dlna::BrowseEntry), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            dlna::BrowseSummary sample{};
            if (!probe || !fetchBrowse(server, folder.object_id, 0, probe, sample, 4)) break;
            for (size_t j = 0; j < sample.count; ++j) {
                if (probe[j].can_play) { folder.can_play = true; break; }
            }
            // Also handle albums split into CD1/CD2 storage folders.
            for (size_t j = 0; !folder.can_play && j < sample.count; ++j) {
                if (!probe[j].inspect_children || !probe[j].object_id[0]) continue;
                if (esp_timer_get_time() >= deadline || uxQueueMessagesWaiting(queue_)) break;
                dlna::BrowseSummary child{};
                if (!fetchBrowse(server, probe[j].object_id, 0, probe + 4, child, 4)) break;
                for (size_t k = 0; k < child.count; ++k) {
                    if (probe[4 + k].can_play) { folder.can_play = true; break; }
                }
            }
        }
        heap_caps_free(probe);
        xSemaphoreTake(mutex_, portMAX_DELAY);
        dlna::BrowseEntry* target_entries = web_browser
            ? web_entries_ : entries_;
        std::memset(target_entries, 0,
                    sizeof(dlna::BrowseEntry) * kPageSize);
        std::memcpy(target_entries, page,
                    sizeof(dlna::BrowseEntry) * summary.count);
        if (web_browser) {
            web_browser_.entry_count = static_cast<uint8_t>(summary.count);
            web_browser_.starting_index = starting_index;
            web_browser_.total_matches = summary.total_matches;
            std::snprintf(web_browser_.object_id,
                          sizeof(web_browser_.object_id), "%s", object_id);
            web_browser_.state = DlnaState::Ready;
            web_browser_.error[0] = '\0';
            ++web_browser_.revision;
        } else {
            snapshot_.entry_count = static_cast<uint8_t>(summary.count);
            snapshot_.starting_index = starting_index;
            snapshot_.total_matches = summary.total_matches;
            std::snprintf(snapshot_.object_id, sizeof(snapshot_.object_id), "%s",
                          object_id);
            snapshot_.state = DlnaState::Ready;
            snapshot_.error[0] = '\0';
            ++snapshot_.revision;
        }
        xSemaphoreGive(mutex_);
        ESP_LOGI(kTag, "%sBrowse '%s': %u/%lu entries from %s",
                 web_browser ? "WebUI " : "", object_id,
                 static_cast<unsigned>(summary.count),
                 static_cast<unsigned long>(summary.total_matches),
                 server.summary.name);
        if (!web_browser) publish();
    } else {
        set_browser_state(DlnaState::Error, "ContentDirectory Browse failed");
    }
    heap_caps_free(page);
}

void DlnaService::buildQueue(const char* container_id,
                             const char* selected_object_id,
                             const char* context_title, bool restoring) {
    ServerRecord server{};
    xSemaphoreTake(mutex_, portMAX_DELAY);
    const uint8_t selected_server = snapshot_.selected_server;
    if (selected_server < snapshot_.server_count)
        server = servers_[selected_server];
    xSemaphoreGive(mutex_);

    auto fail = [&](const char* reason) {
        ESP_LOGE(kTag, "DLNA queue build failed: %s", reason);
        app::Command command{};
        command.kind = app::CommandKind::DlnaQueueFailed;
        app::post_command(command);
    };
    if (!server.control_url[0]) {
        fail("no selected server");
        return;
    }

    auto* page = static_cast<dlna::BrowseEntry*>(heap_caps_calloc(
        kPageSize, sizeof(dlna::BrowseEntry),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    // A directly started media folder may contain album folders rather than
    // audio items itself. Walk a bounded breadth-first container queue so an
    // artist, album group or ordinary music directory can still become one
    // flat playback queue. Root/category containers are filtered by the UI;
    // this worker only applies hard resource limits.
    struct PendingContainer {
        char object_id[dlna::kObjectIdCapacity]{};
    };
    constexpr size_t kMaximumQueueContainers = 128;
    auto* pending = static_cast<PendingContainer*>(heap_caps_calloc(
        kMaximumQueueContainers, sizeof(PendingContainer),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    size_t capacity = 32;
    auto* built = static_cast<dlna::PlaybackTrack*>(heap_caps_calloc(
        capacity, sizeof(dlna::PlaybackTrack),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!page || !pending || !built) {
        heap_caps_free(page);
        heap_caps_free(pending);
        heap_caps_free(built);
        fail("not enough PSRAM");
        return;
    }

    size_t count = 0;
    size_t selected = SIZE_MAX;
    char effective_selected_object_id[dlna::kObjectIdCapacity]{};
    const bool select_first_track = !selected_object_id ||
        !selected_object_id[0];
    size_t pending_count = 1;
    size_t pending_index = 0;
    std::snprintf(pending[0].object_id,
                  sizeof(pending[0].object_id), "%s", container_id);
    bool okay = true;
    bool container_limit_reached = false;
    while (pending_index < pending_count && count < kMaximumQueueTracks) {
        const PendingContainer current = pending[pending_index++];
        uint32_t starting_index = 0;
        while (count < kMaximumQueueTracks) {
            std::memset(page, 0, sizeof(dlna::BrowseEntry) * kPageSize);
            dlna::BrowseSummary summary{};
            if (!fetchBrowse(server, current.object_id, starting_index,
                             page, summary)) {
                okay = false;
                break;
            }
            for (size_t index = 0;
                 index < summary.count && count < kMaximumQueueTracks;
                 ++index) {
                const dlna::BrowseEntry& source = page[index];
                if (source.kind == dlna::EntryKind::Container) {
                    if (!source.object_id[0] || (!source.can_play && !source.inspect_children)) continue;
                    bool known = false;
                    for (size_t known_index = 0;
                         known_index < pending_count; ++known_index) {
                        if (std::strcmp(pending[known_index].object_id,
                                        source.object_id) == 0) {
                            known = true;
                            break;
                        }
                    }
                    if (!known && pending_count < kMaximumQueueContainers) {
                        std::snprintf(pending[pending_count].object_id,
                                      sizeof(pending[pending_count].object_id),
                                      "%s", source.object_id);
                        ++pending_count;
                    } else if (!known) {
                        container_limit_reached = true;
                    }
                    continue;
                }
                if (source.kind != dlna::EntryKind::AudioItem ||
                    !source.resource_url[0]) continue;
                if (count == capacity) {
                    const size_t next_capacity = std::min(
                        kMaximumQueueTracks, capacity * 2);
                    auto* resized = static_cast<dlna::PlaybackTrack*>(
                        heap_caps_realloc(built,
                                          next_capacity * sizeof(*built),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                    if (!resized) {
                        okay = false;
                        break;
                    }
                    std::memset(resized + capacity, 0,
                                (next_capacity - capacity) * sizeof(*built));
                    built = resized;
                    capacity = next_capacity;
                }
                dlna::PlaybackTrack& target = built[count];
                copyPlaybackTitle(source, target.title, sizeof(target.title));
                std::snprintf(target.artist, sizeof(target.artist), "%s",
                              source.artist);
                std::snprintf(target.album, sizeof(target.album), "%s",
                              source.album);
                std::snprintf(target.resource_url,
                              sizeof(target.resource_url), "%s",
                              source.resource_url);
                std::snprintf(target.mime_type, sizeof(target.mime_type), "%s",
                              source.mime_type);
                target.duration_ms = source.duration_ms;
                if ((select_first_track && selected == SIZE_MAX) ||
                    (source.object_id[0] && selected_object_id &&
                     std::strcmp(source.object_id,
                                 selected_object_id) == 0)) {
                    selected = count;
                    std::snprintf(effective_selected_object_id,
                                  sizeof(effective_selected_object_id), "%s",
                                  source.object_id);
                }
                ++count;
            }
            if (!okay || summary.number_returned == 0) break;
            starting_index += summary.number_returned;
            if ((summary.total_matches &&
                 starting_index >= summary.total_matches) ||
                summary.number_returned < kPageSize) break;
        }
        if (!okay) break;
    }

    heap_caps_free(page);
    heap_caps_free(pending);
    if (!okay || !count || selected == SIZE_MAX) {
        heap_caps_free(built);
        fail(!okay ? "ContentDirectory paging failed"
                   : !count ? "container has no playable audio"
                            : "selected item was not found in queue");
        return;
    }
    auto* exact = static_cast<dlna::PlaybackTrack*>(heap_caps_realloc(
        built, count * sizeof(*built),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (exact) built = exact;

    xSemaphoreTake(mutex_, portMAX_DELAY);
    heap_caps_free(queue_tracks_);
    queue_tracks_ = built;
    queue_count_ = count;
    queue_selected_ = selected;
    ++queue_revision_;
    std::snprintf(queue_container_id_, sizeof(queue_container_id_), "%s",
                  container_id);
    std::snprintf(queue_selected_object_id_,
                  sizeof(queue_selected_object_id_), "%s",
                  effective_selected_object_id[0]
                      ? effective_selected_object_id : selected_object_id);
    std::snprintf(queue_context_title_, sizeof(queue_context_title_), "%s",
                  context_title && context_title[0] ? context_title : "DLNA");
    snapshot_.queue_count = static_cast<uint16_t>(std::min<size_t>(
        queue_count_, UINT16_MAX));
    snapshot_.queue_selected = static_cast<uint16_t>(std::min<size_t>(
        queue_selected_, UINT16_MAX));
    snapshot_.queue_revision = queue_revision_;
    snapshot_.queue_saved = true;
    std::snprintf(snapshot_.queue_context_title,
                  sizeof(snapshot_.queue_context_title), "%s",
                  queue_context_title_);
    const uint32_t revision = queue_revision_;
    xSemaphoreGive(mutex_);

    requestCachePersist();

    app::Command ready{};
    ready.kind = app::CommandKind::DlnaQueueReady;
    ready.playback_revision = revision;
    ready.station_index = static_cast<uint16_t>(selected);
    ready.enabled = restoring;
    std::snprintf(ready.dlna_context_title,
                  sizeof(ready.dlna_context_title), "%s",
                  context_title && context_title[0] ? context_title : "DLNA");
    if (!app::post_command(ready)) {
        ESP_LOGW(kTag, "DLNA queue-ready command was dropped");
    }
    ESP_LOGI(kTag,
             "DLNA queue ready: container='%s' tracks=%u selected=%u%s%s",
             container_id, static_cast<unsigned>(count),
             static_cast<unsigned>(selected + 1),
             count == kMaximumQueueTracks ? " (track limit reached)" : "",
             container_limit_reached ? " (folder limit reached)" : "");
}

} // namespace net
