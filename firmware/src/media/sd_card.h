#pragma once

#include <cstddef>
#include <cstdint>

#include "esp_err.h"
#include "media/playlist_name_index.h"
#include "sdmmc_cmd.h"

namespace media {

// Native ESP-IDF SD/FAT adapter. The catalog deliberately contains no LVGL or
// playback objects, so the same data can feed the display, WebUI and controls.
class SdCard final {
public:
    static constexpr const char* kMountPoint = "/sdcard";
    static constexpr size_t kNameCapacity = 256;
    static constexpr size_t kPathCapacity = 768;

    struct Track {
        char name[kNameCapacity]{};
        char path[kPathCapacity]{};
    };

    SdCard() = default;
    ~SdCard();
    SdCard(const SdCard&) = delete;
    SdCard& operator=(const SdCard&) = delete;

    // Mounting never formats a failed card. User media is always preserved.
    esp_err_t mount();
    // Single, quiet probe used while waiting for a removed card to return.
    esp_err_t tryMount();
    void unmount();
    // Reads one harmless sector through the actual data path. Some SPI cards
    // do not answer CMD13 reliably even while block I/O is healthy.
    esp_err_t probe() const;

    // Rebuilds a private playlist from supported files. Directories containing
    // .nomedia are skipped, matching FusionEdge behaviour.
    esp_err_t scan();
    bool trackAt(size_t index, Track& track) const;

    bool mounted() const { return mounted_; }
    size_t trackCount() const { return track_count_; }
    const PlaylistNameIndex& nameIndex() const { return names_; }

private:
    static constexpr const char* kCatalogDirectory = "/sdcard/.fusionbeat";
    static constexpr const char* kCatalogPath = "/sdcard/.fusionbeat/playlist.tsv";
    static constexpr const char* kTemporaryCatalogPath =
        "/sdcard/.fusionbeat/playlist.tmp";

    bool appendOffset(uint32_t offset);
    void clearCatalog();
    esp_err_t mountWithAttempts(unsigned attempts, bool log_failures);

    sdmmc_card_t* card_ = nullptr;
    uint32_t* offsets_ = nullptr;
    size_t offsets_capacity_ = 0;
    size_t track_count_ = 0;
    bool mounted_ = false;
    bool owns_spi_bus_ = false;
    PlaylistNameIndex names_;
};

} // namespace media
