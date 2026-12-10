#include "audio/bluetooth_output_trim.h"
#include "audio/bluetooth_player.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "driver/i2s_std.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hal/hardware_config.h"

namespace {
constexpr char kTag[] = "fusionbeat_bt";
constexpr int64_t kStatusIntervalUs = 5000000;
constexpr int64_t kSettingsTimeoutUs = 3000000;
constexpr int64_t kSettingsVerifyDelayUs = 350000;
constexpr size_t kRxBytes = 2048;
constexpr size_t kSourceRingFrames = 16384;
constexpr size_t kSourcePrefillFrames = 8192;
constexpr size_t kSourceTargetFrames = 8192;
constexpr size_t kSourceBlockFrames = 256;
constexpr int64_t kSourceAudioEnableIntervalUs = 2000000;
constexpr int64_t kSourceAudioEnableResponseTimeoutUs = 1500000;
constexpr int64_t kSourceScanMarginUs = 3000000;
constexpr int64_t kSourceConnectTimeoutUs = 20000000;
constexpr int64_t kSourceReconnectDelayUs = 500000;
constexpr int64_t kSourceRadioWakeDelayUs = 500000;
constexpr int64_t kSourceSwitchDisconnectTimeoutUs = 7000000;
// PLIST profile bitmap: in Source mode the remote endpoint must provide the
// A2DP Sink service (speaker/headset). Phones and PCs paired while the module
// was in Sink mode advertise the opposite A2DP direction and must stay out of
// the Source device list.
constexpr uint16_t kA2dpSinkProfileBit = 1U << 6;
static_assert((kSourceRingFrames & (kSourceRingFrames - 1)) == 0);

bool supportedRate(uint32_t rate) {
    return rate == 44100 || rate == 48000 || rate == 88200 || rate == 96000;
}

bool validBluetoothAddress(const char* value) {
    if (!value || std::strlen(value) != 12) return false;
    for (size_t index = 0; index < 12; ++index) {
        if (!std::isxdigit(static_cast<unsigned char>(value[index]))) return false;
    }
    return true;
}

bool validBluetoothAlias(const char* value) {
    if (!value) return false;
    const size_t length = std::strlen(value);
    if (!length || length > 31) return false;
    for (size_t index = 0; index < length; ++index) {
        const unsigned char byte = static_cast<unsigned char>(value[index]);
        if (byte < 0x20 || byte == ',') return false;
    }
    return true;
}

uint32_t unsignedValue(const char* line) {
    const char* equals = line ? std::strchr(line, '=') : nullptr;
    return equals ? static_cast<uint32_t>(std::strtoul(equals + 1, nullptr, 10)) : 0;
}

uint32_t timeValueMs(const char* value, bool default_seconds) {
    if (!value) return 0;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(value, &end, 10);
    if (end && end[0] == 'm' && end[1] == 's') return static_cast<uint32_t>(parsed);
    if (end && end[0] == 's') return static_cast<uint32_t>(parsed * 1000UL);
    return default_seconds ? static_cast<uint32_t>(parsed * 1000UL)
                           : static_cast<uint32_t>(parsed);
}

template <size_t N>
bool replaceText(char (&target)[N], const char* value) {
    const char* source = value ? value : "";
    if (std::strncmp(target, source, N) == 0) return false;
    std::snprintf(target, N, "%s", source);
    return true;
}
} // namespace

namespace audio {

namespace {
bool roleConfigurationReady(BluetoothModuleRole role, int8_t i2s_config,
                            int8_t aux_config, int16_t avrcp_config) {
    if (role == BluetoothModuleRole::Source) {
        return aux_config == 3 && i2s_config == 3;
    }
    if (role == BluetoothModuleRole::Sink) {
        return i2s_config == 1 &&
               (avrcp_config < 0 || (avrcp_config & 1) != 0);
    }
    return false;
}
} // namespace

BluetoothPlayer::~BluetoothPlayer() {
#if FUSIONBEAT_HAS_BLUETOOTH
    stop();
    stopSourceRelay();
    stop_task_.store(true, std::memory_order_release);
    for (int attempt = 0; task_ && attempt < 100; ++attempt) {
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    deinitI2sRx();
    deinitI2sTx();
    heap_caps_free(source_pcm_ring_);
    source_pcm_ring_ = nullptr;
    if (ready()) uart_driver_delete(static_cast<uart_port_t>(board::kBtUartPort));
    if (state_gate_) vSemaphoreDelete(state_gate_);
    if (bridge_gate_) vSemaphoreDelete(bridge_gate_);
    if (tx_gate_) vSemaphoreDelete(tx_gate_);
    if (remote_command_queue_) vQueueDelete(remote_command_queue_);
#endif
}

esp_err_t BluetoothPlayer::begin() {
#if !FUSIONBEAT_HAS_BLUETOOTH
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (ready()) return ESP_OK;
    state_gate_ = xSemaphoreCreateMutex();
    bridge_gate_ = xSemaphoreCreateMutex();
    tx_gate_ = xSemaphoreCreateMutex();
    remote_command_queue_ = xQueueCreate(8, sizeof(BluetoothRemoteCommand));
    if (!state_gate_ || !bridge_gate_ || !tx_gate_ ||
        !remote_command_queue_) return ESP_ERR_NO_MEM;
    source_pcm_ring_ = static_cast<int16_t*>(heap_caps_malloc(
        kSourceRingFrames * 2 * sizeof(int16_t),
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!source_pcm_ring_) return ESP_ERR_NO_MEM;
    std::memset(source_pcm_ring_, 0,
                kSourceRingFrames * 2 * sizeof(int16_t));

    const uart_config_t uart_config = {
        .baud_rate = board::kBtUartBaud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .rx_flow_ctrl_thresh = 0,
        .source_clk = UART_SCLK_DEFAULT,
        .flags = {},
    };
    const auto port = static_cast<uart_port_t>(board::kBtUartPort);
    esp_err_t result = uart_param_config(port, &uart_config);
    if (result == ESP_OK) {
        result = uart_set_pin(port, board::kBtUartTx, board::kBtUartRx,
                              UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    }
    if (result == ESP_OK) result = uart_driver_install(port, 2048, 0, 0, nullptr, 0);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "UART init failed: %s", esp_err_to_name(result));
        return result;
    }
    uart_flush_input(port);

    if (!initI2sRx()) {
        uart_driver_delete(port);
        return ESP_FAIL;
    }

    snapshot_.available = true;
    snapshot_.state = BluetoothPlaybackState::Disconnected;
#if FUSIONBEAT_HAS_BLUETOOTH
    snapshot_.sample_rate_hz = board::kBtI2sSampleRate;
    snapshot_.bits_per_sample = board::kBtI2sBits;
#else
    snapshot_.sample_rate_hz = 48000;
    snapshot_.bits_per_sample = 16;
#endif
    snapshot_.revision = 1;
    ready_.store(true, std::memory_order_release);
    if (xTaskCreatePinnedToCore(taskEntry, "bt1058", 8192, this, 4,
                                &task_, 1) != pdPASS) {
        ready_.store(false, std::memory_order_release);
        i2s_del_channel(rx_);
        rx_ = nullptr;
        uart_driver_delete(port);
        return ESP_ERR_NO_MEM;
    }

    requestStatus();
    ESP_LOGI(kTag,
             "FSC-BT1058 (QCC5181) ready: UART%d TX=%d RX=%d baud=%d; I2S%d slave RX DATA=%d BCLK=%d LRCK=%d %lu Hz/%d-bit shift=%d",
             board::kBtUartPort, board::kBtUartTx, board::kBtUartRx,
             board::kBtUartBaud, board::kBtI2sPort, board::kBtI2sRxData,
             board::kBtI2sBclk, board::kBtI2sLrck,
             static_cast<unsigned long>(board::kBtI2sSampleRate),
             board::kBtI2sBits, board::kBtI2sSampleShift);
    return ESP_OK;
#endif
}

bool BluetoothPlayer::initI2sRx() {
#if !FUSIONBEAT_HAS_BLUETOOTH
    return false;
#else
    if (rx_) return true;
    deinitI2sTx();
    for (const int pin : {board::kBtI2sBclk, board::kBtI2sLrck,
                          board::kBtI2sRxData, board::kBtI2sTxData}) {
        gpio_reset_pin(static_cast<gpio_num_t>(pin));
        gpio_set_pull_mode(static_cast<gpio_num_t>(pin), GPIO_FLOATING);
    }
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(
        static_cast<i2s_port_t>(board::kBtI2sPort), I2S_ROLE_SLAVE);
    esp_err_t result = i2s_new_channel(&channel, nullptr, &rx_);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "I2S RX channel failed: %s", esp_err_to_name(result));
        return false;
    }

#if FUSIONBEAT_BT_I2S_BITS == 16
    i2s_std_slot_config_t slot = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
#else
    i2s_std_slot_config_t slot = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO);
#endif
    const i2s_std_config_t standard = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(board::kBtI2sSampleRate),
        .slot_cfg = slot,
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = static_cast<gpio_num_t>(board::kBtI2sBclk),
            .ws = static_cast<gpio_num_t>(board::kBtI2sLrck),
            .dout = I2S_GPIO_UNUSED,
            .din = static_cast<gpio_num_t>(board::kBtI2sRxData),
            .invert_flags = {},
        },
    };
    result = i2s_channel_init_std_mode(rx_, &standard);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "I2S RX mode failed: %s", esp_err_to_name(result));
        i2s_del_channel(rx_);
        rx_ = nullptr;
        return false;
    }
    return true;
#endif
}

void BluetoothPlayer::deinitI2sRx() {
#if FUSIONBEAT_HAS_BLUETOOTH
    if (!rx_) return;
    if (bridge_active_.exchange(false, std::memory_order_acq_rel)) {
        i2s_channel_disable(rx_);
    }
    i2s_del_channel(rx_);
    rx_ = nullptr;
#endif
}

bool BluetoothPlayer::initI2sTx() {
#if !FUSIONBEAT_HAS_BLUETOOTH
    return false;
#else
    if (source_tx_) return true;
    deinitI2sRx();
    for (const int pin : {board::kBtI2sBclk, board::kBtI2sLrck,
                          board::kBtI2sRxData, board::kBtI2sTxData}) {
        gpio_reset_pin(static_cast<gpio_num_t>(pin));
        gpio_set_pull_mode(static_cast<gpio_num_t>(pin), GPIO_FLOATING);
    }
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(
        static_cast<i2s_port_t>(board::kBtI2sPort), I2S_ROLE_MASTER);
    esp_err_t result = i2s_new_channel(&channel, &source_tx_, nullptr);
    if (result != ESP_OK) {
        source_tx_ = nullptr;
        ESP_LOGE(kTag, "I2S source TX channel failed: %s",
                 esp_err_to_name(result));
        return false;
    }
    const i2s_std_config_t standard = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(board::kBtI2sSampleRate),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = static_cast<gpio_num_t>(board::kBtI2sBclk),
            .ws = static_cast<gpio_num_t>(board::kBtI2sLrck),
            .dout = static_cast<gpio_num_t>(board::kBtI2sTxData),
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {},
        },
    };
    result = i2s_channel_init_std_mode(source_tx_, &standard);
    if (result == ESP_OK) result = i2s_channel_enable(source_tx_);
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "I2S source TX init failed: %s",
                 esp_err_to_name(result));
        i2s_del_channel(source_tx_);
        source_tx_ = nullptr;
        return false;
    }
    ESP_LOGI(kTag,
             "I2S source TX ready: DATA=%d BCLK=%d LRCK=%d 48 kHz/16-bit",
             board::kBtI2sTxData, board::kBtI2sBclk, board::kBtI2sLrck);
    return true;
#endif
}

void BluetoothPlayer::deinitI2sTx() {
#if FUSIONBEAT_HAS_BLUETOOTH
    if (!source_tx_) return;
    i2s_channel_disable(source_tx_);
    i2s_del_channel(source_tx_);
    source_tx_ = nullptr;
#endif
}

bool BluetoothPlayer::start(uint32_t output_epoch) {
#if !FUSIONBEAT_HAS_BLUETOOTH
    return false;
#else
    if (!ready()) return false;
    sink_requested_.store(true, std::memory_order_release);
    output_epoch_.store(output_epoch, std::memory_order_release);
    bridge_start_pending_.store(true, std::memory_order_release);
    // The BT1058 resamples the selected A2DP codec to its fixed I2S rate.
    // The codec's own sample rate is display information only.
    output_.setStreamRate(board::kBtI2sSampleRate);
    if (!requestRole(BluetoothModuleRole::Sink)) {
        bridge_start_pending_.store(false, std::memory_order_release);
        return false;
    }

    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const bool sink_ready = snapshot_.settings_ready &&
                            snapshot_.module_role == BluetoothModuleRole::Sink &&
                            !snapshot_.role_transitioning;
    xSemaphoreGive(state_gate_);
    return !sink_ready || enableBridge();
#endif
}

bool BluetoothPlayer::enableBridge() {
#if !FUSIONBEAT_HAS_BLUETOOTH
    return false;
#else
    if (!ready() ||
        !bridge_start_pending_.load(std::memory_order_acquire)) return false;
    if (!rx_ && !initI2sRx()) return false;
    if (xSemaphoreTake(bridge_gate_, pdMS_TO_TICKS(250)) != pdTRUE) return false;
    if (!bridge_active_.load(std::memory_order_relaxed)) {
        const esp_err_t result = i2s_channel_enable(rx_);
        if (result != ESP_OK) {
            ESP_LOGE(kTag, "I2S RX enable failed: %s", esp_err_to_name(result));
            xSemaphoreGive(bridge_gate_);
            return false;
        }
        bridge_active_.store(true, std::memory_order_release);
        xSemaphoreTake(state_gate_, portMAX_DELAY);
        snapshot_.bridge_active = true;
        ++snapshot_.revision;
        xSemaphoreGive(state_gate_);
        ESP_LOGI(kTag, "I2S bridge started: epoch=%lu",
                 static_cast<unsigned long>(
                     output_epoch_.load(std::memory_order_acquire)));
    }
    xSemaphoreGive(bridge_gate_);
    requestStreamInfo();
    return true;
#endif
}

void BluetoothPlayer::stop() {
#if FUSIONBEAT_HAS_BLUETOOTH
    sink_requested_.store(false, std::memory_order_release);
    bridge_start_pending_.store(false, std::memory_order_release);
    if (!bridge_gate_ || !bridge_active_.load(std::memory_order_acquire)) return;
    if (xSemaphoreTake(bridge_gate_, pdMS_TO_TICKS(500)) != pdTRUE) {
        ESP_LOGW(kTag, "I2S bridge stop timed out");
        return;
    }
    if (bridge_active_.exchange(false, std::memory_order_acq_rel)) {
        const esp_err_t result = i2s_channel_disable(rx_);
        if (result != ESP_OK) {
            ESP_LOGW(kTag, "I2S RX disable failed: %s", esp_err_to_name(result));
        }
        xSemaphoreTake(state_gate_, portMAX_DELAY);
        snapshot_.bridge_active = false;
        ++snapshot_.revision;
        xSemaphoreGive(state_gate_);
        ESP_LOGI(kTag, "I2S bridge stopped");
    }
    xSemaphoreGive(bridge_gate_);
#endif
}

