#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <ctime>

#include "app/model.h"
#include "audio/audio_output.h"
#include "audio/radio_stream.h"
#include "net/device_settings.h"
#include "net/saved_wifi.h"

namespace app {

// Periodically announces the local time without stopping the current source.
// Speech is downloaded and decoded by a low-priority PSRAM-backed task, then
// AudioOutput mixes the short PCM clip over gently ducked programme audio.
class ClockTtsService final {
public:
    ClockTtsService(net::DeviceSettings& settings, net::SavedWifi& wifi,
                    audio::AudioOutput& output, audio::RadioStream& radio)
        : settings_(settings), wifi_(wifi), output_(output), radio_(radio) {}

    bool begin();
    void setSuspended(bool suspended) {
        suspended_.store(suspended, std::memory_order_release);
        if (suspended) output_.cancelSpeech();
    }
    void requestTest() {
        test_requested_.store(true, std::memory_order_release);
    }

private:
    static void taskEntry(void* context);
    void run();
    bool announce(const ClockTtsSettings& settings, const std::tm& local);
    bool waitForNetworkReserve() const;
    bool fetchSpeech(const char* language, const char* text,
                     uint8_t*& data, size_t& size) const;
    bool decodeAndQueue(const uint8_t* data, size_t size) const;
    void publishState(bool active) const;

    net::DeviceSettings& settings_;
    net::SavedWifi& wifi_;
    audio::AudioOutput& output_;
    audio::RadioStream& radio_;
    std::atomic<bool> test_requested_{false};
    std::atomic<bool> suspended_{false};
    uint64_t last_announced_minute_ = UINT64_MAX;
};

} // namespace app
