#include "media/sd_card.h"

#include <cctype>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hal/hardware_config.h"
#include "hal/shared_spi_lock.h"
#if defined(FUSIONBEAT_SD_SDMMC)
#include "driver/sdmmc_host.h"
#else
#include "driver/sdspi_host.h"
#endif
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/task.h"

#if FUSIONBEAT_HAS_SD

namespace {
constexpr char kTag[] = "fusionbeat_sd";
constexpr size_t kMaximumTracks = UINT16_MAX;
constexpr unsigned kMountAttempts = 4;
constexpr TickType_t kCardPowerUpDelay = pdMS_TO_TICKS(100);
constexpr TickType_t kMountRetryDelay = pdMS_TO_TICKS(250);

struct PendingDirectory {
    PendingDirectory* next;
    uint8_t depth;
    char path[1];
};

PendingDirectory* makePending(const char* path, uint8_t depth,
                              PendingDirectory* next) {
    const size_t length = std::strlen(path);
    auto* item = static_cast<PendingDirectory*>(heap_caps_malloc(
        sizeof(PendingDirectory) + length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!item) return nullptr;
    item->next = next;
    item->depth = depth;
    std::memcpy(item->path, path, length + 1);
    return item;
}

void freePending(PendingDirectory* item) {
    while (item) {
        PendingDirectory* next = item->next;
        heap_caps_free(item);
        item = next;
    }
}

bool isDirectory(const char* path, const dirent* entry) {
    if (entry->d_type == DT_DIR) return true;
    if (entry->d_type != DT_UNKNOWN) return false;
    struct stat info{};
    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

bool hasNoMediaMarker(const char* directory) {
    char path[media::SdCard::kPathCapacity];
    const int length = std::snprintf(path, sizeof(path), "%s/.nomedia", directory);
    if (length < 0 || static_cast<size_t>(length) >= sizeof(path)) return true;
    struct stat info{};
    return stat(path, &info) == 0;
}

bool supportedAudioFile(const char* name) {
    const char* extension = std::strrchr(name, '.');
    if (!extension) return false;
    constexpr const char* kExtensions[] = {
        ".mp3", ".m4a", ".aac", ".wav", ".flac", ".ogg", ".opus",
    };
    for (const char* supported : kExtensions) {
        const char* a = extension;
        const char* b = supported;
        while (*a && *b && std::tolower(static_cast<unsigned char>(*a)) ==
                            std::tolower(static_cast<unsigned char>(*b))) {
            ++a;
            ++b;
        }
        if (*a == '\0' && *b == '\0') return true;
    }
    return false;
}

bool writeCatalogField(FILE* file, const char* text) {
    for (const unsigned char* cursor = reinterpret_cast<const unsigned char*>(text);
         *cursor; ++cursor) {
        const int value = (*cursor == '\t' || *cursor == '\r' || *cursor == '\n')
            ? ' ' : *cursor;
        if (std::fputc(value, file) == EOF) return false;
    }
    return true;
}
} // namespace

namespace media {

SdCard::~SdCard() { unmount(); }

esp_err_t SdCard::mount() {
    return mountWithAttempts(kMountAttempts, true);
}

esp_err_t SdCard::tryMount() {
    return mountWithAttempts(1, false);
}

esp_err_t SdCard::mountWithAttempts(unsigned attempts, bool log_failures) {
    if (mounted_) return ESP_OK;
    if (attempts == 0) return ESP_ERR_INVALID_ARG;
#if defined(FUSIONBEAT_SD_SDMMC)
    vTaskDelay(kCardPowerUpDelay);

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.flags = SDMMC_HOST_FLAG_1BIT;
    host.max_freq_khz = board::kSdSdmmcFreqKhz;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = static_cast<gpio_num_t>(board::kSdClk);
    slot.cmd = static_cast<gpio_num_t>(board::kSdCmd);
    slot.d0 = static_cast<gpio_num_t>(board::kSdD0);
    slot.d1 = slot.d2 = slot.d3 = slot.d4 = slot.d5 = slot.d6 = slot.d7 = GPIO_NUM_NC;
    slot.cd = SDMMC_SLOT_NO_CD;
    slot.wp = SDMMC_SLOT_NO_WP;
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    esp_vfs_fat_mount_config_t mount_config{};
    mount_config.format_if_mount_failed = false;
    mount_config.max_files = 8;
    mount_config.allocation_unit_size = 16 * 1024;

    esp_err_t result = ESP_FAIL;
    for (unsigned attempt = 1; attempt <= attempts; ++attempt) {
        card_ = nullptr;
        result = esp_vfs_fat_sdmmc_mount(
            kMountPoint, &host, &slot, &mount_config, &card_);
        if (result == ESP_OK) break;
        if (log_failures) {
            ESP_LOGW(kTag, "SDMMC mount attempt %u/%u failed (CLK=%d CMD=%d D0=%d %u kHz): %s",
                     attempt, attempts, board::kSdClk, board::kSdCmd, board::kSdD0,
                     static_cast<unsigned>(board::kSdSdmmcFreqKhz), esp_err_to_name(result));
        }
        if (result == ESP_ERR_NO_MEM || result == ESP_ERR_INVALID_ARG ||
            attempt == attempts) {
            break;
        }
        vTaskDelay(kMountRetryDelay);
    }
    if (result != ESP_OK) {
        card_ = nullptr;
        return result;
    }

    mounted_ = true;
    const uint64_t bytes = static_cast<uint64_t>(card_->csd.capacity) *
                           card_->csd.sector_size;
    ESP_LOGI(kTag, "mounted %s, capacity=%llu MiB, SDMMC 1-bit=%u kHz",
             card_->cid.name, static_cast<unsigned long long>(bytes / (1024 * 1024)),
             static_cast<unsigned>(board::kSdSdmmcFreqKhz));
    return ESP_OK;
#else
    hal::SharedSpiLock protocol_lock;
    if (board::kStrictSharedSpiTransactions && !protocol_lock.locked()) {
        return ESP_ERR_TIMEOUT;
    }

    // Keep the card deselected while its supply and level shifter settle. This
    // is especially important on the EDGE wiring where LCD and SD share the
    // bus and the module has no separate power-enable signal.
    gpio_config_t chip_select{};
    chip_select.pin_bit_mask = 1ULL << board::kSdCs;
    chip_select.mode = GPIO_MODE_OUTPUT;
    chip_select.pull_up_en = GPIO_PULLUP_ENABLE;
    chip_select.pull_down_en = GPIO_PULLDOWN_DISABLE;
    chip_select.intr_type = GPIO_INTR_DISABLE;
    const esp_err_t gpio_result = gpio_config(&chip_select);
    if (gpio_result != ESP_OK) return gpio_result;
    gpio_set_level(static_cast<gpio_num_t>(board::kSdCs), 1);
    // Arduino's SPI/SD stack enables weak pulls on the input side, while the
    // native ESP-IDF SDSPI path expects the board to provide them.  Combined
    // TFT/XPT/SD modules do not always populate a sufficiently strong DAT0
    // (MISO) pull-up, leaving the shared line floating between responses.
    esp_err_t pull_result = gpio_set_pull_mode(
        static_cast<gpio_num_t>(board::kSdMiso), GPIO_PULLUP_ONLY);
    if (pull_result != ESP_OK) return pull_result;
    pull_result = gpio_set_pull_mode(
        static_cast<gpio_num_t>(board::kSdMosi), GPIO_PULLUP_ONLY);
    if (pull_result != ESP_OK) return pull_result;
    constexpr gpio_drive_cap_t kSdDrive = GPIO_DRIVE_CAP_3;
    pull_result = gpio_set_drive_capability(
        static_cast<gpio_num_t>(board::kSdSck), kSdDrive);
    if (pull_result != ESP_OK) return pull_result;
    pull_result = gpio_set_drive_capability(
        static_cast<gpio_num_t>(board::kSdMosi), kSdDrive);
    if (pull_result != ESP_OK) return pull_result;
    pull_result = gpio_set_drive_capability(
        static_cast<gpio_num_t>(board::kSdCs), kSdDrive);
    if (pull_result != ESP_OK) return pull_result;
    vTaskDelay(kCardPowerUpDelay);

    if (!board::kSdSharesLcdSpi) {
        spi_bus_config_t bus{};
        bus.mosi_io_num = board::kSdMosi;
        bus.miso_io_num = board::kSdMiso;
        bus.sclk_io_num = board::kSdSck;
        bus.quadwp_io_num = -1;
        bus.quadhd_io_num = -1;
        bus.max_transfer_sz = 16 * 1024;
        const esp_err_t bus_result = spi_bus_initialize(
            static_cast<spi_host_device_t>(board::kSdSpiHost), &bus, SPI_DMA_CH_AUTO);
        if (bus_result != ESP_OK) {
            ESP_LOGE(kTag, "dedicated SPI bus init failed: %s",
                     esp_err_to_name(bus_result));
            return bus_result;
        }
        owns_spi_bus_ = true;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = board::kSdSpiHost;
    host.max_freq_khz = board::kSdClockHz / 1000;
    // Arduino SD keeps optional SPI data CRC disabled.  This combined panel's
    // card path is reliable in that mode, while CMD59 (CRC_ON_OFF) is the first
    // command that intermittently times out through the shared module wiring.
    if (board::kSdSharesLcdSpi) {
        host.flags |= SDMMC_HOST_FLAG_SPI_IGNORE_DATA_CRC;
    }

    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.host_id = static_cast<spi_host_device_t>(board::kSdSpiHost);
    slot.gpio_cs = static_cast<gpio_num_t>(board::kSdCs);
    // On a bus shared with a TFT and XPT2046, MISO is not guaranteed to idle
    // high while every other slave is deselected.  The ESP-IDF SDSPI driver
    // normally waits up to 40 ms for that level before it even sends an SD
    // command; Arduino's SPI/SD path does not perform this precondition.  Skip
    // the pre-command busy poll here and let the SD command/response protocol
    // itself determine whether the card is ready.
    slot.wait_for_miso = 0;

    esp_vfs_fat_mount_config_t mount_config{};
    mount_config.format_if_mount_failed = false;
    mount_config.max_files = 8;
    mount_config.allocation_unit_size = 16 * 1024;

    esp_err_t result = ESP_FAIL;
    for (unsigned attempt = 1; attempt <= attempts; ++attempt) {
        card_ = nullptr;
        result = esp_vfs_fat_sdspi_mount(
            kMountPoint, &host, &slot, &mount_config, &card_);
        if (result == ESP_OK) break;
        if (log_failures) {
            ESP_LOGW(kTag, "mount attempt %u/%u failed on CS=%d at %d Hz: %s",
                     attempt, attempts, board::kSdCs, board::kSdClockHz,
                     esp_err_to_name(result));
        }
        if (result == ESP_ERR_NO_MEM || result == ESP_ERR_INVALID_ARG ||
            attempt == attempts) {
            break;
        }
        // esp_vfs_fat_sdspi_mount removes its temporary SPI device after a
        // failed probe. Return CS high before attaching the next one.
        gpio_set_level(static_cast<gpio_num_t>(board::kSdCs), 1);
        vTaskDelay(kMountRetryDelay);
    }
    if (result != ESP_OK) {
        card_ = nullptr;
        if (owns_spi_bus_) {
            spi_bus_free(static_cast<spi_host_device_t>(board::kSdSpiHost));
            owns_spi_bus_ = false;
        }
        return result;
    }

    mounted_ = true;
    const uint64_t bytes = static_cast<uint64_t>(card_->csd.capacity) *
                           card_->csd.sector_size;
    ESP_LOGI(kTag, "mounted %s, capacity=%llu MiB, SPI=%d Hz, shared=%d",
             card_->cid.name, static_cast<unsigned long long>(bytes / (1024 * 1024)),
             board::kSdClockHz, board::kSdSharesLcdSpi);
    return ESP_OK;
#endif
}

esp_err_t SdCard::probe() const {
    if (!mounted_ || !card_) return ESP_ERR_INVALID_STATE;
    hal::SharedSpiLock protocol_lock;
    if (board::kStrictSharedSpiTransactions && !protocol_lock.locked()) {
        return ESP_ERR_TIMEOUT;
    }
    // Some SPI-mode cards do not answer CMD13 reliably even though ordinary
    // block reads are healthy.  Treating that as card removal caused a
    // destructive unmount/remount loop and interrupted active playback.  The
    // proven FusionEdge check reads one harmless sector instead, so presence
    // is validated through the exact data path the player actually needs.
    alignas(4) std::array<uint8_t, 512> sector{};
    if (card_->csd.sector_size != sector.size() || card_->csd.capacity <= 1) {
        return ESP_ERR_INVALID_SIZE;
    }
    const esp_err_t result = sdmmc_read_sectors(card_, sector.data(), 1, 1);
    if (result != ESP_OK) {
        ESP_LOGW(kTag, "card presence check failed: %s", esp_err_to_name(result));
    }
    return result;
}

void SdCard::clearCatalog() {
    heap_caps_free(offsets_);
    offsets_ = nullptr;
    offsets_capacity_ = 0;
    track_count_ = 0;
    names_.clear();
}

void SdCard::unmount() {
    clearCatalog();
    hal::SharedSpiLock protocol_lock;
    if (mounted_) {
        const esp_err_t result = esp_vfs_fat_sdcard_unmount(kMountPoint, card_);
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "unmount failed: %s", esp_err_to_name(result));
        }
        mounted_ = false;
        card_ = nullptr;
    }
    if (owns_spi_bus_) {
#if defined(FUSIONBEAT_SD_SPI)
        const esp_err_t result = spi_bus_free(
            static_cast<spi_host_device_t>(board::kSdSpiHost));
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "dedicated SPI bus free failed: %s",
                     esp_err_to_name(result));
        }
#endif
        owns_spi_bus_ = false;
    }
}