void BluetoothPlayer::toggle() { sendAt("AT+PLAYPAUSE"); }
void BluetoothPlayer::play() { sendAt("AT+PLAY"); }
void BluetoothPlayer::pause() { sendAt("AT+PAUSE"); }
void BluetoothPlayer::next() { sendAt("AT+FORWARD"); }
void BluetoothPlayer::previous() { sendAt("AT+BACKWARD"); }
void BluetoothPlayer::requestStatus() { sendAt("AT+STAT"); }

bool BluetoothPlayer::requestRole(BluetoothModuleRole role) {
#if !FUSIONBEAT_HAS_BLUETOOTH
    (void)role;
    return false;
#else
    if (!ready() || !state_gate_ ||
        (role != BluetoothModuleRole::Sink &&
         role != BluetoothModuleRole::Source)) return false;
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const bool already_ready = snapshot_.settings_ready &&
                               snapshot_.module_role == role &&
                               !snapshot_.role_transitioning;
    const bool already_transitioning = snapshot_.role_transitioning &&
                                       snapshot_.requested_role == role;
    if (!already_ready && !already_transitioning) {
        requested_role_.store(role, std::memory_order_release);
        snapshot_.requested_role = role;
        snapshot_.role_transitioning = true;
        snapshot_.settings_ready = false;
        snapshot_.settings_busy = true;
        snapshot_.settings_last_ok = true;
        ++snapshot_.settings_revision;
        ++snapshot_.revision;
        role_request_revision_.fetch_add(1, std::memory_order_acq_rel);
        ESP_LOGI(kTag, "Bluetooth role requested: %s",
                 role == BluetoothModuleRole::Sink ? "sink/input"
                                                   : "source/output");
    }
    xSemaphoreGive(state_gate_);
    // The Bluetooth task is the sole owner of direction-specific I2S
    // teardown. It observes role_request_revision_ and stops the old path
    // before issuing MODCFG, avoiding concurrent channel deletion here.
    return true;
#endif
}

bool BluetoothPlayer::queueSettingsOperation(SettingsOperation operation) {
#if !FUSIONBEAT_HAS_BLUETOOTH
    (void)operation;
    return false;
#else
    if (!state_gate_ || !ready()) return false;
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const BluetoothModuleRole role = snapshot_.module_role;
    const bool sink_operation =
        operation == SettingsOperation::AliasStart ||
        operation == SettingsOperation::DiscoverableStart;
    const bool source_operation =
        operation == SettingsOperation::ForgetStart ||
        operation == SettingsOperation::ScanEnableStart ||
        operation == SettingsOperation::ScanStart ||
        operation == SettingsOperation::ConnectEnableStart ||
        operation == SettingsOperation::ConnectStart ||
        operation == SettingsOperation::DisconnectStart ||
        operation == SettingsOperation::RouteSetStart;
    const bool role_allows_operation =
        (!sink_operation && !source_operation &&
         role != BluetoothModuleRole::Unknown) ||
        (sink_operation && role == BluetoothModuleRole::Sink) ||
        (source_operation && role == BluetoothModuleRole::Source);
    const bool accepted = snapshot_.settings_ready && role_allows_operation &&
                          settings_operation_ == SettingsOperation::Idle;
    if (accepted) {
        if (operation == SettingsOperation::RefreshPairStart) {
            snapshot_.remote_rssi_available = false;
            snapshot_.remote_rssi_dbm = 0;
        }
        settings_operation_ = operation;
        settings_due_us_ = esp_timer_get_time();
        settings_deadline_us_ = 0;
        snapshot_.settings_busy = true;
        snapshot_.settings_last_ok = true;
        ++snapshot_.settings_revision;
        ++snapshot_.revision;
    }
    xSemaphoreGive(state_gate_);
    return accepted;
#endif
}

bool BluetoothPlayer::requestSettingsRefresh() {
    return queueSettingsOperation(SettingsOperation::RefreshPairStart);
}

bool BluetoothPlayer::setAlias(const char* alias) {
    if (!validBluetoothAlias(alias)) return false;
    std::snprintf(requested_alias_, sizeof(requested_alias_), "%s", alias);
    return queueSettingsOperation(SettingsOperation::AliasStart);
}

bool BluetoothPlayer::setDiscoverable(bool enabled) {
    requested_discoverable_ = enabled;
    return queueSettingsOperation(SettingsOperation::DiscoverableStart);
}

bool BluetoothPlayer::forgetPairedDevice(const char* address) {
    if (!validBluetoothAddress(address) || !state_gate_) return false;
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const bool connected = snapshot_.a2dp_status >= 3 && snapshot_.a2dp_status <= 5;
    const bool removing_active = connected &&
        (!snapshot_.connected_address[0] ||
         std::strcmp(snapshot_.connected_address, address) == 0);
    xSemaphoreGive(state_gate_);
    if (removing_active) return false;
    std::snprintf(requested_forget_address_, sizeof(requested_forget_address_),
                  "%s", address);
    return queueSettingsOperation(SettingsOperation::ForgetStart);
}

bool BluetoothPlayer::startSourceScan(uint8_t seconds) {
    requested_scan_seconds_ = std::clamp<uint8_t>(seconds, 3, 30);
    if (!state_gate_ || !ready()) return false;
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const bool radio_enabled = snapshot_.module_bluetooth_enabled > 0;
    xSemaphoreGive(state_gate_);
    // DAC-only routing powers down the QCC5181 radio.  It silently ignores
    // AT+SCAN in that state, so wake it for the operation.  The normal route
    // reconciler restores BTEN=0 after the scan when DAC-only is still active.
    return queueSettingsOperation(radio_enabled
        ? SettingsOperation::ScanStart
        : SettingsOperation::ScanEnableStart);
}

bool BluetoothPlayer::connectSourceDevice(const char* address) {
    if (!validBluetoothAddress(address) || !state_gate_ || !ready()) return false;

    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const bool source_ready = snapshot_.settings_ready &&
        snapshot_.module_role == BluetoothModuleRole::Source &&
        !snapshot_.role_transitioning;
    const bool idle = settings_operation_ == SettingsOperation::Idle;
    const bool connected = snapshot_.a2dp_status >= 3 &&
        snapshot_.a2dp_status <= 5;
    const bool radio_enabled = snapshot_.module_bluetooth_enabled > 0;
    if (!source_ready || !idle || snapshot_.a2dp_status == 2) {
        xSemaphoreGive(state_gate_);
        return false;
    }
    if (connected && snapshot_.connected_address[0] &&
        std::strcmp(snapshot_.connected_address, address) == 0) {
        xSemaphoreGive(state_gate_);
        return true;
    }
    // A speaker switch must never rely on the module replacing an existing
    // A2DP link implicitly. Preserve the current endpoint so the Bluetooth
    // task can disconnect it, verify the requested endpoint and roll back if
    // the target is unavailable.
    if (connected && !snapshot_.connected_address[0]) {
        xSemaphoreGive(state_gate_);
        ESP_LOGW(kTag,
                 "speaker switch rejected until active Source endpoint is identified");
        return false;
    }

    std::snprintf(requested_connect_address_,
                  sizeof(requested_connect_address_), "%s", address);
    source_switch_target_reported_ = false;
    source_switch_previous_reported_ = false;
    if (connected) {
        std::snprintf(source_switch_previous_address_,
                      sizeof(source_switch_previous_address_), "%s",
                      snapshot_.connected_address);
        std::snprintf(source_switch_previous_name_,
                      sizeof(source_switch_previous_name_), "%s",
                      snapshot_.source);
        settings_operation_ = SettingsOperation::SwitchDisconnectStart;
        ESP_LOGI(kTag, "speaker switch requested: %s -> %s",
                 source_switch_previous_address_, requested_connect_address_);
    } else {
        source_switch_previous_address_[0] = '\0';
        source_switch_previous_name_[0] = '\0';
        // A manual connection may start with the radio powered down.
        // Wake it before sending the selected speaker's address.
        settings_operation_ = radio_enabled
            ? SettingsOperation::ConnectStart
            : SettingsOperation::ConnectEnableStart;
    }
    settings_due_us_ = esp_timer_get_time();
    settings_deadline_us_ = 0;
    snapshot_.settings_busy = true;
    snapshot_.settings_last_ok = true;
    ++snapshot_.settings_revision;
    ++snapshot_.revision;
    xSemaphoreGive(state_gate_);
    return true;
}

bool BluetoothPlayer::disconnectSourceDevice() {
    return queueSettingsOperation(SettingsOperation::DisconnectStart);
}

void BluetoothPlayer::prepareOutputRoute(BluetoothOutputRoute route) {
    if (route != BluetoothOutputRoute::DacAndBluetooth &&
        route != BluetoothOutputRoute::DacOnly &&
        route != BluetoothOutputRoute::BluetoothOnly) {
        route = BluetoothOutputRoute::DacAndBluetooth;
    }
    output_route_.store(route, std::memory_order_release);
    if (state_gate_) {
        xSemaphoreTake(state_gate_, portMAX_DELAY);
        snapshot_.output_route = route;
        ++snapshot_.settings_revision;
        ++snapshot_.revision;
        xSemaphoreGive(state_gate_);
    }
}

bool BluetoothPlayer::setOutputRoute(BluetoothOutputRoute route) {
    if (route != BluetoothOutputRoute::DacAndBluetooth &&
        route != BluetoothOutputRoute::DacOnly &&
        route != BluetoothOutputRoute::BluetoothOnly) return false;
    prepareOutputRoute(route);
    if (!ready()) return true;
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const bool source_ready = snapshot_.settings_ready &&
        snapshot_.module_role == BluetoothModuleRole::Source &&
        !snapshot_.role_transitioning;
    xSemaphoreGive(state_gate_);
    if (source_ready) queueSettingsOperation(SettingsOperation::RouteSetStart);
    return true;
}

bool BluetoothPlayer::localOutputEnabled() const {
    if (output_route_.load(std::memory_order_acquire) !=
        BluetoothOutputRoute::BluetoothOnly) return true;
    const BluetoothModuleRole requested =
        requested_role_.load(std::memory_order_acquire);
    return requested == BluetoothModuleRole::Sink;
}

void BluetoothPlayer::copySnapshot(BluetoothSnapshot& destination) const {
    if (!state_gate_) {
        destination = {};
        return;
    }
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    destination = snapshot_;
    destination.pcm_dropped = pcm_drop_count_.load(std::memory_order_relaxed);
    destination.dac_underruns = output_.underrunCount();
    destination.dac_write_errors = output_.writeErrorCount();
    xSemaphoreGive(state_gate_);
}

bool BluetoothPlayer::popRemoteCommand(BluetoothRemoteCommand& command) {
#if !FUSIONBEAT_HAS_BLUETOOTH
    (void)command;
    return false;
#else
    return remote_command_queue_ &&
        xQueueReceive(remote_command_queue_, &command, 0) == pdTRUE;
#endif
}

void BluetoothPlayer::sendAt(const char* command) {
#if FUSIONBEAT_HAS_BLUETOOTH
    if (!command || !*command || !tx_gate_ || !ready()) return;
    if (xSemaphoreTake(tx_gate_, pdMS_TO_TICKS(100)) != pdTRUE) return;
    const auto port = static_cast<uart_port_t>(board::kBtUartPort);
    uart_write_bytes(port, command, std::strlen(command));
    uart_write_bytes(port, "\r\n", 2);
    xSemaphoreGive(tx_gate_);
    ESP_LOGD(kTag, "TX: %s", command);
#endif
}

void BluetoothPlayer::requestStreamInfo() {
    sendAt("AT+A2DPRES");
    sendAt("AT+I2SCFG");
    sendAt("AT+A2DPDEC");
}

void BluetoothPlayer::serviceStartupProbe(int64_t now_us) {
#if FUSIONBEAT_HAS_BLUETOOTH
    static constexpr const char* kQueries[] = {
        "AT",          "AT+VER",     "AT+MODCFG", "AT+NAME",
        "AT+BTEN",     "AT+PAIR",    "AT+PLIST",  "AT+I2SCFG",
        "AT+AUXCFG",   "AT+PROFILE", "AT+AVRCPCFG", "AT+STAT",
    };
    if (!startup_probe_active_) return;
    if (!next_startup_probe_us_) next_startup_probe_us_ = now_us + 250000;
    if (now_us < next_startup_probe_us_) return;

    if (startup_probe_step_ < sizeof(kQueries) / sizeof(kQueries[0])) {
        const char* command = kQueries[startup_probe_step_++];
        ESP_LOGI(kTag, "probe TX: %s", command);
        sendAt(command);
        next_startup_probe_us_ = now_us + 350000;
        return;
    }

    startup_probe_active_ = false;
    startup_probe_complete_ = true;
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const BluetoothModuleRole requested =
        requested_role_.load(std::memory_order_acquire);
    const bool role_ready = requested != BluetoothModuleRole::Unknown &&
        snapshot_.module_role == requested &&
        roleConfigurationReady(requested, snapshot_.module_i2s_config,
                               snapshot_.module_aux_config,
                               snapshot_.module_avrcp_config);
    snapshot_.settings_ready = role_ready;
    snapshot_.settings_busy = !role_ready &&
                              requested != BluetoothModuleRole::Unknown;
    snapshot_.role_transitioning = snapshot_.settings_busy;
    if (snapshot_.module_role == BluetoothModuleRole::Sink) {
        snapshot_.paired_device_count = 0;
        std::fill(std::begin(snapshot_.paired_devices),
                  std::end(snapshot_.paired_devices), BluetoothPairedDevice{});
    }
    ++snapshot_.settings_revision;
    ++snapshot_.revision;
    const char* role = snapshot_.module_role == BluetoothModuleRole::Sink
                           ? "sink/input"
                       : snapshot_.module_role == BluetoothModuleRole::Source
                           ? "source/output"
                           : "unknown";
    ESP_LOGI(kTag,
             "read-only probe complete: role=%s I2SCFG=%d AUXCFG=%d PROFILE=%ld AVRCPCFG=%d NAME=%s VER=%s",
             role, static_cast<int>(snapshot_.module_i2s_config),
             static_cast<int>(snapshot_.module_aux_config),
             static_cast<long>(snapshot_.module_profile),
             static_cast<int>(snapshot_.module_avrcp_config),
             snapshot_.module_name[0] ? snapshot_.module_name : "unknown",
             snapshot_.module_version[0] ? snapshot_.module_version : "unknown");
    xSemaphoreGive(state_gate_);
#else
    (void)now_us;
#endif
}

