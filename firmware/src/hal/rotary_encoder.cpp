#include "hal/rotary_encoder.h"

#include "esp_check.h"
#include "hal/gpio_ll.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <algorithm>
#include <climits>
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017) && defined(FUSIONBEAT_HARDWARE_NV3041A)
#include "hal/usb_serial_jtag_ll.h"
#include <cstdio>
#endif

namespace {
constexpr char kTag[] = "panel_inputs";
DRAM_ATTR const int8_t transitions[16] = {
    0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0
};
uint8_t IRAM_ATTR readAb(const hal::EncoderPins& pins) {
    return gpio_ll_get_level(GPIO_LL_GET_HW(0), pins.a.number) |
          (gpio_ll_get_level(GPIO_LL_GET_HW(0), pins.b.number) << 1);
}
esp_err_t pullUp(uint64_t pins) {
    gpio_config_t config{};
    config.pin_bit_mask = pins;
    config.mode = GPIO_MODE_INPUT;
    config.pull_up_en = GPIO_PULLUP_ENABLE;
    return gpio_config(&config);
}
} // namespace

namespace hal {
void RotaryEncoder::Debounce::update(bool pressed) {
    const int64_t now = esp_timer_get_time();
    if (pressed != raw) {
        changed = now;
        raw = pressed;
    } else if (now - changed >= 25000) {
        stable = raw;
    }
}

void RotaryEncoder::Channel::record(uint8_t ab) {
    const int transition = transitions[(previous << 2) | ab];
    previous = ab;
    edges += transition;
    if (edges >= pins.steps || edges <= -pins.steps) {
        const int step = edges > 0 ? pins.direction : -pins.direction;
        if ((step > 0 && pending < INT16_MAX) || (step < 0 && pending > INT16_MIN))
            pending += step;
        edges = 0;
    }
}

void RotaryEncoder::directIsr(void* argument) {
    auto& channel = *static_cast<Channel*>(argument);
    portENTER_CRITICAL_ISR(&channel.lock);
    channel.record(readAb(channel.pins));
    portEXIT_CRITICAL_ISR(&channel.lock);
}

esp_err_t RotaryEncoder::beginDirect(Channel& channel) {
    const auto& pins = channel.pins;
    ESP_RETURN_ON_ERROR(pullUp((1ULL << pins.a.number) | (1ULL << pins.b.number) |
                               (1ULL << pins.button.number)), kTag, "encoder GPIOs");
    channel.previous = readAb(pins);
    channel.button.raw = channel.button.stable = pressed(pins.button);
    const auto a = static_cast<gpio_num_t>(pins.a.number);
    const auto b = static_cast<gpio_num_t>(pins.b.number);
    esp_err_t err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    ESP_RETURN_ON_ERROR(gpio_set_intr_type(a, GPIO_INTR_ANYEDGE), kTag, "A interrupt");
    ESP_RETURN_ON_ERROR(gpio_set_intr_type(b, GPIO_INTR_ANYEDGE), kTag, "B interrupt");
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(a, directIsr, &channel), kTag, "A handler");
    err = gpio_isr_handler_add(b, directIsr, &channel);
    if (err != ESP_OK) gpio_isr_handler_remove(a);
    return err;
}

