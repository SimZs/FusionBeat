#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "audio/audio_output.h"
#include "audio/loudness_meter.h"
#include "app/loudness_profile_store.h"
#include "esp_http_client.h"
#include "esp_audio_simple_dec.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "net/saved_wifi.h"
#include "net/dlna_protocol.h"
#include "net/station_catalog.h"

namespace app { struct RadioFailure; }

namespace audio {

// Plays a selected playlist station; direct MP3, ADTS AAC, native FLAC and Ogg are supported.
class RadioStream final {
    enum class StreamMode : uint8_t { WebRadio = 0, DlnaTrack };

public:
    RadioStream(AudioOutput& output, const net::StationCatalog& catalog, net::SavedWifi& wifi,
                app::LoudnessProfileStore& loudness_profiles)
        : output_(output), catalog_(catalog), wifi_(wifi),
          loudness_profiles_(loudness_profiles) {}
    bool begin();
    void setEnabled(bool enabled) {
        enabled_.store(enabled, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_acq_rel);
    }
    bool waitIdle(TickType_t timeout) const;
    bool selectStation(size_t index, uint32_t ui_generation) {
        net::Station station{};
        if (!catalog_.copyAt(index, station)) return false;
        stream_mode_.store(StreamMode::WebRadio, std::memory_order_release);
        selected_.store(index, std::memory_order_release);
        ui_generation_.store(ui_generation, std::memory_order_release);
        dlna_position_ms_.store(0, std::memory_order_release);
        revision_.fetch_add(1, std::memory_order_acq_rel);
        return true;
    }
    bool selectDlnaTrack(const net::dlna::PlaybackTrack& track,
                         size_t index, uint32_t ui_generation,
                         uint32_t start_position_ms = 0);
    uint32_t revision() const { return revision_.load(std::memory_order_acquire); }
    bool wifiConnected() const { return wifi_.connected(); }
    bool active() const { return active_.load(std::memory_order_acquire); }
    uint32_t streamBitrateBps() const {
        return stream_bitrate_bps_.load(std::memory_order_acquire);
    }
    uint32_t networkBufferedBytes() const {
        return network_buffered_bytes_.load(std::memory_order_acquire);
    }
    uint32_t dlnaPositionMs() const {
        return dlna_position_ms_.load(std::memory_order_acquire);
    }

private:
    // A web-radio connection replaced in the background. Bytes before
    // `offset` in the compressed stream belong to the previous connection.
    struct StreamSplice {
        uint64_t offset = 0;
        uint32_t metadata_interval = 0;
        uint32_t icy_bitrate_kbps = 0;
        char content_type[64] = {};
    };

    struct DownloadContext {
        uint32_t revision = 0;
        uint32_t ui_generation = 1;
        uint32_t output_epoch = 0;
        app::ui_contract::MediaSource media_source =
            app::ui_contract::MediaSource::Web;
        esp_audio_simple_dec_handle_t decoder = nullptr;
        esp_audio_simple_dec_type_t decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
        uint8_t* decoded = nullptr;
        int16_t* stereo = nullptr;
        uint8_t* compressed = nullptr;
        LoudnessMeter* loudness = nullptr;
        LoudnessGain gain{};
        size_t decoded_capacity = 0;
        size_t stereo_capacity = 0;
        size_t compressed_capacity = 0;
        size_t compressed_used = 0;
        size_t audio_bytes_without_pcm = 0;
        int64_t last_pcm_us = 0;
        // Live Vorbis stations can chain a new logical Ogg stream per song.
        // Only the fixed page header and its lacing table span input chunks.
        uint8_t ogg_header[27 + 255]{};
        size_t ogg_header_used = 0;
        size_t ogg_payload_left = 0;
        uint32_t vorbis_serial = 0;
        bool track_vorbis_pages = false;
        bool track_flac_pages = false;
        bool flac_headers = false;
        bool flac_tag_page = false;
        bool flac_tag_published = false;
        uint32_t flac_serial = 0;
        size_t lace_index = 0;
        size_t lace_offset = 0;
        size_t packet_bytes = 0;
        uint8_t packet_type = 0;
        uint8_t* comment_packet = nullptr;
        size_t comment_capacity = 0;
        bool vorbis_serial_known = false;
        char content_type[64] = {};
        char station_name[96] = {};
        char format_name[12] = {};
        uint32_t metadata_interval = 0;
        uint32_t icy_bitrate_kbps = 0;
        // Decoder-reported or measured bitrate; sizes high-rate refills.
        uint32_t stream_kbps = 0;
        uint32_t audio_until_metadata = 0;
        uint16_t metadata_remaining = 0;
        size_t metadata_used = 0;
        uint32_t metadata_blocks = 0;
        uint32_t metadata_nonempty = 0;
        uint32_t metadata_titles = 0;
        char metadata[512] = {};
        char last_title[96] = {};
        bool external_metadata = false;
        bool force_playlist_station_name = false;
        bool allow_icy_metadata = true;
        bool leading_id3_checked = false;
        size_t leading_id3_remaining = 0;
        bool format_ready = false;
        bool estimate_flac_bitrate = false;
        uint64_t bitrate_window_bytes = 0;
        uint32_t bitrate_window_frames = 0;
        bool learned_gain_available = false;
        int16_t learned_gain_tenths_db = 0;
        uint64_t profile_identity = 0;
        int64_t last_profile_save_us = 0;
        bool failed = false;
        app::TextId decode_error = app::TextId::RadioDecodeFailed;
        uint32_t frames = 0;
        uint32_t sample_rate = 0;
        uint8_t pcm_channels = 0;
        uint32_t duration_ms = 0;
        uint32_t start_position_ms = 0;
        // DLNA files can start through an HTTP byte range slightly before the
        // requested timestamp.  `frames` is initialised from this base once
        // the decoder reports its sample rate, then the existing PCM discard
        // path advances precisely to `start_position_ms`.
        uint32_t seek_base_position_ms = 0;
        uint64_t requested_range_start = 0;
        uint64_t response_range_start = 0;
        uint64_t response_range_total = 0;
        bool range_request_active = false;
        bool range_timeline_exact = false;
        bool response_accepts_ranges = false;
        uint32_t last_progress_second = UINT32_MAX;
        std::atomic<uint32_t> input_bytes{0};
        uint32_t last_log_input_bytes = 0;
        std::atomic<uint32_t> worst_read_gap_ms{0};
        std::atomic<uint64_t> http_read_us{0};
        std::atomic<uint32_t> http_reads{0};
        std::atomic<uint64_t> network_wait_us{0};
        std::atomic<uint32_t> network_high_water_bytes{0};
        uint64_t decode_us = 0;
        uint64_t loudness_us = 0;
        uint64_t gain_us = 0;
        uint64_t pcm_wait_us = 0;
        std::atomic<uint32_t> http_eagain{0};
        uint32_t decoded_bytes = 0;
        int64_t last_log = 0;
        int64_t next_cooperative_yield_us = 0;
        StreamBufferHandle_t network_stream = nullptr;
        size_t network_capacity = 0;
        // Reader task only: while set, response headers of a background
        // reconnect go here instead of the fields the decoder still uses.
        StreamSplice* reconnect_headers = nullptr;
        std::atomic<uint32_t> reconnects{0};
    };