void BluetoothPlayer::restartStartupProbe(int64_t now_us, int64_t delay_us) {
#if FUSIONBEAT_HAS_BLUETOOTH
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    snapshot_.module_role = BluetoothModuleRole::Unknown;
    snapshot_.module_i2s_config = -1;
    snapshot_.module_aux_config = -1;
    snapshot_.module_discoverable = -1;
    snapshot_.module_bluetooth_enabled = -1;
    snapshot_.module_avrcp_config = -1;
    snapshot_.module_profile = -1;
    snapshot_.module_name[0] = '\0';
    snapshot_.module_version[0] = '\0';
    snapshot_.remote_rssi_available = false;
    snapshot_.remote_battery_available = false;
    snapshot_.remote_rssi_dbm = 0;
    snapshot_.remote_battery_percent = 0;
    snapshot_.settings_ready = false;
    snapshot_.settings_busy = snapshot_.role_transitioning;
    snapshot_.scanning = false;
    settings_operation_ = SettingsOperation::Idle;
    ++snapshot_.settings_revision;
    ++snapshot_.revision;
    xSemaphoreGive(state_gate_);
    startup_probe_step_ = 0;
    source_audio_enable_pending_ = false;
    source_audio_enable_deadline_us_ = 0;
    source_audio_path_ready_ = false;
    startup_probe_complete_ = false;
    startup_probe_active_ = true;
    next_startup_probe_us_ = now_us + delay_us;
#else
    (void)now_us;
    (void)delay_us;
#endif
}

void BluetoothPlayer::finishSettingsOperation(bool success) {
    settings_operation_ = SettingsOperation::Idle;
    settings_due_us_ = 0;
    settings_deadline_us_ = 0;
    snapshot_.settings_busy = false;
    snapshot_.settings_last_ok = success;
    source_switch_previous_address_[0] = '\0';
    source_switch_previous_name_[0] = '\0';
    source_switch_target_reported_ = false;
    source_switch_previous_reported_ = false;
    ++snapshot_.settings_revision;
    ++snapshot_.revision;
}

void BluetoothPlayer::handleSettingsTerminal(bool accepted, int64_t now_us) {
    switch (settings_operation_) {
    case SettingsOperation::WaitRefreshPair:
        if (!accepted) snapshot_.module_discoverable = -1;
        if (accepted &&
            snapshot_.module_role == BluetoothModuleRole::Source) {
            settings_operation_ = SettingsOperation::RefreshListStart;
            settings_due_us_ = now_us;
            settings_deadline_us_ = 0;
        } else if (accepted && snapshot_.a2dp_status >= 3 &&
                   snapshot_.a2dp_status <= 5 &&
                   snapshot_.connected_address[0]) {
            std::snprintf(rssi_probe_address_, sizeof(rssi_probe_address_),
                          "%s", snapshot_.connected_address);
            rssi_probe_matched_ = false;
            settings_operation_ = SettingsOperation::RemoteRssiStart;
            settings_due_us_ = now_us;
            settings_deadline_us_ = 0;
        } else {
            finishSettingsOperation(accepted);
        }
        break;
    case SettingsOperation::WaitRefreshList:
        if (accepted) {
            // Some QCC5181 firmware revisions omit the active A2DP endpoint
            // from PLIST while it is connected. A2DPDEV is authoritative, so
            // preserve that endpoint in the Source list even in this case.
            if (snapshot_.module_role == BluetoothModuleRole::Source &&
                snapshot_.connected_address[0]) {
                uint8_t target = paired_refresh_count_;
                for (uint8_t index = 0; index < paired_refresh_count_; ++index) {
                    if (std::strcmp(paired_refresh_[index].address,
                                    snapshot_.connected_address) == 0) {
                        target = index;
                        break;
                    }
                }
                if (target == paired_refresh_count_ &&
                    target < kBluetoothPairedDeviceLimit) {
                    ++paired_refresh_count_;
                }
                if (target < kBluetoothPairedDeviceLimit) {
                    const BluetoothPairedDevice* previous = nullptr;
                    for (uint8_t index = 0;
                         index < snapshot_.paired_device_count; ++index) {
                        if (std::strcmp(
                                snapshot_.paired_devices[index].address,
                                snapshot_.connected_address) == 0) {
                            previous = &snapshot_.paired_devices[index];
                            break;
                        }
                    }
                    BluetoothPairedDevice& active = paired_refresh_[target];
                    active.profile |= kA2dpSinkProfileBit;
                    std::snprintf(active.address, sizeof(active.address), "%s",
                                  snapshot_.connected_address);
                    if (!active.name[0]) {
                        const char* name = previous && previous->name[0]
                                               ? previous->name
                                               : snapshot_.source;
                        std::snprintf(active.name, sizeof(active.name), "%s",
                                      name && *name
                                          ? name
                                          : snapshot_.connected_address);
                    }
                }
            }
            snapshot_.paired_device_count = paired_refresh_count_;
            std::copy(std::begin(paired_refresh_), std::end(paired_refresh_),
                      std::begin(snapshot_.paired_devices));
            if (snapshot_.module_role == BluetoothModuleRole::Source &&
                snapshot_.a2dp_status >= 3 && snapshot_.a2dp_status <= 5 &&
                !snapshot_.connected_address[0]) {
                // After module boot QCC5181 can report A2DPSTAT=5 without
                // replaying A2DPDEV. EDGE identifies the live paired endpoint
                // by probing its RSSI; a negative value means an active link.
                rssi_probe_index_ = 0;
                rssi_probe_matched_ = false;
                rssi_probe_address_[0] = '\0';
                settings_operation_ = SettingsOperation::RssiProbeStart;
                settings_due_us_ = now_us;
                settings_deadline_us_ = 0;
                break;
            }
            if (snapshot_.a2dp_status >= 3 && snapshot_.a2dp_status <= 5 &&
                snapshot_.connected_address[0]) {
                std::snprintf(rssi_probe_address_,
                              sizeof(rssi_probe_address_), "%s",
                              snapshot_.connected_address);
                rssi_probe_matched_ = false;
                settings_operation_ = SettingsOperation::RemoteRssiStart;
                settings_due_us_ = now_us;
                settings_deadline_us_ = 0;
                break;
            }
        }
        finishSettingsOperation(accepted);
        break;
    case SettingsOperation::WaitRssiProbe:
        if (accepted && rssi_probe_matched_) {
            finishSettingsOperation(true);
        } else {
            settings_operation_ = SettingsOperation::RssiProbeStart;
            settings_due_us_ = now_us;
            settings_deadline_us_ = 0;
        }
        break;
    case SettingsOperation::WaitRemoteRssi:
        // RSSI is optional telemetry. A module/peer which does not expose it
        // must not make the complete Bluetooth settings refresh fail.
        finishSettingsOperation(true);
        break;
    case SettingsOperation::WaitAliasSet:
        if (!accepted) finishSettingsOperation(false);
        else {
            settings_operation_ = SettingsOperation::AliasVerifyStart;
            settings_due_us_ = now_us + kSettingsVerifyDelayUs;
            settings_deadline_us_ = 0;
        }
        break;
    case SettingsOperation::WaitAliasVerify:
        finishSettingsOperation(
            accepted && std::strcmp(snapshot_.module_name, requested_alias_) == 0);
        break;
    case SettingsOperation::WaitDiscoverableSet:
        if (!accepted) finishSettingsOperation(false);
        else {
            settings_operation_ = SettingsOperation::DiscoverableVerifyStart;
            settings_due_us_ = now_us + kSettingsVerifyDelayUs;
            settings_deadline_us_ = 0;
        }
        break;
    case SettingsOperation::WaitDiscoverableVerify:
        finishSettingsOperation(
            accepted && snapshot_.module_discoverable >= 0 &&
            ((snapshot_.module_discoverable != 0) == requested_discoverable_));
        break;
    case SettingsOperation::WaitForget:
        if (!accepted) finishSettingsOperation(false);
        else {
            settings_operation_ = SettingsOperation::RefreshListStart;
            settings_due_us_ = now_us;
            settings_deadline_us_ = 0;
        }
        break;
    case SettingsOperation::WaitScanEnable:
        if (!accepted) {
            finishSettingsOperation(false);
        } else {
            snapshot_.module_bluetooth_enabled = 1;
            settings_operation_ = SettingsOperation::ScanStart;
            settings_due_us_ = now_us + kSourceRadioWakeDelayUs;
            settings_deadline_us_ = 0;
            ++snapshot_.settings_revision;
            ++snapshot_.revision;
            ESP_LOGI(kTag, "Bluetooth radio enabled temporarily for Source scan");
        }
        break;
    case SettingsOperation::WaitScanCommand:
        if (!accepted) {
            snapshot_.scanning = false;
            finishSettingsOperation(false);
        } else {
            settings_operation_ = SettingsOperation::ScanActive;
            settings_deadline_us_ = now_us +
                static_cast<int64_t>(requested_scan_seconds_) * 1000000LL +
                kSourceScanMarginUs;
        }
        break;
    case SettingsOperation::WaitConnectEnable:
        if (!accepted) {
            finishSettingsOperation(false);
        } else {
            snapshot_.module_bluetooth_enabled = 1;
            settings_operation_ = SettingsOperation::ConnectStart;
            settings_due_us_ = now_us + kSourceRadioWakeDelayUs;
            settings_deadline_us_ = 0;
            ++snapshot_.settings_revision;
            ++snapshot_.revision;
            ESP_LOGI(kTag,
                     "Bluetooth radio enabled for Source pairing");
        }
        break;
    case SettingsOperation::WaitConnectCommand:
        if (!accepted) finishSettingsOperation(false);
        else {
            settings_operation_ = SettingsOperation::WaitConnect;
            settings_deadline_us_ = now_us + kSourceConnectTimeoutUs;
        }
        break;
    case SettingsOperation::WaitSwitchDisconnectCommand:
        if (!accepted && snapshot_.a2dp_status != 1) {
            ESP_LOGW(kTag,
                     "speaker switch aborted: current endpoint rejected disconnect");
            finishSettingsOperation(false);
        } else if (snapshot_.a2dp_status == 1) {
            settings_operation_ = SettingsOperation::SwitchConnectTargetStart;
            settings_due_us_ = now_us;
            settings_deadline_us_ = 0;
        } else {
            settings_operation_ = SettingsOperation::WaitSwitchDisconnect;
            settings_deadline_us_ = now_us + kSourceSwitchDisconnectTimeoutUs;
        }
        break;
    case SettingsOperation::WaitSwitchConnectTargetCommand:
        if (!accepted) {
            ESP_LOGW(kTag,
                     "selected speaker rejected connection; rolling back");
            settings_operation_ =
                SettingsOperation::SwitchRollbackDisconnectStart;
            settings_due_us_ = now_us;
            settings_deadline_us_ = 0;
        } else if (source_switch_target_reported_ &&
                   snapshot_.a2dp_status >= 3 &&
                   snapshot_.a2dp_status <= 5 &&
                   std::strcmp(snapshot_.connected_address,
                               requested_connect_address_) == 0) {
            ESP_LOGI(kTag, "speaker switch complete: %s",
                     requested_connect_address_);
            finishSettingsOperation(true);
        } else {
            settings_operation_ = SettingsOperation::WaitSwitchConnectTarget;
            settings_deadline_us_ = now_us + kSourceConnectTimeoutUs;
        }
        break;
    case SettingsOperation::WaitSwitchRollbackDisconnectCommand:
        if (!accepted && snapshot_.a2dp_status != 1) {
            ESP_LOGE(kTag,
                     "speaker switch rollback could not cancel target connection");
            finishSettingsOperation(false);
        } else if (snapshot_.a2dp_status == 1) {
            settings_operation_ = SettingsOperation::SwitchRestorePreviousStart;
            settings_due_us_ = now_us + kSourceReconnectDelayUs;
            settings_deadline_us_ = 0;
        } else {
            settings_operation_ =
                SettingsOperation::WaitSwitchRollbackDisconnect;
            settings_deadline_us_ = now_us + kSourceSwitchDisconnectTimeoutUs;
        }
        break;
    case SettingsOperation::WaitSwitchRestorePreviousCommand:
        if (!accepted) {
            ESP_LOGE(kTag,
                     "previous speaker rejected automatic rollback connection");
            finishSettingsOperation(false);
        } else if (source_switch_previous_reported_ &&
                   snapshot_.a2dp_status >= 3 &&
                   snapshot_.a2dp_status <= 5 &&
                   std::strcmp(snapshot_.connected_address,
                               source_switch_previous_address_) == 0) {
            ESP_LOGW(kTag,
                     "selected speaker unavailable; previous speaker restored: %s",
                     source_switch_previous_address_);
            finishSettingsOperation(false);
        } else {
            settings_operation_ = SettingsOperation::WaitSwitchRestorePrevious;
            settings_deadline_us_ = now_us + kSourceConnectTimeoutUs;
        }
        break;
    case SettingsOperation::WaitDisconnectCommand:
        if (!accepted) finishSettingsOperation(false);
        else {
            settings_operation_ = SettingsOperation::WaitDisconnect;
            settings_deadline_us_ = now_us + kSourceConnectTimeoutUs;
        }
        break;
    case SettingsOperation::WaitRouteSet:
        if (!accepted) finishSettingsOperation(false);
        else {
            settings_operation_ = SettingsOperation::RouteVerifyStart;
            settings_due_us_ = now_us + kSettingsVerifyDelayUs;
            settings_deadline_us_ = 0;
        }
        break;
    case SettingsOperation::WaitRouteVerify: {
        const bool desired = output_route_.load(std::memory_order_acquire) !=
            BluetoothOutputRoute::DacOnly;
        const bool verified = accepted &&
            snapshot_.module_bluetooth_enabled >= 0 &&
            ((snapshot_.module_bluetooth_enabled != 0) == desired);
        // BTEN=1 powers the radio back up, but the QCC5181 firmware does not
        // consistently restart AUTOCONN. EDGE explicitly reconnects the last
        // A2DP endpoint with the documented address-less command as well.
        if (verified && desired &&
            (snapshot_.a2dp_status < 2 || snapshot_.a2dp_status > 5)) {
            settings_operation_ = SettingsOperation::ReconnectStart;
            settings_due_us_ = now_us + kSourceReconnectDelayUs;
            settings_deadline_us_ = 0;
            ESP_LOGI(kTag,
                     "Bluetooth enabled; last Source speaker reconnect scheduled");
        } else {
            finishSettingsOperation(verified);
        }
        break;
    }
    case SettingsOperation::WaitReconnectCommand:
        if (!accepted) finishSettingsOperation(false);
        else {
            settings_operation_ = SettingsOperation::WaitReconnect;
            settings_deadline_us_ = now_us + kSourceConnectTimeoutUs;
        }
        break;
    default:
        break;
    }
}

