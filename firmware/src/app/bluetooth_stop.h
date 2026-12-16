#pragma once
#include "app/ui_contract.h"

namespace app {

// A speaker may send PAUSE just before it disconnects. Give the disconnect
// time to arrive without blocking the controller or stopping DAC audio.
class BluetoothStop {
    using Output = ui_contract::AudioOutput;
    using Source = ui_contract::MediaSource;
    Output output_ = Output::Count;
    Source source_ = Source::Count;
    uint32_t generation_ = 0;
    bool connected_ = false;
    int64_t due_ = 0;

public:
    constexpr void update(int64_t now, Output output, Source source, uint32_t generation,
                          bool playing, bool connected, bool switching) {
        const bool changed = output != output_ || source != source_ || generation != generation_;
        if (changed || !playing || switching) due_ = 0;
        if (output == Output::BluetoothOnly) {
            if (connected) due_ = 0;
            else if (!changed && connected_ && playing && !switching) due_ = now + 750000;
        } else if (!connected || output != Output::DacAndBluetooth) {
            due_ = 0;
        }
        connected_ = connected;
        output_ = output;
        source_ = source;
        generation_ = generation;
    }

    constexpr void pause(int64_t now) {
        if (connected_ && output_ == Output::DacAndBluetooth && !due_) due_ = now + 750000;
    }
    constexpr void cancel() { due_ = 0; }
    constexpr bool take(int64_t now) {
        if (!due_ || now < due_) return false;
        due_ = 0;
        return true;
    }
};
} // namespace app
