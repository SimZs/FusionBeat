#include "audio/audio_output.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "app/event_bus.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include "hal/es8311_codec.h"
#include "hal/hardware_config.h"
#include "hal/tca9554_expander.h"

namespace {
constexpr char kTag[] = "fusionbeat_audio";
// 64 KiB is only ~370 ms at 44.1 kHz stereo and cannot absorb a short
// Wi-Fi/HTTP stall on a lossless stream. Storage lives in PSRAM.
constexpr size_t kStreamBytes = 256 * 1024;
constexpr size_t kMinimumPrefillBytes = 128 * 1024;
constexpr size_t kMaximumPrefillBytes = 192 * 1024;
constexpr size_t kBluetoothPrefillBytes = 16 * 1024;
constexpr uint32_t kTargetPrefillMs = 500;
constexpr size_t kFramesPerBlock = 256;
#if FUSIONBEAT_HAS_LED_STRIP
// Stereo 40–180 Hz bandpass with unity gain at the center. Only the
// visualization sees this signal. The DAC and BT samples are read-only here.
struct StripMeter {
    struct Channel {
        float low = 0, band = 0, envelope = 0;
    } channel[2];
    uint32_t rate = 0;
    float g = 0, norm = 0, alpha = 0;
    float fast = 0, slow = 0, valley = 0;
    uint32_t cooldown = 0;
    bool beat = false;
    static constexpr float damping = 140.0f / 84.852814f;

