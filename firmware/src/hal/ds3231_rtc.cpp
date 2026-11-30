#include "hal/ds3231_rtc.h"

#include <cstdint>

#include "hal/hardware_config.h"
#include "hal/shared_i2c.h"
#include "esp_check.h"
#include "esp_log.h"

namespace {
constexpr char kTag[] = "ds3231";

uint8_t fromBcd(uint8_t value) { return static_cast<uint8_t>((value >> 4) * 10 + (value & 0x0f)); }
uint8_t toBcd(int value) { return static_cast<uint8_t>(((value / 10) << 4) | (value % 10)); }

// Gregorian civil date to Unix days; independent of the process TZ.
int64_t daysFromCivil(int year, unsigned month, unsigned day) {
    year -= month <= 2;
    const int era = (year >= 0 ? year : year - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(year - era * 400);
    const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097LL + static_cast<int>(doe) - 719468LL;
}

bool validDate(int year, int month, int day, int hour, int minute, int second) {
    if (year < 2021 || year > 2099 || month < 1 || month > 12 || day < 1 ||
        day > 31 || hour > 23 || minute > 59 || second > 59) return false;
    static constexpr uint8_t days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int maximum = days_in_month[month - 1];
    if (month == 2 && (year % 4 == 0) && (year % 100 != 0 || year % 400 == 0)) maximum = 29;
    return day <= maximum;
}
} // namespace

namespace hal {

esp_err_t Ds3231Rtc::begin() {
#if !FUSIONBEAT_HAS_RTC
    return ESP_ERR_NOT_SUPPORTED;
#else
    i2c_master_bus_handle_t bus = sharedI2c();
    if (!bus) return ESP_ERR_INVALID_STATE;
    const esp_err_t probe = i2c_master_probe(bus, board::kRtcAddress, 100);
    if (probe != ESP_OK) return probe;
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = board::kRtcAddress,
        .scl_speed_hz = board::kRtcClockHz,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(bus, &config, &device_), kTag,
                        "add DS3231");
    ESP_LOGI(kTag, "DS3231 detected at 0x%02x", board::kRtcAddress);
    return ESP_OK;
#endif
}

bool Ds3231Rtc::readUtc(std::time_t& epoch) const {
    if (!device_) return false;
    uint8_t status_register = 0x0f;
    uint8_t status = 0;
    if (i2c_master_transmit_receive(device_, &status_register, 1, &status, 1, 50) != ESP_OK ||
        (status & 0x80)) return false; // Oscillator stop flag: battery time is invalid.
    uint8_t first_register = 0x00;
    uint8_t raw[7]{};
    if (i2c_master_transmit_receive(device_, &first_register, 1, raw, sizeof(raw), 50) != ESP_OK)
        return false;
    const int second = fromBcd(raw[0] & 0x7f);
    const int minute = fromBcd(raw[1] & 0x7f);
    int hour = 0;
    if (raw[2] & 0x40) {
        hour = fromBcd(raw[2] & 0x1f) % 12;
        if (raw[2] & 0x20) hour += 12;
    } else hour = fromBcd(raw[2] & 0x3f);
    const int day = fromBcd(raw[4] & 0x3f);
    const int month = fromBcd(raw[5] & 0x1f);
    const int year = 2000 + fromBcd(raw[6]);
    if (!validDate(year, month, day, hour, minute, second)) return false;
    epoch = static_cast<std::time_t>(daysFromCivil(year, month, day) * 86400LL +
                                    hour * 3600 + minute * 60 + second);
    return true;
}

bool Ds3231Rtc::writeUtc(std::time_t epoch) const {
    if (!device_) return false;
    std::tm utc{};
    if (!gmtime_r(&epoch, &utc) || utc.tm_year + 1900 < 2021 || utc.tm_year + 1900 > 2099)
        return false;
    const uint8_t values[8] = {
        0x00, toBcd(utc.tm_sec), toBcd(utc.tm_min), toBcd(utc.tm_hour),
        toBcd(utc.tm_wday + 1), toBcd(utc.tm_mday), toBcd(utc.tm_mon + 1),
        toBcd(utc.tm_year + 1900 - 2000),
    };
    if (i2c_master_transmit(device_, values, sizeof(values), 50) != ESP_OK) return false;
    uint8_t status_register = 0x0f;
    uint8_t status = 0;
    if (i2c_master_transmit_receive(device_, &status_register, 1, &status, 1, 50) != ESP_OK)
        return false;
    const uint8_t clear_osf[2] = {0x0f, static_cast<uint8_t>(status & ~0x80)};
    return i2c_master_transmit(device_, clear_osf, sizeof(clear_osf), 50) == ESP_OK;
}

} // namespace hal