void BluetoothPlayer::serviceSettingsOperation(int64_t now_us) {
#if FUSIONBEAT_HAS_BLUETOOTH
    char command[72]{};
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    // The module has one untagged terminal-response channel.  Never start a
    // settings transaction while AT+A2DPAUDIO is waiting for its OK/ERROR.
    if (source_audio_enable_pending_) {
        xSemaphoreGive(state_gate_);
        return;
    }
    if (settings_operation_ == SettingsOperation::Idle) {
        xSemaphoreGive(state_gate_);
        return;
    }
    if (settings_deadline_us_ && now_us >= settings_deadline_us_) {
        if (settings_operation_ == SettingsOperation::WaitRssiProbe) {
            ESP_LOGW(kTag, "Source RSSI probe timed out for %s",
                     rssi_probe_address_);
            settings_operation_ = SettingsOperation::RssiProbeStart;
            settings_due_us_ = now_us;
            settings_deadline_us_ = 0;
            xSemaphoreGive(state_gate_);
            return;
        }
        if (settings_operation_ == SettingsOperation::WaitRemoteRssi) {
            ESP_LOGW(kTag, "active Bluetooth RSSI query timed out for %s",
                     rssi_probe_address_);
            snapshot_.remote_rssi_available = false;
            snapshot_.remote_rssi_dbm = 0;
            finishSettingsOperation(true);
            xSemaphoreGive(state_gate_);
            return;
        }
        if (settings_operation_ ==
                SettingsOperation::WaitSwitchConnectTargetCommand ||
            settings_operation_ ==
                SettingsOperation::WaitSwitchConnectTarget) {
            ESP_LOGW(kTag,
                     "selected speaker did not connect; starting rollback to %s",
                     source_switch_previous_address_);
            settings_operation_ =
                SettingsOperation::SwitchRollbackDisconnectStart;
            settings_due_us_ = now_us;
            settings_deadline_us_ = 0;
            xSemaphoreGive(state_gate_);
            return;
        }
        if (settings_operation_ == SettingsOperation::ScanActive) {
            // Some QCC5181 firmware revisions do not emit +SCAN=E.  Reaching
            // the requested scan window is therefore a normal successful
            // completion, not a settings failure.  Keep controls locked until
            // this point, then stop discovery and publish the collected rows.
            snapshot_.scanning = false;
            std::snprintf(command, sizeof(command), "AT+SCAN=0");
            ESP_LOGI(kTag, "Bluetooth scan window complete: %u device(s)",
                     static_cast<unsigned>(snapshot_.scan_device_count));
            finishSettingsOperation(true);
            xSemaphoreGive(state_gate_);
            sendAt(command);
            return;
        }
        ESP_LOGW(kTag, "Bluetooth settings command timed out (state=%u)",
                 static_cast<unsigned>(settings_operation_));
        finishSettingsOperation(false);
        xSemaphoreGive(state_gate_);
        if (command[0]) sendAt(command);
        return;
    }
    if (now_us < settings_due_us_) {
        xSemaphoreGive(state_gate_);
        return;
    }

    switch (settings_operation_) {
    case SettingsOperation::RefreshPairStart:
        std::snprintf(command, sizeof(command), "AT+DEVSTAT");
        settings_operation_ = SettingsOperation::WaitRefreshPair;
        break;
    case SettingsOperation::RefreshListStart:
        paired_refresh_count_ = 0;
        std::fill(std::begin(paired_refresh_), std::end(paired_refresh_),
                  BluetoothPairedDevice{});
        std::snprintf(command, sizeof(command), "AT+PLIST");
        settings_operation_ = SettingsOperation::WaitRefreshList;
        break;
    case SettingsOperation::RssiProbeStart: {
        while (rssi_probe_index_ < snapshot_.paired_device_count &&
               snapshot_.paired_devices[rssi_probe_index_].profile != 0 &&
               (snapshot_.paired_devices[rssi_probe_index_].profile &
                kA2dpSinkProfileBit) == 0) {
            ++rssi_probe_index_;
        }
        if (rssi_probe_index_ >= snapshot_.paired_device_count) {
            ESP_LOGW(kTag,
                     "connected Source speaker could not be identified by RSSI");
            finishSettingsOperation(true);
            break;
        }
        const BluetoothPairedDevice& candidate =
            snapshot_.paired_devices[rssi_probe_index_++];
        std::snprintf(rssi_probe_address_, sizeof(rssi_probe_address_), "%s",
                      candidate.address);
        rssi_probe_matched_ = false;
        std::snprintf(command, sizeof(command), "AT+RSSI=%s",
                      rssi_probe_address_);
        settings_operation_ = SettingsOperation::WaitRssiProbe;
        break;
    }
    case SettingsOperation::RemoteRssiStart:
        if (!rssi_probe_address_[0]) {
            finishSettingsOperation(true);
            break;
        }
        rssi_probe_matched_ = false;
        std::snprintf(command, sizeof(command), "AT+RSSI=%s",
                      rssi_probe_address_);
        settings_operation_ = SettingsOperation::WaitRemoteRssi;
        break;
    case SettingsOperation::AliasStart:
        std::snprintf(command, sizeof(command), "AT+NAME=%s,0", requested_alias_);
        settings_operation_ = SettingsOperation::WaitAliasSet;
        break;
    case SettingsOperation::AliasVerifyStart:
        std::snprintf(command, sizeof(command), "AT+NAME");
        settings_operation_ = SettingsOperation::WaitAliasVerify;
        break;
    case SettingsOperation::DiscoverableStart:
        std::snprintf(command, sizeof(command), "AT+PAIR=%u",
                      requested_discoverable_ ? 1U : 0U);
        settings_operation_ = SettingsOperation::WaitDiscoverableSet;
        break;
    case SettingsOperation::DiscoverableVerifyStart:
        std::snprintf(command, sizeof(command), "AT+DEVSTAT");
        settings_operation_ = SettingsOperation::WaitDiscoverableVerify;
        break;
    case SettingsOperation::ForgetStart:
        std::snprintf(command, sizeof(command), "AT+PLIST=%s",
                      requested_forget_address_);
        settings_operation_ = SettingsOperation::WaitForget;
        break;
    case SettingsOperation::ScanEnableStart:
        std::snprintf(command, sizeof(command), "AT+BTEN=1");
        settings_operation_ = SettingsOperation::WaitScanEnable;
        break;
    case SettingsOperation::ScanStart:
        snapshot_.scan_device_count = 0;
        snapshot_.scanning = true;
        std::fill(std::begin(snapshot_.scan_devices),
                  std::end(snapshot_.scan_devices), BluetoothScanDevice{});
        ++snapshot_.settings_revision;
        ++snapshot_.revision;
        std::snprintf(command, sizeof(command), "AT+SCAN=1,%u",
                      static_cast<unsigned>(requested_scan_seconds_));
        settings_operation_ = SettingsOperation::WaitScanCommand;
        break;
    case SettingsOperation::ConnectEnableStart:
        std::snprintf(command, sizeof(command), "AT+BTEN=1");
        settings_operation_ = SettingsOperation::WaitConnectEnable;
        break;
    case SettingsOperation::ConnectStart:
        std::snprintf(command, sizeof(command), "AT+A2DPCONN=%s",
                      requested_connect_address_);
        settings_operation_ = SettingsOperation::WaitConnectCommand;
        break;
    case SettingsOperation::SwitchDisconnectStart:
        std::snprintf(command, sizeof(command), "AT+A2DPDISC");
        settings_operation_ = SettingsOperation::WaitSwitchDisconnectCommand;
        ESP_LOGI(kTag,
                 "disconnecting current speaker before one-click switch");
        break;
    case SettingsOperation::SwitchConnectTargetStart:
        source_switch_target_reported_ = false;
        std::snprintf(command, sizeof(command), "AT+A2DPCONN=%s",
                      requested_connect_address_);
        settings_operation_ =
            SettingsOperation::WaitSwitchConnectTargetCommand;
        ESP_LOGI(kTag, "connecting selected speaker: %s",
                 requested_connect_address_);
        break;
    case SettingsOperation::SwitchRollbackDisconnectStart:
        std::snprintf(command, sizeof(command), "AT+A2DPDISC");
        settings_operation_ =
            SettingsOperation::WaitSwitchRollbackDisconnectCommand;
        ESP_LOGW(kTag, "cancelling failed target before restoring %s",
                 source_switch_previous_address_);
        break;
    case SettingsOperation::SwitchRestorePreviousStart:
        source_switch_previous_reported_ = false;
        std::snprintf(command, sizeof(command), "AT+A2DPCONN=%s",
                      source_switch_previous_address_);
        settings_operation_ =
            SettingsOperation::WaitSwitchRestorePreviousCommand;
        ESP_LOGW(kTag, "restoring previous speaker: %s",
                 source_switch_previous_address_);
        break;
    case SettingsOperation::DisconnectStart:
        std::snprintf(command, sizeof(command), "AT+A2DPDISC");
        settings_operation_ = SettingsOperation::WaitDisconnectCommand;
        break;
    case SettingsOperation::RouteSetStart:
        std::snprintf(command, sizeof(command), "AT+BTEN=%u",
                      output_route_.load(std::memory_order_acquire) ==
                              BluetoothOutputRoute::DacOnly
                          ? 0U : 1U);
        settings_operation_ = SettingsOperation::WaitRouteSet;
        break;
    case SettingsOperation::RouteVerifyStart:
        std::snprintf(command, sizeof(command), "AT+BTEN");
        settings_operation_ = SettingsOperation::WaitRouteVerify;
        break;
    case SettingsOperation::ReconnectStart:
        std::snprintf(command, sizeof(command), "AT+A2DPCONN");
        settings_operation_ = SettingsOperation::WaitReconnectCommand;
        ESP_LOGI(kTag, "reconnecting the last paired Source speaker");
        break;
    default:
        break;
    }
    if (command[0]) settings_deadline_us_ = now_us + kSettingsTimeoutUs;
    xSemaphoreGive(state_gate_);
    if (command[0]) {
        ESP_LOGI(kTag, "settings TX: %s", command);
        sendAt(command);
    }
#else
    (void)now_us;
#endif
}

void BluetoothPlayer::handlePairedListEntry(const char* value) {
    if (!value || !*value || std::strcmp(value, "E") == 0 ||
        settings_operation_ != SettingsOperation::WaitRefreshList) return;

    char record[160]{};
    std::snprintf(record, sizeof(record), "%s", value);
    std::array<char*, 6> fields{};
    size_t field_count = 0;
    char* cursor = record;
    while (cursor && field_count < fields.size()) {
        fields[field_count++] = cursor;
        char* comma = std::strchr(cursor, ',');
        if (!comma) break;
        *comma = '\0';
        cursor = comma + 1;
    }
    size_t address_field = field_count;
    for (size_t index = 0; index < field_count; ++index) {
        if (validBluetoothAddress(fields[index])) {
            address_field = index;
            break;
        }
    }
    if (address_field == field_count) return;

    BluetoothPairedDevice device{};
    std::snprintf(device.address, sizeof(device.address), "%s",
                  fields[address_field]);
    if (address_field >= 2) {
        device.profile = static_cast<uint16_t>(
            std::strtoul(fields[address_field - 1], nullptr, 10));
    }
    const char* name = address_field + 1 < field_count
                           ? fields[address_field + 1] : device.address;
    std::snprintf(device.name, sizeof(device.name), "%s",
                  name && *name ? name : device.address);

    if (snapshot_.module_role == BluetoothModuleRole::Source &&
        device.profile != 0 &&
        (device.profile & kA2dpSinkProfileBit) == 0) {
        ESP_LOGI(kTag,
                 "paired device ignored in Source list: profile=%u address=%s name=%s",
                 static_cast<unsigned>(device.profile), device.address,
                 device.name);
        return;
    }

    for (uint8_t index = 0; index < paired_refresh_count_; ++index) {
        if (std::strcmp(paired_refresh_[index].address, device.address) == 0) {
            paired_refresh_[index] = device;
            return;
        }
    }
    if (paired_refresh_count_ < kBluetoothPairedDeviceLimit) {
        paired_refresh_[paired_refresh_count_++] = device;
    }
}

void BluetoothPlayer::handleScanResult(const char* value) {
    if (!value || !*value ||
        settings_operation_ != SettingsOperation::ScanActive) return;

    char fields[5][16]{};
    const char* cursor = value;
    for (size_t field = 0; field < 5; ++field) {
        const char* comma = std::strchr(cursor, ',');
        if (!comma) return;
        const size_t length = std::min<size_t>(
            static_cast<size_t>(comma - cursor), sizeof(fields[field]) - 1);
        std::memcpy(fields[field], cursor, length);
        fields[field][length] = '\0';
        cursor = comma + 1;
    }
    if (std::strtoul(fields[1], nullptr, 10) != 2 ||
        !validBluetoothAddress(fields[2])) return;

    const long parsed_rssi = std::strtol(fields[3], nullptr, 10);
    const size_t reported_name = std::strtoul(fields[4], nullptr, 10);
    const size_t available_name = std::strlen(cursor);
    uint32_t class_of_device = 0;
    bool class_of_device_known = false;
    if (reported_name <= available_name) {
        const char* class_field = cursor + reported_name;
        if (*class_field == ',' && std::strlen(class_field + 1) >= 6) {
            char class_text[7]{};
            std::memcpy(class_text, class_field + 1, 6);
            char* class_end = nullptr;
            class_of_device = std::strtoul(class_text, &class_end, 16);
            class_of_device_known = class_end == class_text + 6;
        }
    }
    if (class_of_device_known) {
        const uint8_t major_device_class = static_cast<uint8_t>(
            (class_of_device >> 8) & 0x1fU);
        // Audio/Video is major class 0x04. Class 0 is uncategorized and kept
        // for older speakers; definite phones and computers are not valid
        // A2DP Sink targets for this Source list.
        if (major_device_class != 0 && major_device_class != 0x04) {
            ESP_LOGI(kTag,
                     "scan device ignored: %s COD=%06lX major=%u (not audio output)",
                     fields[2], static_cast<unsigned long>(class_of_device),
                     static_cast<unsigned>(major_device_class));
            return;
        }
    }
    const size_t name_length = std::min({
        reported_name, available_name,
        sizeof(snapshot_.scan_devices[0].name) - 1});

    uint8_t target = snapshot_.scan_device_count;
    for (uint8_t index = 0; index < snapshot_.scan_device_count; ++index) {
        if (std::strcmp(snapshot_.scan_devices[index].address,
                        fields[2]) == 0) {
            target = index;
            break;
        }
    }
    if (target == snapshot_.scan_device_count) {
        if (target >= kBluetoothScanDeviceLimit) return;
        ++snapshot_.scan_device_count;
    }
    BluetoothScanDevice& device = snapshot_.scan_devices[target];
    std::snprintf(device.address, sizeof(device.address), "%s", fields[2]);
    device.rssi_dbm = static_cast<int16_t>(
        std::clamp<long>(parsed_rssi, -127, 0));
    if (name_length) {
        std::memcpy(device.name, cursor, name_length);
        device.name[name_length] = '\0';
    } else {
        std::snprintf(device.name, sizeof(device.name), "%s", device.address);
    }
    ++snapshot_.settings_revision;
    ++snapshot_.revision;
    if (class_of_device_known) {
        ESP_LOGI(kTag, "scan device: %s RSSI=%d name=%s COD=%06lX",
                 device.address, static_cast<int>(device.rssi_dbm), device.name,
                 static_cast<unsigned long>(class_of_device));
    } else {
        ESP_LOGI(kTag, "scan device: %s RSSI=%d name=%s COD=unknown",
                 device.address, static_cast<int>(device.rssi_dbm), device.name);
    }
}

