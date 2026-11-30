#include "net/default_media.h"

#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <string>

#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"

namespace {
constexpr char kTag[] = "default_media";
constexpr char kCurrentPlaylist[] = "/edgefs/data/fusionbeat_playlist.csv";
constexpr char kLegacyPlaylist[] = "/edgefs/data/playlist.csv";
constexpr uint8_t kMagic[] = {'F', 'B', 'D', 'M', 'E', 'D', 'I', 'A'};
constexpr uint16_t kVersion = 1;

extern const uint8_t kBundleStart[]
    asm("_binary_default_media_fbd_start");
extern const uint8_t kBundleEnd[]
    asm("_binary_default_media_fbd_end");

bool fileExists(const char* path) {
    struct stat info{};
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

bool readU16(const uint8_t*& cursor, size_t& remaining, uint16_t& value) {
    if (remaining < 2U) return false;
    value = static_cast<uint16_t>(cursor[0]) |
            static_cast<uint16_t>(cursor[1] << 8U);
    remaining -= 2;
    cursor += 2;
    return true;
}

bool readU32(const uint8_t*& cursor, size_t& remaining, uint32_t& value) {
    if (remaining < 4U) return false;
    value = static_cast<uint32_t>(cursor[0]) |
            (static_cast<uint32_t>(cursor[1]) << 8U) |
            (static_cast<uint32_t>(cursor[2]) << 16U) |
            (static_cast<uint32_t>(cursor[3]) << 24U);
    remaining -= 4;
    cursor += 4;
    return true;
}

bool safeRelativePath(const std::string& path) {
    return !path.empty() && path.front() != '/' &&
           path.find('\\') == std::string::npos &&
           path.find("../") == std::string::npos && path != ".." &&
           path.find("/..") == std::string::npos;
}

esp_err_t ensureParents(const std::string& path) {
    for (size_t slash = 1; (slash = path.find('/', slash)) != std::string::npos;
         ++slash) {
        const std::string directory = path.substr(0, slash);
        if (mkdir(directory.c_str(), 0755) != 0 && errno != EEXIST) {
            ESP_LOGE(kTag, "cannot create %s: errno=%d", directory.c_str(), errno);
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t writeAtomically(const std::string& path, const uint8_t* bytes,
                          size_t size) {
    esp_err_t result = ensureParents(path);
    if (result != ESP_OK) return result;

    const std::string temporary = path + ".factory.tmp";
    FILE* file = std::fopen(temporary.c_str(), "wb");
    if (!file) {
        ESP_LOGE(kTag, "cannot open %s: errno=%d", temporary.c_str(), errno);
        return ESP_FAIL;
    }
    const bool written = std::fwrite(bytes, 1, size, file) == size;
    const bool closed = std::fclose(file) == 0;
    if (!written || !closed) {
        unlink(temporary.c_str());
        ESP_LOGE(kTag, "cannot write %s", temporary.c_str());
        return ESP_FAIL;
    }
    if (rename(temporary.c_str(), path.c_str()) != 0) {
        unlink(temporary.c_str());
        ESP_LOGE(kTag, "cannot publish %s: errno=%d", path.c_str(), errno);
        return ESP_FAIL;
    }
    return ESP_OK;
}
} // namespace

namespace net {

esp_err_t installDefaultMediaIfNeeded() {
    if (fileExists(kCurrentPlaylist) || fileExists(kLegacyPlaylist)) {
        return ESP_OK;
    }

    const uint8_t* cursor = kBundleStart;
    // The linker provides two distinct symbols. Comparing a pointer derived
    // from kBundleStart with kBundleEnd is not a portable array-end check.
    size_t remaining = reinterpret_cast<uintptr_t>(kBundleEnd) -
                       reinterpret_cast<uintptr_t>(kBundleStart);
    if (remaining < sizeof(kMagic) + 4U ||
        std::memcmp(cursor, kMagic, sizeof(kMagic)) != 0) {
        ESP_LOGE(kTag, "invalid embedded media bundle header");
        return ESP_ERR_INVALID_RESPONSE;
    }
    cursor += sizeof(kMagic);
    remaining -= sizeof(kMagic);

    uint16_t version = 0;
    uint16_t file_count = 0;
    if (!readU16(cursor, remaining, version) || !readU16(cursor, remaining, file_count) ||
        version != kVersion || file_count == 0) {
        ESP_LOGE(kTag, "unsupported embedded media bundle");
        return ESP_ERR_INVALID_VERSION;
    }

    size_t installed_bytes = 0;
    for (uint16_t index = 0; index < file_count; ++index) {
        uint16_t path_length = 0;
        uint32_t data_length = 0;
        if (!readU16(cursor, remaining, path_length) ||
            !readU32(cursor, remaining, data_length) || path_length == 0 ||
            remaining < path_length || remaining - path_length < data_length) {
            ESP_LOGE(kTag, "truncated embedded media bundle at entry %u", index);
            return ESP_ERR_INVALID_SIZE;
        }
        const std::string relative(reinterpret_cast<const char*>(cursor),
                                   path_length);
        remaining -= path_length;
        remaining -= data_length;
        if (index + 1 == file_count && remaining != 0) {
            ESP_LOGE(kTag, "unexpected trailing data in factory media: %u bytes",
                     static_cast<unsigned>(remaining));
            return ESP_ERR_INVALID_SIZE;
        }
        cursor += path_length;
        if (!safeRelativePath(relative)) {
            ESP_LOGE(kTag, "unsafe embedded media path");
            return ESP_ERR_INVALID_ARG;
        }
        const std::string target = "/edgefs/" + relative;
        const esp_err_t result = writeAtomically(target, cursor, data_length);
        if (result != ESP_OK) return result;
        cursor += data_length;
        installed_bytes += data_length;
    }

    if (!fileExists(kCurrentPlaylist)) {
        ESP_LOGE(kTag, "factory playlist missing after installation");
        return ESP_ERR_INVALID_SIZE;
    }
    ESP_LOGI(kTag, "installed %u factory media files (%u bytes)", file_count,
             static_cast<unsigned>(installed_bytes));
    return ESP_OK;
}

} // namespace net
