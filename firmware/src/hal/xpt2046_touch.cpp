#include "hal/xpt2046_touch.h"

#include "hal/hardware_config.h"
#include "hal/shared_spi_lock.h"
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "nvs.h"

namespace {
constexpr char kTag[] = "touch";
constexpr uint8_t kReadX = 0xd0;
constexpr uint8_t kReadY = 0x90;
constexpr uint8_t kReadZ1 = 0xb0;
constexpr uint8_t kReadZ2 = 0xc0;
constexpr size_t kCoordinateSamples = 3;
constexpr char kCalibrationNamespace[] = "fb_touch";
constexpr char kCalibrationKey[] = "affine";
constexpr uint32_t kCalibrationMagic = 0x46425443; // FBTC
constexpr uint16_t kCalibrationVersion = 2;
constexpr double kMaximumAcceptedErrorPixels = 24.0;

struct StoredCalibration {
    uint32_t magic = kCalibrationMagic;
    uint16_t version = kCalibrationVersion;
    uint16_t width = board::kWidth;
    uint16_t height = board::kHeight;
    uint16_t reserved = 0;
    float coefficients[6]{};
    uint16_t maximum_error_tenths = 0;
    uint16_t reserved2 = 0;
};

std::atomic<uint8_t> calibration_phase{
    static_cast<uint8_t>(hal::TouchCalibrationPhase::Default)};
std::atomic<uint8_t> calibration_step{0};
std::atomic<uint8_t> calibration_total{5};
std::atomic<uint16_t> calibration_error_tenths{0};
std::atomic<bool> calibration_stored{false};

bool solve3x3(double matrix[3][4], double output[3]) {
    for (size_t column = 0; column < 3; ++column) {
        size_t pivot = column;
        for (size_t row = column + 1; row < 3; ++row) {
            if (std::fabs(matrix[row][column]) >
                std::fabs(matrix[pivot][column])) {
                pivot = row;
            }
        }
        if (std::fabs(matrix[pivot][column]) < 1e-9) return false;
        if (pivot != column) {
            for (size_t item = column; item < 4; ++item) {
                std::swap(matrix[column][item], matrix[pivot][item]);
            }
        }
        const double divisor = matrix[column][column];
        for (size_t item = column; item < 4; ++item) {
            matrix[column][item] /= divisor;
        }
        for (size_t row = 0; row < 3; ++row) {
            if (row == column) continue;
            const double factor = matrix[row][column];
            for (size_t item = column; item < 4; ++item) {
                matrix[row][item] -= factor * matrix[column][item];
            }
        }
    }
    for (size_t row = 0; row < 3; ++row) output[row] = matrix[row][3];
    return true;
}

bool validCoefficients(const float* coefficients) {
    if (!coefficients) return false;
    for (size_t i = 0; i < 6; ++i) {
        if (!std::isfinite(coefficients[i])) return false;
    }
    // Normal XPT2046 transforms are close to 0.1 pixel/raw-count. Reject
    // corrupted NVS blobs while leaving generous room for swapped axes.
    return std::fabs(coefficients[0]) < 2.0f &&
           std::fabs(coefficients[1]) < 2.0f &&
           std::fabs(coefficients[3]) < 2.0f &&
           std::fabs(coefficients[4]) < 2.0f &&
           std::fabs(coefficients[2]) < 10000.0f &&
           std::fabs(coefficients[5]) < 10000.0f;
}

int median3(std::array<uint16_t, kCoordinateSamples> values) {
    std::sort(values.begin(), values.end());
    return values[1];
}

int mapClamped(int value, int minimum, int maximum, int extent) {
    value = std::clamp(value, minimum, maximum);
    const int64_t numerator =
        static_cast<int64_t>(value - minimum) * (extent - 1);
    return static_cast<int>(numerator / (maximum - minimum));
}
} // namespace

