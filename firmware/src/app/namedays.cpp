#include "app/namedays.h"

#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "net/edge_storage.h"

namespace {

constexpr char kTag[] = "fusionbeat_namedays";
constexpr char kDataDirectory[] = "/edgefs/data";
constexpr char kCalendarPath[] = "/edgefs/data/fusionbeat_namedays.json";
constexpr char kTemporaryPath[] = "/edgefs/data/fusionbeat_namedays.json.tmp";
constexpr size_t kMaximumDayBytes = 192;
constexpr size_t kFilesystemWriteReserve = 64 * 1024;

void setError(char* error, size_t size, const char* message) {
    if (error && size) std::snprintf(error, size, "%s", message ? message : "");
}

bool validUtf8Text(const char* value, size_t maximum, bool allow_empty) {
    if (!value) return false;
    const auto* bytes = reinterpret_cast<const unsigned char*>(value);
    const size_t length = std::strlen(value);
    if ((!allow_empty && !length) || length >= maximum) return false;
    for (size_t index = 0; index < length;) {
        const unsigned char first = bytes[index];
        if (first < 0x20 || first == 0x7f) return false;
        if (first < 0x80) {
            ++index;
            continue;
        }
        size_t continuation = 0;
        uint32_t codepoint = 0;
        if ((first & 0xe0) == 0xc0) {
            continuation = 1;
            codepoint = first & 0x1f;
        } else if ((first & 0xf0) == 0xe0) {
            continuation = 2;
            codepoint = first & 0x0f;
        } else if ((first & 0xf8) == 0xf0) {
            continuation = 3;
            codepoint = first & 0x07;
        } else {
            return false;
        }
        if (index + continuation >= length) return false;
        for (size_t part = 1; part <= continuation; ++part) {
            if ((bytes[index + part] & 0xc0) != 0x80) return false;
            codepoint = (codepoint << 6) | (bytes[index + part] & 0x3f);
        }
        if ((continuation == 1 && codepoint < 0x80) ||
            (continuation == 2 && codepoint < 0x800) ||
            (continuation == 3 && codepoint < 0x10000) ||
            codepoint > 0x10ffff ||
            (codepoint >= 0xd800 && codepoint <= 0xdfff)) return false;
        index += continuation + 1;
    }
    return true;
}

bool normalizeCode(const char* input, char* output, size_t output_size) {
    if (!input || !output || output_size < 3) return false;
    const size_t length = std::strlen(input);
    if (length < 2 || length >= output_size || input[0] == '-' ||
        input[length - 1] == '-') return false;
    bool dash = false;
    for (size_t index = 0; index < length; ++index) {
        const unsigned char value = static_cast<unsigned char>(input[index]);
        if (value == '-') {
            if (dash) return false;
            output[index] = '-';
            dash = true;
        } else if (std::isalnum(value)) {
            output[index] = static_cast<char>(std::tolower(value));
            dash = false;
        } else {
            return false;
        }
    }
    output[length] = '\0';
    if (std::strcmp(output, "cs") == 0) output[1] = 'z';
    return true;
}

int dayIndex(uint8_t month, uint8_t day) {
    constexpr uint8_t kMonthDays[] = {31, 29, 31, 30, 31, 30,
                                      31, 31, 30, 31, 30, 31};
    if (month < 1 || month > 12 || day < 1 || day > kMonthDays[month - 1]) {
        return -1;
    }
    int index = day - 1;
    for (uint8_t current = 1; current < month; ++current) {
        index += kMonthDays[current - 1];
    }
    return index;
}

bool copyFirstTwoNames(const char* source, char* output, size_t output_size) {
    if (!source || !output || !output_size) return false;
    output[0] = '\0';
    size_t used = 0;
    uint8_t separators = 0;
    while (*source && std::isspace(static_cast<unsigned char>(*source))) ++source;
    while (*source && used + 1 < output_size) {
        if (*source == ',') {
            while (used && std::isspace(
                       static_cast<unsigned char>(output[used - 1]))) --used;
            if (++separators >= 2) break;
            if (used && used + 2 < output_size) {
                output[used++] = ',';
                output[used++] = ' ';
            }
            ++source;
            while (*source && std::isspace(
                       static_cast<unsigned char>(*source))) ++source;
            continue;
        }
        output[used++] = *source++;
    }
    while (used && std::isspace(static_cast<unsigned char>(output[used - 1]))) {
        --used;
    }
    output[used] = '\0';
    return used != 0;
}

bool hasWriteCapacity(size_t bytes) {
    size_t total = 0;
    size_t used = 0;
    if (esp_littlefs_info("spiffs", &total, &used) != ESP_OK || used > total) {
        return false;
    }
    const size_t free = total - used;
    return bytes <= free && free - bytes >= kFilesystemWriteReserve;
}

char* allocateStorage(size_t bytes) {
    void* memory = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) memory = std::malloc(bytes);
    return static_cast<char*>(memory);
}

} // namespace