void BluetoothPlayer::pushPcm(const int16_t* stereo, size_t frames,
                              uint32_t sample_rate_hz) {
    if (!stereo || !frames || !source_pcm_ring_ ||
        !source_relay_enabled_.load(std::memory_order_acquire)) return;
    if (sample_rate_hz < 8000 || sample_rate_hz > 96000) return;
    if (source_input_rate_.exchange(sample_rate_hz,
                                    std::memory_order_acq_rel) != sample_rate_hz) {
        source_rate_revision_.fetch_add(1, std::memory_order_acq_rel);
    }

    const uint32_t write =
        source_pcm_write_frame_.load(std::memory_order_relaxed);
    const uint32_t read =
        source_pcm_read_frame_.load(std::memory_order_acquire);
    const uint32_t used = std::min<uint32_t>(write - read,
                                             kSourceRingFrames);
    const size_t accepted = std::min<size_t>(frames,
                                             kSourceRingFrames - used);
    constexpr uint32_t mask = kSourceRingFrames - 1;
    for (size_t index = 0; index < accepted; ++index) {
        const uint32_t target =
            (write + static_cast<uint32_t>(index)) & mask;
        source_pcm_ring_[target * 2] = stereo[index * 2];
        source_pcm_ring_[target * 2 + 1] = stereo[index * 2 + 1];
    }
    if (accepted < frames) {
        source_dropped_frames_.fetch_add(static_cast<uint32_t>(frames - accepted),
                                         std::memory_order_relaxed);
    }
    if (accepted) {
        source_pcm_write_frame_.store(
            write + static_cast<uint32_t>(accepted),
            std::memory_order_release);
    }
}

uint32_t BluetoothPlayer::sourceBufferedFrames() const {
    const uint32_t write =
        source_pcm_write_frame_.load(std::memory_order_acquire);
    const uint32_t read =
        source_pcm_read_frame_.load(std::memory_order_acquire);
    return std::min<uint32_t>(write - read, kSourceRingFrames);
}

bool BluetoothPlayer::popSourcePcm(int16_t* output, size_t output_frames,
                                   bool native_rate, uint32_t step_q16,
                                   uint32_t& phase_q16, int& applied_slip) {
    if (!output || !output_frames || !step_q16) return false;
    const uint32_t read =
        source_pcm_read_frame_.load(std::memory_order_relaxed);
    const uint32_t write =
        source_pcm_write_frame_.load(std::memory_order_acquire);
    const uint32_t available = std::min<uint32_t>(write - read,
                                                  kSourceRingFrames);
    constexpr uint32_t mask = kSourceRingFrames - 1;
    const auto frame = [&](uint32_t offset) {
        return source_pcm_ring_ + 2 * ((read + offset) & mask);
    };
    if (native_rate) {
        // Independent I2S clocks: outside the deadband consume one extra/fewer
        // stereo frame, spreading the transition over the block to avoid a click.
        const int slip = available > kSourceTargetFrames + 2048 ? 1 :
                         available < kSourceTargetFrames - 2048 ? -1 : 0;
        const uint32_t consume = static_cast<uint32_t>(output_frames + slip);
        if (available < consume || consume == 0) return false;
        applied_slip = slip;
        if (!slip) {
            const size_t first = std::min<size_t>(output_frames, kSourceRingFrames - (read & mask));
            std::memcpy(output, frame(0), first * 2 * sizeof(*output));
            std::memcpy(output + first * 2, frame(first), (output_frames - first) * 2 * sizeof(*output));
        } else {
            for (size_t i = 0; i < output_frames; ++i) {
                const auto* a = frame(std::min<size_t>(i, consume - 1));
                const auto* b = frame(slip > 0 ? i + 1 : (i ? i - 1 : 0));
                for (int ch = 0; ch < 2; ++ch) {
                    const int weight = static_cast<int>(i + 1);
                    output[2 * i + ch] = a[ch] + (b[ch] - a[ch]) * weight / static_cast<int>(output_frames);
                }
            }
        }
        source_pcm_read_frame_.store(read + consume, std::memory_order_release);
        phase_q16 = 0;
        return true;
    }

    const uint64_t end = uint64_t(phase_q16) + uint64_t(step_q16) * output_frames;
    const uint32_t last = (end - step_q16) >> 16;
    if (available < std::max<uint32_t>(last + 3, end >> 16)) return false;
    uint64_t phase = phase_q16;
    for (size_t i = 0; i < output_frames; ++i, phase += step_q16) {
        const uint32_t offset = phase >> 16;
        const auto* prev = frame(offset ? offset - 1 : 0);
        const auto* left = frame(offset);
        const auto* right = frame(offset + 1);
        const auto* next = frame(offset + 2);
        const float t = (phase & 0xffff) * (1.0f / 65536.0f);
        for (int ch = 0; ch < 2; ++ch) {
            const int a = prev[ch], b = left[ch], c = right[ch], d = next[ch];
            const float sample = b + 0.5f * t * ((c - a) + t * ((2*a - 5*b + 4*c - d)
                                                          + t * (3*(b - c) + d - a)));
            output[2*i + ch] = static_cast<int16_t>(std::clamp(sample, -32768.0f, 32767.0f));
        }
    }
    // Keep the left neighbour in the ring for the first interpolation of the next block.
    const uint32_t whole = end >> 16;
    const uint32_t release = whole ? whole - 1 : 0;
    phase_q16 = static_cast<uint32_t>(end - (uint64_t(release) << 16));
    source_pcm_read_frame_.store(read + release, std::memory_order_release);
    return true;
}

bool BluetoothPlayer::startSourceRelay() {
#if !FUSIONBEAT_HAS_BLUETOOTH
    return false;
#else
    if (source_relay_task_) return true;
    if (!source_pcm_ring_ || !initI2sTx()) return false;
    source_pcm_read_frame_.store(0, std::memory_order_relaxed);
    source_pcm_write_frame_.store(0, std::memory_order_relaxed);
    source_relay_stop_.store(false, std::memory_order_release);
    source_relay_fault_.store(false, std::memory_order_release);
    source_relay_enabled_.store(true, std::memory_order_release);
    // Feed the independent BT I2S clock from the audio core. A busy HTTPS
    // reader on core 0 can otherwise starve TX until the mirror ring overflows.
    constexpr int relayCore = 1;
    constexpr int relayPriority = 6; // Above DAC output (5); I2S writes block.
    if (xTaskCreatePinnedToCore(sourceRelayTaskEntry, "bt_source_pcm", 4096,
                                this, relayPriority, &source_relay_task_, relayCore) != pdPASS) {
        source_relay_enabled_.store(false, std::memory_order_release);
        source_relay_task_ = nullptr;
        deinitI2sTx();
        return false;
    }
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    snapshot_.source_relay_active = true;
    ++snapshot_.revision;
    xSemaphoreGive(state_gate_);
    ESP_LOGI(kTag, "Bluetooth source PCM relay started");
    return true;
#endif
}

void BluetoothPlayer::stopSourceRelay() {
#if FUSIONBEAT_HAS_BLUETOOTH
    source_relay_enabled_.store(false, std::memory_order_release);
    if (source_relay_task_) {
        source_relay_stop_.store(true, std::memory_order_release);
        for (int attempt = 0; source_relay_task_ && attempt < 500; ++attempt) {
            vTaskDelay(pdMS_TO_TICKS(2));
        }
    }
    deinitI2sTx();
    source_pcm_read_frame_.store(0, std::memory_order_relaxed);
    source_pcm_write_frame_.store(0, std::memory_order_relaxed);
    if (state_gate_) {
        xSemaphoreTake(state_gate_, portMAX_DELAY);
        if (snapshot_.source_relay_active) {
            snapshot_.source_relay_active = false;
            ++snapshot_.revision;
        }
        xSemaphoreGive(state_gate_);
    }
#endif
}

void BluetoothPlayer::sourceRelayTaskEntry(void* context) {
    static_cast<BluetoothPlayer*>(context)->sourceRelayRun();
}

void BluetoothPlayer::sourceRelayRun() {
#if FUSIONBEAT_HAS_BLUETOOTH
    std::array<int16_t, kSourceBlockFrames * 2> pcm{};
    uint32_t phase_q16 = 0;
    int previous_gain = btTrimGainQ14(bluetoothOutputTrimDb.load());
    uint32_t seen_rate_revision = source_rate_revision_.load();
    bool primed = false;
    uint32_t blocks = 0;
    uint32_t rebuffer = 0;
    uint32_t min_buffered = kSourceRingFrames;
    uint32_t max_buffered = 0;
    uint32_t extra_frames = 0, repeated_frames = 0;
    int64_t last_write_us = 0, max_write_gap_us = 0;
    uint32_t write_errors = 0;
    uint8_t consecutive_write_errors = 0;
    int64_t next_log = esp_timer_get_time() + kStatusIntervalUs;
    while (!source_relay_stop_.load(std::memory_order_acquire)) {
        const uint32_t rate_revision = source_rate_revision_.load(
            std::memory_order_acquire);
        if (rate_revision != seen_rate_revision) {
            seen_rate_revision = rate_revision;
            source_pcm_read_frame_.store(
                source_pcm_write_frame_.load(std::memory_order_acquire),
                std::memory_order_release);
            phase_q16 = 0;
            primed = false;
        }
        const uint32_t buffered = sourceBufferedFrames();
        min_buffered = std::min(min_buffered, buffered);
        max_buffered = std::max(max_buffered, buffered);
        if (!primed && buffered >= kSourcePrefillFrames) primed = true;
        bool have_pcm = false;
        if (primed) {
            const uint32_t input_rate = source_input_rate_.load(
                std::memory_order_acquire);
            const int32_t fill_error = static_cast<int32_t>(buffered) -
                static_cast<int32_t>(kSourceTargetFrames);
            const int32_t correction = std::clamp<int32_t>(
                fill_error / 128, static_cast<int32_t>(-64),
                static_cast<int32_t>(64));
            const uint32_t base_step = static_cast<uint32_t>(
                (static_cast<uint64_t>(input_rate) << 16) /
                board::kBtI2sSampleRate);
            int applied_slip = 0;
            have_pcm = popSourcePcm(
                pcm.data(), kSourceBlockFrames, input_rate == board::kBtI2sSampleRate,
                static_cast<uint32_t>(std::max<int32_t>(
                    1, static_cast<int32_t>(base_step) + correction)),
                phase_q16, applied_slip);
            extra_frames += applied_slip > 0;
            repeated_frames += applied_slip < 0;
        }
        if (!have_pcm) {
            if (primed) ++rebuffer;
            primed = false;
            phase_q16 = 0;
            std::fill(pcm.begin(), pcm.end(), 0);
        }
        const int gain = btTrimGainQ14(bluetoothOutputTrimDb.load());
        if (have_pcm && (gain != 16384 || gain != previous_gain)) {
            for (int frame = 0; frame < static_cast<int>(kSourceBlockFrames); ++frame) {
                const int step = previous_gain + (gain - previous_gain) * (frame + 1) /
                                                  static_cast<int>(kSourceBlockFrames);
                pcm[2 * frame] = trimBtSample(pcm[2 * frame], step);
                pcm[2 * frame + 1] = trimBtSample(pcm[2 * frame + 1], step);
            }
        }
        previous_gain = gain;
        size_t written = 0;
        const esp_err_t result = i2s_channel_write(
            source_tx_, pcm.data(), sizeof(pcm), &written, 100);
        const int64_t now = esp_timer_get_time();
        if (result == ESP_OK && written == sizeof(pcm)) {
            if (last_write_us) max_write_gap_us = std::max(max_write_gap_us, now - last_write_us);
            last_write_us = now;
            ++blocks;
            consecutive_write_errors = 0;
        } else {
            ++write_errors;
            ++consecutive_write_errors;
            // A deleted/disabled channel returns immediately. Always yield on
            // this path so a transition fault can never starve CPU0/IDLE0.
            vTaskDelay(1);
            if (consecutive_write_errors >= 3) {
                ESP_LOGE(kTag,
                         "source PCM relay stopping after repeated I2S write errors: %s written=%u",
                         esp_err_to_name(result),
                         static_cast<unsigned>(written));
                source_relay_fault_.store(true, std::memory_order_release);
                break;
            }
        }
        if (now >= next_log) {
            ESP_LOGI(kTag,
                     "source PCM/5s: blocks=%lu buffered=%lu dropped=%lu rebuffer=%lu write_errors=%lu rate=%lu stack_hwm=%u buf_min=%lu buf_max=%lu write_gap_max_us=%lld slip_extra=%lu slip_repeat=%lu",
                     static_cast<unsigned long>(blocks),
                     static_cast<unsigned long>(sourceBufferedFrames()),
                     static_cast<unsigned long>(source_dropped_frames_.exchange(0, std::memory_order_relaxed)),
                     static_cast<unsigned long>(rebuffer),
                     static_cast<unsigned long>(write_errors),
                     static_cast<unsigned long>(source_input_rate_.load()),
                     static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
                     static_cast<unsigned long>(min_buffered), static_cast<unsigned long>(max_buffered),
                     static_cast<long long>(max_write_gap_us),
                     static_cast<unsigned long>(extra_frames), static_cast<unsigned long>(repeated_frames));
            min_buffered = kSourceRingFrames;
            max_buffered = extra_frames = repeated_frames = 0;
            max_write_gap_us = 0;
            blocks = rebuffer = write_errors = 0;
            next_log = now + kStatusIntervalUs;
        }
    }
    source_relay_task_ = nullptr;
    vTaskDelete(nullptr);
#endif
}

void BluetoothPlayer::serviceSourceRelay(int64_t now_us) {
#if FUSIONBEAT_HAS_BLUETOOTH
    if (source_audio_enable_pending_ &&
        now_us >= source_audio_enable_deadline_us_) {
        source_audio_enable_pending_ = false;
        source_audio_enable_deadline_us_ = 0;
        next_source_audio_enable_us_ = now_us + kSourceAudioEnableIntervalUs;
        ESP_LOGW(kTag,
                 "A2DP source audio enable response timed out; retry scheduled");
    }
    if (source_relay_fault_.exchange(false, std::memory_order_acq_rel)) {
        ESP_LOGW(kTag, "recovering faulted Bluetooth source PCM relay");
        stopSourceRelay();
    }
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const bool source_ready = snapshot_.settings_ready &&
        snapshot_.module_role == BluetoothModuleRole::Source &&
        !snapshot_.role_transitioning;
    const uint8_t a2dp = snapshot_.a2dp_status;
    const int8_t bluetooth_enabled = snapshot_.module_bluetooth_enabled;
    const bool operation_idle = settings_operation_ == SettingsOperation::Idle;
    xSemaphoreGive(state_gate_);

    const BluetoothOutputRoute route =
        output_route_.load(std::memory_order_acquire);
    const bool wants_bluetooth = route != BluetoothOutputRoute::DacOnly;
    if (source_ready && wants_bluetooth) {
        if (!source_relay_task_ && now_us >= next_source_relay_start_us_) {
            if (startSourceRelay()) {
                next_source_relay_start_us_ = 0;
            } else {
                // I2S setup needs contiguous internal DMA memory.  A decoder
                // can temporarily leave too little of it; retrying every
                // 10-20 ms only floods the log and further starves the system.
                next_source_relay_start_us_ = now_us + 1000000;
                ESP_LOGW(kTag,
                         "Bluetooth source PCM relay could not start; retry in 1 s");
            }
        }
    } else if (source_relay_task_ || source_tx_) {
        stopSourceRelay();
        next_source_relay_start_us_ = 0;
    } else {
        next_source_relay_start_us_ = 0;
    }

    if (source_ready && operation_idle &&
        bluetooth_enabled >= 0 &&
        ((bluetooth_enabled != 0) != wants_bluetooth)) {
        queueSettingsOperation(SettingsOperation::RouteSetStart);
        return;
    }

    if (source_relay_task_ && a2dp >= 3 && a2dp <= 5 &&
        !source_audio_path_ready_ && !source_audio_enable_pending_ &&
        operation_idle &&
        now_us >= next_source_audio_enable_us_) {
        sendAt("AT+A2DPAUDIO=1");
        source_audio_enable_pending_ = true;
        source_audio_enable_deadline_us_ =
            now_us + kSourceAudioEnableResponseTimeoutUs;
        next_source_audio_enable_us_ = now_us +
            kSourceAudioEnableIntervalUs;
        ESP_LOGI(kTag, "arming Bluetooth source audio path");
    }
#else
    (void)now_us;
#endif
}

