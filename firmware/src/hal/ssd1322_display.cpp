#include "hal/ssd1322_display.h"
#include "hal/hardware_config.h"

#if defined(FUSIONBEAT_DISPLAY_SSD1322)

#include "hal/shared_spi_lock.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <cstring>

namespace {
constexpr char kTag[] = "ssd1322";
constexpr int kOledWidth = 256;
constexpr int kOledHeight = 64;
static_assert(board::kWidth == kOledWidth && board::kHeight == kOledHeight,
              "SSD1322 requires a 256x64 skin");
constexpr size_t kStripeBytes = 2048;
constexpr size_t kFrameBytes = (kOledWidth * kOledHeight) / 2; // 8192 bytes

inline uint8_t rgb565ToGray4(uint16_t px, bool invert) {
    const uint16_t c = static_cast<uint16_t>((px >> 8) | (px << 8));
    const uint8_t r = static_cast<uint8_t>(((c >> 11) & 0x1F) * 255 / 31);
    const uint8_t g = static_cast<uint8_t>(((c >> 5) & 0x3F) * 255 / 63);
    const uint8_t b = static_cast<uint8_t>((c & 0x1F) * 255 / 31);
    uint8_t luma = static_cast<uint8_t>((r * 77U + g * 150U + b * 29U) >> 12);
    if (luma > 15) luma = 15;
    return invert ? static_cast<uint8_t>(15 - luma) : luma;
}
} // namespace