namespace hal {

esp_err_t Xpt2046Touch::prepareChipSelect() {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    return ESP_ERR_NOT_SUPPORTED;
#else
    // Some XPT2046 breakout boards do not pull CS high strongly enough during
    // reset. Deselect the controller before the LCD sends its initialization
    // sequence on the shared bus.
    const gpio_config_t chip_select = {
        .pin_bit_mask = 1ULL << board::kTouchCs,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&chip_select), kTag, "XPT2046 CS");
    return gpio_set_level(static_cast<gpio_num_t>(board::kTouchCs), 1);
#endif
}

esp_err_t Xpt2046Touch::begin() {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (device_) return ESP_OK;
    ESP_RETURN_ON_ERROR(prepareChipSelect(), kTag, "deselect XPT2046");
    const spi_device_interface_config_t device_config = {
        .command_bits = 0,
        .address_bits = 0,
        .dummy_bits = 0,
        .mode = 0,
        .clock_source = SPI_CLK_SRC_DEFAULT,
        .duty_cycle_pos = 128,
        .cs_ena_pretrans = 0,
        .cs_ena_posttrans = 0,
        .clock_speed_hz = board::kTouchClockHz,
        .input_delay_ns = 0,
        // The strict shared-bus profile uses explicit CS just like the LCD.
        // This prevents low-cost XPT2046 boards from holding MISO while SDSPI
        // owns the bus after a touch poll.
        .spics_io_num = board::kStrictSharedSpiTransactions
            ? -1 : board::kTouchCs,
        .flags = 0,
        .queue_size = 1,
        .pre_cb = nullptr,
        .post_cb = nullptr,
    };
    ESP_RETURN_ON_ERROR(
        spi_bus_add_device(static_cast<spi_host_device_t>(board::kSpiHost),
                           &device_config, &device_),
        kTag, "attach XPT2046 to LCD SPI bus");

    // A controller without an IRQ line cannot be probed by identity. Verify
    // that a complete ADC transaction succeeds; coordinate/pressure validity
    // is checked on every poll.
    uint16_t probe = 0;
    const esp_err_t probe_result = readAdc(kReadZ1, probe);
    if (probe_result != ESP_OK) {
        spi_bus_remove_device(device_);
        device_ = nullptr;
        return probe_result;
    }
    const esp_err_t calibration_result = loadCalibration();
    if (calibration_result != ESP_OK && calibration_result != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGW(kTag, "touch calibration load failed: %s",
                 esp_err_to_name(calibration_result));
    }
    ESP_LOGI(kTag,
             "XPT2046 ready on shared SPI host=%d CS=%d clock=%dHz "
             "raw=%d..%d/%d..%d threshold=%d",
             board::kSpiHost, board::kTouchCs, board::kTouchClockHz,
             board::kTouchRawXMin, board::kTouchRawXMax,
             board::kTouchRawYMin, board::kTouchRawYMax,
             board::kTouchPressureThreshold);
    return ESP_OK;
#endif
}

esp_err_t Xpt2046Touch::loadCalibration() {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    return ESP_ERR_NOT_SUPPORTED;
#else
    calibration_valid_ = false;
    calibration_stored.store(false, std::memory_order_release);
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kCalibrationNamespace, NVS_READONLY, &handle);
    if (result != ESP_OK) {
        reportCalibrationProgress(TouchCalibrationPhase::Default, 0, 5);
        return result;
    }
    StoredCalibration stored{};
    size_t size = sizeof(stored);
    result = nvs_get_blob(handle, kCalibrationKey, &stored, &size);
    nvs_close(handle);
    if (result != ESP_OK) {
        reportCalibrationProgress(TouchCalibrationPhase::Default, 0, 5);
        return result;
    }
    if (size != sizeof(stored) || stored.magic != kCalibrationMagic ||
        stored.version != kCalibrationVersion ||
        stored.width != board::kWidth || stored.height != board::kHeight ||
        !validCoefficients(stored.coefficients)) {
        reportCalibrationProgress(TouchCalibrationPhase::Failed, 0, 5);
        return ESP_ERR_INVALID_CRC;
    }
    std::memcpy(calibration_, stored.coefficients, sizeof(calibration_));
    calibration_valid_ = true;
    calibration_stored.store(true, std::memory_order_release);
    reportCalibrationProgress(TouchCalibrationPhase::Calibrated, 5, 5,
                              stored.maximum_error_tenths);
    ESP_LOGI(kTag, "stored affine touch calibration loaded, max_error=%.1f px",
             static_cast<double>(stored.maximum_error_tenths) / 10.0);
    return ESP_OK;
