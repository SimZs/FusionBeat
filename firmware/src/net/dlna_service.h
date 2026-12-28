#pragma once

#include <cstddef>
#include <cstdint>

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "net/dlna_protocol.h"

namespace net {

class SavedWifi;

enum class DlnaState : uint8_t {
    Idle = 0,
    Discovering,
    Browsing,
    Ready,
    Error,
};

struct DlnaServerSummary {
    char name[dlna::kServerNameCapacity]{};
    char address[64]{};
};

struct DlnaSnapshot {
    DlnaState state = DlnaState::Idle;
    uint32_t revision = 0;
    uint8_t server_count = 0;
    uint8_t selected_server = UINT8_MAX;
    uint8_t entry_count = 0;
    uint32_t starting_index = 0;
    uint32_t total_matches = 0;
    uint16_t queue_count = 0;
    uint16_t queue_selected = 0;
    uint32_t queue_revision = 0;
    bool queue_saved = false;
    char object_id[dlna::kObjectIdCapacity]{};
    char queue_context_title[96]{};
    char error[96]{};
    DlnaServerSummary servers[8]{};
};

struct DlnaEntrySummary {
    dlna::EntryKind kind = dlna::EntryKind::Container;
    bool can_play = false;
    char object_id[dlna::kObjectIdCapacity]{};
    char title[dlna::kTitleCapacity]{};
    char artist[dlna::kMetadataCapacity]{};
    uint32_t duration_ms = 0;
};

// Folder navigation is deliberately session-local.  The display and WebUI
// share the resulting playback queue, but not the directory currently being
// inspected, so browsing from a phone can never replace the list underneath
// the device's encoder/touch UI.
struct DlnaBrowserSnapshot {
    DlnaState state = DlnaState::Idle;
    uint32_t revision = 0;
    uint8_t entry_count = 0;
    uint32_t starting_index = 0;
    uint32_t total_matches = 0;
    char object_id[dlna::kObjectIdCapacity]{};
    char error[96]{};
};

// Native ESP-IDF SSDP + UPnP ContentDirectory service. All multicast, HTTP,
// SOAP and XML work stays on a low-priority PSRAM-stack worker. LittleFS cache
// I/O is handed back to the existing internal-stack controller task because
// flash operations temporarily disable the PSRAM cache.
class DlnaService final {
public:
    static constexpr size_t kMaximumServers = 8;
    static constexpr size_t kPageSize = 24;
    static constexpr size_t kMaximumQueueTracks = 512;

    explicit DlnaService(SavedWifi& wifi) : wifi_(wifi) {}

    bool begin();
    bool loadCache();
    bool requestRestore();
    bool requestDiscovery();
    bool requestSelectServer(uint8_t index);
    bool requestBrowse(const char* object_id, uint32_t starting_index = 0);
    bool requestWebBrowse(const char* object_id, uint32_t starting_index = 0);
    bool requestBuildQueue(const char* container_id,
                           const char* selected_object_id,
                           const char* context_title);
    bool persistCache();
    bool copySnapshot(DlnaSnapshot& output) const;
    bool copyEntry(size_t index, DlnaEntrySummary& output) const;
    bool copyWebBrowser(DlnaBrowserSnapshot& output) const;
    bool copyWebEntry(size_t index, DlnaEntrySummary& output) const;
    bool copyPlayableEntry(size_t index, dlna::BrowseEntry& output) const;
    bool copyQueueTrack(size_t index, dlna::PlaybackTrack& output) const;
    size_t queueCount() const;
    size_t queueSelected() const;
    uint32_t queueRevision() const;

private:
    enum class RequestKind : uint8_t {
        Restore,
        Discover,
        SelectServer,
        Browse,
        BuildQueue,
    };
    struct Request {
        RequestKind kind = RequestKind::Discover;
        uint8_t server_index = 0;
        uint32_t starting_index = 0;
        bool restoring = false;
        bool web_browser = false;
        char object_id[dlna::kObjectIdCapacity]{};
        char selected_object_id[dlna::kObjectIdCapacity]{};
        char context_title[96]{};
    };
    struct ServerRecord {
        DlnaServerSummary summary{};
        char udn[dlna::kUdnCapacity]{};
        char description_url[dlna::kLocationCapacity]{};
        char control_url[dlna::kUrlCapacity]{};
    };

    static void taskEntry(void* context);
    void run();
    bool restore();
    bool discover();
    void selectServer(uint8_t index);
    void browse(const char* object_id, uint32_t starting_index,
                bool web_browser = false);
    void buildQueue(const char* container_id, const char* selected_object_id,
                    const char* context_title, bool restoring = false);
    void restoreQueueOrBrowseRoot();
    void clearQueueLocked();
    bool fetchDescription(const char* location, ServerRecord& output);
    bool fetchBrowse(const ServerRecord& server, const char* object_id,
                     uint32_t starting_index, dlna::BrowseEntry* output,
                     dlna::BrowseSummary& summary, size_t limit = kPageSize);
    bool loadCacheFile();
    bool persistCacheFile();
    void requestCachePersist();
    void setState(DlnaState state, const char* error = nullptr);
    void publish();

    SavedWifi& wifi_;
    QueueHandle_t queue_ = nullptr;
    TaskHandle_t task_ = nullptr;
    mutable SemaphoreHandle_t mutex_ = nullptr;
    ServerRecord* servers_ = nullptr;
    dlna::BrowseEntry* entries_ = nullptr;
    dlna::BrowseEntry* web_entries_ = nullptr;
    dlna::PlaybackTrack* queue_tracks_ = nullptr;
    size_t queue_count_ = 0;
    size_t queue_selected_ = 0;
    uint32_t queue_revision_ = 0;
    char queue_container_id_[dlna::kObjectIdCapacity]{};
    char queue_selected_object_id_[dlna::kObjectIdCapacity]{};
    char queue_context_title_[96]{};
    DlnaSnapshot snapshot_{};
    DlnaBrowserSnapshot web_browser_{};
    bool cache_loaded_ = false; // Pending validation, protected by mutex_.
};

} // namespace net
