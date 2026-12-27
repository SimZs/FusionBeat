#pragma once

#include <atomic>
#include <array>
#include <cstddef>
#include <cstdint>

#include "app/equalizer.h"
#include "app/localization.h"
#include "driver/i2s_common.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"

namespace audio {

// Optional post-volume PCM consumer. It is intentionally non-blocking: the
// DAC task must never wait for a secondary output such as Bluetooth.
class PcmMirror {
public:
    virtual ~PcmMirror() = default;
    virtual void pushPcm(const int16_t* stereo, size_t frames,
                         uint32_t sample_rate_hz) = 0;
    virtual bool localOutputEnabled() const = 0;
};

enum class OutputMode : uint8_t { Off, Tone, Radio, Bluetooth };

// The only owner of the DAC/I2S peripheral. Producers never call I2S directly.
class AudioOutput final {
public:
    esp_err_t begin();
    // Requests a serialized output transition and returns its epoch.  The caller
    // can wait for that epoch before starting a new PCM producer, so fresh data
    // can never be mistaken for data that still belongs to the old stream.
    uint32_t setMode(OutputMode mode);
    bool waitForEpoch(uint32_t expected_epoch, TickType_t timeout);
    OutputMode mode() const { return mode_.load(std::memory_order_relaxed); }
    uint32_t epoch() const { return reset_epoch_.load(std::memory_order_acquire); }
    uint8_t pcmFillPercent() const;
    uint32_t writeErrorCount() const { return write_errors_.load(std::memory_order_relaxed); }
    uint32_t underrunCount() const {
        return underrun_count_.load(std::memory_order_acquire);
    }
    uint8_t ledLevelLeft() const {
        return led_level_left_.load(std::memory_order_relaxed);
    }
    uint8_t ledLevelRight() const {
        return led_level_right_.load(std::memory_order_relaxed);
    }
    // The LED task requests analysis only for the multi-pixel stereo effect.
    void enableStripMeter(bool enabled) const {
        strip_meter_enabled_.store(enabled, std::memory_order_relaxed);
    }
    uint32_t stripLevels() const {
        return strip_levels_.load(std::memory_order_relaxed);
    }
    uint32_t stripBeat() const {
        return strip_beat_.load(std::memory_order_relaxed);
    }
    bool audioActive() const {
        return audio_active_.load(std::memory_order_acquire);
    }
    uint32_t currentSampleRate() const {
        return current_sample_rate_.load(std::memory_order_acquire);
    }
    // Copies a complete, already resampled stereo announcement to PSRAM. The
    // DAC task mixes it over the current source while smoothly ducking the
    // program audio; no stream transition or reconnect is required.
    bool queueSpeech(const int16_t* stereo, size_t frames,
                     uint32_t sample_rate);
    void cancelSpeech();
    bool speechActive() const {
        return speech_active_.load(std::memory_order_acquire);
    }
    void setVolumePercent(uint8_t percent);
    uint8_t volumePercent() const {
        return volume_percent_.load(std::memory_order_acquire);
    }
    void setMuted(bool muted);
    bool muted() const { return muted_.load(std::memory_order_acquire); }
    void setEqualizer(const app::EqualizerSettings& settings);
    void setStreamRate(uint32_t rate);
    void setPcmMirror(PcmMirror* mirror) {
        pcm_mirror_.store(mirror, std::memory_order_release);
    }
    void markStreamEnd(uint32_t expected_epoch) {
        if (epoch() == expected_epoch) {
            stream_end_epoch_.store(expected_epoch, std::memory_order_release);
        }
    }
    void setPlayingStatus(app::TextId status) {
        playing_status_.store(status, std::memory_order_release);
    }
    bool pushStereoPcm(const int16_t* pcm, size_t bytes, uint32_t expected_epoch);

private:
    struct SpeechBuffer {
        int16_t* stereo = nullptr;
        size_t frames = 0;
        uint32_t sample_rate = 0;
    };

    static void taskEntry(void* context);
    void run();
    bool reconfigureRate(uint32_t rate);

    i2s_chan_handle_t tx_ = nullptr;
    StreamBufferHandle_t pcm_stream_ = nullptr;
    SemaphoreHandle_t pcm_gate_ = nullptr;
    SemaphoreHandle_t transition_done_ = nullptr;
    uint8_t* pcm_storage_ = nullptr;
    StaticStreamBuffer_t pcm_control_{};
    std::atomic<OutputMode> mode_{OutputMode::Off};
    std::atomic<uint32_t> requested_rate_{48000};
    std::atomic<uint32_t> reset_epoch_{0};
    std::atomic<uint32_t> acknowledged_epoch_{0};
    std::atomic<int64_t> transition_requested_us_{0};
    std::atomic<uint32_t> buffered_bytes_{0};
    std::atomic<uint32_t> write_errors_{0};
    std::atomic<uint32_t> underrun_count_{0};
    std::atomic<uint8_t> led_level_left_{0};
    std::atomic<uint8_t> led_level_right_{0};
    mutable std::atomic<bool> strip_meter_enabled_{false};
    std::atomic<uint32_t> strip_levels_{0};
    std::atomic<uint32_t> strip_beat_{0};
    std::atomic<bool> audio_active_{false};
    std::atomic<uint32_t> current_sample_rate_{48000};
    std::atomic<SpeechBuffer*> queued_speech_{nullptr};
    std::atomic<bool> speech_active_{false};
    std::atomic<uint32_t> speech_cancel_revision_{0};
    std::atomic<uint32_t> stream_end_epoch_{UINT32_MAX};
    std::atomic<uint8_t> volume_percent_{100};
    std::atomic<bool> muted_{false};
    std::array<std::atomic<int8_t>, app::kEqualizerBandCount>
        equalizer_bands_db_{};
    std::atomic<uint32_t> equalizer_revision_{0};
    std::atomic<app::TextId> playing_status_{app::TextId::RadioPlaying};
    std::atomic<PcmMirror*> pcm_mirror_{nullptr};
};

} // namespace audio