#endif
}

esp_err_t Xpt2046Touch::readAdc(uint8_t command, uint16_t& value) {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    (void)command;
    (void)value;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!device_) return ESP_ERR_INVALID_STATE;
    spi_transaction_t transaction{};
    transaction.flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA;
    transaction.length = 24;
    transaction.tx_data[0] = command;
    transaction.tx_data[1] = 0;
    transaction.tx_data[2] = 0;
    if (board::kStrictSharedSpiTransactions) {
        gpio_set_level(static_cast<gpio_num_t>(board::kTouchCs), 0);
    }
    const esp_err_t transmit_result =
        spi_device_polling_transmit(device_, &transaction);
    if (board::kStrictSharedSpiTransactions) {
        gpio_set_level(static_cast<gpio_num_t>(board::kTouchCs), 1);
    }
    ESP_RETURN_ON_ERROR(transmit_result, kTag, "XPT2046 ADC transaction");
    value = static_cast<uint16_t>(
        ((static_cast<uint16_t>(transaction.rx_data[1]) << 8) |
         transaction.rx_data[2]) >> 3);
    return ESP_OK;
#endif
}

bool Xpt2046Touch::readRawPoint(int& raw_x, int& raw_y) {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    (void)raw_x;
    (void)raw_y;
    return false;
#else
    SharedSpiLock protocol_lock;
    if (!protocol_lock.locked()) return false;
    uint16_t z1 = 0;
    uint16_t z2 = 0;
    if (readAdc(kReadZ1, z1) != ESP_OK ||
        readAdc(kReadZ2, z2) != ESP_OK) {
        return false;
    }
    const int pressure = static_cast<int>(z1) + 4095 - z2;
    const int threshold = last_point_.pressed
        ? board::kTouchPressureThreshold * 3 / 4
        : board::kTouchPressureThreshold;
    // Z1 alone varies considerably across a resistive sheet and can become
    // much smaller near a corner even for a genuine press.  Requiring Z1 to
    // pass the full pressure threshold created an artificial dead zone in the
    // top-left corner of inexpensive XPT2046 panels.  The combined Z1/Z2
    // pressure remains the authoritative test; retain only a small Z1 floor
    // to reject a floating, completely untouched controller.
    const int z1_floor = std::max(20, threshold / 4);
    if (z1 < z1_floor || pressure < threshold) return false;

    std::array<uint16_t, kCoordinateSamples> xs{};
    std::array<uint16_t, kCoordinateSamples> ys{};
    for (size_t i = 0; i < kCoordinateSamples; ++i) {
        if (readAdc(kReadX, xs[i]) != ESP_OK ||
            readAdc(kReadY, ys[i]) != ESP_OK) {
            return false;
        }
    }
    raw_x = median3(xs);
    raw_y = median3(ys);
    return raw_x > 0 && raw_x < 4095 && raw_y > 0 && raw_y < 4095;
#endif
}

RawTouchPoint Xpt2046Touch::pollRaw() {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    return {};
#else
    int raw_x = 0;
    int raw_y = 0;
    if (!device_ || !readRawPoint(raw_x, raw_y)) return {};
    return {
        .pressed = true,
        .x = static_cast<uint16_t>(raw_x),
        .y = static_cast<uint16_t>(raw_y),
    };
#endif
}