namespace hal {

esp_err_t Ssd1322Display::begin() {
    gpio_config_t io_conf{};
    io_conf.pin_bit_mask = (1ULL << board::kLcdDc) | (1ULL << board::kLcdCs);
    if constexpr (board::kLcdReset >= 0) {
        io_conf.pin_bit_mask |= (1ULL << board::kLcdReset);
    }
    io_conf.mode = GPIO_MODE_OUTPUT;
    ESP_RETURN_ON_ERROR(gpio_config(&io_conf), kTag, "GPIO config");
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdDc), 1);
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);

    const spi_bus_config_t bus = {
        .mosi_io_num = board::kLcdMosi,
        .miso_io_num = -1,
        .sclk_io_num = board::kLcdSck,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = kStripeBytes,
    };
    esp_err_t err = spi_bus_initialize(static_cast<spi_host_device_t>(board::kSpiHost), &bus, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "SPI bus init failed: %s", esp_err_to_name(err));
        return err;
    }

    // Mode 3 with software CS across command and data transfers.
    const spi_device_interface_config_t dev_cfg = {
        .command_bits = 0,
        .address_bits = 0,
        .dummy_bits = 0,
        .mode = 3,
        .clock_source = SPI_CLK_SRC_DEFAULT,
        .duty_cycle_pos = 128,
        .cs_ena_pretrans = 0,
        .cs_ena_posttrans = 0,
        .clock_speed_hz = board::kLcdClockHz,
        .input_delay_ns = 0,
        .spics_io_num = -1,
        .flags = 0,
        .queue_size = 1,
        .pre_cb = nullptr,
        .post_cb = nullptr,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(static_cast<spi_host_device_t>(board::kSpiHost), &dev_cfg, &spi_),
                        kTag, "SPI add device");

    gray4_fb_ = static_cast<uint8_t*>(heap_caps_calloc(1, kFrameBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    tx_buf_ = static_cast<uint8_t*>(heap_caps_calloc(1, kStripeBytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    if (!gray4_fb_ || !tx_buf_) {
        heap_caps_free(gray4_fb_);
        heap_caps_free(tx_buf_);
        gray4_fb_ = tx_buf_ = nullptr;
        spi_bus_remove_device(spi_);
        spi_ = nullptr;
        spi_bus_free(static_cast<spi_host_device_t>(board::kSpiHost));
        return ESP_ERR_NO_MEM;
    }

    if constexpr (board::kLcdReset >= 0) {
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdReset), 1);
        vTaskDelay(pdMS_TO_TICKS(5));
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdReset), 0);
        vTaskDelay(pdMS_TO_TICKS(15));
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdReset), 1);
        vTaskDelay(pdMS_TO_TICKS(15));
    }

    // Exact Jamis_SSD1322::begin() sequence
    const uint8_t unlock = 0x12;
    ESP_RETURN_ON_ERROR(sendCommand(0xFD, &unlock, 1), kTag, "unlock");
    ESP_RETURN_ON_ERROR(sendCommand(0xA4), kTag, "display mode off");
    const uint8_t clk = 0x91;
    ESP_RETURN_ON_ERROR(sendCommand(0xB3, &clk, 1), kTag, "clock div");
    const uint8_t mux = 0x3F;
    ESP_RETURN_ON_ERROR(sendCommand(0xCA, &mux, 1), kTag, "mux ratio");
    const uint8_t offset = 0x00;
    ESP_RETURN_ON_ERROR(sendCommand(0xA2, &offset, 1), kTag, "display offset");
    const uint8_t start_line = 0x00;
    ESP_RETURN_ON_ERROR(sendCommand(0xA1, &start_line, 1), kTag, "start line");
    const uint8_t remap[2] = {0x14, 0x11};
    ESP_RETURN_ON_ERROR(sendCommand(0xA0, remap, 2), kTag, "remap");
    const uint8_t gpio_cfg = 0x00;
    ESP_RETURN_ON_ERROR(sendCommand(0xB5, &gpio_cfg, 1), kTag, "gpio");
    const uint8_t func_sel = 0x01;
    ESP_RETURN_ON_ERROR(sendCommand(0xAB, &func_sel, 1), kTag, "func sel");
    const uint8_t enh_a[2] = {0xA0, 0xB5};
    ESP_RETURN_ON_ERROR(sendCommand(0xB4, enh_a, 2), kTag, "display enh A");
    const uint8_t contrast = 0x7F;
    ESP_RETURN_ON_ERROR(sendCommand(0xC1, &contrast, 1), kTag, "contrast");
    const uint8_t master_curr = 0x0F;
    ESP_RETURN_ON_ERROR(sendCommand(0xC7, &master_curr, 1), kTag, "master current");
    ESP_RETURN_ON_ERROR(sendCommand(0xB9), kTag, "linear gray scale");
    const uint8_t phase = 0xE2;
    ESP_RETURN_ON_ERROR(sendCommand(0xB1, &phase, 1), kTag, "phase length");
    const uint8_t enh_b[2] = {0xA2, 0x20};
    ESP_RETURN_ON_ERROR(sendCommand(0xD1, enh_b, 2), kTag, "display enh B");
    const uint8_t precharge = 0x1F;
    ESP_RETURN_ON_ERROR(sendCommand(0xBB, &precharge, 1), kTag, "precharge");
    const uint8_t precharge2 = 0x08;
    ESP_RETURN_ON_ERROR(sendCommand(0xB6, &precharge2, 1), kTag, "second precharge");
    const uint8_t vcomh = 0x07;
    ESP_RETURN_ON_ERROR(sendCommand(0xBE, &vcomh, 1), kTag, "vcomh");
    ESP_RETURN_ON_ERROR(sendCommand(0xA6), kTag, "normal display");
    ESP_RETURN_ON_ERROR(sendCommand(0xA9), kTag, "exit partial");
    ESP_RETURN_ON_ERROR(sendCommand(0xAF), kTag, "display on");

    ESP_RETURN_ON_ERROR(pushFrame(), kTag, "clear ram");
    power_on_ = true;
    ESP_RETURN_ON_ERROR(applyContrast(brightness_percent_), kTag, "brightness");
    ESP_LOGI(kTag, "SSD1322 256x64 host=%d Hz=%d PSRAM=%u DMA=%u largest DMA=%u",
             board::kSpiHost, board::kLcdClockHz, unsigned(kFrameBytes), unsigned(kStripeBytes),
             unsigned(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA)));
    return ESP_OK;
}

