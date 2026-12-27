#pragma once

#include <atomic>
#include <cstdint>

#include "app/model.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"

namespace audio { class AudioOutput; }

namespace hal {

// Native ESP-IDF RMT driver for a WS2812/SK6812 compatible RGB LED or strip.
// Rendering runs independently from LVGL and never blocks the audio producer.
class LedStrip final {
public:
    explicit LedStrip(const audio::AudioOutput& audio) : audio_(audio) {}

    esp_err_t begin(const app::LedStripSettings& settings);
    void applySettings(const app::LedStripSettings& settings);
    void setNetworkReady(bool ready) {
        network_ready_.store(ready, std::memory_order_release);
    }
    void setPlaybackActive(bool active) {
        playback_active_.store(active, std::memory_order_release);
    }
    void setScreensaverActive(bool active) {
        screensaver_active_.store(active, std::memory_order_release);
    }
    void setMaintenanceActive(bool active) {
        maintenance_active_.store(active, std::memory_order_release);
    }
    void notifyVolume(uint8_t percent);

private:
    struct Rgb { uint8_t r; uint8_t g; uint8_t b; };
    enum class Mode : uint8_t {
        Off,
        Boot,
        Stop,
        Buffering,
        Playing,
        Volume,
        Screensaver,
    };

    static void taskEntry(void* context);
    void run();
    void render(uint32_t frame, int64_t now_us);
    void show(uint16_t count, uint8_t brightness);
    void clear(uint16_t count);
    void setPixel(uint16_t index, Rgb color, uint16_t count);
    static Rgb hsv(uint8_t hue, uint8_t saturation, uint8_t value);
    static Rgb levelColor(uint8_t level, uint8_t value);
    uint32_t random();

    const audio::AudioOutput& audio_;
    rmt_channel_handle_t channel_ = nullptr;
    rmt_encoder_handle_t encoder_ = nullptr;
    Rgb* pixels_ = nullptr;
    uint8_t* encoded_ = nullptr;
    uint8_t* sparkle_ = nullptr;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> screensaver_enabled_{true};
    std::atomic<app::LedStripEffect> effect_{
        app::LedStripEffect::StandardStereo};
    std::atomic<uint8_t> brightness_{60};
    std::atomic<uint16_t> count_{1};
    std::atomic<bool> network_ready_{false};
    std::atomic<bool> playback_active_{false};
    std::atomic<bool> screensaver_active_{false};
    std::atomic<bool> maintenance_active_{false};
    std::atomic<uint8_t> volume_percent_{0};
    std::atomic<int64_t> volume_until_us_{0};
    uint8_t smooth_left_ = 0;
    uint8_t smooth_right_ = 0;
    app::LedStripEffect meter_effect_ = app::LedStripEffect::StandardStereo;
    struct Wave {
        int64_t start_us = 0;
        uint8_t hue = 0;
    };
    Wave waves_[5]{};
    uint32_t last_beat_ = 0;
    uint8_t wave_slot_ = 0;
    uint8_t wave_hue_ = 0;
    float stereo_reference_ = 0;
    uint8_t stereo_left_ = 0;
    uint8_t stereo_right_ = 0;
    struct Peak {
        int64_t next_drop_us = 0;
        uint16_t position = 0;
    };
    Peak left_peak_{}, right_peak_{};
    uint16_t stereo_count_ = 0;
    uint32_t random_state_ = 0x51A7BEEFu;
};

} // namespace hal
