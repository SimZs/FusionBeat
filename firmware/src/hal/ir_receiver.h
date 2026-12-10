#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "hal/hardware_config.h"

#if FUSIONBEAT_HAS_IR
#include "driver/rmt_rx.h"
#include "freertos/task.h"
#endif

namespace hal {

enum class IrProtocol : uint8_t {
    None = 0,
    Nec,
    NecExtended,
    RawHash,
};

struct IrFrame {
    IrProtocol protocol = IrProtocol::None;
    uint64_t code = 0;
    bool repeat = false;
    uint16_t symbol_count = 0;
    uint64_t legacy_hash = 0;
};

const char* irProtocolName(IrProtocol protocol);

class IrReceiver final {
public:
    IrReceiver() = default;
    ~IrReceiver();
    IrReceiver(const IrReceiver&) = delete;
    IrReceiver& operator=(const IrReceiver&) = delete;

    esp_err_t begin();
    bool wait(IrFrame& frame, TickType_t timeout);

private:
#if FUSIONBEAT_HAS_IR
    static constexpr size_t kMaximumSymbols = 128;
    static bool received(rmt_channel_handle_t channel,
                         const rmt_rx_done_event_data_t* event, void* context);
    static bool decode(const rmt_symbol_word_t* symbols, size_t count, IrFrame& frame);
    esp_err_t arm();

    rmt_channel_handle_t channel_ = nullptr;
    TaskHandle_t waiting_task_ = nullptr;
    volatile size_t received_symbols_ = 0;
    alignas(4) rmt_symbol_word_t symbols_[kMaximumSymbols]{};
    rmt_receive_config_t receive_config_{};
#endif
};

} // namespace hal
