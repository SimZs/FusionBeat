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

constexpr bool usesMusicMeter(app::LedStripEffect effect, uint16_t count) {
    return effect == app::LedStripEffect::PulseWave ||
           effect == app::LedStripEffect::Twinkle ||
           ((effect == app::LedStripEffect::StandardStereo ||
             effect == app::LedStripEffect::Streamline) && count > 1);
}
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
    audio_.enableStripMeter(settings.enabled && usesMusicMeter(settings.effect, settings.led_count));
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
    const auto effect = effect_.load(std::memory_order_acquire);
    clear(count);
    if (!enabled_.load(std::memory_order_acquire)) {
        stereo_reference_ = 0;
        meter_effect_ = app::LedStripEffect::Count;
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

    if (mode != Mode::Playing || !usesMusicMeter(effect, count) || effect != meter_effect_)
        stereo_reference_ = 0;
    if (effect == app::LedStripEffect::PulseWave &&
        (mode != Mode::Playing || effect != meter_effect_)) {
        for (auto& wave : waves_) wave = {};
        last_beat_ = audio_.stripBeat();
    }
    meter_effect_ = effect;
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
        if (count == 1) {
            const uint8_t pulse = static_cast<uint8_t>(130.0f + 110.0f * std::sin(phase * 4.0f));
            setPixel(0, {pulse, 0, 0}, count);
        } else {
            // A red scanner crosses the strip in at most 750 ms. Use each pixel's
            // most recent pass in either direction to keep the tail on turns.
            const unsigned sweep_ms = std::min(750U, (count - 1U) * 70U);
            const unsigned cycle_ms = 2 * sweep_ms;
            const unsigned trail_ms = std::min(210U, sweep_ms);
            const unsigned tick = (now_us / 1000) % cycle_ms;
            for (uint16_t i = 0; i < count; ++i) {
                const unsigned offset = i * sweep_ms / (count - 1U);
                const unsigned age = std::min((tick + cycle_ms - offset) % cycle_ms,
                                              (tick + offset) % cycle_ms);
                const unsigned ahead = std::min((offset + cycle_ms - tick) % cycle_ms,
                                                (2U * cycle_ms - offset - tick) % cycle_ms);
                const unsigned tail = trail_ms - std::min(age, trail_ms);
                const unsigned glow = 40U - std::min(ahead, 40U);
                const unsigned red = std::max(255U * tail * tail / (trail_ms * trail_ms),
                                              255U * glow / 40U);
                setPixel(i, {static_cast<uint8_t>(red), 0, 0}, count);
            }
        }
    } else if (mode == Mode::Screensaver) {
        const uint8_t value = static_cast<uint8_t>(20.0f + 150.0f *
            (0.5f + 0.5f * std::sin(phase)));
        const Rgb color = hsv(static_cast<uint8_t>(frame / 2), 220, value);
        for (uint16_t i = 0; i < count; ++i) setPixel(i, color, count);
    } else if (mode == Mode::Stop) {
        if (count == 1) {
            setPixel(0, hsv(static_cast<uint8_t>(frame), 255, 150), count);
        } else {
            const uint16_t head = static_cast<uint16_t>((frame / 2U) % count);
            for (uint16_t i = 0; i < count; ++i) {
                const uint16_t distance = (i + count - head) % count;
                const uint8_t value = distance < 4 ?
                    static_cast<uint8_t>(210U / (distance + 1U)) : 0;
                setPixel(i, hsv(static_cast<uint8_t>(frame + i * 7U),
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
        if (effect != app::LedStripEffect::PulseWave && usesMusicMeter(effect, count)) {
            const uint32_t levels = audio_.stripLevels();
            const auto to_level = [](uint16_t magnitude) -> uint8_t {
                if (!magnitude) return 0;
                const float db = 20.0f * std::log10(magnitude / 32767.0f);
                return static_cast<uint8_t>(std::clamp(
                    (db + 48.0f) * (255.0f / 45.0f), 0.0f, 255.0f) + 0.5f);
            };
            const uint8_t music_left = to_level(levels & 0xffffU);
            const uint8_t music_right = to_level(levels >> 16);
            // Input spans 45 dB. Follow the louder channel slowly so the
            // two bars retain their balance. Never amplify the noise floor.
            const float reference = std::max<float>(102, std::max(music_left, music_right));
            if (stereo_reference_ == 0 || stereo_count_ != count) {
                if (effect == app::LedStripEffect::Twinkle) {
                    std::memset(sparkle_, 0, count);
                    last_beat_ = audio_.stripBeat();
                }
                stereo_count_ = count;
                left_peak_ = right_peak_ = {};
                stereo_reference_ = reference;
                stereo_left_ = stereo_right_ = 0;
            }
            stereo_reference_ += (reference - stereo_reference_) * 0.02f;
            // Show roughly -8 to +6 dB around the reference. Immediate
            // attack, at most 2 LEDs of decay per 25 ms on a 15-LED side.
            const auto bar = [this](uint8_t raw, uint8_t previous) {
                const int target = std::clamp(static_cast<int>(
                    (raw - stereo_reference_ + 45.0f) * (255.0f / 79.0f) + 0.5f), 0, 255);
                return static_cast<uint8_t>(std::max(target, previous - 34));
            };
            stereo_left_ = bar(music_left, stereo_left_);
            stereo_right_ = bar(music_right, stereo_right_);
        }
        switch (effect) {
        case app::LedStripEffect::StandardStereo:
            if (count == 1) {
                setPixel(0, levelColor(combined,
                    static_cast<uint8_t>(35U + combined * 220U / 255U)), count);
            } else {
                const uint16_t left_count = count / 2;
                const uint16_t right_count = count - left_count;
                const uint16_t left_lit = static_cast<uint16_t>(
                    (static_cast<uint32_t>(stereo_left_) * left_count + 127U) / 255U);
                const uint16_t right_lit = static_cast<uint16_t>(
                    (static_cast<uint32_t>(stereo_right_) * right_count + 127U) / 255U);
                const auto draw_side = [&](uint16_t length, uint16_t lit,
                                           Peak& peak, bool left) {
                    const auto index = [&](uint16_t i) -> uint16_t {
                        return left ? left_count - 1U - i : left_count + i;
                    };
                    // Reserve the outer fifth for red (three of fifteen).
                    const unsigned red_start = length - std::max(1, (length + 2) / 5);
                    for (uint16_t i = 0; i < lit; ++i) {
                        const uint8_t level = static_cast<uint8_t>(i * 255U /
                            std::max<uint16_t>(length - 1, 1));
                        setPixel(index(i), length > 1 && i >= red_start
                            ? Rgb{240, 0, 0} : levelColor(level, 240), count);
                    }
                    if (length < 3) return;
                    if (lit >= peak.position) {
                        peak.position = lit;
                        peak.next_drop_us = now_us + 300000;
                    } else if (now_us >= peak.next_drop_us) {
                        const int64_t step = 1350000 / length;
                        const int64_t drops = 1 + (now_us - peak.next_drop_us) / step;
                        peak.position -= std::min<int64_t>(drops, peak.position - lit);
                        peak.next_drop_us += drops * step;
                    }
                    if (peak.position)
                        setPixel(index(peak.position - 1), {180, 180, 180}, count);
                };
                draw_side(left_count, left_lit, left_peak_, true);
                draw_side(right_count, right_lit, right_peak_, false);
            }
            break;
        case app::LedStripEffect::PulseWave: {
            const uint32_t beat = audio_.stripBeat();
            if (beat != last_beat_) {
                last_beat_ = beat;
                wave_hue_ += 97;
                waves_[wave_slot_] = {now_us, wave_hue_};
                wave_slot_ = (wave_slot_ + 1U) % 5U;
            }
            // Mirror each distance around the center, including odd lengths.
            // The crest reaches the ends in 420 ms, followed by a fading tail.
            const int radius = (count - 1) / 2;
            for (auto& wave : waves_) {
                if (!wave.start_us) continue;
                const int64_t age = now_us - wave.start_us;
                if (age >= 640000) { wave = {}; continue; }
                for (int d = 0; d <= radius; ++d) {
                    const int lag = static_cast<int>(age) - d * 420000 / std::max(1, radius);
                    if (lag < -35000 || lag >= 220000) continue;
                    const int fade = lag < 0 ? 255 + lag * 255 / 35000 :
                                               255 - lag * 255 / 220000;
                    const auto color = hsv(wave.hue, 255, fade * fade / 255);
                    auto& pixel = pixels_[radius - d];
                    pixel.r = std::max(pixel.r, color.r);
                    pixel.g = std::max(pixel.g, color.g);
                    pixel.b = std::max(pixel.b, color.b);
                    pixels_[count - 1 - radius + d] = pixel;
                }
            }
            break;
        }
        case app::LedStripEffect::Twinkle: {
            const uint32_t beat = audio_.stripBeat();
            const bool attack = beat != last_beat_;
            last_beat_ = beat;
            const unsigned music = std::max(stereo_left_, stereo_right_);
            // Stochastic rounding also lets very short strips twinkle.
            const unsigned density = 5U + music * 56U / 255U;
            const unsigned target = (count * density + random() % 100U) / 100U;
            const unsigned limit = (count * 7U + 5U) / 10U;
            unsigned active = 0;
            for (uint16_t i = 0; i < count; ++i) {
                const unsigned faded = sparkle_[i] * 7U / 8U;
                sparkle_[i] = faded >= 22U ? faded : 0U;
                if (sparkle_[i]) ++active;
            }
            // Fill gradually. A kick adds brighter stars immediately, even
            // when the regular stars have already reached their target.
            unsigned burst = attack ? std::max(1U, (count + 5U) / 10U) : 0U;
            unsigned add = target > active ? (target - active + 2U) / 3U : 0U;
            if (count < 4 && random() % 12U != 0) add = 0;
            if (attack && count == 1) sparkle_[0] = 255;
            unsigned remaining = count - active;
            for (uint16_t i = 0; i < count && remaining && (burst || add) && active < limit; ++i) {
                if (sparkle_[i]) continue;
                // Sample dark pixels without replacement, uniformly across the strip.
                const bool select = random() % remaining < std::min(burst + add, limit - active);
                --remaining;
                if (!select) continue;
                if (burst && (!add || random() % (burst + add) < burst)) {
                    sparkle_[i] = 255;
                    --burst;
                } else {
                    sparkle_[i] = static_cast<uint8_t>(120U + random() % 101U);
                    --add;
                }
                ++active;
            }
            for (uint16_t i = 0; i < count; ++i) {
                setPixel(i, hsv(static_cast<uint8_t>(150U + i * 9U + frame),
                                80, sparkle_[i]), count);
            }
            break;
        }
        case app::LedStripEffect::Streamline:
            if (count == 1) {
                setPixel(0, combined > 225 ? Rgb{255, 0, 0} :
                    Rgb{combined, combined, combined}, count);
            } else {
                // EDGE layout: both meters grow toward higher pixel indices.
                const auto meter = [&](uint16_t start, uint16_t length,
                                       uint8_t level, Peak& peak) {
                    const uint16_t lit = (level * length + 127U) / 255U;
                    for (uint16_t i = 0; i < lit; ++i)
                        setPixel(start + i, {220, 220, 220}, count);
                    if (length == 1) return;
                    const int64_t step = 500000 / length;
                    if (lit >= peak.position) {
                        peak.position = lit;
                        peak.next_drop_us = now_us + step;
                    } else if (now_us >= peak.next_drop_us) {
                        const int64_t drops = 1 + (now_us - peak.next_drop_us) / step;
                        peak.position -= std::min<int64_t>(drops, peak.position - lit);
                        peak.next_drop_us += drops * step;
                    }
                    if (!peak.position) return;
                    const uint16_t pos = std::min<uint16_t>(peak.position, length - 1);
                    setPixel(start + pos, {255, 0, 0}, count);
                    if (pos + 1 < length)
                        setPixel(start + pos + 1, {180, 0, 0}, count);
                };
                const uint16_t split = count / 2;
                meter(0, split, stereo_left_, left_peak_);
                meter(split, count - split, stereo_right_, right_peak_);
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
