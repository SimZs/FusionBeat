#include "net/edge_storage.h"
#include "net/default_media.h"

#include <algorithm>
#include <array>

#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_partition.h"

namespace {
constexpr char kTag[] = "fusionbeat_fs";
constexpr char kPartitionLabel[] = "spiffs";
constexpr size_t kBlankProbeBytes = 8192;

bool partitionIsErased() {
    const esp_partition_t* partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, kPartitionLabel);
    if (!partition) return false;

    std::array<uint8_t, 256> bytes{};
    const size_t probe_size =
        std::min(kBlankProbeBytes, static_cast<size_t>(partition->size));
    for (size_t offset = 0; offset < probe_size; offset += bytes.size()) {
        const size_t length = std::min(bytes.size(), probe_size - offset);
        if (esp_partition_read(partition, offset, bytes.data(), length) != ESP_OK) {
            return false;
        }
        if (!std::all_of(bytes.begin(), bytes.begin() + length,
                         [](uint8_t value) { return value == 0xFF; })) {
            return false;
        }
    }
    return probe_size > 0;
}
} // namespace

namespace net {

esp_err_t mountEdgeStorage() {
    if (esp_littlefs_mounted(kPartitionLabel)) {
        return installDefaultMediaIfNeeded();
    }
    const bool blank_partition = partitionIsErased();
    esp_vfs_littlefs_conf_t config{};
    config.base_path = "/edgefs";
    config.partition_label = kPartitionLabel;
    // Only a completely erased first-install partition may be formatted
    // automatically. A damaged filesystem is left untouched for recovery.
    config.format_if_mount_failed = blank_partition;
    if (blank_partition) {
        ESP_LOGI(kTag, "blank LittleFS partition detected; formatting first installation");
    }
    const esp_err_t err = esp_vfs_littlefs_register(&config);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "existing LittleFS mount failed: %s (not formatted)",
                 esp_err_to_name(err));
        return err;
    }
    return installDefaultMediaIfNeeded();
}

} // namespace net
