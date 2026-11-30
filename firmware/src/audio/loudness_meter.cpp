#include "audio/loudness_meter.h"

#include <algorithm>
#include <cmath>

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kPcmScale = 1.0f / 32768.0f;
constexpr float kLoudnessOffset = -0.691f;
constexpr size_t kMomentarySegments = 4;
constexpr size_t kShortTermSegments = 30;
constexpr float kGainIncreaseDbPerSecond = 0.5f;
constexpr float kGainDecreaseDbPerSecond = 2.0f;
constexpr float kLimiterReleaseSeconds = 0.25f;
constexpr float kPcmFullScale = 32768.0f;
constexpr float kLimiterCeilingLinear = 0.89125094f; // -1 dBFS.
}

namespace audio {

float LoudnessMeter::Biquad::process(float input) {
    const float output = b0 * input + z1;
    z1 = b1 * input - a1 * output + z2;
    z2 = b2 * input - a2 * output;
    return output;
}

void LoudnessMeter::Biquad::clear() {
    z1 = 0.0f;
    z2 = 0.0f;
}

void LoudnessMeter::reset(uint32_t sample_rate, uint8_t channels) {
    sample_rate_ = sample_rate;
    decimate_by_two_ = sample_rate > 48000;
    analysis_sample_rate_ = decimate_by_two_ ? sample_rate / 2 : sample_rate;
    channels_ = channels;
    downsample_pending_ = false;
    pending_left_ = 0.0f;
    pending_right_ = 0.0f;
    next_segment_ = 0;
    segment_count_ = 0;
    segment_phase_ = 0;
    current_energy_sum_ = 0.0f;
    current_frames_ = 0;
    interval_sample_peak_ = 0.0f;
    stream_sample_peak_ = 0.0f;
    segments_ = {};
    histogram_ = {};
    configureFilters(analysis_sample_rate_);
}

void LoudnessMeter::configureFilters(uint32_t sample_rate) {
    // The constants and bilinear-transform equations reproduce the K-weighting
    // filter coefficients published with ITU-R BS.1770 at 48 kHz, and allow the
    // same response to be generated for every sample rate accepted by the player.
    constexpr float kShelfFrequency = 1681.974450955533f;
    constexpr float kShelfGainDb = 3.999843853973347f;
    constexpr float kShelfQ = 0.7071752369554196f;
    constexpr float kShelfExponent = 0.4996667741545416f;
    constexpr float kHighPassFrequency = 38.13547087602444f;
    constexpr float kHighPassQ = 0.5003270373238773f;

    const float rate = static_cast<float>(sample_rate);
    const float shelf_k = std::tan(kPi * kShelfFrequency / rate);
    const float vh = std::pow(10.0f, kShelfGainDb / 20.0f);
    const float vb = std::pow(vh, kShelfExponent);
    const float shelf_a0 = 1.0f + shelf_k / kShelfQ + shelf_k * shelf_k;

    Biquad shelf{};
    shelf.b0 = (vh + vb * shelf_k / kShelfQ + shelf_k * shelf_k) / shelf_a0;
    shelf.b1 = 2.0f * (shelf_k * shelf_k - vh) / shelf_a0;
    shelf.b2 = (vh - vb * shelf_k / kShelfQ + shelf_k * shelf_k) / shelf_a0;
    shelf.a1 = 2.0f * (shelf_k * shelf_k - 1.0f) / shelf_a0;
    shelf.a2 = (1.0f - shelf_k / kShelfQ + shelf_k * shelf_k) / shelf_a0;

    const float high_pass_k = std::tan(kPi * kHighPassFrequency / rate);
    const float high_pass_a0 =
        1.0f + high_pass_k / kHighPassQ + high_pass_k * high_pass_k;
    Biquad high_pass{};
    // BS.1770 deliberately uses this unity numerator rather than normalising
    // it by a0; at 48 kHz this gives b={1,-2,1}, a={1,-1.990047,0.990072}.
    high_pass.b0 = 1.0f;
    high_pass.b1 = -2.0f;
    high_pass.b2 = 1.0f;
    high_pass.a1 = 2.0f * (high_pass_k * high_pass_k - 1.0f) / high_pass_a0;
    high_pass.a2 =
        (1.0f - high_pass_k / kHighPassQ + high_pass_k * high_pass_k) /
        high_pass_a0;

    for (auto& filter : filters_) {
        filter.shelf = shelf;
        filter.high_pass = high_pass;
        filter.clear();
    }
}

void LoudnessMeter::processInterleaved16(const int16_t* pcm, size_t frames,
                                         uint8_t channels) {
    if (!pcm || !frames || analysis_sample_rate_ == 0 || channels != channels_ ||
        (channels != 1 && channels != 2)) return;

    for (size_t frame = 0; frame < frames; ++frame) {
        float left = static_cast<float>(pcm[frame * channels]) * kPcmScale;
        float right = channels == 2
            ? static_cast<float>(pcm[frame * channels + 1]) * kPcmScale
            : left;

        // Peak protection must see every source sample even when the K-weighted
        // loudness analysis is decimated. Pair averaging is a cheap low-pass
        // before the exact 2:1 conversion used by 88.2/96 kHz sources.
        const float peak = std::max(std::fabs(left), std::fabs(right));
        interval_sample_peak_ = std::max(interval_sample_peak_, peak);
        stream_sample_peak_ = std::max(stream_sample_peak_, peak);
        if (decimate_by_two_) {
            if (!downsample_pending_) {
                pending_left_ = left;
                pending_right_ = right;
                downsample_pending_ = true;
                continue;
            }
            left = 0.5f * (pending_left_ + left);
            right = 0.5f * (pending_right_ + right);
            downsample_pending_ = false;
        }

        const float filtered_left = filters_[0].process(left);
        float energy = filtered_left * filtered_left;

        if (channels == 2) {
            const float filtered_right = filters_[1].process(right);
            energy += filtered_right * filtered_right;
        }

        current_energy_sum_ += energy;
        ++current_frames_;

        // Ten phase units per frame gives exact 100 ms boundaries even when
        // the sample rate is not divisible by ten (for example 11025 Hz).
        segment_phase_ += 10;
        if (segment_phase_ >= analysis_sample_rate_) {
            segment_phase_ -= analysis_sample_rate_;
            finishSegment();
        }
    }
}

void LoudnessMeter::finishSegment() {
    if (!current_frames_) return;
    segments_[next_segment_] = {current_energy_sum_, current_frames_};
    next_segment_ = (next_segment_ + 1) % segments_.size();
    segment_count_ = std::min(segment_count_ + 1, segments_.size());
    current_energy_sum_ = 0.0f;
    current_frames_ = 0;

    float block_energy = 0.0f;
    if (windowEnergy(kMomentarySegments, block_energy)) addGatedBlock(block_energy);
}

bool LoudnessMeter::windowEnergy(size_t wanted_segments, float& energy) const {
    if (segment_count_ < wanted_segments || wanted_segments == 0) return false;
    float sum = 0.0f;
    uint32_t frames = 0;
    for (size_t offset = 0; offset < wanted_segments; ++offset) {
        const size_t index =
            (next_segment_ + segments_.size() - 1 - offset) % segments_.size();
        sum += segments_[index].energy_sum;
        frames += segments_[index].frames;
    }
    if (!frames) return false;
    energy = sum / static_cast<float>(frames);
    return energy > 0.0f;
}

void LoudnessMeter::addGatedBlock(float energy) {
    const float loudness = energyToLufs(energy);
    if (!std::isfinite(loudness) || loudness < kAbsoluteGateLufs) return;
    const float position = (loudness - kAbsoluteGateLufs) / kHistogramWidthLu;
    const size_t index = std::min(static_cast<size_t>(std::max(position, 0.0f)),
                                  histogram_.size() - 1);
    histogram_[index].energy_sum += energy;
    ++histogram_[index].count;
}

bool LoudnessMeter::integratedLoudness(float& loudness, uint32_t& gated_blocks) const {
    float absolute_energy = 0.0f;
    uint32_t absolute_blocks = 0;
    for (const auto& bin : histogram_) {
        absolute_energy += bin.energy_sum;
        absolute_blocks += bin.count;
    }
    if (!absolute_blocks || absolute_energy <= 0.0f) return false;

    const float absolute_loudness = energyToLufs(
        absolute_energy / static_cast<float>(absolute_blocks));
    const float relative_gate = std::max(kAbsoluteGateLufs, absolute_loudness - 10.0f);

    float gated_energy = 0.0f;
    gated_blocks = 0;
    for (size_t index = 0; index < histogram_.size(); ++index) {
        const float bin_centre = kAbsoluteGateLufs +
            (static_cast<float>(index) + 0.5f) * kHistogramWidthLu;
        if (bin_centre < relative_gate) continue;
        gated_energy += histogram_[index].energy_sum;
        gated_blocks += histogram_[index].count;
    }
    if (!gated_blocks || gated_energy <= 0.0f) return false;
    loudness = energyToLufs(gated_energy / static_cast<float>(gated_blocks));
    return std::isfinite(loudness);
}

float LoudnessMeter::energyToLufs(float energy) {
    return energy > 0.0f ? kLoudnessOffset + 10.0f * std::log10(energy) : -INFINITY;
}

LoudnessMeter::Snapshot LoudnessMeter::takeSnapshot(float target_lufs) {
    Snapshot result{};
    float energy = 0.0f;
    if (windowEnergy(kMomentarySegments, energy)) {
        result.momentary_lufs = energyToLufs(energy);
        result.momentary_valid = std::isfinite(result.momentary_lufs);
    }
    if (windowEnergy(kShortTermSegments, energy)) {
        result.short_term_lufs = energyToLufs(energy);
        result.short_term_valid = std::isfinite(result.short_term_lufs);
    }
    result.integrated_valid = integratedLoudness(result.integrated_lufs,
                                                  result.gated_blocks);
    if (result.integrated_valid) {
        result.recommended_gain_db = target_lufs - result.integrated_lufs;
    }
    if (interval_sample_peak_ > 0.0f) {
        result.sample_peak_dbfs = 20.0f * std::log10(interval_sample_peak_);
        result.peak_valid = std::isfinite(result.sample_peak_dbfs);
    }
    if (stream_sample_peak_ > 0.0f) {
        result.stream_peak_dbfs = 20.0f * std::log10(stream_sample_peak_);
        result.stream_peak_valid = std::isfinite(result.stream_peak_dbfs);
    }
    interval_sample_peak_ = 0.0f;
    return result;
}

void LoudnessGain::reset(uint32_t sample_rate, float initial_gain_linear) {
    sample_rate_ = sample_rate;
    current_gain_ = std::max(initial_gain_linear, 0.0f);
    target_gain_ = current_gain_;
    limiter_gain_ = 1.0f;
    minimum_limiter_gain_ = 1.0f;
    limiter_active_frames_ = 0;
    if (!sample_rate) {
        increase_multiplier_ = 1.0f;
        decrease_multiplier_ = 1.0f;
        limiter_release_coefficient_ = 1.0f;
        return;
    }
    const float rate = static_cast<float>(sample_rate);
    increase_multiplier_ = std::pow(
        10.0f, kGainIncreaseDbPerSecond / (20.0f * rate));
    decrease_multiplier_ = std::pow(
        10.0f, -kGainDecreaseDbPerSecond / (20.0f * rate));
    limiter_release_coefficient_ = 1.0f - std::exp(
        -1.0f / (kLimiterReleaseSeconds * rate));
}

void LoudnessGain::setTargetGainDb(float gain_db) {
    target_gain_ = std::pow(10.0f, gain_db / 20.0f);
}

void LoudnessGain::processInterleaved16(const int16_t* input, size_t frames,
                                        uint8_t channels, int16_t* output_stereo) {
    if (!input || !output_stereo || !frames || (channels != 1 && channels != 2)) return;

    // Keep the hot state in registers for the complete decoder block. Besides
    // avoiding one function call per PCM frame, this prevents repeated member
    // loads/stores in the limiter's inner loop.
    float current_gain = current_gain_;
    const float target_gain = target_gain_;
    const float increase_multiplier = increase_multiplier_;
    const float decrease_multiplier = decrease_multiplier_;
    float limiter_gain = limiter_gain_;
    const float limiter_release_coefficient = limiter_release_coefficient_;
    float minimum_limiter_gain = minimum_limiter_gain_;
    uint32_t limiter_active_frames = limiter_active_frames_;
    const size_t right_offset = channels == 2 ? 1 : 0;
    size_t source_index = 0;
    constexpr float ceiling = kPcmFullScale * kLimiterCeilingLinear;

    for (size_t frame = 0; frame < frames; ++frame, source_index += channels) {
        if (current_gain < target_gain) {
            current_gain = std::min(target_gain, current_gain * increase_multiplier);
        } else if (current_gain > target_gain) {
            current_gain = std::max(target_gain, current_gain * decrease_multiplier);
        }

        const int16_t left = input[source_index];
        const int16_t right = input[source_index + right_offset];
        const int32_t left_magnitude = left == INT16_MIN
            ? 32768 : std::abs(static_cast<int32_t>(left));
        const int32_t right_magnitude = right == INT16_MIN
            ? 32768 : std::abs(static_cast<int32_t>(right));
        const float normalized_peak = static_cast<float>(
            std::max(left_magnitude, right_magnitude)) * current_gain;

        if (normalized_peak > ceiling) {
            const float required_gain = ceiling / normalized_peak;
            limiter_gain = std::min(limiter_gain, required_gain);
        } else if (limiter_gain < 1.0f) {
            limiter_gain += (1.0f - limiter_gain) * limiter_release_coefficient;
            limiter_gain = std::min(limiter_gain, 1.0f);
        }

        minimum_limiter_gain = std::min(minimum_limiter_gain, limiter_gain);
        if (limiter_gain < 0.9999f) ++limiter_active_frames;
        const float total_gain = current_gain * limiter_gain;
        output_stereo[2 * frame] = scaleSample(left, total_gain);
        output_stereo[2 * frame + 1] = scaleSample(right, total_gain);
    }

    current_gain_ = current_gain;
    limiter_gain_ = limiter_gain;
    minimum_limiter_gain_ = minimum_limiter_gain;
    limiter_active_frames_ = limiter_active_frames;
}

int16_t LoudnessGain::scaleSample(int16_t sample, float gain) {
    const float scaled = static_cast<float>(sample) * gain;
    const int32_t rounded = static_cast<int32_t>(scaled >= 0.0f
        ? scaled + 0.5f : scaled - 0.5f);
    return static_cast<int16_t>(std::clamp<int32_t>(rounded, INT16_MIN, INT16_MAX));
}

float LoudnessGain::linearToDb(float gain) {
    return gain > 0.0f ? 20.0f * std::log10(gain) : -INFINITY;
}

LoudnessGain::Status LoudnessGain::takeStatus() {
    Status result{};
    result.current_gain_db = linearToDb(current_gain_);
    result.target_gain_db = linearToDb(target_gain_);
    result.maximum_limiter_reduction_db = linearToDb(minimum_limiter_gain_);
    result.limiter_active_frames = limiter_active_frames_;
    minimum_limiter_gain_ = limiter_gain_;
    limiter_active_frames_ = 0;
    return result;
}

} // namespace audio
