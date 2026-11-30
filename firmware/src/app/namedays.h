#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace app {

inline constexpr size_t kNamedayCount = 366;
inline constexpr size_t kNamedayCodeCapacity = 16;
inline constexpr size_t kNamedayNameCapacity = 40;
inline constexpr size_t kMaximumNamedayPackageBytes = 32 * 1024;

struct NamedayInfo {
    bool available = false;
    char code[kNamedayCodeCapacity]{};
    char name[kNamedayNameCapacity]{};
    uint32_t revision = 0;
};

enum class NamedayPackageResult : uint8_t {
    Ok,
    Invalid,
    TooLarge,
    StorageError,
    NotFound,
};

// FusionBeat deliberately keeps one current calendar. Importing another valid
// package replaces it atomically, so unused locales never consume LittleFS or
// PSRAM. Reads are protected because the HTTP worker may replace the calendar
// while the LVGL task is rendering the weather page.
class NamedayRegistry final {
public:
    NamedayRegistry() = default;
    ~NamedayRegistry();
    NamedayRegistry(const NamedayRegistry&) = delete;
    NamedayRegistry& operator=(const NamedayRegistry&) = delete;

    esp_err_t begin();
    NamedayInfo snapshot() const;
    bool forDate(uint8_t month, uint8_t day, char* output,
                 size_t output_size) const;

    NamedayPackageResult installPackage(const char* json, size_t length,
                                         char* error, size_t error_size);
    NamedayPackageResult removePackage(char* error, size_t error_size);

private:
    struct Calendar {
        char* storage = nullptr;
        uint32_t offsets[kNamedayCount]{};
        char code[kNamedayCodeCapacity]{};
        char name[kNamedayNameCapacity]{};
    };

    bool loadDocument(const char* json, size_t length, Calendar& calendar,
                      char* error, size_t error_size) const;
    void replace(Calendar& calendar);
    void clear();

    mutable SemaphoreHandle_t mutex_ = nullptr;
    Calendar calendar_{};
    uint32_t revision_ = 0;
};

} // namespace app