esp_err_t Ssd1322Display::sendCommand(uint8_t cmd, const uint8_t* data, size_t len) {
    if (!spi_) return ESP_ERR_INVALID_STATE;
    SharedSpiLock lock;
    if (!lock.locked()) return ESP_ERR_TIMEOUT;
    ESP_RETURN_ON_ERROR(spi_device_acquire_bus(spi_, portMAX_DELAY), kTag, "acquire bus");

    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 0);
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdDc), 0);
    spi_transaction_t t{};
    t.length = 8;
    t.flags = SPI_TRANS_USE_TXDATA;
    t.tx_data[0] = cmd;
    esp_err_t res = spi_device_polling_transmit(spi_, &t);

    if (res == ESP_OK && data && len > 0) {
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdDc), 1);
        spi_transaction_t td{};
        td.length = len * 8;
        if (len <= sizeof(td.tx_data)) {
            td.flags = SPI_TRANS_USE_TXDATA;
            std::memcpy(td.tx_data, data, len);
        } else {
            td.tx_buffer = data;
        }
        res = spi_device_polling_transmit(spi_, &td);
    }
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);
    spi_device_release_bus(spi_);
    return res;
}

esp_err_t Ssd1322Display::pushFrame() {
    if (!spi_ || !gray4_fb_ || !tx_buf_) return ESP_ERR_INVALID_STATE;
    SharedSpiLock lock;
    if (!lock.locked()) return ESP_ERR_TIMEOUT;
    ESP_RETURN_ON_ERROR(spi_device_acquire_bus(spi_, portMAX_DELAY), kTag, "acquire bus");



    // Exact Jamis_SSD1322::display() single-CS transaction
    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 0);

    auto txCmd = [&](uint8_t c) -> esp_err_t {
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdDc), 0);
        spi_transaction_t t{};
        t.length = 8;
        t.flags = SPI_TRANS_USE_TXDATA;
        t.tx_data[0] = c;
        return spi_device_polling_transmit(spi_, &t);
    };
    auto txDat = [&](const void* d, size_t bytes) -> esp_err_t {
        gpio_set_level(static_cast<gpio_num_t>(board::kLcdDc), 1);
        const auto* ptr = static_cast<const uint8_t*>(d);
        size_t rem = bytes;
        esp_err_t r = ESP_OK;
        while (rem > 0 && r == ESP_OK) {
            const size_t chunk = rem > kStripeBytes ? kStripeBytes : rem;
            spi_transaction_t t{};
            t.length = chunk * 8;
            if (chunk <= sizeof(t.tx_data)) {
                t.flags = SPI_TRANS_USE_TXDATA;
                std::memcpy(t.tx_data, ptr, chunk);
            } else {
                std::memcpy(tx_buf_, ptr, chunk);
                t.tx_buffer = tx_buf_;
            }
            r = spi_device_polling_transmit(spi_, &t);
            ptr += chunk;
            rem -= chunk;
        }
        return r;
    };

    const uint8_t col_addr[2] = {0x1C, 0x5B};
    const uint8_t row_addr[2] = {0x00, 0x3F};
    esp_err_t res = txCmd(0x15);
    if (res == ESP_OK) res = txDat(col_addr, 2);
    if (res == ESP_OK) res = txCmd(0x75);
    if (res == ESP_OK) res = txDat(row_addr, 2);
    if (res == ESP_OK) res = txCmd(0x5C);
    if (res == ESP_OK) res = txDat(gray4_fb_, kFrameBytes);

    gpio_set_level(static_cast<gpio_num_t>(board::kLcdCs), 1);
    spi_device_release_bus(spi_);
    return res;
}