    uint32_t update(const int16_t* pcm, uint32_t hz, uint32_t left, uint32_t right) {
        beat = false;
        if (hz == 0) return 0;
        if (rate != hz) {
            rate = hz;
            fast = slow = valley = 0;
            cooldown = 0;
            channel[0] = channel[1] = {};
            g = std::tan(3.14159265f * 84.852814f / hz);
            norm = 1.0f / (1.0f + g * (g + damping));
            alpha = 1.0f - std::exp(-float(kFramesPerBlock) / (0.018f * hz));
        }
        uint32_t packed = 0;
        float bass_peak = 0;
        for (unsigned side = 0; side < 2; ++side) {
            auto& ch = channel[side];
            float bass = 0;
            for (size_t i = side; i < 2 * kFramesPerBlock; i += 2) {
                const float v = (ch.band + g * (pcm[i] - ch.low)) * norm;
                ch.band = 2.0f * v - ch.band;
                ch.low += 2.0f * g * v;
                bass += std::fabs(v);
            }
            const float wide = side == 0 ? left : right;
            bass_peak = std::max(bass_peak, damping * bass / kFramesPerBlock);
            const float level = (0.70f * damping * bass + 0.30f * wide) / kFramesPerBlock;
            // Integrate every PCM block, independent of LED refresh timing.
            ch.envelope += alpha * (level - ch.envelope);
            packed |= static_cast<uint32_t>(std::min(65535.0f, ch.envelope + 0.5f)) << (16 * side);
        }
        // Detect a fresh bass attack, not a sustained note. Measure time in
        // PCM frames so that LED refresh jitter cannot lose a short kick.
        fast += alpha * (bass_peak - fast);
        slow += (alpha * 0.075f) * (fast - slow);
        valley = std::min(valley, fast);
        cooldown = cooldown > kFramesPerBlock ? cooldown - kFramesPerBlock : 0;
        if (!cooldown && fast > 140.0f && fast > slow * 1.16f &&
            fast > valley * 1.32f + 50.0f) {
            beat = true;
            cooldown = hz * 135U / 1000U;
        }
        if (cooldown) valley = fast;
        return packed;
    }
};
#endif
constexpr int kTonePeak = 3000; // Roughly -21 dBFS.
constexpr int kRampStep = 8;
constexpr uint32_t kRadioFadeInMs = 12;
constexpr uint32_t kVolumeRampMs = 20;
constexpr int64_t kLevelEventIntervalUs = 100000;
constexpr float kPi = 3.14159265358979323846f;
constexpr int32_t kUnityGainQ15 = 32768;
constexpr int32_t kSpeechDuckGainQ15 = 4125; // -18 dB program audio.
constexpr int32_t kSpeechGainQ15 = 26214; // -1.9 dB speech headroom.
constexpr uint32_t kSpeechDuckRampMs = 90;
constexpr size_t kMaximumSpeechPcmBytes = 3 * 1024 * 1024;

int32_t volumeGainQ15(uint8_t percent) {
    // A square-law curve gives useful resolution at normal listening levels:
    // 50% is -12 dB, while 100% remains exact unity gain.
    const int32_t value = std::min<uint8_t>(percent, 100);
    return value * value * kUnityGainQ15 / 10000;
}

#if FUSIONBEAT_HAS_AMPLIFIER_POWER
esp_err_t setAmplifierPower(bool enabled) {
    const bool high = enabled == board::kAmplifierPowerActiveHigh;
#if defined(FUSIONBEAT_AMPLIFIER_POWER_EXPANDER_TCA9554)
    return hal::tca9554SetPin(static_cast<uint8_t>(board::kPaCtrlExpanderPin), high);
#else
    return gpio_set_level(static_cast<gpio_num_t>(board::kAmplifierPowerGpio),
                   high ? 1 : 0);
#endif
}

esp_err_t configureAmplifierPower() {
#if defined(FUSIONBEAT_AMPLIFIER_POWER_EXPANDER_TCA9554)
    return setAmplifierPower(false);
#else
    const gpio_config_t config = {
        .pin_bit_mask = UINT64_C(1) << board::kAmplifierPowerGpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_err_t result = gpio_config(&config);
    if (result == ESP_OK) return setAmplifierPower(false);
    return result;
#endif
}
#else
esp_err_t setAmplifierPower(bool) { return ESP_OK; }
esp_err_t configureAmplifierPower() { return ESP_OK; }
#endif

constexpr i2s_std_clk_config_t dacClockConfig(uint32_t rate) {
    i2s_std_clk_config_t config = I2S_STD_CLK_DEFAULT_CONFIG(rate);
#if defined(FUSIONBEAT_AUDIO_ES8311)
    // Match ES8311 coeff table: 256xFs up to 48 kHz, 128xFs for 64/88.2/96 kHz.
    if (rate > 50000) {
        config.mclk_multiple = I2S_MCLK_MULTIPLE_128;
    }
#else
    // CS4344 accepts 256 x Fs up to 50 kHz and again from 84 kHz.
    // In between, e.g. at 64 kHz, it locks to 128 x Fs instead.
    if (board::kDacMclk >= 0 && rate > 50000 && rate < 84000) {
        config.mclk_multiple = I2S_MCLK_MULTIPLE_128;
    }
#endif
    return config;
}

size_t prefillBytesForRate(uint32_t sample_rate) {
    // Stereo 16-bit PCM uses four bytes per frame. Preserve the proven 128 KiB
    // minimum at ordinary radio rates, but keep about half a second ready at
    // 88.2/96 kHz where the same byte count covers much less time.
    const size_t timed_bytes = static_cast<size_t>(
        static_cast<uint64_t>(sample_rate) * 4 * kTargetPrefillMs / 1000);
    return std::clamp(timed_bytes, kMinimumPrefillBytes,
                      kMaximumPrefillBytes) & ~size_t{3};
}

bool isPcmMode(audio::OutputMode mode) {
    return mode == audio::OutputMode::Radio ||
           mode == audio::OutputMode::Bluetooth;
}

struct Biquad {
    float b0 = 1.0f;
    float b1 = 0.0f;
    float b2 = 0.0f;
    float a1 = 0.0f;
    float a2 = 0.0f;
    float z1 = 0.0f;
    float z2 = 0.0f;

    float process(float input) {
        const float output = b0 * input + z1;
        z1 = b1 * input - a1 * output + z2;
        z2 = b2 * input - a2 * output;
        return output;
    }

    void reset() { z1 = z2 = 0.0f; }
};

class EqualizerProcessor {
public:
    void reset() {
        for (auto& channel : filters_) {
            for (auto& filter : channel) filter.reset();
        }
    }

    void process(int16_t* stereo, size_t frames, uint32_t sample_rate,
                 const std::array<int8_t, app::kEqualizerBandCount>& target) {
        bool coefficients_changed = sample_rate_ != sample_rate || !initialized_;
        if (!initialized_) {
            for (size_t band = 0; band < current_db_.size(); ++band)
                current_db_[band] = target[band];
            initialized_ = true;
        } else {
            for (size_t band = 0; band < current_db_.size(); ++band) {
                const float before = current_db_[band];
                const float wanted = target[band];
                current_db_[band] += std::clamp(wanted - current_db_[band],
                                                -0.25f, 0.25f);
                coefficients_changed |= current_db_[band] != before;
            }
        }
        if (coefficients_changed) configure(sample_rate);

        for (size_t frame = 0; frame < frames; ++frame) {
            for (size_t channel = 0; channel < 2; ++channel) {
                float sample = static_cast<float>(stereo[frame * 2 + channel]) *
                               preamp_;
                for (size_t band = 0; band < app::kEqualizerBandCount; ++band)
                    sample = filters_[channel][band].process(sample);
                stereo[frame * 2 + channel] = static_cast<int16_t>(
                    std::lround(std::clamp(sample, -32768.0f, 32767.0f)));
            }
        }
    }

private:
    void configure(uint32_t sample_rate) {
        static constexpr float centers[app::kEqualizerBandCount] = {
            60.0f, 250.0f, 1000.0f, 4000.0f, 12000.0f};
        constexpr float q = 0.9f;
        sample_rate_ = sample_rate;
        float maximum_boost = 0.0f;
        for (const float gain : current_db_)
            maximum_boost = std::max(maximum_boost, gain);
        // Positive EQ boosts receive matching digital headroom. This keeps the
        // upstream loudness normalizer/limiter from turning a useful profile
        // into post-EQ clipping.
        preamp_ = std::pow(10.0f, -maximum_boost / 20.0f);

        for (size_t band = 0; band < app::kEqualizerBandCount; ++band) {
            Biquad coefficients{};
            if (centers[band] < static_cast<float>(sample_rate) * 0.45f &&
                std::fabs(current_db_[band]) >= 0.01f) {
                const float amplitude = std::pow(10.0f, current_db_[band] / 40.0f);
                const float omega = 2.0f * kPi * centers[band] / sample_rate;
                const float alpha = std::sin(omega) / (2.0f * q);
                const float cosine = std::cos(omega);
                const float a0 = 1.0f + alpha / amplitude;
                coefficients.b0 = (1.0f + alpha * amplitude) / a0;
                coefficients.b1 = (-2.0f * cosine) / a0;
                coefficients.b2 = (1.0f - alpha * amplitude) / a0;
                coefficients.a1 = (-2.0f * cosine) / a0;
                coefficients.a2 = (1.0f - alpha / amplitude) / a0;
            }
            for (auto& channel : filters_) {
                channel[band].b0 = coefficients.b0;
                channel[band].b1 = coefficients.b1;
                channel[band].b2 = coefficients.b2;
                channel[band].a1 = coefficients.a1;
                channel[band].a2 = coefficients.a2;
            }
        }
    }

    std::array<std::array<Biquad, app::kEqualizerBandCount>, 2> filters_{};
    std::array<float, app::kEqualizerBandCount> current_db_{};
    uint32_t sample_rate_ = 0;
    float preamp_ = 1.0f;
    bool initialized_ = false;
};
}

namespace audio {

esp_err_t AudioOutput::begin() {
#if !FUSIONBEAT_HAS_AUDIO_OUTPUT
    ESP_LOGI(kTag, "audio output disabled in myhardware.h");
    return ESP_ERR_NOT_SUPPORTED;
#else
    static_assert(board::kDacMclk == I2S_GPIO_UNUSED ||
                  (GPIO_IS_VALID_OUTPUT_GPIO(board::kDacMclk) &&
                   (board::kDacMclk < 26 || board::kDacMclk > 37) &&
                   board::kDacMclk != board::kDacData && board::kDacMclk != board::kDacBclk &&
                   board::kDacMclk != board::kDacLrck),
                  "DAC MCLK requires a free output GPIO on the ESP32-S3 N16R8 module");
    esp_err_t err = configureAmplifierPower();
    if (err != ESP_OK) return err;

    pcm_storage_ = static_cast<uint8_t*>(heap_caps_malloc(kStreamBytes + 1, MALLOC_CAP_SPIRAM));
    if (!pcm_storage_) return ESP_ERR_NO_MEM;
    pcm_stream_ = xStreamBufferCreateStatic(kStreamBytes, 1, pcm_storage_, &pcm_control_);
    if (!pcm_stream_) return ESP_ERR_NO_MEM;
    pcm_gate_ = xSemaphoreCreateMutex();
    if (!pcm_gate_) return ESP_ERR_NO_MEM;
    transition_done_ = xSemaphoreCreateBinary();
    if (!transition_done_) return ESP_ERR_NO_MEM;

    const i2s_chan_config_t channel_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    err = i2s_new_channel(&channel_cfg, &tx_, nullptr);
    if (err != ESP_OK) return err;
    const i2s_std_config_t std_cfg = {
        .clk_cfg = dacClockConfig(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = static_cast<gpio_num_t>(board::kDacMclk),
            .bclk = static_cast<gpio_num_t>(board::kDacBclk),
            .ws = static_cast<gpio_num_t>(board::kDacLrck),
            .dout = static_cast<gpio_num_t>(board::kDacData),
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {},
        },
    };
    err = i2s_channel_init_std_mode(tx_, &std_cfg);
    if (err == ESP_OK) err = i2s_channel_enable(tx_);
#if defined(FUSIONBEAT_AUDIO_ES8311)
    if (err == ESP_OK) {
        const esp_err_t codec_err =
            hal::beginEs8311(48000, board::kEs8311DacVolumeReg);
        if (codec_err != ESP_OK) {
            i2s_channel_disable(tx_);
            err = codec_err;
            ESP_LOGE(kTag, "ES8311 init failed: %s", esp_err_to_name(codec_err));
        }
    }
#endif
    if (err != ESP_OK) {
        i2s_del_channel(tx_);
        tx_ = nullptr;
        return err;
    }
    if (xTaskCreatePinnedToCore(taskEntry, "dac_output", 6144, this, 5, nullptr, 1) != pdPASS) {
        i2s_channel_disable(tx_);
        i2s_del_channel(tx_);
        tx_ = nullptr;
        return ESP_ERR_NO_MEM;
    }
#if FUSIONBEAT_HAS_AMPLIFIER_POWER
#if defined(FUSIONBEAT_AMPLIFIER_POWER_EXPANDER_TCA9554)
    ESP_LOGI(kTag,
             "I2S DAC ready: 16-bit stereo, DATA=%d BCLK=%d LRCK=%d MCLK=%d "
             "AMP_POWER=TCA9554:EXIO%d active=%s startup=%lums hold=%lums",
             board::kDacData, board::kDacBclk, board::kDacLrck, board::kDacMclk,
             board::kPaCtrlExpanderPin,
             board::kAmplifierPowerActiveHigh ? "HIGH" : "LOW",
             static_cast<unsigned long>(board::kAmplifierPowerStartupMs),
             static_cast<unsigned long>(board::kAmplifierPowerHoldMs));
#else
    ESP_LOGI(kTag,
             "I2S DAC ready: 16-bit stereo, DATA=%d BCLK=%d LRCK=%d MCLK=%d "
             "AMP_POWER=%d active=%s startup=%lums hold=%lums",
             board::kDacData, board::kDacBclk, board::kDacLrck, board::kDacMclk,
             board::kAmplifierPowerGpio,
             board::kAmplifierPowerActiveHigh ? "HIGH" : "LOW",
             static_cast<unsigned long>(board::kAmplifierPowerStartupMs),
             static_cast<unsigned long>(board::kAmplifierPowerHoldMs));
#endif
#else
    ESP_LOGI(kTag,
             "I2S DAC ready: 16-bit stereo, DATA=%d BCLK=%d LRCK=%d MCLK=%d "
             "amplifier power=external",
             board::kDacData, board::kDacBclk, board::kDacLrck, board::kDacMclk);
#endif
    return ESP_OK;
#endif
}

uint32_t AudioOutput::setMode(OutputMode mode) {
    // A user-initiated source/station transition takes precedence over a
    // clock announcement. It also prevents already-resampled speech from
    // crossing into a source with a different sample rate.
    cancelSpeech();
    // Publish the requested state before the epoch.  The output task acquires
    // the epoch first, which makes the matching mode visible as one request.
    mode_.store(mode, std::memory_order_relaxed);
    buffered_bytes_.store(0, std::memory_order_relaxed);
    stream_end_epoch_.store(UINT32_MAX, std::memory_order_release);
    audio_active_.store(false, std::memory_order_release);
    led_level_left_.store(0, std::memory_order_relaxed);
    led_level_right_.store(0, std::memory_order_relaxed);
    transition_requested_us_.store(esp_timer_get_time(), std::memory_order_relaxed);
    // Same-mode requests are intentional: Radio -> Radio is a station switch
    // which must still fade, mute and discard every byte from the old station.
    const uint32_t requested_epoch = reset_epoch_.fetch_add(1, std::memory_order_release) + 1;
    ESP_LOGI(kTag, "output transition requested: epoch=%lu mode=%u",
             static_cast<unsigned long>(requested_epoch), static_cast<unsigned>(mode));
    return requested_epoch;
}

bool AudioOutput::queueSpeech(const int16_t* stereo, size_t frames,
                              uint32_t sample_rate) {
    if (!stereo || !frames || sample_rate < 8000 || sample_rate > 96000 ||
        frames > kMaximumSpeechPcmBytes / (2 * sizeof(int16_t)) ||
        speech_active_.load(std::memory_order_acquire)) return false;
    const size_t bytes = frames * 2 * sizeof(int16_t);
    auto* samples = static_cast<int16_t*>(
        heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    auto* buffer = static_cast<SpeechBuffer*>(
        heap_caps_malloc(sizeof(SpeechBuffer), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!samples || !buffer) {
        heap_caps_free(samples);
        heap_caps_free(buffer);
        return false;
    }
    std::memcpy(samples, stereo, bytes);
    buffer->stereo = samples;
    buffer->frames = frames;
    buffer->sample_rate = sample_rate;
    SpeechBuffer* expected = nullptr;
    if (!queued_speech_.compare_exchange_strong(
            expected, buffer, std::memory_order_release,
            std::memory_order_acquire)) {
        heap_caps_free(samples);
        heap_caps_free(buffer);
        return false;
    }
    speech_active_.store(true, std::memory_order_release);
    ESP_LOGI(kTag, "speech overlay queued: %u frames at %lu Hz",
             static_cast<unsigned>(frames),
             static_cast<unsigned long>(sample_rate));
    return true;
}

void AudioOutput::cancelSpeech() {
    speech_cancel_revision_.fetch_add(1, std::memory_order_acq_rel);
    if (SpeechBuffer* queued =
            queued_speech_.exchange(nullptr, std::memory_order_acq_rel)) {
        heap_caps_free(queued->stereo);
        heap_caps_free(queued);
    }
    speech_active_.store(false, std::memory_order_release);
}

bool AudioOutput::waitForEpoch(uint32_t expected_epoch, TickType_t timeout) {
    if (acknowledged_epoch_.load(std::memory_order_acquire) >= expected_epoch) return true;
    const TickType_t started = xTaskGetTickCount();
    while (acknowledged_epoch_.load(std::memory_order_acquire) < expected_epoch) {
        const TickType_t elapsed = xTaskGetTickCount() - started;
        if (elapsed >= timeout) return false;
        if (xSemaphoreTake(transition_done_, timeout - elapsed) != pdTRUE) return false;
    }
    return true;
}

uint8_t AudioOutput::pcmFillPercent() const {
    const uint32_t bytes = buffered_bytes_.load(std::memory_order_relaxed);
    return static_cast<uint8_t>(std::min<uint32_t>(bytes, kStreamBytes) * 100 / kStreamBytes);
}

void AudioOutput::setVolumePercent(uint8_t percent) {
    volume_percent_.store(std::min<uint8_t>(percent, 100), std::memory_order_release);
}

void AudioOutput::setMuted(bool muted) {
    muted_.store(muted, std::memory_order_release);
}

void AudioOutput::setEqualizer(const app::EqualizerSettings& settings) {
    if (!app::validEqualizerSettings(settings)) return;
    for (size_t band = 0; band < app::kEqualizerBandCount; ++band)
        equalizer_bands_db_[band].store(settings.bands_db[band],
                                        std::memory_order_relaxed);
    equalizer_revision_.fetch_add(1, std::memory_order_release);
    ESP_LOGI(kTag, "equalizer profile=%u bands=%d,%d,%d,%d,%d dB",
             static_cast<unsigned>(settings.preset), settings.bands_db[0],
             settings.bands_db[1], settings.bands_db[2], settings.bands_db[3],
             settings.bands_db[4]);
}

void AudioOutput::setStreamRate(uint32_t rate) {
    if (rate >= 8000 && rate <= 96000) {
        requested_rate_.store(rate, std::memory_order_release);
    }
}

bool AudioOutput::pushStereoPcm(const int16_t* pcm, size_t bytes, uint32_t expected_epoch) {
    if (!pcm || bytes == 0 || xSemaphoreTake(pcm_gate_, pdMS_TO_TICKS(150)) != pdTRUE) return false;
    if (!isPcmMode(mode()) || epoch() != expected_epoch) {
        xSemaphoreGive(pcm_gate_);
        return false;
    }
    const auto* data = reinterpret_cast<const uint8_t*>(pcm);
    size_t offset = 0;
    while (offset < bytes && isPcmMode(mode()) && epoch() == expected_epoch) {
        const size_t sent = xStreamBufferSend(pcm_stream_, data + offset, bytes - offset,
                                              pdMS_TO_TICKS(100));
        if (sent == 0) break;
        offset += sent;
    }
    const bool complete = offset == bytes && isPcmMode(mode()) &&
                          epoch() == expected_epoch;
    xSemaphoreGive(pcm_gate_);
    return complete;
}

void AudioOutput::taskEntry(void* context) {
    static_cast<AudioOutput*>(context)->run();
}

bool AudioOutput::reconfigureRate(uint32_t rate) {
#if defined(FUSIONBEAT_AUDIO_ES8311)
    if (hal::es8311SetMuted(true) != ESP_OK) return false;
#endif
    if (i2s_channel_disable(tx_) != ESP_OK) return false;
    const i2s_std_clk_config_t clock_cfg = dacClockConfig(rate);
    esp_err_t err = i2s_channel_reconfig_std_clock(tx_, &clock_cfg);
    const esp_err_t enable_err = i2s_channel_enable(tx_);
    if (err == ESP_OK) err = enable_err;
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "I2S rate change to %lu failed: %s",
                 static_cast<unsigned long>(rate), esp_err_to_name(err));
        return false;
    }
#if defined(FUSIONBEAT_AUDIO_ES8311)
    {
        const esp_err_t codec_err = hal::es8311SetSampleRate(rate);
        if (codec_err != ESP_OK) {
            ESP_LOGW(kTag, "ES8311 rate change to %lu failed: %s",
                     static_cast<unsigned long>(rate), esp_err_to_name(codec_err));
            return false;
        }
        // The output ramp releases mute only once the clock is valid.
    }
#endif
    ESP_LOGI(kTag, "I2S sample rate: %lu Hz", static_cast<unsigned long>(rate));
    return true;
}

void AudioOutput::run() {
    std::array<int16_t, 256> wave{};
    for (size_t i = 0; i < wave.size(); ++i) {
        wave[i] = static_cast<int16_t>(std::lround(
            32767.0f * std::sin(2.0f * kPi * i / wave.size())));
    }
    std::array<int16_t, kFramesPerBlock * 2> pcm{};
    uint32_t sample_rate = 48000;
    bool rate_valid = true;
    size_t prefill_bytes = prefillBytesForRate(sample_rate);
    uint32_t phase = 0;
    int tone_level = 0;
    OutputMode previous_mode = OutputMode::Off;
    uint32_t previous_reset_epoch = reset_epoch_.load(std::memory_order_acquire);
    bool primed = false;
    bool radio_zero_preroll = false;
    uint32_t radio_fade_frame = 0;
    uint32_t blocks = 0;
    uint32_t underruns = 0;

    int32_t master_gain_q15 = muted_.load(std::memory_order_acquire)
        ? 0 : volumeGainQ15(volume_percent_.load(std::memory_order_acquire));
    int64_t next_log = esp_timer_get_time() + 5000000;
    int64_t next_level_event_us = esp_timer_get_time();
    uint64_t level_absolute_sum = 0;
    uint32_t level_sample_count = 0;
    EqualizerProcessor equalizer;
#if FUSIONBEAT_HAS_LED_STRIP
    StripMeter strip_meter{};
#endif
    std::array<int8_t, app::kEqualizerBandCount> equalizer_target{};
    uint32_t equalizer_revision = UINT32_MAX;
    SpeechBuffer* active_speech = nullptr;
    size_t speech_frame = 0;
    uint32_t speech_revision =
        speech_cancel_revision_.load(std::memory_order_acquire);
    int32_t duck_gain_q15 = kUnityGainQ15;
    bool amplifier_powered = false;
    int64_t amplifier_hold_until_us = 0;

    const auto ensure_amplifier_power = [&]() {
#if FUSIONBEAT_HAS_AMPLIFIER_POWER
        const int64_t now = esp_timer_get_time();
        amplifier_hold_until_us = now +
            static_cast<int64_t>(board::kAmplifierPowerHoldMs) * 1000;
        if (!amplifier_powered) {
            if (setAmplifierPower(true) != ESP_OK) return;
            amplifier_powered = true;
            ESP_LOGI(kTag, "amplifier power ON");
            if constexpr (board::kAmplifierPowerStartupMs > 0) {
                // No non-zero PCM is written during the power-stage settling time.
                vTaskDelay(pdMS_TO_TICKS(board::kAmplifierPowerStartupMs));
            }
        }
#if defined(FUSIONBEAT_AUDIO_ES8311)
        const bool user_muted = muted_.load(std::memory_order_acquire);
        if (!user_muted && hal::es8311Muted()) {
            hal::es8311SetMuted(false);
        }
#endif
#endif
    };

    const auto update_amplifier_idle = [&](bool audio_needed) {
#if FUSIONBEAT_HAS_AMPLIFIER_POWER
        const int64_t now = esp_timer_get_time();
        if (audio_needed) {
            amplifier_hold_until_us = now +
                static_cast<int64_t>(board::kAmplifierPowerHoldMs) * 1000;
        } else if (amplifier_powered && now >= amplifier_hold_until_us) {
#if defined(FUSIONBEAT_AUDIO_ES8311)
            // Mute DAC register 0x31 before disabling PA_CTRL to prevent turn-off pop.
            hal::es8311SetMuted(true);
#endif
            if (setAmplifierPower(false) != ESP_OK) return;
            amplifier_powered = false;
            ESP_LOGI(kTag, "amplifier power OFF");
        }
#else
        (void)audio_needed;
#endif
    };

    const auto write_block = [&](int16_t* data) {
        const uint32_t cancel_revision =
            speech_cancel_revision_.load(std::memory_order_acquire);
        if (active_speech && cancel_revision != speech_revision) {
            heap_caps_free(active_speech->stereo);
            heap_caps_free(active_speech);
            active_speech = nullptr;
            speech_frame = 0;
        }
        if (!active_speech && cancel_revision == speech_revision) {
            active_speech =
                queued_speech_.exchange(nullptr, std::memory_order_acq_rel);
            speech_frame = 0;
            if (active_speech && active_speech->sample_rate != sample_rate) {
                ESP_LOGW(kTag, "speech overlay rate changed before playback: %lu -> %lu Hz",
                         static_cast<unsigned long>(active_speech->sample_rate),
                         static_cast<unsigned long>(sample_rate));
                heap_caps_free(active_speech->stereo);
                heap_caps_free(active_speech);
                active_speech = nullptr;
                speech_active_.store(false, std::memory_order_release);
            }
        }
        speech_revision = cancel_revision;
        const uint32_t revision =
            equalizer_revision_.load(std::memory_order_acquire);
        if (revision != equalizer_revision) {
            for (size_t band = 0; band < app::kEqualizerBandCount; ++band) {
                equalizer_target[band] = equalizer_bands_db_[band].load(
                    std::memory_order_relaxed);
            }
            equalizer_revision = revision;
        }
        if (isPcmMode(mode_.load(std::memory_order_relaxed)))
            equalizer.process(data, kFramesPerBlock, sample_rate,
                              equalizer_target);
        const bool speech_in_block = active_speech != nullptr;
        if (speech_in_block) ensure_amplifier_power();
        const int32_t duck_target = speech_in_block
            ? kSpeechDuckGainQ15 : kUnityGainQ15;
        const int32_t duck_frames = std::max<int32_t>(
            1, static_cast<int32_t>(sample_rate * kSpeechDuckRampMs / 1000));
        const int32_t duck_step = std::max<int32_t>(
            1, (kUnityGainQ15 - kSpeechDuckGainQ15 + duck_frames - 1) /
                   duck_frames);
        for (size_t frame = 0; frame < kFramesPerBlock; ++frame) {
            if (duck_gain_q15 < duck_target)
                duck_gain_q15 = std::min(duck_gain_q15 + duck_step, duck_target);
            else if (duck_gain_q15 > duck_target)
                duck_gain_q15 = std::max(duck_gain_q15 - duck_step, duck_target);
            int32_t left = static_cast<int32_t>(data[2 * frame]) *
                           duck_gain_q15 / kUnityGainQ15;
            int32_t right = static_cast<int32_t>(data[2 * frame + 1]) *
                            duck_gain_q15 / kUnityGainQ15;
            if (active_speech && speech_frame < active_speech->frames) {
                left += static_cast<int32_t>(active_speech->stereo[
                            2 * speech_frame]) * kSpeechGainQ15 /
                        kUnityGainQ15;
                right += static_cast<int32_t>(active_speech->stereo[
                             2 * speech_frame + 1]) * kSpeechGainQ15 /
                         kUnityGainQ15;
                ++speech_frame;
            }
            data[2 * frame] = static_cast<int16_t>(
                std::clamp<int32_t>(left, -32768, 32767));
            data[2 * frame + 1] = static_cast<int16_t>(
                std::clamp<int32_t>(right, -32768, 32767));
        }
        if (active_speech && speech_frame >= active_speech->frames) {
            ESP_LOGI(kTag, "speech overlay complete");
            heap_caps_free(active_speech->stereo);
            heap_caps_free(active_speech);
            active_speech = nullptr;
            speech_frame = 0;
            speech_active_.store(false, std::memory_order_release);
        }
        uint32_t block_absolute_sum = 0;
        uint32_t left_absolute_sum = 0;
        uint32_t right_absolute_sum = 0;
        for (size_t sample = 0; sample < pcm.size(); ++sample) {
            const int32_t value = data[sample];
            const uint32_t absolute = static_cast<uint32_t>(value < 0 ? -value : value);
            block_absolute_sum += absolute;
            if ((sample & 1U) == 0) left_absolute_sum += absolute;
            else right_absolute_sum += absolute;
        }
        const auto led_level = [](uint32_t sum) {
            const float average = static_cast<float>(sum) / kFramesPerBlock;
            const float dbfs = average > 0.5f
                ? 20.0f * std::log10(average / 32767.0f) : -60.0f;
            return static_cast<uint8_t>(std::clamp(
                (dbfs + 48.0f) * (255.0f / 45.0f), 0.0f, 255.0f) + 0.5f);
        };
        led_level_left_.store(led_level(left_absolute_sum),
                              std::memory_order_relaxed);
        led_level_right_.store(led_level(right_absolute_sum),
                               std::memory_order_relaxed);
#if FUSIONBEAT_HAS_LED_STRIP
        if (strip_meter_enabled_.load(std::memory_order_relaxed)) {
            strip_levels_.store(strip_meter.update(data, sample_rate, left_absolute_sum,
                                                    right_absolute_sum), std::memory_order_relaxed);
            if (strip_meter.beat) strip_beat_.fetch_add(1, std::memory_order_relaxed);
        } else if (strip_meter.rate) {
            strip_meter.rate = 0;
            strip_levels_.store(0, std::memory_order_relaxed);
        }
#endif
        level_absolute_sum += block_absolute_sum;
        level_sample_count += pcm.size();
        const int64_t level_now = esp_timer_get_time();
        if (level_now >= next_level_event_us) {
            const float average = level_sample_count
                ? static_cast<float>(level_absolute_sum) / level_sample_count : 0.0f;
            const float dbfs = average > 0.5f
                ? 20.0f * std::log10(average / 32767.0f) : -60.0f;
            const float visual = std::clamp((dbfs + 42.0f) * (100.0f / 36.0f),
                                            0.0f, 100.0f);
            app::UiEvent event{};
            event.kind = app::UiEventKind::AudioLevelChanged;
            event.audio_left = ledLevelLeft();
            event.audio_right = ledLevelRight();
            event.audio_level = static_cast<uint8_t>(visual + 0.5f);
            app::post_ui(event);
            level_absolute_sum = 0;
            level_sample_count = 0;
            next_level_event_us = level_now + kLevelEventIntervalUs;
        }
        const int32_t target_gain_q15 = muted_.load(std::memory_order_acquire)
            ? 0 : volumeGainQ15(volume_percent_.load(std::memory_order_acquire));
#if defined(FUSIONBEAT_AUDIO_ES8311)
        if (target_gain_q15 > 0 && amplifier_powered && hal::es8311Muted()) {
            hal::es8311SetMuted(false);
        }
#endif
        const int32_t ramp_frames = std::max<int32_t>(
            1, static_cast<int32_t>(sample_rate * kVolumeRampMs / 1000));
        const int32_t ramp_step = std::max<int32_t>(
            1, (kUnityGainQ15 + ramp_frames - 1) / ramp_frames);
        for (size_t frame = 0; frame < kFramesPerBlock; ++frame) {
            if (master_gain_q15 < target_gain_q15) {
                master_gain_q15 = std::min(master_gain_q15 + ramp_step,
                                           target_gain_q15);
            } else if (master_gain_q15 > target_gain_q15) {
                master_gain_q15 = std::max(master_gain_q15 - ramp_step,
                                           target_gain_q15);
            }
            data[2 * frame] = static_cast<int16_t>(
                static_cast<int32_t>(data[2 * frame]) * master_gain_q15 /
                kUnityGainQ15);
            data[2 * frame + 1] = static_cast<int16_t>(
                static_cast<int32_t>(data[2 * frame + 1]) * master_gain_q15 /
                kUnityGainQ15);
        }
#if defined(FUSIONBEAT_AUDIO_ES8311)
        if (target_gain_q15 == 0 && master_gain_q15 == 0 && !hal::es8311Muted()) {
            hal::es8311SetMuted(true);
        }
#endif
        if (PcmMirror* mirror = pcm_mirror_.load(std::memory_order_acquire)) {
            mirror->pushPcm(data, kFramesPerBlock, sample_rate);
            if (!mirror->localOutputEnabled()) {
                std::memset(data, 0, sizeof(pcm));
            }
        }
        size_t written = 0;
        const esp_err_t err = i2s_channel_write(tx_, data, sizeof(pcm), &written, 100);
        if (err != ESP_OK || written != sizeof(pcm)) {
            const uint32_t write_errors = write_errors_.fetch_add(1, std::memory_order_relaxed) + 1;
            if (write_errors <= 3 || write_errors % 100 == 0) {
                ESP_LOGW(kTag, "I2S write: %s, %u/%u bytes", esp_err_to_name(err),
                         static_cast<unsigned>(written), static_cast<unsigned>(sizeof(pcm)));
            }
            vTaskDelay(pdMS_TO_TICKS(1));
            return false;
        }
        ++blocks;
        return true;
    };

    while (true) {
        const uint32_t reset_epoch = reset_epoch_.load(std::memory_order_acquire);
        const OutputMode mode = mode_.load(std::memory_order_acquire);
        if (mode != previous_mode || reset_epoch != previous_reset_epoch) {
            // End audible output at zero before changing streams.  A
            // blocking I2S write means both the fade block and the following
            // zero block have left the DMA chain before the transition is acked.
            bool wrote_fade = false;
            if (rate_valid && isPcmMode(previous_mode) && primed) {
                const size_t received = xStreamBufferReceive(
                    pcm_stream_, pcm.data(), sizeof(pcm), 0);
                if (received) {
                    const size_t frames = std::min(received / (2 * sizeof(int16_t)),
                                                   kFramesPerBlock);
                    for (size_t i = 0; i < frames; ++i) {
                        const int32_t gain = static_cast<int32_t>(frames - 1 - i);
                        const int32_t divisor = static_cast<int32_t>(frames);
                        pcm[2 * i] = static_cast<int16_t>(
                            static_cast<int32_t>(pcm[2 * i]) * gain / divisor);
                        pcm[2 * i + 1] = static_cast<int16_t>(
                            static_cast<int32_t>(pcm[2 * i + 1]) * gain / divisor);
                    }
                    std::fill(reinterpret_cast<uint8_t*>(pcm.data()) + received,
                              reinterpret_cast<uint8_t*>(pcm.data()) + sizeof(pcm), 0);
                    wrote_fade = write_block(pcm.data());
                }
            } else if (previous_mode == OutputMode::Tone && tone_level > 0) {
                const uint32_t increment = static_cast<uint32_t>(
                    (uint64_t{1000} << 32) / sample_rate);
                for (size_t i = 0; i < kFramesPerBlock; ++i) {
                    const int level = tone_level * static_cast<int>(kFramesPerBlock - 1 - i) /
                                      static_cast<int>(kFramesPerBlock);
                    const int16_t value = static_cast<int16_t>(
                        static_cast<int32_t>(wave[phase >> 24]) * level / 32767);
                    pcm[2 * i] = value;
                    pcm[2 * i + 1] = value;
                    phase += increment;
                }
                wrote_fade = write_block(pcm.data());
            }
            if (wrote_fade) {
                std::memset(pcm.data(), 0, sizeof(pcm));
                write_block(pcm.data());
            }
            // Wait for an in-flight producer block, then drain the old station.
            xSemaphoreTake(pcm_gate_, portMAX_DELAY);
            while (xStreamBufferReceive(pcm_stream_, pcm.data(), sizeof(pcm), 0) != 0) {}
            xSemaphoreGive(pcm_gate_);
            primed = false;
            audio_active_.store(false, std::memory_order_release);
            radio_zero_preroll = false;
            radio_fade_frame = 0;
            equalizer.reset();
#if FUSIONBEAT_HAS_LED_STRIP
            strip_meter.rate = 0;
            strip_levels_.store(0, std::memory_order_relaxed);
#endif
            tone_level = 0;
            previous_mode = mode;
            previous_reset_epoch = reset_epoch;
            buffered_bytes_.store(0, std::memory_order_relaxed);
            acknowledged_epoch_.store(reset_epoch, std::memory_order_release);
            xSemaphoreGive(transition_done_);
            const int64_t requested_us = transition_requested_us_.load(std::memory_order_relaxed);
            ESP_LOGI(kTag, "output transition complete: epoch=%lu mode=%u elapsed=%lld us",
                     static_cast<unsigned long>(reset_epoch), static_cast<unsigned>(mode),
                     static_cast<long long>(esp_timer_get_time() - requested_us));
            continue;
        }
        const uint32_t wanted_rate = isPcmMode(mode)
            ? requested_rate_.load(std::memory_order_acquire) : 48000;
        if (!rate_valid || wanted_rate != sample_rate) {
            rate_valid = reconfigureRate(wanted_rate);
            if (!rate_valid) {
                // Invalidate the cached clock even if the request changes back.
                primed = false;
                audio_active_.store(false, std::memory_order_release);
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            sample_rate = wanted_rate;
            current_sample_rate_.store(sample_rate, std::memory_order_release);
            prefill_bytes = mode == OutputMode::Bluetooth
                ? kBluetoothPrefillBytes : prefillBytesForRate(sample_rate);
            primed = false;
            audio_active_.store(false, std::memory_order_release);
        }
        const size_t wanted_prefill = mode == OutputMode::Bluetooth
            ? kBluetoothPrefillBytes : prefillBytesForRate(sample_rate);
        if (wanted_prefill != prefill_bytes) {
            prefill_bytes = wanted_prefill;
            primed = false;
            audio_active_.store(false, std::memory_order_release);
        }

        if (mode == OutputMode::Tone) {
            ensure_amplifier_power();
            audio_active_.store(true, std::memory_order_release);
            const uint32_t increment = static_cast<uint32_t>((uint64_t{1000} << 32) / sample_rate);
            for (size_t i = 0; i < kFramesPerBlock; ++i) {
                tone_level += std::min(kRampStep, kTonePeak - tone_level);
                const int16_t value = static_cast<int16_t>(
                    static_cast<int32_t>(wave[phase >> 24]) * tone_level / 32767);
                pcm[2 * i] = value;
                pcm[2 * i + 1] = value;
                phase += increment;
            }
        } else if (isPcmMode(mode)) {
            const size_t available_before_read =
                xStreamBufferBytesAvailable(pcm_stream_);
            const bool stream_ending = stream_end_epoch_.load(
                std::memory_order_acquire) == reset_epoch;
            if (!primed &&
                (available_before_read >= prefill_bytes ||
                 (stream_ending && available_before_read > 0))) {
                primed = true;
                radio_zero_preroll = true;
                radio_fade_frame = 0;
                ensure_amplifier_power();
                ESP_LOGI(kTag, "%s PCM primed: %u bytes (target=%u)",
                         mode == OutputMode::Bluetooth ? "Bluetooth" : "radio",
                         static_cast<unsigned>(xStreamBufferBytesAvailable(pcm_stream_)),
                         static_cast<unsigned>(prefill_bytes));
                app::UiEvent event{};
                event.kind = app::UiEventKind::StatusChanged;
                event.generation = 1;
                event.text_id = playing_status_.load(std::memory_order_acquire);
                app::post_ui(event);
            }
            size_t received = 0;
            if (primed && radio_zero_preroll) {
                // Feed a complete zero block after the amplifier has settled.
                // Real PCM starts in the next iteration at zero gain, avoiding
                // a step at the amplifier input.
                std::memset(pcm.data(), 0, sizeof(pcm));
                radio_zero_preroll = false;
            } else if (primed) {
                received = xStreamBufferReceive(pcm_stream_, pcm.data(), sizeof(pcm), 0);
            }
            if (stream_ending && received > 0 && received < sizeof(pcm) &&
                received % (2 * sizeof(int16_t)) == 0) {
                std::memset(reinterpret_cast<uint8_t*>(pcm.data()) + received, 0,
                            sizeof(pcm) - received);
                received = sizeof(pcm);
            }
            if (received == sizeof(pcm)) {
                audio_active_.store(true, std::memory_order_release);
                ensure_amplifier_power();
                const uint32_t fade_frames = std::max<uint32_t>(
                    kFramesPerBlock, sample_rate * kRadioFadeInMs / 1000);
                if (radio_fade_frame < fade_frames) {
                    for (size_t i = 0; i < kFramesPerBlock; ++i) {
                        const int64_t gain = std::min(radio_fade_frame, fade_frames);
                        pcm[2 * i] = static_cast<int16_t>(
                            static_cast<int64_t>(pcm[2 * i]) * gain / fade_frames);
                        pcm[2 * i + 1] = static_cast<int16_t>(
                            static_cast<int64_t>(pcm[2 * i + 1]) * gain / fade_frames);
                        if (radio_fade_frame < fade_frames) ++radio_fade_frame;
                    }
                }
            } else {
                if (primed && !radio_zero_preroll && received != 0) {
                    // A partial block cannot preserve stereo frame alignment.
                    // Treat it as an underrun and restart through mute/prefill.
                    received = 0;
                }
                if (primed && !radio_zero_preroll && radio_fade_frame != 0) {
                    ++underruns;
                    underrun_count_.fetch_add(1, std::memory_order_release);
                    primed = false;
                    audio_active_.store(false, std::memory_order_release);
                    radio_fade_frame = 0;
                }
                std::memset(pcm.data(), 0, sizeof(pcm));
            }
        } else {
            audio_active_.store(false, std::memory_order_release);
            std::memset(pcm.data(), 0, sizeof(pcm));
        }

        buffered_bytes_.store(isPcmMode(mode)
            ? static_cast<uint32_t>(xStreamBufferBytesAvailable(pcm_stream_)) : 0,
            std::memory_order_relaxed);

        write_block(pcm.data());
        const bool speech_needed =
            speech_active_.load(std::memory_order_acquire);
        const bool program_needed = mode == OutputMode::Tone ||
            (isPcmMode(mode) && primed);
        update_amplifier_idle(program_needed || speech_needed);

        if (esp_timer_get_time() >= next_log) {
            ESP_LOGI(kTag, "mode=%u rate=%lu blocks=%lu pcm=%u/%u underrun=%lu write_errors=%lu stack_hwm=%u",
                     static_cast<unsigned>(mode), static_cast<unsigned long>(sample_rate),
                     static_cast<unsigned long>(blocks),
                     static_cast<unsigned>(xStreamBufferBytesAvailable(pcm_stream_)),
                     static_cast<unsigned>(kStreamBytes), static_cast<unsigned long>(underruns),
                     static_cast<unsigned long>(writeErrorCount()),
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
            blocks = 0;
            next_log = esp_timer_get_time() + 5000000;
        }
    }
}

} // namespace audio