    struct NetworkReaderContext {
        RadioStream* owner = nullptr;
        DownloadContext* download = nullptr;
        esp_http_client_handle_t client = nullptr;
        StreamBufferHandle_t stream = nullptr;
        SemaphoreHandle_t stopped = nullptr;
        uint8_t* read_buffer = nullptr;
        size_t read_capacity = 0;
        uint32_t revision = 0;
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        const char* end_reason = "connection ended";
        app::TextId failure_reason = app::TextId::RadioReadFailed;
        uint32_t stack_high_water = 0;
        // Background reconnect (web radio only; DLNA keeps its byte timeline).
        bool allow_reconnect = false;
        QueueHandle_t splices = nullptr;
        uint64_t written_bytes = 0;
        uint64_t bytes_since_reconnect = 0;
        uint32_t failed_reconnects = 0;
        std::atomic<bool> reconnecting{false};
    };

    static void taskEntry(void* context);
    static void metadataTaskEntry(void* context);
    static void networkTaskEntry(void* context);
    static esp_err_t httpEvent(esp_http_client_event_t* event);
    void run();
    void runMetadata();
    void readNetwork(NetworkReaderContext& context);
    bool reconnectStream(NetworkReaderContext& reader, const char* reason);
    void restartStreamParsing(DownloadContext& context, const StreamSplice& splice);
    bool playOnce(const net::Station* station,
                  const net::dlna::PlaybackTrack* dlna_track,
                  size_t index, uint32_t revision, bool& completed, app::RadioFailure& failure);
    bool consume(DownloadContext& context, uint8_t* data, int length);
    void scanFlacTags(DownloadContext& context, const uint8_t* data, size_t length);
    bool decodePayload(DownloadContext& context, uint8_t* data, size_t length);
    bool consumeIcy(DownloadContext& context, uint8_t* data, int length);
    void publishMetadata(DownloadContext& context);
    void status(app::TextId message);

    AudioOutput& output_;
    const net::StationCatalog& catalog_;
    net::SavedWifi& wifi_;
    app::LoudnessProfileStore& loudness_profiles_;
    std::atomic<bool> keep_wifi_connected_{true};
    std::atomic<StreamMode> stream_mode_{StreamMode::WebRadio};
    std::atomic<bool> enabled_{false};
    std::atomic<size_t> selected_{0};
    std::atomic<uint32_t> ui_generation_{1};
    std::atomic<uint32_t> revision_{1};
    std::atomic<uint32_t> stream_bitrate_bps_{0};
    std::atomic<uint32_t> network_buffered_bytes_{0};
    std::atomic<uint32_t> dlna_position_ms_{0};
    std::atomic<bool> active_{false};
    SemaphoreHandle_t selection_mutex_ = nullptr;
    net::dlna::PlaybackTrack* dlna_track_ = nullptr;
};

} // namespace audio