namespace app {

NamedayRegistry::~NamedayRegistry() {
    clear();
    if (mutex_) vSemaphoreDelete(mutex_);
}

void NamedayRegistry::clear() {
    if (calendar_.storage) std::free(calendar_.storage);
    calendar_ = Calendar{};
}

void NamedayRegistry::replace(Calendar& calendar) {
    if (mutex_) xSemaphoreTake(mutex_, portMAX_DELAY);
    clear();
    calendar_ = calendar;
    calendar = Calendar{};
    ++revision_;
    if (mutex_) xSemaphoreGive(mutex_);
}

bool NamedayRegistry::loadDocument(const char* json, size_t length,
                                   Calendar& calendar, char* error,
                                   size_t error_size) const {
    if (calendar.storage) std::free(calendar.storage);
    calendar = Calendar{};
    if (!json || !length || length > kMaximumNamedayPackageBytes ||
        std::memchr(json, '\0', length)) {
        setError(error, error_size, "empty or oversized name-day package");
        return false;
    }
    cJSON* root = cJSON_ParseWithLength(json, length);
    if (!root || !cJSON_IsObject(root)) {
        setError(error, error_size, "invalid JSON object");
        cJSON_Delete(root);
        return false;
    }
    const cJSON* schema = cJSON_GetObjectItemCaseSensitive(root, "schema");
    const cJSON* code = cJSON_GetObjectItemCaseSensitive(root, "code");
    const cJSON* name = cJSON_GetObjectItemCaseSensitive(root, "name");
    const cJSON* days = cJSON_GetObjectItemCaseSensitive(root, "days");
    if (!cJSON_IsNumber(schema) || schema->valuedouble != 1 ||
        !cJSON_IsString(code) || !cJSON_IsString(name) ||
        !cJSON_IsArray(days) || cJSON_GetArraySize(days) != kNamedayCount ||
        !normalizeCode(code->valuestring, calendar.code,
                       sizeof(calendar.code)) ||
        !validUtf8Text(name->valuestring, sizeof(calendar.name), false)) {
        setError(error, error_size,
                 "schema, code, name or 366-day calendar is invalid");
        cJSON_Delete(root);
        return false;
    }
    std::snprintf(calendar.name, sizeof(calendar.name), "%s", name->valuestring);
    size_t storage_size = 0;
    for (size_t index = 0; index < kNamedayCount; ++index) {
        const cJSON* item = cJSON_GetArrayItem(days, static_cast<int>(index));
        if (!cJSON_IsString(item) ||
            !validUtf8Text(item->valuestring, kMaximumDayBytes, true)) {
            setError(error, error_size, "invalid UTF-8 day entry");
            cJSON_Delete(root);
            return false;
        }
        storage_size += std::strlen(item->valuestring) + 1;
    }
    calendar.storage = allocateStorage(storage_size);
    if (!calendar.storage) {
        setError(error, error_size, "not enough memory for name-day calendar");
        cJSON_Delete(root);
        return false;
    }
    char* cursor = calendar.storage;
    for (size_t index = 0; index < kNamedayCount; ++index) {
        const char* value = cJSON_GetArrayItem(days, static_cast<int>(index))->valuestring;
        const size_t bytes = std::strlen(value) + 1;
        calendar.offsets[index] = static_cast<uint32_t>(cursor - calendar.storage);
        std::memcpy(cursor, value, bytes);
        cursor += bytes;
    }
    cJSON_Delete(root);
    setError(error, error_size, "");
    return true;
}

esp_err_t NamedayRegistry::begin() {
    if (!mutex_) mutex_ = xSemaphoreCreateMutex();
    if (!mutex_) return ESP_ERR_NO_MEM;
    const esp_err_t mounted = net::mountEdgeStorage();
    if (mounted != ESP_OK) return mounted;

    FILE* file = std::fopen(kCalendarPath, "rb");
    if (!file) return errno == ENOENT ? ESP_OK : ESP_FAIL;
    if (std::fseek(file, 0, SEEK_END) != 0) {
        std::fclose(file);
        return ESP_FAIL;
    }
    const long file_size = std::ftell(file);
    if (file_size <= 0 ||
        file_size > static_cast<long>(kMaximumNamedayPackageBytes) ||
        std::fseek(file, 0, SEEK_SET) != 0) {
        std::fclose(file);
        ESP_LOGW(kTag, "ignored invalid name-day package size");
        return ESP_ERR_INVALID_SIZE;
    }
    char* document = allocateStorage(static_cast<size_t>(file_size) + 1);
    if (!document) {
        std::fclose(file);
        return ESP_ERR_NO_MEM;
    }
    const size_t read = std::fread(document, 1, static_cast<size_t>(file_size), file);
    std::fclose(file);
    document[read] = '\0';
    Calendar loaded{};
    char error[128]{};
    const bool valid = read == static_cast<size_t>(file_size) &&
        loadDocument(document, read, loaded, error, sizeof(error));
    std::free(document);
    if (!valid) {
        ESP_LOGW(kTag, "ignored invalid name-day package: %s",
                 error[0] ? error : "read failed");
        if (loaded.storage) std::free(loaded.storage);
        return ESP_ERR_INVALID_ARG;
    }
    char code[kNamedayCodeCapacity]{};
    char name[kNamedayNameCapacity]{};
    std::snprintf(code, sizeof(code), "%s", loaded.code);
    std::snprintf(name, sizeof(name), "%s", loaded.name);
    replace(loaded);
    ESP_LOGI(kTag, "loaded name-day calendar %s (%s)", code, name);
    return ESP_OK;
}

NamedayInfo NamedayRegistry::snapshot() const {
    NamedayInfo result{};
    if (mutex_) xSemaphoreTake(mutex_, portMAX_DELAY);
    result.available = calendar_.storage != nullptr;
    std::snprintf(result.code, sizeof(result.code), "%s", calendar_.code);
    std::snprintf(result.name, sizeof(result.name), "%s", calendar_.name);
    result.revision = revision_;
    if (mutex_) xSemaphoreGive(mutex_);
    return result;
}

bool NamedayRegistry::forDate(uint8_t month, uint8_t day, char* output,
                              size_t output_size) const {
    if (!output || !output_size) return false;
    output[0] = '\0';
    const int index = dayIndex(month, day);
    if (index < 0) return false;
    if (mutex_) xSemaphoreTake(mutex_, portMAX_DELAY);
    const bool copied = calendar_.storage && copyFirstTwoNames(
        calendar_.storage + calendar_.offsets[index], output, output_size);
    if (mutex_) xSemaphoreGive(mutex_);
    return copied;
}

NamedayPackageResult NamedayRegistry::installPackage(
    const char* json, size_t length, char* error, size_t error_size) {
    if (length > kMaximumNamedayPackageBytes) {
        setError(error, error_size, "name-day package is larger than 32 KiB");
        return NamedayPackageResult::TooLarge;
    }
    Calendar candidate{};
    if (!loadDocument(json, length, candidate, error, error_size)) {
        return NamedayPackageResult::Invalid;
    }
    if (net::mountEdgeStorage() != ESP_OK) {
        std::free(candidate.storage);
        setError(error, error_size, "LittleFS is unavailable");
        return NamedayPackageResult::StorageError;
    }
    if (mkdir(kDataDirectory, 0755) != 0 && errno != EEXIST) {
        std::free(candidate.storage);
        setError(error, error_size, "could not create data directory");
        return NamedayPackageResult::StorageError;
    }
    if (!hasWriteCapacity(length)) {
        std::free(candidate.storage);
        setError(error, error_size,
                 "not enough LittleFS space with 64 KiB safety reserve");
        return NamedayPackageResult::StorageError;
    }
    std::remove(kTemporaryPath);
    FILE* file = std::fopen(kTemporaryPath, "wb");
    bool okay = file && std::fwrite(json, 1, length, file) == length;
    if (file && okay && std::fflush(file) != 0) okay = false;
    if (file && std::fclose(file) != 0) okay = false;
    if (!file || !okay || std::rename(kTemporaryPath, kCalendarPath) != 0) {
        std::remove(kTemporaryPath);
        std::free(candidate.storage);
        setError(error, error_size, "could not save package atomically");
        return NamedayPackageResult::StorageError;
    }
    char code[kNamedayCodeCapacity]{};
    char name[kNamedayNameCapacity]{};
    std::snprintf(code, sizeof(code), "%s", candidate.code);
    std::snprintf(name, sizeof(name), "%s", candidate.name);
    replace(candidate);
    ESP_LOGI(kTag, "installed name-day calendar %s (%s)", code, name);
    setError(error, error_size, "");
    return NamedayPackageResult::Ok;
}

NamedayPackageResult NamedayRegistry::removePackage(char* error,
                                                     size_t error_size) {
    const NamedayInfo info = snapshot();
    if (!info.available) {
        setError(error, error_size, "name-day package not found");
        return NamedayPackageResult::NotFound;
    }
    if (std::remove(kCalendarPath) != 0) {
        setError(error, error_size, "could not remove name-day package");
        return errno == ENOENT ? NamedayPackageResult::NotFound
                               : NamedayPackageResult::StorageError;
    }
    if (mutex_) xSemaphoreTake(mutex_, portMAX_DELAY);
    clear();
    ++revision_;
    if (mutex_) xSemaphoreGive(mutex_);
    ESP_LOGI(kTag, "removed name-day calendar %s", info.code);
    setError(error, error_size, "");
    return NamedayPackageResult::Ok;
}

} // namespace app