void BluetoothPlayer::serviceRoleReconcile(int64_t now_us) {
#if FUSIONBEAT_HAS_BLUETOOTH
    const BluetoothModuleRole desired =
        requested_role_.load(std::memory_order_acquire);
    const uint32_t request_revision =
        role_request_revision_.load(std::memory_order_acquire);
    if (request_revision != applied_role_request_revision_) {
        applied_role_request_revision_ = request_revision;
        role_reconcile_state_ = RoleReconcileState::Assess;
        role_reconcile_due_us_ = 0;
        role_disconnect_deadline_us_ = 0;
        role_reconcile_attempts_ = 0;
        // Serialize all I2S teardown on this task. requestRole() has already
        // published role_transitioning, so serviceSourceRelay cannot restart
        // the old Source path later in this loop.
        if (desired == BluetoothModuleRole::Sink) stopSourceRelay();
        else if (desired == BluetoothModuleRole::Source) stop();
    }
    if (desired == BluetoothModuleRole::Unknown || startup_probe_active_ ||
        !startup_probe_complete_) return;
    if (role_reconcile_due_us_ && now_us < role_reconcile_due_us_) return;

    auto fail_transition = [&](const char* reason) {
        role_reconcile_state_ = RoleReconcileState::Failed;
        role_reconcile_due_us_ = 0;
        role_disconnect_deadline_us_ = 0;
        xSemaphoreTake(state_gate_, portMAX_DELAY);
        snapshot_.settings_ready = false;
        snapshot_.settings_busy = false;
        snapshot_.settings_last_ok = false;
        snapshot_.role_transitioning = false;
        ++snapshot_.settings_revision;
        ++snapshot_.revision;
        xSemaphoreGive(state_gate_);
        ESP_LOGE(kTag, "Bluetooth role transition to %s failed: %s",
                 desired == BluetoothModuleRole::Sink ? "sink/input"
                                                      : "source/output",
                 reason);
    };

    if (role_reconcile_state_ == RoleReconcileState::WaitRoleReboot ||
        role_reconcile_state_ == RoleReconcileState::WaitConfigReboot) {
        role_reconcile_state_ = RoleReconcileState::Assess;
    }

    if (role_reconcile_state_ == RoleReconcileState::WaitDisconnect) {
        xSemaphoreTake(state_gate_, portMAX_DELAY);
        const uint8_t a2dp_status = snapshot_.a2dp_status;
        const uint8_t avrcp_status = snapshot_.avrcp_status;
        xSemaphoreGive(state_gate_);
        if (a2dp_status <= 1 && avrcp_status <= 1) {
            ESP_LOGI(kTag, "active sink profiles disconnected; role change may proceed");
            role_reconcile_state_ = RoleReconcileState::Assess;
            role_disconnect_deadline_us_ = 0;
            role_reconcile_due_us_ = now_us + 350000;
        } else if (role_disconnect_deadline_us_ &&
                   now_us >= role_disconnect_deadline_us_) {
            fail_transition("active sink profiles did not disconnect");
        } else {
            requestStatus();
            role_reconcile_due_us_ = now_us + 500000;
        }
        return;
    }

    if (role_reconcile_state_ == RoleReconcileState::WaitConfigSettle) {
        ESP_LOGI(kTag, "rebooting FSC-BT1058 to verify role audio configuration");
        sendAt("AT+REBOOT");
        role_reconcile_state_ = RoleReconcileState::WaitConfigReboot;
        role_reconcile_due_us_ = 0;
        restartStartupProbe(now_us, 1500000);
        return;
    }
    if (role_reconcile_state_ == RoleReconcileState::Ready) {
        if (desired == BluetoothModuleRole::Sink &&
            bridge_start_pending_.load(std::memory_order_acquire) &&
            !bridge_active_.load(std::memory_order_acquire)) {
            if (!enableBridge()) fail_transition("I2S receive bridge could not start");
        }
        return;
    }
    if (role_reconcile_state_ == RoleReconcileState::Failed) {
        return;
    }

    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const BluetoothModuleRole role = snapshot_.module_role;
    const int8_t i2s_config = snapshot_.module_i2s_config;
    const int8_t aux_config = snapshot_.module_aux_config;
    const int16_t avrcp_config = snapshot_.module_avrcp_config;
    const uint8_t a2dp_status = snapshot_.a2dp_status;
    const uint8_t avrcp_status = snapshot_.avrcp_status;
    xSemaphoreGive(state_gate_);

    if (role == BluetoothModuleRole::Unknown) {
        fail_transition("MODCFG could not be read");
        return;
    }
    if (role_reconcile_attempts_ >= 3) {
        fail_transition("configuration did not verify after three attempts");
        return;
    }

    if (desired == BluetoothModuleRole::Source &&
        role == BluetoothModuleRole::Sink &&
        (a2dp_status > 1 || avrcp_status > 1)) {
        ESP_LOGI(kTag,
                 "disconnecting active sink profiles before source transition: A2DP=%u AVRCP=%u",
                 static_cast<unsigned>(a2dp_status),
                 static_cast<unsigned>(avrcp_status));
        sendAt("AT+DSCA");
        role_reconcile_state_ = RoleReconcileState::WaitDisconnect;
        role_reconcile_due_us_ = now_us + 350000;
        role_disconnect_deadline_us_ = now_us + 6000000;
        return;
    }

    if (role != desired) {
        ++role_reconcile_attempts_;
        const unsigned modcfg = desired == BluetoothModuleRole::Source ? 1U : 0U;
        ESP_LOGI(kTag,
                 "switching FSC-BT1058 to %s role (MODCFG=%u, attempt %u/3)",
                 desired == BluetoothModuleRole::Sink ? "sink/input"
                                                      : "source/output",
                 modcfg, static_cast<unsigned>(role_reconcile_attempts_));
        char command[20];
        std::snprintf(command, sizeof(command), "AT+MODCFG=%u", modcfg);
        sendAt(command); // MODCFG reboots the module automatically.
        role_reconcile_state_ = RoleReconcileState::WaitRoleReboot;
        role_reconcile_due_us_ = 0;
        restartStartupProbe(now_us, 1500000);
        return;
    }

    bool configuration_changed = false;
    if (desired == BluetoothModuleRole::Source && aux_config != 3) {
        ESP_LOGI(kTag, "setting source audio input: AUXCFG=3 (I2S)");
        sendAt("AT+AUXCFG=3");
        configuration_changed = true;
    }
    if (desired == BluetoothModuleRole::Sink && avrcp_config >= 0 &&
        (avrcp_config & 1) == 0) {
        char command[24];
        std::snprintf(command, sizeof(command), "AT+AVRCPCFG=%u",
                      static_cast<unsigned>(avrcp_config | 1));
        ESP_LOGI(kTag, "enabling automatic sink metadata: %s", command);
        sendAt(command);
        configuration_changed = true;
    }
    const int expected_i2s = desired == BluetoothModuleRole::Source ? 3 : 1;
    if (i2s_config != expected_i2s) {
        char command[20];
        std::snprintf(command, sizeof(command), "AT+I2SCFG=%d", expected_i2s);
        ESP_LOGI(kTag, "setting %s I2S configuration: %s",
                 desired == BluetoothModuleRole::Sink ? "sink" : "source",
                 command);
        sendAt(command);
        configuration_changed = true;
    }
    if (configuration_changed) {
        ++role_reconcile_attempts_;
        role_reconcile_state_ = RoleReconcileState::WaitConfigSettle;
        role_reconcile_due_us_ = now_us + 500000;
        return;
    }

    if (!roleConfigurationReady(desired, i2s_config, aux_config, avrcp_config)) {
        fail_transition("role configuration read-back is inconsistent");
        return;
    }

    role_reconcile_state_ = RoleReconcileState::Ready;
    role_reconcile_due_us_ = 0;
    role_disconnect_deadline_us_ = 0;
    xSemaphoreTake(state_gate_, portMAX_DELAY);
    snapshot_.requested_role = desired;
    snapshot_.settings_ready = true;
    snapshot_.settings_busy = false;
    snapshot_.settings_last_ok = true;
    snapshot_.role_transitioning = false;
    if (desired == BluetoothModuleRole::Sink) {
        snapshot_.paired_device_count = 0;
        std::fill(std::begin(snapshot_.paired_devices),
                  std::end(snapshot_.paired_devices), BluetoothPairedDevice{});
    }
    ++snapshot_.settings_revision;
    ++snapshot_.revision;
    xSemaphoreGive(state_gate_);
    ESP_LOGI(kTag,
             "FSC-BT1058 %s role verified: MODCFG=%u AUXCFG=%d I2SCFG=%d AVRCPCFG=%d",
             desired == BluetoothModuleRole::Sink ? "sink/input" : "source/output",
             desired == BluetoothModuleRole::Source ? 1U : 0U,
             static_cast<int>(aux_config), static_cast<int>(i2s_config),
             static_cast<int>(avrcp_config));
    if (desired == BluetoothModuleRole::Sink &&
        bridge_start_pending_.load(std::memory_order_acquire) &&
        !enableBridge()) {
        fail_transition("I2S receive bridge could not start");
    }
#else
    (void)now_us;
#endif
}

void BluetoothPlayer::taskEntry(void* context) {
    static_cast<BluetoothPlayer*>(context)->run();
}