esp_err_t Xpt2046Touch::calibrate(const TouchCalibrationPoint* points,
                                  size_t count,
                                  uint16_t* maximum_error_tenths) {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    (void)points;
    (void)count;
    (void)maximum_error_tenths;
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (!points || count < 3) return ESP_ERR_INVALID_ARG;
    double normal[3][3]{};
    double rhs_x[3]{};
    double rhs_y[3]{};
    for (size_t i = 0; i < count; ++i) {
        const double row[3] = {
            static_cast<double>(points[i].raw_x),
            static_cast<double>(points[i].raw_y), 1.0};
        for (size_t r = 0; r < 3; ++r) {
            rhs_x[r] += row[r] * points[i].screen_x;
            rhs_y[r] += row[r] * points[i].screen_y;
            for (size_t c = 0; c < 3; ++c) normal[r][c] += row[r] * row[c];
        }
    }
    double matrix_x[3][4]{};
    double matrix_y[3][4]{};
    for (size_t r = 0; r < 3; ++r) {
        for (size_t c = 0; c < 3; ++c) {
            matrix_x[r][c] = normal[r][c];
            matrix_y[r][c] = normal[r][c];
        }
        matrix_x[r][3] = rhs_x[r];
        matrix_y[r][3] = rhs_y[r];
    }
    double solved_x[3]{};
    double solved_y[3]{};
    if (!solve3x3(matrix_x, solved_x) || !solve3x3(matrix_y, solved_y)) {
        reportCalibrationProgress(TouchCalibrationPhase::Failed, 0,
                                  static_cast<uint8_t>(count));
        return ESP_ERR_INVALID_ARG;
    }
    float candidate[6] = {
        static_cast<float>(solved_x[0]), static_cast<float>(solved_x[1]),
        static_cast<float>(solved_x[2]), static_cast<float>(solved_y[0]),
        static_cast<float>(solved_y[1]), static_cast<float>(solved_y[2]),
    };
    if (!validCoefficients(candidate)) return ESP_ERR_INVALID_ARG;

    double maximum_error = 0.0;
    for (size_t i = 0; i < count; ++i) {
        const double mapped_x = solved_x[0] * points[i].raw_x +
                                solved_x[1] * points[i].raw_y + solved_x[2];
        const double mapped_y = solved_y[0] * points[i].raw_x +
                                solved_y[1] * points[i].raw_y + solved_y[2];
        maximum_error = std::max(maximum_error,
            std::hypot(mapped_x - points[i].screen_x,
                       mapped_y - points[i].screen_y));
    }
    const uint16_t error_tenths = static_cast<uint16_t>(std::min<double>(
        65535.0, std::round(maximum_error * 10.0)));
    if (maximum_error > kMaximumAcceptedErrorPixels) {
        reportCalibrationProgress(TouchCalibrationPhase::Failed, 0,
                                  static_cast<uint8_t>(count), error_tenths);
        return ESP_ERR_INVALID_RESPONSE;
    }

    StoredCalibration stored{};
    std::memcpy(stored.coefficients, candidate, sizeof(candidate));
    stored.maximum_error_tenths = error_tenths;
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kCalibrationNamespace, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_set_blob(handle, kCalibrationKey, &stored, sizeof(stored));
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) {
        reportCalibrationProgress(TouchCalibrationPhase::Failed, 0,
                                  static_cast<uint8_t>(count), error_tenths);
        return result;
    }
    std::memcpy(calibration_, candidate, sizeof(calibration_));
    calibration_valid_ = true;
    calibration_stored.store(true, std::memory_order_release);
    reportCalibrationProgress(TouchCalibrationPhase::Calibrated,
                              static_cast<uint8_t>(count),
                              static_cast<uint8_t>(count), error_tenths);
    if (maximum_error_tenths) *maximum_error_tenths = error_tenths;
    ESP_LOGI(kTag, "touch calibration saved, max_error=%.1f px",
             maximum_error);
    return ESP_OK;
#endif
}