esp_err_t RotaryEncoder::begin() {
    esp_err_t result = ESP_OK;
    for (size_t i = 0; i < channels_.size(); ++i) {
        auto& channel = channels_[i];
        channel.pins = encoderPins[i];
        if (!channel.pins.a.used()) continue;
        if (channel.pins.a.expanded) {
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
            for (auto pin : {channel.pins.a, channel.pins.b, channel.pins.button})
                input_mask_ |= 1U << pin.number;
#endif
        } else {
            const esp_err_t err = beginDirect(channel);
            channel.ready = err == ESP_OK;
            if (err != ESP_OK) result = err;
        }
    }
    for (size_t i = 0; i < panelButtons.size(); ++i) {
        const auto pin = panelButtons[i];
        if (!pin.used()) continue;
        if (pin.expanded) {
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
            input_mask_ |= 1U << pin.number;
#endif
        } else {
            const esp_err_t err = pullUp(1ULL << pin.number);
            button_ready_[i] = err == ESP_OK;
            if (err != ESP_OK) result = err;
        }
    }
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
    if (input_mask_) {
        const esp_err_t err = beginExpander();
#if defined(FUSIONBEAT_HARDWARE_NV3041A)
        if (usb_serial_jtag_ll_txfifo_writable()) {
            char line[64];
            const int len = std::snprintf(line, sizeof(line), "MCP23017 0x%02x INTA=GPIO%d init=%s\r\n",
                    board::kExpanderAddress, board::kExpanderIntGpio, esp_err_to_name(err));
            if (len > 0 && len < int(sizeof(line))) {
                usb_serial_jtag_ll_write_txfifo(reinterpret_cast<const uint8_t*>(line), len);
                usb_serial_jtag_ll_txfifo_flush();
            }
        }
#endif
        if (err != ESP_OK) result = err;
        for (auto& channel : channels_)
            if (channel.pins.a.expanded) channel.ready = err == ESP_OK;
        for (size_t i = 0; i < panelButtons.size(); ++i)
            if (panelButtons[i].expanded) button_ready_[i] = err == ESP_OK;
    }
#endif
    for (size_t i = 0; i < panelButtons.size(); ++i)
        if (button_ready_[i]) buttons_[i].raw = buttons_[i].stable = pressed(panelButtons[i]);

    if (channels_[0].ready && channels_[0].pins.button.used()) {
        primary_events_ = xQueueCreate(16, sizeof(ButtonEdge));
        if (!primary_events_) return ESP_ERR_NO_MEM;
    }
    primary_reported_pressed_ = channels_[0].button.stable;

#if FUSIONBEAT_HAS_EXTRA_CONTROLS
    clicks_ = xQueueCreate(24, sizeof(Click));
    if (!clicks_) {
        if (primary_events_) { vQueueDelete(primary_events_); primary_events_ = nullptr; }
        return ESP_ERR_NO_MEM;
    }
#else
    if (!primary_events_) return result;
#endif
    if (xTaskCreate([](void* arg) { static_cast<RotaryEncoder*>(arg)->sampleButtons(); },
                    "panel_buttons", 2048, this, 5, nullptr) != pdPASS) {
        if (primary_events_) { vQueueDelete(primary_events_); primary_events_ = nullptr; }
#if FUSIONBEAT_HAS_EXTRA_CONTROLS
        vQueueDelete(clicks_);
        clicks_ = nullptr;
#endif
        return ESP_ERR_NO_MEM;
    }
    return result;
}

bool RotaryEncoder::pressed(ContactPin pin) const {
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
    if (pin.expanded) return !(levels_.load(std::memory_order_relaxed) & (1U << pin.number));
#endif
    return !gpio_get_level(static_cast<gpio_num_t>(pin.number));
}

RotaryEncoderSample RotaryEncoder::poll(size_t index) {
    auto& channel = channels_[index];
    if (!channel.ready) return {};
    ButtonEdge state{};
    if (index == 0 && primary_events_) {
        if (xQueueReceive(primary_events_, &state, 0) == pdTRUE) {
            primary_reported_pressed_ = state.pressed;
        }
    }
    portENTER_CRITICAL(&channel.lock);
    const int16_t delta = channel.pending;
    channel.pending = 0;
    portEXIT_CRITICAL(&channel.lock);
    return {delta, index == 0 && primary_reported_pressed_, state.time_us,
            index == 0 && primary_events_ && uxQueueMessagesWaiting(primary_events_) != 0};
}

void RotaryEncoder::sampleButtons() {
    bool queued_pressed = channels_[0].button.stable;
    TickType_t tick = xTaskGetTickCount();
#if FUSIONBEAT_HAS_EXTRA_CONTROLS
    auto sample = [this](Debounce& state, ContactPin pin, PanelButton button) {
        const bool before = state.stable;
        state.update(pressed(pin));
        if (before && !state.stable) {
            const Click click{button, esp_timer_get_time()};
            if (xQueueSend(clicks_, &click, 0) != pdTRUE)
                ESP_LOGW(kTag, "panel click queue full");
        }
    };
#endif
    for (;;) {
        auto& primary = channels_[0];
        if (primary.ready && primary.pins.button.used() && primary_events_) {
            primary.button.update(pressed(primary.pins.button));
            if (primary.button.stable != queued_pressed) {
                const ButtonEdge state{primary.button.stable, esp_timer_get_time()};
                if (xQueueSend(primary_events_, &state, 0) == pdTRUE) queued_pressed = state.pressed;
            }
        }
#if FUSIONBEAT_HAS_EXTRA_CONTROLS
        for (size_t i = 0; i < panelButtons.size(); ++i)
            if (button_ready_[i]) sample(buttons_[i], panelButtons[i], static_cast<PanelButton>(i));
        auto& secondary = channels_[1];
        if (secondary.ready) sample(secondary.button, secondary.pins.button, PanelButton::SecondEncoder);
#endif
        vTaskDelayUntil(&tick, std::max<TickType_t>(1, pdMS_TO_TICKS(5)));
    }
}
} // namespace hal