#include "hal/ir_receiver.h"

#include <algorithm>

#include "esp_log.h"

namespace {
constexpr char kTag[] = "fusionbeat_ir_rx";

#if FUSIONBEAT_HAS_IR
bool nearDuration(uint32_t actual, uint32_t expected) {
    const uint32_t tolerance = expected / 3;
    return actual >= expected - tolerance && actual <= expected + tolerance;
}

uint64_t normalizedHash(const rmt_symbol_word_t* symbols, size_t count) {
    uint32_t shortest = UINT32_MAX;
    size_t pulse_count = 0;
    for (size_t i = 0; i < count; ++i) {
        const uint16_t durations[] = {symbols[i].duration0, symbols[i].duration1};
        for (uint16_t duration : durations) {
            if (!duration) continue;
            ++pulse_count;
            if (duration >= 150) shortest = std::min(shortest, static_cast<uint32_t>(duration));
        }
    }
    if (!pulse_count || shortest == UINT32_MAX) return 0;

    // FNV-1a over polarity plus pulse lengths expressed in units of the
    // shortest carrier burst.  Ratio quantisation removes normal RMT jitter.
    uint64_t hash = 1469598103934665603ULL;
    const auto add = [&hash](uint8_t value) {
        hash ^= value;
        hash *= 1099511628211ULL;
    };
    add(static_cast<uint8_t>(std::min<size_t>(pulse_count, 255)));
    for (size_t i = 0; i < count; ++i) {
        const uint16_t durations[] = {symbols[i].duration0, symbols[i].duration1};
        const uint8_t levels[] = {static_cast<uint8_t>(symbols[i].level0),
                                  static_cast<uint8_t>(symbols[i].level1)};
        for (size_t half = 0; half < 2; ++half) {
            if (!durations[half]) continue;
            const uint32_t units = std::clamp<uint32_t>(
                (durations[half] + shortest / 2) / shortest, 1, 63);
            add(static_cast<uint8_t>((levels[half] ? 0x80 : 0) | units));
        }
    }
    return hash;
}
#endif
} // namespace