esp_err_t Xpt2046Touch::resetCalibration() {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    return ESP_ERR_NOT_SUPPORTED;
#else
    nvs_handle_t handle = 0;
    esp_err_t result = nvs_open(kCalibrationNamespace, NVS_READWRITE, &handle);
    if (result == ESP_OK) {
        result = nvs_erase_key(handle, kCalibrationKey);
        if (result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
        if (result == ESP_OK) result = nvs_commit(handle);
        nvs_close(handle);
    }
    if (result != ESP_OK) return result;
    calibration_valid_ = false;
    std::memset(calibration_, 0, sizeof(calibration_));
    calibration_stored.store(false, std::memory_order_release);
    reportCalibrationProgress(TouchCalibrationPhase::Default, 0, 5);
    ESP_LOGI(kTag, "stored touch calibration removed");
    return ESP_OK;
#endif
}

TouchCalibrationStatus Xpt2046Touch::calibrationStatus() {
    TouchCalibrationStatus status{};
#if defined(FUSIONBEAT_TOUCH_XPT2046)
    status.available = true;
#endif
    status.stored = calibration_stored.load(std::memory_order_acquire);
    status.phase = static_cast<TouchCalibrationPhase>(
        calibration_phase.load(std::memory_order_acquire));
    status.active = status.phase == TouchCalibrationPhase::Running;
    status.step = calibration_step.load(std::memory_order_acquire);
    status.total = calibration_total.load(std::memory_order_acquire);
    status.maximum_error_tenths =
        calibration_error_tenths.load(std::memory_order_acquire);
    return status;
}

void Xpt2046Touch::reportCalibrationProgress(TouchCalibrationPhase phase,
                                             uint8_t step, uint8_t total,
                                             uint16_t maximum_error_tenths) {
    calibration_step.store(step, std::memory_order_release);
    calibration_total.store(total, std::memory_order_release);
    calibration_error_tenths.store(maximum_error_tenths,
                                   std::memory_order_release);
    calibration_phase.store(static_cast<uint8_t>(phase),
                            std::memory_order_release);
}

TouchPoint Xpt2046Touch::releaseOrHoldLast() {
    // One failed/noisy pressure sample should not turn a drag into a release.
    // The following LVGL poll releases it, keeping the maximum added latency
    // below one UI frame.
    if (last_point_.pressed && missed_samples_++ == 0) return last_point_;
    missed_samples_ = 0;
    last_point_ = {};
    return {};
}

TouchPoint Xpt2046Touch::poll() {
#if !defined(FUSIONBEAT_TOUCH_XPT2046)
    return {};
#else
    if (!device_) return {};
    int raw_x = 0;
    int raw_y = 0;
    if (!readRawPoint(raw_x, raw_y)) return releaseOrHoldLast();

    int x = 0;
    int y = 0;
    if (calibration_valid_) {
        x = static_cast<int>(std::lround(
            calibration_[0] * raw_x + calibration_[1] * raw_y +
            calibration_[2]));
        y = static_cast<int>(std::lround(
            calibration_[3] * raw_x + calibration_[4] * raw_y +
            calibration_[5]));
        x = std::clamp(x, 0, board::kWidth - 1);
        y = std::clamp(y, 0, board::kHeight - 1);
    } else {
        if (board::kTouchSwapXy) std::swap(raw_x, raw_y);
        x = mapClamped(raw_x, board::kTouchRawXMin,
                       board::kTouchRawXMax, board::kWidth);
        y = mapClamped(raw_y, board::kTouchRawYMin,
                       board::kTouchRawYMax, board::kHeight);
        if (board::kTouchInvertX) x = board::kWidth - 1 - x;
        if (board::kTouchInvertY) y = board::kHeight - 1 - y;
    }
    if (rotation_180_) {
        x = board::kWidth - 1 - x;
        y = board::kHeight - 1 - y;
    }
    missed_samples_ = 0;
    last_point_ = {.pressed = true, .x = x, .y = y};
    return last_point_;
#endif
}

} // namespace hal
