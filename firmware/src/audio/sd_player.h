#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "audio/audio_output.h"
#include "audio/local_metadata.h"
#include "audio/local_track_info.h"
#include "audio/loudness_meter.h"
#include "esp_audio_simple_dec.h"
#include "freertos/FreeRTOS.h"
#include "media/sd_card.h"

namespace audio {

// Local-file PCM producer. It owns no hardware: decoded stereo samples always
// enter AudioOutput's epoch-protected queue, just like the web-radio producer.
class SdPlayer final {
public:
    SdPlayer(AudioOutput& output, const media::SdCard& card)
        : output_(output), card_(card) {}

    bool begin();
    bool selectTrack(size_t index, uint32_t ui_generation,
                     uint32_t start_position_ms = 0);
    void setEnabled(bool enabled);
    void setPaused(bool paused);
    bool waitIdle(TickType_t timeout) const;
    bool waitParked(TickType_t timeout) const;
    bool active() const { return active_.load(std::memory_order_acquire); }
    uint32_t positionMs() const {
        return position_ms_.load(std::memory_order_acquire);
    }
    uint32_t durationMs() const {
        return duration_ms_.load(std::memory_order_acquire);
    }

    uint32_t revision() const {
        return revision_.load(std::memory_order_acquire);
    }
    bool mediaAccessIdle() const {
        return !active_.load(std::memory_order_acquire) ||
               parked_.load(std::memory_order_acquire);
    }

private:
    enum class PlayResult : uint8_t { Stopped, Completed, Failed };

    struct DecodeContext {
        uint32_t revision = 0;
        uint32_t ui_generation = 1;
        uint32_t output_epoch = 0;
        esp_audio_simple_dec_handle_t decoder = nullptr;
        esp_audio_simple_dec_type_t decoder_type = ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
        // The physical decoder can differ from the user-facing container.
        // Indexed M4A seeking feeds AAC access units to the AAC decoder, but
        // the track must remain identified as M4A in the UI.
        esp_audio_simple_dec_type_t display_type = ESP_AUDIO_SIMPLE_DEC_TYPE_NONE;
        uint8_t* decoded = nullptr;
        int16_t* converted = nullptr;
        int16_t* stereo = nullptr;
        uint8_t* compressed = nullptr;
        LoudnessMeter* loudness = nullptr;
        LoudnessGain gain{};
        size_t decoded_capacity = 0;
        size_t converted_capacity = 0;
        size_t stereo_capacity = 0;
        size_t compressed_capacity = 0;
        size_t compressed_used = 0;
        bool format_ready = false;
        uint32_t sample_rate = 0;
        uint32_t duration_ms = 0;
        uint32_t seek_target_ms = 0;
        uint32_t seek_base_ms = 0;
        uint64_t file_size = 0;
        uint64_t position_frames = 0;
        int64_t next_progress_us = 0;
        uint64_t input_bytes = 0;
        uint64_t decoded_bytes = 0;
        uint32_t frames = 0;
        uint64_t decode_us = 0;
        uint64_t loudness_us = 0;
        uint64_t gain_us = 0;
        uint64_t pcm_wait_us = 0;
        int64_t last_log = 0;
        uint64_t last_log_input_bytes = 0;
        int64_t next_cooperative_yield_us = 0;
    };

    static void taskEntry(void* context);
    void run();
    PlayResult playOnce(const media::SdCard::Track& track, uint32_t revision);
    bool consume(DecodeContext& context, const uint8_t* data, size_t length, bool eos);
    bool waitPlayable(DecodeContext& context);
    bool isCurrent(uint32_t revision) const;
    void status(app::TextId message, uint32_t generation) const;
    void publishProgress(DecodeContext& context, bool force = false);

    AudioOutput& output_;
    const media::SdCard& card_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> active_{false};
    std::atomic<bool> parked_{false};
    std::atomic<size_t> selected_{0};
    std::atomic<uint32_t> requested_position_ms_{0};
    std::atomic<uint32_t> position_ms_{0};
    std::atomic<uint32_t> duration_ms_{0};
    std::atomic<uint32_t> ui_generation_{1};
    std::atomic<uint32_t> revision_{1};

    // Seeking restarts the decoder, but it does not change the physical file.
    // Keep the last probe and tags in the SD task so a same-track seek does not
    // repeat several small, expensive transactions on the display's SPI bus.
    LocalTrackInfo cached_track_info_{};
    LocalMetadata cached_metadata_{};
    char cached_track_path_[media::SdCard::kPathCapacity]{};
    bool cached_track_valid_ = false;
};

} // namespace audio