namespace hal {

const char* irProtocolName(IrProtocol protocol) {
    switch (protocol) {
    case IrProtocol::Nec: return "NEC";
    case IrProtocol::NecExtended: return "NEC_EXT";
    case IrProtocol::RawHash: return "RAW";
    case IrProtocol::None: return "NONE";
    }
    return "NONE";
}

IrReceiver::~IrReceiver() {
#if FUSIONBEAT_HAS_IR
    if (channel_) {
        rmt_disable(channel_);
        rmt_del_channel(channel_);
    }
#endif
}

esp_err_t IrReceiver::begin() {
#if !FUSIONBEAT_HAS_IR
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (channel_) return ESP_OK;
    waiting_task_ = xTaskGetCurrentTaskHandle();
    rmt_rx_channel_config_t config{};
    config.gpio_num = static_cast<gpio_num_t>(board::kIrGpio);
    config.clk_src = RMT_CLK_SRC_DEFAULT;
    config.resolution_hz = board::kIrResolutionHz;
    config.mem_block_symbols = 64;
    config.intr_priority = 0;
    config.flags.invert_in = false;
    config.flags.with_dma = false;
    config.flags.io_loop_back = false;
    config.flags.allow_pd = false;
    esp_err_t err = rmt_new_rx_channel(&config, &channel_);
    if (err != ESP_OK) return err;

    rmt_rx_event_callbacks_t callbacks{};
    callbacks.on_recv_done = received;
    err = rmt_rx_register_event_callbacks(channel_, &callbacks, this);
    if (err == ESP_OK) err = rmt_enable(channel_);
    // ESP32-S3's RMT RX hardware filter is only a few microseconds wide at
    // this clock.  Longer noise rejection belongs in the software decoder.
    receive_config_.signal_range_min_ns = 1000;
    receive_config_.signal_range_max_ns = 15000000; // 15 ms silence terminates a frame
    receive_config_.flags.en_partial_rx = false;
    if (err == ESP_OK) err = arm();
    if (err != ESP_OK) {
        if (channel_) {
            rmt_disable(channel_);
            rmt_del_channel(channel_);
            channel_ = nullptr;
        }
        return err;
    }
    ESP_LOGI(kTag, "RMT IR receiver ready: GPIO%d, %lu Hz, active-%s",
             board::kIrGpio, static_cast<unsigned long>(board::kIrResolutionHz),
             board::kIrActiveLow ? "low" : "high");
    return ESP_OK;
#endif
}

bool IrReceiver::wait(IrFrame& frame, TickType_t timeout) {
#if !FUSIONBEAT_HAS_IR
    (void)frame;
    (void)timeout;
    return false;
#else
    if (!channel_ || ulTaskNotifyTake(pdTRUE, timeout) == 0) return false;
    const size_t count = std::min(static_cast<size_t>(received_symbols_), kMaximumSymbols);
    const bool decoded = decode(symbols_, count, frame);
    const esp_err_t err = arm();
    if (err != ESP_OK) ESP_LOGE(kTag, "IR receive re-arm failed: %s", esp_err_to_name(err));
    return decoded;
#endif
}

#if FUSIONBEAT_HAS_IR
esp_err_t IrReceiver::arm() {
    received_symbols_ = 0;
    return rmt_receive(channel_, symbols_, sizeof(symbols_), &receive_config_);
}

bool IrReceiver::received(rmt_channel_handle_t, const rmt_rx_done_event_data_t* event,
                          void* context) {
    auto* self = static_cast<IrReceiver*>(context);
    self->received_symbols_ = event ? event->num_symbols : 0;
    BaseType_t higher_priority_task_woken = pdFALSE;
    if (self->waiting_task_) {
        vTaskNotifyGiveFromISR(self->waiting_task_, &higher_priority_task_woken);
    }
    return higher_priority_task_woken == pdTRUE;
}

bool IrReceiver::decode(const rmt_symbol_word_t* symbols, size_t count, IrFrame& frame) {
    frame = {};
    frame.symbol_count = static_cast<uint16_t>(std::min<size_t>(count, UINT16_MAX));
    if (!symbols || count < 2) return false;

    // NEC repeat: 9 ms mark, 2.25 ms space and a final 560 us mark.
    if (count <= 4 && nearDuration(symbols[0].duration0, 9000) &&
        nearDuration(symbols[0].duration1, 2250) &&
        nearDuration(symbols[1].duration0, 560)) {
        frame.protocol = IrProtocol::Nec;
        frame.repeat = true;
        return true;
    }

    // NEC and extended NEC: header plus 32 least-significant-bit-first symbols.
    const bool samsung = nearDuration(symbols[0].duration0, 4500);
    if (count >= 33 && (samsung || nearDuration(symbols[0].duration0, 9000)) &&
        nearDuration(symbols[0].duration1, 4500)) {
        uint32_t raw = 0;
        bool valid = true;
        for (size_t bit = 0; bit < 32; ++bit) {
            const auto& symbol = symbols[bit + 1];
            if (!nearDuration(symbol.duration0, 560)) {
                valid = false;
                break;
            }
            if (nearDuration(symbol.duration1, 1690)) raw |= (1UL << bit);
            else if (!nearDuration(symbol.duration1, 560)) {
                valid = false;
                break;
            }
        }
        const uint8_t address = raw & 0xff;
        const uint8_t inverse_address = (raw >> 8) & 0xff;
        const uint8_t command = (raw >> 16) & 0xff;
        const uint8_t inverse_command = (raw >> 24) & 0xff;
        if (valid && static_cast<uint8_t>(command ^ inverse_command) == 0xff) {
            if (samsung) frame.legacy_hash = normalizedHash(symbols, count);
            frame.protocol = !samsung && static_cast<uint8_t>(address ^ inverse_address) == 0xff
                ? IrProtocol::Nec : IrProtocol::NecExtended;
            frame.code = raw;
            return true;
        }
    }

    frame.protocol = IrProtocol::RawHash;
    frame.code = normalizedHash(symbols, count);
    return frame.code != 0;
}
#endif

} // namespace hal
