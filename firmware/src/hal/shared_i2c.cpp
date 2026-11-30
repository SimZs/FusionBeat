#include "hal/shared_i2c.h"

#include "hal/hardware_config.h"
#include "esp_check.h"
#include "esp_log.h"

namespace {
constexpr char kTag[] = "shared_i2c";
i2c_master_bus_handle_t bus = nullptr;
}

namespace hal {

esp_err_t beginSharedI2c() {
#if !FUSIONBEAT_HAS_I2C
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (bus) return ESP_OK;
    const i2c_master_bus_config_t config = {
        .i2c_port = static_cast<i2c_port_num_t>(board::kI2cPort),
        .sda_io_num = static_cast<gpio_num_t>(board::kI2cSda),
        .scl_io_num = static_cast<gpio_num_t>(board::kI2cScl),
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags = {.enable_internal_pullup = board::kI2cInternalPullups},
    };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&config, &bus), kTag, "create shared I2C");
    ESP_LOGI(kTag, "I2C%d ready on GPIO%d/GPIO%d", board::kI2cPort,
             board::kI2cSda, board::kI2cScl);
    return ESP_OK;
#endif
}

i2c_master_bus_handle_t sharedI2c() { return bus; }

} // namespace hal