void BluetoothPlayer::run() {
#if FUSIONBEAT_HAS_BLUETOOTH
    std::array<uint8_t, kRxBytes> rx_bytes{};
    // A 16-bit RX block contains kRxBytes / 2 samples. The same destination
    // also has ample room for the kRxBytes / 4 samples produced when a 32-bit
    // module slot is narrowed to int16_t. Sizing this as if every input were
    // 32-bit silently discarded half of every 16-bit FSC-BT1058 block.
    std::array<int16_t, kRxBytes / sizeof(int16_t)> pcm{};
    int64_t next_status_us = esp_timer_get_time() + kStatusIntervalUs;
    int64_t next_error_log_us = 0;
    int64_t next_pcm_log_us = esp_timer_get_time() + kStatusIntervalUs;
    uint32_t pcm_rx_bytes = 0;
    uint32_t pcm_pushed_bytes = 0;
    uint32_t pcm_reads = 0;
    uint32_t pcm_dropped_blocks = 0;
    uint32_t pcm_peak = 0;

    while (!stop_task_.load(std::memory_order_acquire)) {
        processUart();
        const int64_t now = esp_timer_get_time();
        serviceStartupProbe(now);
        serviceRoleReconcile(now);
        serviceSettingsOperation(now);
        serviceSourceRelay(now);
        if (now >= next_status_us) {
            xSemaphoreTake(state_gate_, portMAX_DELAY);
            const bool settings_idle =
                settings_operation_ == SettingsOperation::Idle &&
                !source_audio_enable_pending_;
            xSemaphoreGive(state_gate_);
            if (settings_idle) requestStatus();
            next_status_us = now + kStatusIntervalUs;
        }

        if (!bridge_active_.load(std::memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (xSemaphoreTake(bridge_gate_, pdMS_TO_TICKS(50)) != pdTRUE) continue;
        if (!bridge_active_.load(std::memory_order_relaxed)) {
            xSemaphoreGive(bridge_gate_);
            continue;
        }

        size_t bytes_read = 0;
        // i2s_channel_read() takes milliseconds, not FreeRTOS ticks. Passing
        // pdMS_TO_TICKS() here made the driver convert the timeout a second
        // time; with a 100 Hz tick the intended 20 ms became a non-blocking
        // read and almost every DMA block was discarded as a timeout.
        const esp_err_t result = i2s_channel_read(
            rx_, rx_bytes.data(), rx_bytes.size(), &bytes_read, 50);
        // The IDF can return ESP_ERR_TIMEOUT after already copying one or more
        // DMA fragments. bytes_read is authoritative: those samples are valid
        // and must not be thrown away merely because the final fragment timed
        // out.
        const bool received_pcm = bytes_read != 0;
        if (received_pcm) {
            ++pcm_reads;
            pcm_rx_bytes += static_cast<uint32_t>(bytes_read);
            size_t samples = 0;
            if (board::kBtI2sBits == 32) {
                const auto* source = reinterpret_cast<const int32_t*>(rx_bytes.data());
                samples = std::min(bytes_read / sizeof(int32_t), pcm.size());
                for (size_t index = 0; index < samples; ++index) {
                    pcm[index] = static_cast<int16_t>(
                        source[index] >> board::kBtI2sSampleShift);
                }
            } else {
                samples = std::min(bytes_read / sizeof(int16_t), pcm.size());
                std::memcpy(pcm.data(), rx_bytes.data(), samples * sizeof(int16_t));
            }
            // Never forward a partial stereo frame.
            samples &= ~size_t{1};
            if (samples) {
                for (size_t index = 0; index < samples; ++index) {
                    const int32_t value = pcm[index];
                    pcm_peak = std::max<uint32_t>(
                        pcm_peak, static_cast<uint32_t>(value < 0 ? -value : value));
                }
                const size_t pcm_bytes = samples * sizeof(int16_t);
                if (output_.pushStereoPcm(
                        pcm.data(), pcm_bytes,
                        output_epoch_.load(std::memory_order_acquire))) {
                    pcm_pushed_bytes += static_cast<uint32_t>(pcm_bytes);
                } else {
                    ++pcm_dropped_blocks;
                    pcm_drop_count_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        } else if (result != ESP_OK && result != ESP_ERR_TIMEOUT &&
                   now >= next_error_log_us) {
            ESP_LOGW(kTag, "I2S RX read failed: %s", esp_err_to_name(result));
            next_error_log_us = now + 2000000;
        }
        xSemaphoreGive(bridge_gate_);

        // In slave mode the IDF read can return immediately while the module
        // is disconnected and therefore supplies no BCLK/LRCK. Yield only on
        // that empty path. A successful 2048-byte read already waits for about
        // 10.7 ms of 48 kHz stereo PCM; delaying after it would halve the
        // producer rate on a 100 Hz FreeRTOS tick and repeatedly underrun the
        // DAC-side stream buffer.
        if (!received_pcm) vTaskDelay(1);

        const int64_t pcm_log_now = esp_timer_get_time();
        if (pcm_log_now >= next_pcm_log_us) {
            ESP_LOGI(kTag,
                     "PCM input/5s: rx=%lu pushed=%lu reads=%lu dropped=%lu peak=%lu",
                     static_cast<unsigned long>(pcm_rx_bytes),
                     static_cast<unsigned long>(pcm_pushed_bytes),
                     static_cast<unsigned long>(pcm_reads),
                     static_cast<unsigned long>(pcm_dropped_blocks),
                     static_cast<unsigned long>(pcm_peak));
            pcm_rx_bytes = 0;
            pcm_pushed_bytes = 0;
            pcm_reads = 0;
            pcm_dropped_blocks = 0;
            pcm_peak = 0;
            next_pcm_log_us = pcm_log_now + kStatusIntervalUs;
        }
    }
    task_ = nullptr;
    vTaskDelete(nullptr);
#endif
}

void BluetoothPlayer::processUart() {
#if FUSIONBEAT_HAS_BLUETOOTH
    uint8_t bytes[128];
    const int received = uart_read_bytes(static_cast<uart_port_t>(board::kBtUartPort),
                                         bytes, sizeof(bytes), 0);
    for (int index = 0; index < received; ++index) {
        consumeUartByte(static_cast<char>(bytes[index]));
    }
#endif
}

void BluetoothPlayer::consumeUartByte(char byte) {
    if (byte == '\r' || byte == '\n') {
        if (line_length_) {
            line_[line_length_] = '\0';
            parseLine(line_);
            line_length_ = 0;
        }
        return;
    }
    if (line_length_ + 1 < sizeof(line_)) {
        line_[line_length_++] = byte;
    } else {
        line_length_ = 0;
        ESP_LOGW(kTag, "discarded oversized UART line");
    }
}

void BluetoothPlayer::clearMediaUnlocked() {
    snapshot_.title[0] = '\0';
    snapshot_.artist[0] = '\0';
    snapshot_.album[0] = '\0';
    snapshot_.codec[0] = '\0';
    snapshot_.source[0] = '\0';
    snapshot_.position_ms = 0;
    snapshot_.duration_ms = 0;
#if FUSIONBEAT_HAS_BLUETOOTH
    snapshot_.sample_rate_hz = board::kBtI2sSampleRate;
    snapshot_.bits_per_sample = board::kBtI2sBits;
#else
    snapshot_.sample_rate_hz = 48000;
    snapshot_.bits_per_sample = 16;
#endif
    ++snapshot_.metadata_revision;
}

void BluetoothPlayer::parseLine(const char* line) {
#if FUSIONBEAT_HAS_BLUETOOTH
    if (!line || !*line) return;
    ESP_LOGD(kTag, "RX: %s", line);
    if (startup_probe_active_) ESP_LOGI(kTag, "probe RX: %s", line);
    bool changed = false;
    bool metadata_changed = false;
    bool settings_changed = false;
    bool request_info = false;
    uint32_t new_rate = 0;

    xSemaphoreTake(state_gate_, portMAX_DELAY);
    const auto apply_a2dp_status = [&](uint32_t status) {
        const uint8_t previous_status = snapshot_.a2dp_status;
        const uint8_t compact = static_cast<uint8_t>(std::min<uint32_t>(status, 255));
        changed = changed || snapshot_.a2dp_status != compact;
        snapshot_.a2dp_status = compact;
        if (status == 1) {
            source_audio_enable_pending_ = false;
            source_audio_enable_deadline_us_ = 0;
            source_audio_path_ready_ = false;
            const bool was_connected =
                snapshot_.state == BluetoothPlaybackState::Connected ||
                snapshot_.state == BluetoothPlaybackState::Playing ||
                snapshot_.state == BluetoothPlaybackState::Paused;
            changed = changed || snapshot_.state != BluetoothPlaybackState::Disconnected;
            snapshot_.state = BluetoothPlaybackState::Disconnected;
            if (was_connected) {
                if (snapshot_.connected_address[0]) {
                    snapshot_.connected_address[0] = '\0';
                    settings_changed = true;
                }
                clearMediaUnlocked();
                metadata_changed = true;
            }
            if (snapshot_.remote_rssi_available ||
                snapshot_.remote_battery_available ||
                snapshot_.remote_rssi_dbm != 0 ||
                snapshot_.remote_battery_percent != 0) {
                snapshot_.remote_rssi_available = false;
                snapshot_.remote_battery_available = false;
                snapshot_.remote_rssi_dbm = 0;
                snapshot_.remote_battery_percent = 0;
                settings_changed = true;
            }
            if (settings_operation_ ==
                SettingsOperation::WaitSwitchDisconnect) {
                settings_operation_ =
                    SettingsOperation::SwitchConnectTargetStart;
                settings_due_us_ = esp_timer_get_time();
                settings_deadline_us_ = 0;
                ESP_LOGI(kTag,
                         "current speaker disconnected; target connection may start");
            } else if (settings_operation_ ==
                       SettingsOperation::WaitSwitchRollbackDisconnect) {
                settings_operation_ =
                    SettingsOperation::SwitchRestorePreviousStart;
                settings_due_us_ =
                    esp_timer_get_time() + kSourceReconnectDelayUs;
                settings_deadline_us_ = 0;
            } else if (settings_operation_ ==
                           SettingsOperation::WaitSwitchConnectTarget &&
                       previous_status == 2) {
                settings_operation_ =
                    SettingsOperation::SwitchRollbackDisconnectStart;
                settings_due_us_ = esp_timer_get_time();
                settings_deadline_us_ = 0;
                ESP_LOGW(kTag,
                         "selected speaker returned to standby; rolling back");
            } else if (settings_operation_ ==
                           SettingsOperation::WaitSwitchRestorePrevious &&
                       previous_status == 2) {
                ESP_LOGE(kTag,
                         "previous speaker could not be restored automatically");
                finishSettingsOperation(false);
            } else if (settings_operation_ == SettingsOperation::WaitDisconnect) {
                settings_operation_ = SettingsOperation::RefreshListStart;
                settings_due_us_ = esp_timer_get_time();
                settings_deadline_us_ = 0;
            } else if (previous_status == 2 &&
                       settings_operation_ == SettingsOperation::WaitReconnect) {
                finishSettingsOperation(false);
                ESP_LOGW(kTag,
                         "last Source speaker rejected automatic reconnect");
            }
        } else if (status >= 3 && status <= 5) {
            if (snapshot_.state == BluetoothPlaybackState::Unknown ||
                snapshot_.state == BluetoothPlaybackState::Disconnected) {
                snapshot_.state = BluetoothPlaybackState::Connected;
                changed = true;
            }
            if (settings_operation_ == SettingsOperation::WaitReconnectCommand ||
                settings_operation_ == SettingsOperation::WaitReconnect) {
                settings_operation_ = SettingsOperation::RefreshListStart;
                settings_due_us_ = esp_timer_get_time();
                settings_deadline_us_ = 0;
                ESP_LOGI(kTag, "last Source speaker reconnected automatically");
            }
            if (settings_operation_ ==
                    SettingsOperation::WaitSwitchConnectTarget &&
                source_switch_target_reported_ &&
                std::strcmp(snapshot_.connected_address,
                            requested_connect_address_) == 0) {
                ESP_LOGI(kTag, "speaker switch complete: %s",
                         requested_connect_address_);
                finishSettingsOperation(true);
            } else if (settings_operation_ ==
                           SettingsOperation::WaitSwitchRestorePrevious &&
                       source_switch_previous_reported_ &&
                       std::strcmp(snapshot_.connected_address,
                                   source_switch_previous_address_) == 0) {
                ESP_LOGW(kTag,
                         "selected speaker unavailable; previous speaker restored: %s",
                         source_switch_previous_address_);
                finishSettingsOperation(false);
            }
            if (status == 4) request_info = true;
        }
    };
    const auto apply_play_status = [&](uint32_t status) {
        BluetoothPlaybackState playback = snapshot_.state;
        if (status == 0 || status == 2) playback = BluetoothPlaybackState::Paused;
        if (status == 1 || status == 3 || status == 4) {
            playback = BluetoothPlaybackState::Playing;
            request_info = true;
        }
        if (playback != snapshot_.state) {
            snapshot_.state = playback;
            changed = true;
        }
    };

    if ((std::strcmp(line, "OK") == 0 || std::strcmp(line, "ERROR") == 0) &&
        source_audio_enable_pending_) {
        const bool accepted = std::strcmp(line, "OK") == 0;
        source_audio_enable_pending_ = false;
        source_audio_enable_deadline_us_ = 0;
        if (accepted) {
            source_audio_path_ready_ = true;
            next_source_audio_enable_us_ = 0;
            ESP_LOGI(kTag, "A2DP source audio path accepted");
        } else {
            source_audio_path_ready_ = false;
            next_source_audio_enable_us_ =
                esp_timer_get_time() + kSourceAudioEnableIntervalUs;
            ESP_LOGW(kTag,
                     "A2DP source audio enable rejected; retry scheduled");
        }
    } else if ((std::strcmp(line, "OK") == 0 ||
                std::strcmp(line, "ERROR") == 0) &&
               settings_operation_ != SettingsOperation::Idle) {
        handleSettingsTerminal(std::strcmp(line, "OK") == 0,
                               esp_timer_get_time());
    } else if (std::strncmp(line, "+MODCFG=", 8) == 0) {
        const uint32_t value = unsignedValue(line);
        const BluetoothModuleRole role = value == 0 ? BluetoothModuleRole::Sink
                                         : value == 1 ? BluetoothModuleRole::Source
                                                      : BluetoothModuleRole::Unknown;
        changed = snapshot_.module_role != role;
        snapshot_.module_role = role;
    } else if (std::strncmp(line, "+I2SCFG=", 8) == 0) {
        const int8_t value = static_cast<int8_t>(unsignedValue(line));
        changed = snapshot_.module_i2s_config != value;
        snapshot_.module_i2s_config = value;
    } else if (std::strncmp(line, "+AUXCFG=", 8) == 0) {
        const int8_t value = static_cast<int8_t>(unsignedValue(line));
        changed = snapshot_.module_aux_config != value;
        snapshot_.module_aux_config = value;
    } else if (std::strncmp(line, "+PROFILE=", 9) == 0) {
        const int32_t value = static_cast<int32_t>(unsignedValue(line));
        changed = snapshot_.module_profile != value;
        snapshot_.module_profile = value;
    } else if (std::strncmp(line, "+AVRCPCFG=", 10) == 0) {
        const int16_t value = static_cast<int16_t>(unsignedValue(line));
        changed = snapshot_.module_avrcp_config != value;
        snapshot_.module_avrcp_config = value;
    } else if (std::strncmp(line, "+BTEN=", 6) == 0) {
        const int8_t value = unsignedValue(line) != 0 ? 1 : 0;
        changed = snapshot_.module_bluetooth_enabled != value;
        settings_changed = changed;
        snapshot_.module_bluetooth_enabled = value;
    } else if (std::strncmp(line, "+PAIR=", 6) == 0) {
        const int8_t value = unsignedValue(line) != 0 ? 1 : 0;
        changed = snapshot_.module_discoverable != value;
        settings_changed = changed;
        snapshot_.module_discoverable = value;
        ESP_LOGI(kTag, "pairing/discoverable state: PAIR=%d",
                 static_cast<int>(value));
    } else if (std::strncmp(line, "+DEVSTAT=", 9) == 0) {
        const int8_t value = (unsignedValue(line) & (1UL << 1)) ? 1 : 0;
        changed = snapshot_.module_discoverable != value;
        settings_changed = changed;
        snapshot_.module_discoverable = value;
    } else if (std::strncmp(line, "+PLIST=", 7) == 0) {
        handlePairedListEntry(line + 7);
        ESP_LOGI(kTag, "paired-device record: %s", line + 7);
    } else if (std::strncmp(line, "+RSSI=", 6) == 0) {
        const char* value = line + 6;
        const char* comma = std::strchr(value, ',');
        if ((settings_operation_ == SettingsOperation::WaitRssiProbe ||
             settings_operation_ == SettingsOperation::WaitRemoteRssi) &&
            comma && static_cast<size_t>(comma - value) == 12) {
            char address[13]{};
            std::memcpy(address, value, 12);
            const long rssi = std::strtol(comma + 1, nullptr, 10);
            if (std::strcmp(address, rssi_probe_address_) == 0 &&
                rssi < 0 && rssi >= -127) {
                const int16_t compact = static_cast<int16_t>(rssi);
                changed = changed || !snapshot_.remote_rssi_available ||
                    snapshot_.remote_rssi_dbm != compact;
                snapshot_.remote_rssi_available = true;
                snapshot_.remote_rssi_dbm = compact;
                rssi_probe_matched_ = true;
                settings_changed = true;
                if (settings_operation_ == SettingsOperation::WaitRssiProbe) {
                    const BluetoothPairedDevice* matched = nullptr;
                    for (uint8_t index = 0;
                         index < snapshot_.paired_device_count; ++index) {
                        if (std::strcmp(snapshot_.paired_devices[index].address,
                                        address) == 0) {
                            matched = &snapshot_.paired_devices[index];
                            break;
                        }
                    }
                    const char* name = matched && matched->name[0]
                                           ? matched->name : address;
                    const bool address_changed = replaceText(
                        snapshot_.connected_address, address);
                    const bool source_changed = replaceText(snapshot_.source, name);
                    changed = changed || address_changed || source_changed;
                    ESP_LOGI(kTag,
                             "connected Source speaker identified by RSSI: %s %ld dBm name=%s",
                             address, rssi, name);
                } else {
                    ESP_LOGI(kTag, "active Bluetooth RSSI: %s %ld dBm",
                             address, rssi);
                }
            }
        }
    } else if (std::strncmp(line, "+HFPBATT=", 9) == 0) {
        const uint32_t level = std::min<uint32_t>(unsignedValue(line), 5);
        const uint8_t percent = static_cast<uint8_t>(level * 20);
        changed = changed || !snapshot_.remote_battery_available ||
            snapshot_.remote_battery_percent != percent;
        snapshot_.remote_battery_available = true;
        snapshot_.remote_battery_percent = percent;
        settings_changed = true;
    } else if (std::strncmp(line, "+PAIRED=", 8) == 0) {
        ESP_LOGI(kTag, "phone pairing completed: %s", line + 8);
    } else if (std::strncmp(line, "+UNPAIRED=", 10) == 0) {
        ESP_LOGI(kTag, "phone pairing removed: %s", line + 10);
    } else if (std::strcmp(line, "+SCAN=E") == 0) {
        if (settings_operation_ == SettingsOperation::ScanActive) {
            snapshot_.scanning = false;
            finishSettingsOperation(true);
            settings_changed = true;
        }
    } else if (std::strncmp(line, "+SCAN=", 6) == 0) {
        handleScanResult(line + 6);
    } else if (std::strncmp(line, "+A2DPSTAT=", 10) == 0) {
        apply_a2dp_status(unsignedValue(line));
    } else if (std::strncmp(line, "+AVRCPSTAT=", 11) == 0) {
        const uint8_t value = static_cast<uint8_t>(
            std::min<uint32_t>(unsignedValue(line), 255));
        changed = snapshot_.avrcp_status != value;
        snapshot_.avrcp_status = value;
    } else if (std::strncmp(line, "+PLAYSTAT=", 10) == 0) {
        apply_play_status(unsignedValue(line));
    } else if (std::strncmp(line, "+TRACKSTAT=", 11) == 0) {
        unsigned long status = 0;
        unsigned long position = 0;
        unsigned long duration = 0;
        if (std::sscanf(line + 11, "%lu,%lu,%lu", &status, &position,
                        &duration) == 3) {
            changed = snapshot_.position_ms != position ||
                      snapshot_.duration_ms != duration;
            snapshot_.position_ms = static_cast<uint32_t>(position);
            snapshot_.duration_ms = static_cast<uint32_t>(duration);
            apply_play_status(static_cast<uint32_t>(status));
        }
    } else if (std::strncmp(line, "+TRACKINFO=", 11) == 0) {
        char title[sizeof(snapshot_.title)]{};
        char artist[sizeof(snapshot_.artist)]{};
        char album[sizeof(snapshot_.album)]{};
        const char* value = line + 11;
        const char* first = std::strchr(value, ',');
        const char* second = first ? std::strchr(first + 1, ',') : nullptr;
        const auto copy_span = [](char* target, size_t capacity,
                                  const char* begin, const char* end) {
            if (!target || !capacity || !begin) return;
            const size_t available = end ? static_cast<size_t>(end - begin)
                                         : std::strlen(begin);
            const size_t count = std::min(available, capacity - 1);
            std::memcpy(target, begin, count);
            target[count] = '\0';
        };
        copy_span(title, sizeof(title), value, first);
        if (first) copy_span(artist, sizeof(artist), first + 1, second);
        if (second) copy_span(album, sizeof(album), second + 1, nullptr);
        if (std::strcmp(title, "Not Provided") == 0) {
            title[0] = '\0';
            artist[0] = '\0';
            album[0] = '\0';
        }
        const bool title_changed = replaceText(snapshot_.title, title);
        const bool artist_changed = replaceText(snapshot_.artist, artist);
        const bool album_changed = replaceText(snapshot_.album, album);
        metadata_changed = title_changed || artist_changed || album_changed;
    } else if (std::strncmp(line, "+A2DPDEC=", 9) == 0) {
        static constexpr const char* kCodecs[] = {
            "unknown", "SBC", "AAC", "LDAC", "aptX", "aptX HD",
            "aptX Adaptive",
        };
        const uint32_t codec = unsignedValue(line);
        changed = replaceText(snapshot_.codec,
                              codec < sizeof(kCodecs) / sizeof(kCodecs[0])
                                  ? kCodecs[codec] : kCodecs[0]);
        snapshot_.bits_per_sample = board::kBtI2sBits;
    } else if (std::strncmp(line, "+A2DPSR=", 8) == 0) {
        const uint32_t rate = unsignedValue(line);
        if (supportedRate(rate)) {
            changed = snapshot_.sample_rate_hz != rate;
            snapshot_.sample_rate_hz = rate;
        }
    } else if (std::strncmp(line, "+I2SSR=", 7) == 0) {
        if (snapshot_.module_role == BluetoothModuleRole::Source &&
            unsignedValue(line) == board::kBtI2sSampleRate) {
            source_audio_path_ready_ = true;
        }
        ESP_LOGI(kTag, "BT1058 I2S rate: %lu Hz",
                 static_cast<unsigned long>(unsignedValue(line)));
    } else if (std::strncmp(line, "+A2DPDEV=", 9) == 0) {
        const char* value = line + 9;
        const char* comma = std::strchr(value, ',');
        char address[sizeof(snapshot_.connected_address)]{};
        if (comma && static_cast<size_t>(comma - value) == 12) {
            std::memcpy(address, value, 12);
            address[12] = '\0';
        }
        const bool address_changed = replaceText(snapshot_.connected_address, address);
        if (address_changed) {
            snapshot_.remote_rssi_available = false;
            snapshot_.remote_battery_available = false;
            snapshot_.remote_rssi_dbm = 0;
            snapshot_.remote_battery_percent = 0;
        }
        const bool source_changed = replaceText(
            snapshot_.source, comma && comma[1] ? comma + 1 : value);
        changed = address_changed || source_changed;
        bool source_list_changed = false;
        if (snapshot_.module_role == BluetoothModuleRole::Source && address[0]) {
            const char* remote_name = comma && comma[1] ? comma + 1 : address;
            uint8_t target = snapshot_.paired_device_count;
            for (uint8_t index = 0; index < snapshot_.paired_device_count;
                 ++index) {
                if (std::strcmp(snapshot_.paired_devices[index].address,
                                address) == 0) {
                    target = index;
                    break;
                }
            }
            if (target == snapshot_.paired_device_count &&
                target < kBluetoothPairedDeviceLimit) {
                ++snapshot_.paired_device_count;
                source_list_changed = true;
            }
            if (target < kBluetoothPairedDeviceLimit) {
                BluetoothPairedDevice& device = snapshot_.paired_devices[target];
                source_list_changed = source_list_changed ||
                    std::strcmp(device.address, address) != 0 ||
                    std::strcmp(device.name, remote_name) != 0 ||
                    (device.profile & kA2dpSinkProfileBit) == 0;
                device.profile |= kA2dpSinkProfileBit;
                std::snprintf(device.address, sizeof(device.address), "%s",
                              address);
                std::snprintf(device.name, sizeof(device.name), "%s",
                              remote_name);
            }
        }
        settings_changed = address_changed || source_list_changed;
        if ((settings_operation_ ==
                 SettingsOperation::WaitSwitchConnectTargetCommand ||
             settings_operation_ ==
                 SettingsOperation::WaitSwitchConnectTarget) &&
            address[0] &&
            std::strcmp(address, requested_connect_address_) == 0) {
            source_switch_target_reported_ = true;
            if (settings_operation_ ==
                    SettingsOperation::WaitSwitchConnectTarget &&
                snapshot_.a2dp_status >= 3 && snapshot_.a2dp_status <= 5) {
                ESP_LOGI(kTag, "speaker switch complete: %s", address);
                finishSettingsOperation(true);
            }
        } else if ((settings_operation_ ==
                        SettingsOperation::WaitSwitchRestorePreviousCommand ||
                    settings_operation_ ==
                        SettingsOperation::WaitSwitchRestorePrevious) &&
                   address[0] &&
                   std::strcmp(address,
                               source_switch_previous_address_) == 0) {
            source_switch_previous_reported_ = true;
            if (settings_operation_ ==
                    SettingsOperation::WaitSwitchRestorePrevious &&
                snapshot_.a2dp_status >= 3 && snapshot_.a2dp_status <= 5) {
                ESP_LOGW(kTag,
                         "selected speaker unavailable; previous speaker restored: %s",
                         address);
                finishSettingsOperation(false);
            }
        } else if (settings_operation_ == SettingsOperation::WaitConnect &&
            address[0] &&
            std::strcmp(address, requested_connect_address_) == 0) {
            settings_operation_ = SettingsOperation::RefreshListStart;
            settings_due_us_ = esp_timer_get_time();
            settings_deadline_us_ = 0;
        } else if (address[0] &&
                   (settings_operation_ ==
                        SettingsOperation::WaitReconnectCommand ||
                    settings_operation_ == SettingsOperation::WaitReconnect)) {
            settings_operation_ = SettingsOperation::RefreshListStart;
            settings_due_us_ = esp_timer_get_time();
            settings_deadline_us_ = 0;
            ESP_LOGI(kTag, "last Source speaker identity restored: %s",
                     address);
        }
    } else if (std::strncmp(line, "+CT", 3) == 0) {
        struct RemoteEvent {
            const char* wire;
            BluetoothRemoteCommand command;
            const char* name;
        };
        static constexpr RemoteEvent kRemoteEvents[] = {
            {"+CTPLAY", BluetoothRemoteCommand::Play, "PLAY"},
            {"+CTPAUSE", BluetoothRemoteCommand::Pause, "PAUSE"},
            {"+CTSTOP", BluetoothRemoteCommand::Stop, "STOP"},
            {"+CTFWD", BluetoothRemoteCommand::Next, "NEXT"},
            {"+CTBACK", BluetoothRemoteCommand::Previous, "PREVIOUS"},
            {"+CTVOLUP", BluetoothRemoteCommand::VolumeUp, "VOLUME UP"},
            {"+CTVOLDN", BluetoothRemoteCommand::VolumeDown, "VOLUME DOWN"},
        };
        for (const RemoteEvent& event : kRemoteEvents) {
            if (std::strcmp(line, event.wire) != 0) continue;
            if (snapshot_.module_role == BluetoothModuleRole::Source) {
                snapshot_.remote_command = event.command;
                ++snapshot_.remote_command_revision;
                if (!remote_command_queue_ ||
                    xQueueSend(remote_command_queue_, &event.command, 0) !=
                        pdTRUE) {
                    ESP_LOGW(kTag, "Source speaker command queue full: %s",
                             event.name);
                } else {
                    ESP_LOGI(kTag, "Source speaker button: %s (%s)",
                             event.name, event.wire);
                }
            } else {
                ESP_LOGW(kTag, "ignored delayed Source button event: %s",
                         event.wire);
            }
            break;
        }
    } else if (std::strncmp(line, "+DEVMOD:", 8) == 0) {
        const BluetoothModuleRole role = std::strcmp(line + 8, "SLAVE") == 0
                                             ? BluetoothModuleRole::Sink
                                         : std::strcmp(line + 8, "MASTER") == 0
                                             ? BluetoothModuleRole::Source
                                             : BluetoothModuleRole::Unknown;
        changed = snapshot_.module_role != role;
        snapshot_.module_role = role;
    } else if (std::strncmp(line, "+STAT=", 6) == 0) {
        unsigned long dev = 0, spp = 0, gatt = 0, hfp = 0;
        unsigned long a2dp = 0, avrcp = 0, bis = 0, cis = 0;
        const int count = std::sscanf(line + 6,
                                      "%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu",
                                      &dev, &spp, &gatt, &hfp, &a2dp, &avrcp,
                                      &bis, &cis);
        if (count >= 1) {
            const int8_t discoverable = (dev & (1UL << 1)) ? 1 : 0;
            settings_changed = snapshot_.module_discoverable != discoverable;
            changed = changed || settings_changed;
            snapshot_.module_discoverable = discoverable;
        }
        if (count >= 5) apply_a2dp_status(static_cast<uint32_t>(a2dp));
        if (count >= 6) {
            const uint8_t value = static_cast<uint8_t>(
                std::min<unsigned long>(avrcp, 255));
            changed = changed || snapshot_.avrcp_status != value;
            snapshot_.avrcp_status = value;
        }
    } else if (std::strncmp(line, "+NAME=", 6) == 0) {
        changed = replaceText(snapshot_.module_name, line + 6);
        settings_changed = changed;
    } else if (std::strncmp(line, "+VER=", 5) == 0) {
        changed = replaceText(snapshot_.module_version, line + 5);
    } else if (std::strncmp(line, "+TITL=", 6) == 0) {
        metadata_changed = replaceText(snapshot_.title, line + 6);
    } else if (std::strncmp(line, "+ARTS=", 6) == 0) {
        metadata_changed = replaceText(snapshot_.artist, line + 6);
    } else if (std::strncmp(line, "+ALBM=", 6) == 0) {
        metadata_changed = replaceText(snapshot_.album, line + 6);
    } else if (std::strncmp(line, "+PYTM=", 6) == 0) {
        const uint32_t value = timeValueMs(line + 6, false);
        changed = snapshot_.duration_ms != value;
        snapshot_.duration_ms = value;
    } else if (std::strncmp(line, "+PYPS=", 6) == 0) {
        const uint32_t value = timeValueMs(line + 6, true);
        changed = snapshot_.position_ms != value;
        snapshot_.position_ms = value;
    } else if (std::strncmp(line, "+Rate1=", 7) == 0 ||
               std::strncmp(line, "+ARATE=", 7) == 0) {
        new_rate = unsignedValue(line);
        if (supportedRate(new_rate)) {
            changed = snapshot_.sample_rate_hz != new_rate;
            snapshot_.sample_rate_hz = new_rate;
        }
    } else if (std::strncmp(line, "+Code1=", 7) == 0 ||
               std::strncmp(line, "+CODE=", 6) == 0) {
        const char* equals = std::strchr(line, '=');
        changed = replaceText(snapshot_.codec, equals ? equals + 1 : "");
    } else if (std::strncmp(line, "+ABIT=", 6) == 0) {
        const uint32_t bits = unsignedValue(line);
        if (bits >= 8 && bits <= 32) {
            changed = snapshot_.bits_per_sample != bits;
            snapshot_.bits_per_sample = static_cast<uint8_t>(bits);
        }
    } else if (std::strncmp(line, "+SRC=", 5) == 0) {
        changed = replaceText(snapshot_.source, line + 5);
    } else if (std::strcmp(line, "BT_PA") == 0) {
        changed = snapshot_.state != BluetoothPlaybackState::Playing;
        snapshot_.state = BluetoothPlaybackState::Playing;
        request_info = true;
    } else if (std::strcmp(line, "BT_CN") == 0) {
        changed = snapshot_.state != BluetoothPlaybackState::Connected;
        snapshot_.state = BluetoothPlaybackState::Connected;
    } else if (std::strcmp(line, "BT_STOP") == 0) {
        changed = snapshot_.state != BluetoothPlaybackState::Paused;
        snapshot_.state = BluetoothPlaybackState::Paused;
    } else if (std::strcmp(line, "BT_DISC") == 0) {
        source_audio_enable_pending_ = false;
        source_audio_enable_deadline_us_ = 0;
        source_audio_path_ready_ = false;
        changed = snapshot_.state != BluetoothPlaybackState::Disconnected;
        snapshot_.state = BluetoothPlaybackState::Disconnected;
        snapshot_.connected_address[0] = '\0';
        snapshot_.remote_rssi_available = false;
        snapshot_.remote_battery_available = false;
        snapshot_.remote_rssi_dbm = 0;
        snapshot_.remote_battery_percent = 0;
        settings_changed = true;
        clearMediaUnlocked();
        metadata_changed = true;
        if (settings_operation_ == SettingsOperation::WaitDisconnect) {
            settings_operation_ = SettingsOperation::RefreshListStart;
            settings_due_us_ = esp_timer_get_time();
            settings_deadline_us_ = 0;
        }
    }
    if (metadata_changed) ++snapshot_.metadata_revision;
    if (settings_changed) ++snapshot_.settings_revision;
    if (changed || metadata_changed) ++snapshot_.revision;
    xSemaphoreGive(state_gate_);

    if (new_rate && supportedRate(new_rate) && bridgeActive()) {
        output_.setStreamRate(new_rate);
        ESP_LOGI(kTag, "stream rate: %lu Hz", static_cast<unsigned long>(new_rate));
    }
    if (request_info) requestStreamInfo();
    if (changed || metadata_changed) ESP_LOGI(kTag, "RX: %s", line);
#endif
}

} // namespace audio
