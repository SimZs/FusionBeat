#include "hal/rotary_encoder.h"

#if defined(FUSIONBEAT_GPIO_EXPANDER_MCP23017)
#include "hal/shared_i2c.h"
#include "esp_check.h"
#include "esp_log.h"

namespace {
constexpr char kTag[] = "mcp23017";
constexpr uint8_t kIodir = 0x00, kIpol = 0x02, kGpinten = 0x04;
constexpr uint8_t kIntcon = 0x08, kIocon = 0x0a, kGppu = 0x0c;
constexpr uint8_t kIntf = 0x0e, kIntcap = 0x10, kGpio = 0x12;
constexpr auto kInt = static_cast<gpio_num_t>(board::kExpanderIntGpio);
}

namespace hal {
esp_err_t RotaryEncoder::readPair(uint8_t reg, uint16_t& value) {
    uint8_t bytes[2];
    const auto err = i2c_master_transmit_receive(device_, &reg, 1, bytes, 2, 20);
    if (err == ESP_OK) value = bytes[0] | (uint16_t(bytes[1]) << 8);
    return err;
}

esp_err_t RotaryEncoder::updatePair(uint8_t reg, uint16_t mask, uint16_t bits) {
    uint16_t old;
    ESP_RETURN_ON_ERROR(readPair(reg, old), kTag, "read register %u", reg);
    const uint16_t value = (old & ~mask) | (bits & mask);
    const uint8_t bytes[] = {reg, uint8_t(value), uint8_t(value >> 8)};
    return i2c_master_transmit(device_, bytes, sizeof(bytes), 20);
}

esp_err_t RotaryEncoder::configureExpander() {
    // BANK=0, sequential register access, mirrored open-drain INTA/INTB.
    const uint8_t config[] = {kIocon, 0x44};
    ESP_RETURN_ON_ERROR(i2c_master_transmit(device_, config, sizeof(config), 20), kTag, "IOCON");
    ESP_RETURN_ON_ERROR(updatePair(kGpinten, input_mask_, 0), kTag, "mask contacts");
    ESP_RETURN_ON_ERROR(updatePair(kIodir, input_mask_, input_mask_), kTag, "set inputs");
    ESP_RETURN_ON_ERROR(updatePair(kGppu, input_mask_, input_mask_), kTag, "enable pull-ups");
    ESP_RETURN_ON_ERROR(updatePair(kIpol, input_mask_, 0), kTag, "normal input polarity");
    ESP_RETURN_ON_ERROR(updatePair(kIntcon, input_mask_, 0), kTag, "interrupt on change");
    uint16_t value;
    ESP_RETURN_ON_ERROR(readPair(kGpio, value), kTag, "initial levels");
    recordPorts(value, true);
    return updatePair(kGpinten, input_mask_, input_mask_);
}

esp_err_t RotaryEncoder::beginExpander() {
    auto bus = sharedI2c();
    ESP_RETURN_ON_FALSE(bus, ESP_ERR_INVALID_STATE, kTag, "shared I2C unavailable");
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, board::kExpanderAddress, 50), kTag, "probe MCP23017");
    gpio_config_t irq{};
    irq.pin_bit_mask = 1ULL << kInt;
    irq.mode = GPIO_MODE_INPUT;
    irq.pull_up_en = GPIO_PULLUP_ENABLE;
    irq.intr_type = GPIO_INTR_NEGEDGE;
    ESP_RETURN_ON_ERROR(gpio_config(&irq), kTag, "INTA input");
    esp_err_t err = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = board::kExpanderAddress;
    config.scl_speed_hz = 400000;
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &device_), kTag, "attach expander");
    err = configureExpander();
    if (err == ESP_OK && xTaskCreate([](void* arg) {
        static_cast<RotaryEncoder*>(arg)->runExpander();
    }, "mcp_inputs", 3072, this, 5, &worker_) != pdPASS) err = ESP_ERR_NO_MEM;
    if (err == ESP_OK) err = gpio_isr_handler_add(kInt, expanderIsr, this);
    if (err != ESP_OK) {
        if (worker_) vTaskDelete(worker_);
        updatePair(kGpinten, input_mask_, 0);
        i2c_master_bus_rm_device(device_);
        device_ = nullptr;
        return err;
    }
    xTaskNotifyGive(worker_);
    ESP_LOGI(kTag, "ready, contact mask 0x%04x", input_mask_);
    return ESP_OK;
}

void RotaryEncoder::expanderIsr(void* argument) {
    auto* self = static_cast<RotaryEncoder*>(argument);
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR(self->worker_, &wake);
    if (wake) portYIELD_FROM_ISR();
}

void RotaryEncoder::recordPorts(uint16_t levels, bool initialize) {
    levels_.store(levels, std::memory_order_relaxed);
    for (auto& channel : channels_) {
        const auto& pins = channel.pins;
        if (!pins.a.expanded) continue;
        const uint8_t ab = ((levels >> pins.a.number) & 1U) | (((levels >> pins.b.number) & 1U) << 1);
        portENTER_CRITICAL(&channel.lock);
        if (initialize) {
            channel.previous = ab;
            channel.button.raw = channel.button.stable = !(levels & (1U << pins.button.number));
        } else {
            channel.record(ab);
        }
        portEXIT_CRITICAL(&channel.lock);
    }
}

void RotaryEncoder::runExpander() {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        unsigned passes = 0;
        for (;;) {
            esp_err_t err = ESP_OK;
            uint16_t flags = 0, capture = 0, live = 0;
            if (!gpio_get_level(kInt)) {
                err = readPair(kIntf, flags);
                if (err == ESP_OK && flags) {
                    err = readPair(kIntcap, capture);
                    // An idle bank's capture can be from an earlier interrupt.
                    const uint16_t banks = ((flags & 0xff) ? 0xff : 0) | ((flags >> 8) ? 0xff00 : 0);
                    if (err == ESP_OK) recordPorts((levels_.load() & ~banks) | (capture & banks));
                }
            }
            if (err == ESP_OK) err = readPair(kGpio, live);
            if (err != ESP_OK) {
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            recordPorts(live);
            if (gpio_get_level(kInt)) break;
            if (++passes % 8 == 0) vTaskDelay(1);
        }
    }
}
} // namespace hal
#endif
