#include "hal/led_strip.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "audio/audio_output.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/hardware_config.h"

namespace {
constexpr char kTag[] = "fusionbeat_led";
constexpr uint32_t kRmtResolutionHz = 10000000; // 0.1 us ticks
constexpr uint32_t kFramePeriodMs = 25;         // 40 FPS maximum
constexpr float kPi = 3.14159265358979323846f;
}

namespace hal {

esp_err_t LedStrip::begin(const app::LedStripSettings& settings) {
#if !FUSIONBEAT_HAS_LED_STRIP
    (void)settings;
    ESP_LOGI(kTag, "LED strip disabled in myhardware.h");
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (settings.effect >= app::LedStripEffect::Count ||
        settings.brightness_percent > 100 || settings.led_count < 1 ||
        settings.led_count > board::kLedStripMaxCount) return ESP_ERR_INVALID_ARG;
    pixels_ = static_cast<Rgb*>(heap_caps_calloc(
        board::kLedStripMaxCount, sizeof(Rgb), MALLOC_CAP_8BIT));
    encoded_ = static_cast<uint8_t*>(heap_caps_calloc(
        board::kLedStripMaxCount * 3, 1, MALLOC_CAP_8BIT));
    sparkle_ = static_cast<uint8_t*>(heap_caps_calloc(
        board::kLedStripMaxCount, 1, MALLOC_CAP_8BIT));
    if (!pixels_ || !encoded_ || !sparkle_) return ESP_ERR_NO_MEM;

    const rmt_tx_channel_config_t channel_config = {
        .gpio_num = static_cast<gpio_num_t>(board::kLedStripGpio),
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = kRmtResolutionHz,
        .mem_block_symbols = 64,
        .trans_queue_depth = 2,
        .intr_priority = 0,
        .flags = {},
    };
    esp_err_t err = rmt_new_tx_channel(&channel_config, &channel_);
    if (err != ESP_OK) return err;

    const rmt_bytes_encoder_config_t encoder_config = {
        .bit0 = {
            .duration0 = 3, .level0 = 1,
            .duration1 = 9, .level1 = 0,
        },
        .bit1 = {
            .duration0 = 9, .level0 = 1,
            .duration1 = 3, .level1 = 0,
        },
        .flags = {.msb_first = 1},
    };
    err = rmt_new_bytes_encoder(&encoder_config, &encoder_);
    if (err == ESP_OK) err = rmt_enable(channel_);
    if (err != ESP_OK) return err;

    applySettings(settings);
    if (xTaskCreatePinnedToCoreWithCaps(
            taskEntry, "led_strip", 4096, this, 1, nullptr, 1,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(kTag,
             "native RMT RGB ready: GPIO=%d LEDs=%u max=%u order=%s",
             board::kLedStripGpio, static_cast<unsigned>(settings.led_count),
             static_cast<unsigned>(board::kLedStripMaxCount),
             board::kLedStripGrbOrder ? "GRB" : "RGB");
    return ESP_OK;
#endif
}

void LedStrip::applySettings(const app::LedStripSettings& settings) {
#if FUSIONBEAT_HAS_LED_STRIP
    enabled_.store(settings.enabled, std::memory_order_release);
    screensaver_enabled_.store(settings.screensaver_enabled,
                               std::memory_order_release);
    effect_.store(settings.effect, std::memory_order_release);
    brightness_.store(std::min<uint8_t>(settings.brightness_percent, 100),
                      std::memory_order_release);
    count_.store(std::clamp<uint16_t>(settings.led_count, 1,
                                     board::kLedStripMaxCount),
                 std::memory_order_release);
#else
    (void)settings;
#endif
}

void LedStrip::notifyVolume(uint8_t percent) {
    volume_percent_.store(std::min<uint8_t>(percent, 100),
                          std::memory_order_release);
    volume_until_us_.store(esp_timer_get_time() + 1300000,
                           std::memory_order_release);
}

void LedStrip::taskEntry(void* context) {
    static_cast<LedStrip*>(context)->run();
}

uint32_t LedStrip::random() {
    random_state_ ^= random_state_ << 13;
    random_state_ ^= random_state_ >> 17;
    random_state_ ^= random_state_ << 5;
    return random_state_;
}

LedStrip::Rgb LedStrip::hsv(uint8_t hue, uint8_t saturation, uint8_t value) {
    if (saturation == 0) return {value, value, value};
    const uint8_t region = hue / 43;
    const uint8_t remainder = static_cast<uint8_t>((hue - region * 43) * 6);
    const uint8_t p = static_cast<uint8_t>(
        static_cast<uint16_t>(value) * (255 - saturation) / 255);
    const uint8_t q = static_cast<uint8_t>(
        static_cast<uint16_t>(value) *
        (255 - static_cast<uint16_t>(saturation) * remainder / 255) / 255);
    const uint8_t t = static_cast<uint8_t>(
        static_cast<uint16_t>(value) *
        (255 - static_cast<uint16_t>(saturation) * (255 - remainder) / 255) /
        255);
    switch (region) {
    case 0: return {value, t, p};
    case 1: return {q, value, p};
    case 2: return {p, value, t};
    case 3: return {p, q, value};
    case 4: return {t, p, value};
    default: return {value, p, q};
    }
}

LedStrip::Rgb LedStrip::levelColor(uint8_t level, uint8_t value) {
    // Green at quiet levels, amber in the middle and red at peaks.
    const uint8_t hue = static_cast<uint8_t>(85U -
        static_cast<uint16_t>(level) * 85U / 255U);
    return hsv(hue, 255, value);
}

void LedStrip::clear(uint16_t count) {
    std::memset(pixels_, 0, static_cast<size_t>(count) * sizeof(Rgb));
}

void LedStrip::setPixel(uint16_t index, Rgb color, uint16_t count) {
    if (index < count) pixels_[index] = color;
}

void LedStrip::render(uint32_t frame, int64_t now_us) {
#if FUSIONBEAT_HAS_LED_STRIP
    const uint16_t count = count_.load(std::memory_order_acquire);
    clear(count);
    if (!enabled_.load(std::memory_order_acquire)) {
        show(count, 0);
        return;
    }

    const bool screensaver = screensaver_active_.load(std::memory_order_acquire);
    const bool playing = playback_active_.load(std::memory_order_acquire);
    const bool audio_active = audio_.audioActive();
    Mode mode = Mode::Stop;
    if (!network_ready_.load(std::memory_order_acquire)) mode = Mode::Boot;
    else if (now_us < volume_until_us_.load(std::memory_order_acquire)) mode = Mode::Volume;
    else if (screensaver) {
        if (!screensaver_enabled_.load(std::memory_order_acquire)) mode = Mode::Off;
        else mode = playing && audio_active ? Mode::Playing : Mode::Screensaver;
    } else if (playing && !audio_active) mode = Mode::Buffering;
    else if (playing) mode = Mode::Playing;

    if (mode == Mode::Off) {
        show(count, 0);
        return;
    }

    const float phase = static_cast<float>(frame % 240U) * 2.0f * kPi / 240.0f;
    if (mode == Mode::Boot) {
        if (count == 1) {
            const uint8_t pulse = static_cast<uint8_t>(70.0f + 150.0f *
                (0.5f + 0.5f * std::sin(phase * 2.0f)));
            setPixel(0, {0, static_cast<uint8_t>(pulse / 2), pulse}, count);
        } else {
            const uint16_t span = static_cast<uint16_t>(count * 2U - 2U);
            const uint16_t step = static_cast<uint16_t>(frame % span);
            const uint16_t head = step < count ? step : span - step;
            for (uint16_t i = 0; i < count; ++i) {
                const uint16_t distance = i > head ? i - head : head - i;
                const uint8_t value = distance == 0 ? 255 :
                    (distance == 1 ? 90 : (distance == 2 ? 25 : 0));
                setPixel(i, {0, static_cast<uint8_t>(value / 2), value}, count);
            }
        }
    } else if (mode == Mode::Buffering) {
        const uint8_t value = static_cast<uint8_t>(35.0f + 190.0f *
            (0.5f + 0.5f * std::sin(phase * 3.0f)));
        for (uint16_t i = 0; i < count; ++i) {
            setPixel(i, {value, static_cast<uint8_t>(value / 5U), 0}, count);
        }
    } else if (mode == Mode::Screensaver) {
        const uint8_t value = static_cast<uint8_t>(20.0f + 150.0f *
            (0.5f + 0.5f * std::sin(phase)));
        const Rgb color = hsv(static_cast<uint8_t>(frame / 2), 220, value);
        for (uint16_t i = 0; i < count; ++i) setPixel(i, color, count);
    } else if (mode == Mode::Stop) {
        if (count == 1) {
            setPixel(0, hsv(static_cast<uint8_t>(frame * 2U), 255, 150), count);
        } else {
            const uint16_t head = static_cast<uint16_t>(frame % count);
            for (uint16_t i = 0; i < count; ++i) {
                const uint16_t distance = (i + count - head) % count;
                const uint8_t value = distance < 4 ?
                    static_cast<uint8_t>(210U / (distance + 1U)) : 0;
                setPixel(i, hsv(static_cast<uint8_t>(frame * 2U + i * 7U),
                                255, value), count);
            }
        }
    } else if (mode == Mode::Volume) {
        const uint8_t volume = volume_percent_.load(std::memory_order_acquire);
        if (count == 1) {
            setPixel(0, levelColor(static_cast<uint8_t>(volume * 255U / 100U),
                                   static_cast<uint8_t>(55U + volume * 2U)), count);
        } else {
            const uint16_t lit = static_cast<uint16_t>(
                (static_cast<uint32_t>(volume) * count + 99U) / 100U);
            for (uint16_t i = 0; i < lit; ++i) {
                setPixel(i, levelColor(static_cast<uint8_t>(i * 255U /
                    std::max<uint16_t>(count - 1, 1)), 230), count);
            }
        }
    } else {
        const uint8_t raw_left = audio_.ledLevelLeft();
        const uint8_t raw_right = audio_.ledLevelRight();
        smooth_left_ = raw_left >= smooth_left_ ? raw_left :
            static_cast<uint8_t>(smooth_left_ * 7U / 8U);
        smooth_right_ = raw_right >= smooth_right_ ? raw_right :
            static_cast<uint8_t>(smooth_right_ * 7U / 8U);
        const uint8_t combined = std::max(smooth_left_, smooth_right_);
        switch (effect_.load(std::memory_order_acquire)) {
        case app::LedStripEffect::StandardStereo:
            if (count == 1) {
                setPixel(0, levelColor(combined,
                    static_cast<uint8_t>(35U + combined * 220U / 255U)), count);
            } else {
                const uint16_t left_count = count / 2;
                const uint16_t right_count = count - left_count;
                const uint16_t left_lit = static_cast<uint16_t>(
                    (static_cast<uint32_t>(smooth_left_) * left_count + 254U) / 255U);
                const uint16_t right_lit = static_cast<uint16_t>(
                    (static_cast<uint32_t>(smooth_right_) * right_count + 254U) / 255U);
                for (uint16_t i = 0; i < left_lit; ++i) {
                    const uint8_t level = static_cast<uint8_t>(i * 255U /
                        std::max<uint16_t>(left_count - 1, 1));
                    setPixel(left_count - 1U - i, levelColor(level, 240), count);
                }
                for (uint16_t i = 0; i < right_lit; ++i) {
                    const uint8_t level = static_cast<uint8_t>(i * 255U /
                        std::max<uint16_t>(right_count - 1, 1));
                    setPixel(left_count + i, levelColor(level, 240), count);
                }
            }
            break;
        case app::LedStripEffect::RainbowFlow:
            for (uint16_t i = 0; i < count; ++i) {
                const uint8_t value = static_cast<uint8_t>(45U + combined * 210U / 255U);
                setPixel(i, hsv(static_cast<uint8_t>(frame * 2U + i * 256U / count),
                                255, value), count);
            }
            break;
        case app::LedStripEffect::Twinkle:
            for (uint16_t i = 0; i < count; ++i) sparkle_[i] = sparkle_[i] * 4U / 5U;
            if ((random() & 0xFFU) < static_cast<uint32_t>(25U + combined / 2U)) {
                sparkle_[random() % count] = static_cast<uint8_t>(120U + (random() % 136U));
            }
            for (uint16_t i = 0; i < count; ++i) {
                setPixel(i, hsv(static_cast<uint8_t>(150U + i * 9U + frame),
                                80, sparkle_[i]), count);
            }
            break;
        case app::LedStripEffect::Streamline:
            if (count == 1) {
                setPixel(0, combined > 225 ? Rgb{255, 0, 0} :
                    Rgb{combined, combined, combined}, count);
            } else {
                const uint16_t lit = static_cast<uint16_t>(
                    (static_cast<uint32_t>(combined) * count + 254U) / 255U);
                for (uint16_t i = 0; i < lit; ++i) {
                    const bool peak = i + 1U == lit && combined > 220;
                    setPixel(i, peak ? Rgb{255, 0, 0} : Rgb{220, 220, 220}, count);
                }
            }
            break;
        case app::LedStripEffect::Count:
            break;
        }
    }
    show(count, brightness_.load(std::memory_order_acquire));
#else
    (void)frame;
    (void)now_us;
#endif
}

void LedStrip::show(uint16_t count, uint8_t brightness) {
#if FUSIONBEAT_HAS_LED_STRIP
    const uint16_t scale = static_cast<uint16_t>(brightness) * 255U / 100U;
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t r = static_cast<uint8_t>(pixels_[i].r * scale / 255U);
        const uint8_t g = static_cast<uint8_t>(pixels_[i].g * scale / 255U);
        const uint8_t b = static_cast<uint8_t>(pixels_[i].b * scale / 255U);
        if (board::kLedStripGrbOrder) {
            encoded_[i * 3U] = g;
            encoded_[i * 3U + 1U] = r;
        } else {
            encoded_[i * 3U] = r;
            encoded_[i * 3U + 1U] = g;
        }
        encoded_[i * 3U + 2U] = b;
    }
    const rmt_transmit_config_t transmit = {
        .loop_count = 0,
        .flags = {.eot_level = 0, .queue_nonblocking = 0},
    };
    if (rmt_transmit(channel_, encoder_, encoded_, count * 3U, &transmit) == ESP_OK) {
        rmt_tx_wait_all_done(channel_, 20);
    }
#else
    (void)count;
    (void)brightness;
#endif
}

void LedStrip::run() {
    uint32_t frame = 0;
    while (true) {
        if (maintenance_active_.load(std::memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        render(frame++, esp_timer_get_time());
        vTaskDelay(pdMS_TO_TICKS(kFramePeriodMs));
    }
}

} // namespace hal
