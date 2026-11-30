#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>

namespace audio {
inline constexpr int kMinBtTrimDb = -20;
inline constexpr int kMaxBtTrimDb = 6;
inline std::atomic<int> bluetoothOutputTrimDb{0};

inline bool validBtTrim(long db) {
    return db >= kMinBtTrimDb && db <= kMaxBtTrimDb;
}

inline int btTrimGainQ14(int db) {
    // round(16384 * 10^(dB / 20)), from -20 through +6 dB.
    constexpr int gains[] = {1638, 1838, 2063, 2314, 2597, 2914, 3269, 3668, 4115, 4618, 5181, 5813, 6523, 7318, 8211, 9213, 10338, 11599, 13014, 14602, 16384, 18383, 20626, 23143, 25967, 29135, 32690};
    return gains[std::clamp(db, kMinBtTrimDb, kMaxBtTrimDb) - kMinBtTrimDb];
}

inline int16_t trimBtSample(int16_t sample, int gain) {
    return static_cast<int16_t>(std::clamp(sample * gain / 16384, -32768, 32767));
}
} // namespace audio