esp_err_t Ssd1322Display::flush(int x1, int y1, int x2_exclusive, int y2_exclusive, const void* rgb565) {
    return queueFlush(x1, y1, x2_exclusive, y2_exclusive, rgb565, true);
}

esp_err_t Ssd1322Display::queueFlush(int x1, int y1, int x2_exclusive, int y2_exclusive,
                                     const void* rgb565, bool last_part) {
    if (!spi_ || !gray4_fb_ || !tx_buf_ || !rgb565) return ESP_ERR_INVALID_STATE;
    if (x1 < 0 || y1 < 0 || x2_exclusive > kOledWidth || y2_exclusive > kOledHeight ||
        x1 >= x2_exclusive || y1 >= y2_exclusive) {
        return ESP_ERR_INVALID_ARG;
    }

    const auto* src = static_cast<const uint16_t*>(rgb565);
    const int src_w = x2_exclusive - x1;
    for (int y = y1; y < y2_exclusive; ++y) {
        const uint16_t* row_src = src + (y - y1) * src_w;
        uint8_t* row_dst = gray4_fb_ + y * (kOledWidth / 2);
        for (int x = x1; x < x2_exclusive; ++x) {
            const uint8_t g4 = rgb565ToGray4(row_src[x - x1], inverted_);
            const int byte_idx = x >> 1;
            if ((x & 1) == 0) {
                row_dst[byte_idx] = static_cast<uint8_t>((row_dst[byte_idx] & 0x0F) | (g4 << 4));
            } else {
                row_dst[byte_idx] = static_cast<uint8_t>((row_dst[byte_idx] & 0xF0) | g4);
            }
        }
    }
    return last_part ? pushFrame() : ESP_OK;
}

// All transfers finish synchronously before queueFlush returns.
esp_err_t Ssd1322Display::waitFlush() { return ESP_OK; }

esp_err_t Ssd1322Display::setPower(bool on) {
    if (!spi_) return ESP_ERR_INVALID_STATE;
    if (power_on_ == on) return ESP_OK;
    ESP_RETURN_ON_ERROR(sendCommand(on ? 0xAF : 0xAE), kTag, "display power");
    power_on_ = on;
    return on ? applyContrast(brightness_percent_) : ESP_OK;
}

esp_err_t Ssd1322Display::applyContrast(uint8_t percent) {
    const uint8_t contrast = static_cast<uint8_t>(static_cast<uint32_t>(percent) * 255U / 100U);
    return sendCommand(0xC1, &contrast, 1);
}

esp_err_t Ssd1322Display::setBrightness(uint8_t percent) {
    if (percent > 100) return ESP_ERR_INVALID_ARG;
    brightness_percent_ = percent;
    if (!power_on_) return ESP_OK;
    return applyContrast(percent);
}

esp_err_t Ssd1322Display::setRotation180(bool enabled) {
    if (!spi_) return ESP_ERR_INVALID_STATE;
    if (rotation_180_ == enabled) return ESP_OK;
    const uint8_t remap[2] = {static_cast<uint8_t>(enabled ? 0x06 : 0x14), 0x11};
    ESP_RETURN_ON_ERROR(sendCommand(0xA0, remap, 2), kTag, "rotation");
    rotation_180_ = enabled;
    return ESP_OK;
}

esp_err_t Ssd1322Display::setInverted(bool enabled) {
    if (!spi_) return ESP_ERR_INVALID_STATE;
    if (inverted_ == enabled) return ESP_OK;
    // Convert cached pixels too, including areas LVGL has not invalidated.
    for (size_t i = 0; i < kFrameBytes; ++i) gray4_fb_[i] ^= 0xff;
    inverted_ = enabled;
    return pushFrame();
}



int Ssd1322Display::width() const { return kOledWidth; }
int Ssd1322Display::height() const { return kOledHeight; }
} // namespace hal
#endif // FUSIONBEAT_DISPLAY_SSD1322