#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace audio {

// Passive ITU-R BS.1770-style loudness meter for 16-bit mono/stereo PCM.
// It never modifies the samples. K-weighted 400 ms blocks feed the gated
// integrated value, while the last 3 seconds provide the short-term value.
// Inputs above 48 kHz are pair-averaged and analysed at half rate; sample-peak
// tracking still examines every original PCM frame.
class LoudnessMeter final {
public:
    struct Snapshot {
        float momentary_lufs = 0.0f;
        float short_term_lufs = 0.0f;
        float integrated_lufs = 0.0f;
        float sample_peak_dbfs = 0.0f;
        float stream_peak_dbfs = 0.0f;
        float recommended_gain_db = 0.0f;
        uint32_t gated_blocks = 0;
        bool momentary_valid = false;
        bool short_term_valid = false;
        bool integrated_valid = false;
        bool peak_valid = false;
        bool stream_peak_valid = false;
    };

    void reset(uint32_t sample_rate, uint8_t channels);
    void processInterleaved16(const int16_t* pcm, size_t frames, uint8_t channels);
    Snapshot takeSnapshot(float target_lufs = -18.0f);

    uint32_t sampleRate() const { return sample_rate_; }
    uint8_t channels() const { return channels_; }

private:
    struct Biquad {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float b2 = 0.0f;
        float a1 = 0.0f;
        float a2 = 0.0f;
        float z1 = 0.0f;
        float z2 = 0.0f;

        float process(float input);
        void clear();
    };

    struct ChannelFilter {
        Biquad shelf;
        Biquad high_pass;

        float process(float input) { return high_pass.process(shelf.process(input)); }
        void clear() { shelf.clear(); high_pass.clear(); }
    };

    struct Segment {
        float energy_sum = 0.0f;
        uint32_t frames = 0;
    };

    struct HistogramBin {
        float energy_sum = 0.0f;
        uint32_t count = 0;
    };

    static constexpr size_t kSegments = 30; // 3 seconds at 100 ms per segment.
    static constexpr float kAbsoluteGateLufs = -70.0f;
    static constexpr float kHistogramMaximumLufs = 10.0f;
    static constexpr float kHistogramWidthLu = 0.1f;
    static constexpr size_t kHistogramBins = static_cast<size_t>(
        (kHistogramMaximumLufs - kAbsoluteGateLufs) / kHistogramWidthLu);

    void configureFilters(uint32_t sample_rate);
    void finishSegment();
    bool windowEnergy(size_t segment_count, float& energy) const;
    void addGatedBlock(float energy);
    bool integratedLoudness(float& loudness, uint32_t& gated_blocks) const;
    static float energyToLufs(float energy);

    std::array<ChannelFilter, 2> filters_{};
    std::array<Segment, kSegments> segments_{};
    std::array<HistogramBin, kHistogramBins> histogram_{};
    uint32_t sample_rate_ = 0;
    uint32_t analysis_sample_rate_ = 0;
    uint8_t channels_ = 0;
    bool decimate_by_two_ = false;
    bool downsample_pending_ = false;
    float pending_left_ = 0.0f;
    float pending_right_ = 0.0f;
    size_t next_segment_ = 0;
    size_t segment_count_ = 0;
    uint32_t segment_phase_ = 0;
    float current_energy_sum_ = 0.0f;
    uint32_t current_frames_ = 0;
    float interval_sample_peak_ = 0.0f;
    float stream_sample_peak_ = 0.0f;
};

// Slowly moves a per-stream gain towards the loudness target and applies a
// final sample-peak safety limiter. The limiter attacks on the current frame,
// needs no look-ahead buffer, and releases gradually to avoid rapid pumping.
class LoudnessGain final {
public:
    struct Status {
        float current_gain_db = 0.0f;
        float target_gain_db = 0.0f;
        float maximum_limiter_reduction_db = 0.0f;
        uint32_t limiter_active_frames = 0;
    };

    void reset(uint32_t sample_rate, float initial_gain_linear = 0.25f);
    void setTargetGainDb(float gain_db);
    void processInterleaved16(const int16_t* input, size_t frames, uint8_t channels,
                              int16_t* output_stereo);
    Status takeStatus();

private:
    static int16_t scaleSample(int16_t sample, float gain);
    static float linearToDb(float gain);

    uint32_t sample_rate_ = 0;
    float current_gain_ = 0.25f;
    float target_gain_ = 0.25f;
    float increase_multiplier_ = 1.0f;
    float decrease_multiplier_ = 1.0f;
    float limiter_gain_ = 1.0f;
    float limiter_release_coefficient_ = 1.0f;
    float minimum_limiter_gain_ = 1.0f;
    uint32_t limiter_active_frames_ = 0;
};

} // namespace audio
