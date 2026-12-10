#pragma once

#include "hal/panel_inputs.h"
#include <atomic>
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
#include "driver/i2c_master.h"
#endif

namespace hal {

struct RotaryEncoderSample {
    int16_t delta = 0;
    bool pressed = false;
    int64_t edge_us = 0;
    bool more_edges = false;
};

class RotaryEncoder {
public:
    esp_err_t begin();
    RotaryEncoderSample poll(size_t index = 0);
#if FUSIONBEAT_HAS_EXTRA_CONTROLS
    struct Click { PanelButton button; int64_t time_us; };
    bool nextClick(Click& click) { return clicks_ && xQueueReceive(clicks_, &click, 0) == pdTRUE; }
#endif

private:
    struct Debounce {
        bool raw = false, stable = false;
        int64_t changed = 0;
        void update(bool pressed);
    };
    struct Channel {
        EncoderPins pins;
        portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
        uint8_t previous = 0;
        int edges = 0;
        int16_t pending = 0;
        bool ready = false;
        Debounce button;
        void IRAM_ATTR record(uint8_t ab);
    };
    static void IRAM_ATTR directIsr(void* argument);
    esp_err_t beginDirect(Channel& channel);
    bool pressed(ContactPin pin) const;
    std::array<Channel, 2> channels_{};
    std::array<Debounce, panelButtons.size()> buttons_{};
    std::array<bool, panelButtons.size()> button_ready_{};
    void sampleButtons();
    struct ButtonEdge { bool pressed; int64_t time_us; };
    QueueHandle_t primary_events_ = nullptr;
    bool primary_reported_pressed_ = false;
#if FUSIONBEAT_HAS_EXTRA_CONTROLS
    QueueHandle_t clicks_ = nullptr;
#endif
#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
    esp_err_t beginExpander();
    esp_err_t configureExpander();
    esp_err_t readPair(uint8_t reg, uint16_t& value);
    esp_err_t updatePair(uint8_t reg, uint16_t mask, uint16_t bits);
    void runExpander();
    void recordPorts(uint16_t levels, bool initialize = false);
    static void IRAM_ATTR expanderIsr(void* argument);
    TaskHandle_t worker_ = nullptr;
    i2c_master_dev_handle_t device_ = nullptr;
    uint16_t input_mask_ = 0;
    std::atomic<uint16_t> levels_{UINT16_MAX};
#endif
};
} // namespace hal