bool SdCard::appendOffset(uint32_t offset) {
    if (track_count_ >= kMaximumTracks) return false;
    if (track_count_ == offsets_capacity_) {
        const size_t next_capacity = offsets_capacity_ ? offsets_capacity_ * 2 : 256;
        auto* resized = static_cast<uint32_t*>(heap_caps_realloc(
            offsets_, next_capacity * sizeof(uint32_t),
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!resized) return false;
        offsets_ = resized;
        offsets_capacity_ = next_capacity;
    }
    offsets_[track_count_++] = offset;
    return true;
}

esp_err_t SdCard::scan() {
    if (!mounted_) return ESP_ERR_INVALID_STATE;
    hal::SharedSpiLock protocol_lock;
    if (board::kStrictSharedSpiTransactions && !protocol_lock.locked()) {
        return ESP_ERR_TIMEOUT;
    }
    clearCatalog();

    PlaylistNameIndex::Builder names_builder{};
    if (!names_.beginBuild(names_builder)) return ESP_ERR_NO_MEM;

    if (mkdir(kCatalogDirectory, 0775) != 0 && errno != EEXIST) {
        ESP_LOGE(kTag, "cannot create catalog directory: errno=%d", errno);
        return ESP_FAIL;
    }
    FILE* catalog = std::fopen(kTemporaryCatalogPath, "wb");
    if (!catalog) {
        ESP_LOGE(kTag, "cannot create temporary catalog: errno=%d", errno);
        return ESP_FAIL;
    }

    PendingDirectory* pending = makePending(kMountPoint, 0, nullptr);
    if (!pending) {
        std::fclose(catalog);
        std::remove(kTemporaryCatalogPath);
        return ESP_ERR_NO_MEM;
    }

    esp_err_t result = ESP_OK;
    size_t visited_entries = 0;
    while (pending && result == ESP_OK) {
        PendingDirectory* current = pending;
        pending = current->next;
        if (hasNoMediaMarker(current->path)) {
            heap_caps_free(current);
            continue;
        }

        DIR* directory = opendir(current->path);
        if (!directory) {
            ESP_LOGW(kTag, "cannot open directory '%s': errno=%d", current->path, errno);
            heap_caps_free(current);
            continue;
        }

        while (dirent* entry = readdir(directory)) {
            if (std::strcmp(entry->d_name, ".") == 0 ||
                std::strcmp(entry->d_name, "..") == 0 ||
                std::strcmp(entry->d_name, ".fusionbeat") == 0) {
                continue;
            }
            char full_path[kPathCapacity];
            const int path_length = std::snprintf(
                full_path, sizeof(full_path), "%s/%s", current->path, entry->d_name);
            if (path_length < 0 || static_cast<size_t>(path_length) >= sizeof(full_path)) {
                ESP_LOGW(kTag, "path too long, skipped: %s/%s", current->path,
                         entry->d_name);
                continue;
            }

            if (isDirectory(full_path, entry)) {
                if (current->depth < board::kSdScanMaxDepth) {
                    PendingDirectory* child = makePending(
                        full_path, static_cast<uint8_t>(current->depth + 1), pending);
                    if (!child) {
                        result = ESP_ERR_NO_MEM;
                        break;
                    }
                    pending = child;
                }
            } else if (supportedAudioFile(entry->d_name)) {
                const long offset = std::ftell(catalog);
                if (offset < 0 || static_cast<unsigned long>(offset) > UINT32_MAX ||
                    !appendOffset(static_cast<uint32_t>(offset)) ||
                    !names_.append(names_builder, entry->d_name) ||
                    !writeCatalogField(catalog, entry->d_name) ||
                    std::fputc('\t', catalog) == EOF ||
                    !writeCatalogField(catalog, full_path) ||
                    std::fputc('\n', catalog) == EOF) {
                    result = offsets_ ? ESP_FAIL : ESP_ERR_NO_MEM;
                    break;
                }
            }

            if ((++visited_entries & 31U) == 0) vTaskDelay(1);
        }
        closedir(directory);
        heap_caps_free(current);
    }
    freePending(pending);

    if (result == ESP_OK && (std::fflush(catalog) != 0 || fsync(fileno(catalog)) != 0)) {
        result = ESP_FAIL;
    }
    if (std::fclose(catalog) != 0 && result == ESP_OK) result = ESP_FAIL;
    if (result == ESP_OK) {
        std::remove(kCatalogPath);
        if (std::rename(kTemporaryCatalogPath, kCatalogPath) != 0) result = ESP_FAIL;
    }
    if (result == ESP_OK && names_builder.count != track_count_) result = ESP_FAIL;
    if (result == ESP_OK) {
        if (!names_.commit(names_builder)) {
            names_.discard(names_builder);
            result = ESP_ERR_NO_MEM;
        }
    } else {
        names_.discard(names_builder);
    }
    if (result != ESP_OK) {
        std::remove(kTemporaryCatalogPath);
        clearCatalog();
        ESP_LOGE(kTag, "scan failed: %s (errno=%d)", esp_err_to_name(result), errno);
        return result;
    }

    ESP_LOGI(kTag, "scan complete: %u audio files, %u filesystem entries",
             static_cast<unsigned>(track_count_), static_cast<unsigned>(visited_entries));
    return ESP_OK;
}

bool SdCard::trackAt(size_t index, Track& track) const {
    track = {};
    if (!mounted_ || index >= track_count_ || !offsets_) return false;
    hal::SharedSpiLock protocol_lock;
    if (board::kStrictSharedSpiTransactions && !protocol_lock.locked()) {
        return false;
    }
    FILE* file = std::fopen(kCatalogPath, "rb");
    if (!file) return false;
    bool success = false;
    char line[kNameCapacity + kPathCapacity + 2];
    if (std::fseek(file, static_cast<long>(offsets_[index]), SEEK_SET) == 0 &&
        std::fgets(line, sizeof(line), file)) {
        char* separator = std::strchr(line, '\t');
        if (separator) {
            *separator++ = '\0';
            char* end = std::strpbrk(separator, "\r\n");
            if (end) *end = '\0';
            if (line[0] && separator[0]) {
                std::snprintf(track.name, sizeof(track.name), "%s", line);
                std::snprintf(track.path, sizeof(track.path), "%s", separator);
                success = true;
            }
        }
    }
    std::fclose(file);
    return success;
}

} // namespace media

#endif  // FUSIONBEAT_HAS_SD
