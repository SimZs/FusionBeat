#include "audio/decoder_registry.h"

#include <atomic>
#include <cstdint>

#include "esp_audio_dec_default.h"
#include "esp_audio_simple_dec_default.h"
#include "esp_audio_types.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace {
constexpr char kTag[] = "fusionbeat_decoder";
// 0 = not attempted, 1 = registration in progress, 2 = ready, 3 = failed.
std::atomic<uint8_t> registry_state{0};
}

namespace audio {

bool ensureDecodersRegistered() {
    uint8_t state = registry_state.load(std::memory_order_acquire);
    if (state == 2) return true;
    if (state == 3) return false;

    uint8_t expected = 0;
    if (registry_state.compare_exchange_strong(
            expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
        const esp_audio_err_t codec_result = esp_audio_dec_register_default();
        const esp_audio_err_t container_result =
            esp_audio_simple_dec_register_default();
        const bool ready = codec_result == ESP_AUDIO_ERR_OK &&
                           container_result == ESP_AUDIO_ERR_OK;
        registry_state.store(ready ? 2 : 3, std::memory_order_release);
        if (ready) {
            ESP_LOGI(kTag, "shared audio decoder registry ready");
        } else {
            ESP_LOGE(kTag, "decoder registration failed: codec=%d container=%d",
                     static_cast<int>(codec_result),
                     static_cast<int>(container_result));
        }
        return ready;
    }

    while ((state = registry_state.load(std::memory_order_acquire)) == 1) {
        vTaskDelay(1);
    }
    return state == 2;
}

} // namespace audio
