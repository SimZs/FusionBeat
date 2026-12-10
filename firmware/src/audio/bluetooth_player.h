#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

#include "audio/audio_output.h"
#include "driver/i2s_common.h"
#include "driver/uart.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace audio {

enum class BluetoothPlaybackState : uint8_t {
    Unknown,
    Disconnected,
    Connected,
    Playing,
    Paused,
};

enum class BluetoothModuleRole : uint8_t {
    Unknown,
    Sink,
    Source,
};

enum class BluetoothOutputRoute : uint8_t {
    DacAndBluetooth,
    DacOnly,
    BluetoothOnly,
};

enum class BluetoothRemoteCommand : uint8_t {
    None,
    Play,
    Pause,
    Stop,
    Next,
    Previous,
    VolumeUp,
    VolumeDown,
};

inline constexpr size_t kBluetoothPairedDeviceLimit = 8;
inline constexpr size_t kBluetoothScanDeviceLimit = 12;

struct BluetoothPairedDevice {
    uint16_t profile = 0;
    char address[13]{};
    char name[48]{};
};

struct BluetoothScanDevice {
    int16_t rssi_dbm = -127;
    char address[13]{};
    char name[48]{};
};

struct BluetoothSnapshot {
    uint32_t revision = 0;
    uint32_t pcm_dropped = 0;
    uint32_t dac_underruns = 0;
    uint32_t dac_write_errors = 0;
    uint32_t metadata_revision = 0;
    uint32_t settings_revision = 0;
    uint32_t remote_command_revision = 0;
    BluetoothRemoteCommand remote_command = BluetoothRemoteCommand::None;
    BluetoothPlaybackState state = BluetoothPlaybackState::Unknown;
    BluetoothModuleRole module_role = BluetoothModuleRole::Unknown;
    BluetoothModuleRole requested_role = BluetoothModuleRole::Unknown;
    bool available = false;
    bool bridge_active = false;
    bool role_transitioning = false;
    bool settings_ready = false;
    bool settings_busy = false;
    bool settings_last_ok = true;
    bool scanning = false;
    bool source_relay_active = false;
    bool remote_rssi_available = false;
    bool remote_battery_available = false;
    int8_t module_i2s_config = -1;
    int8_t module_aux_config = -1;
    int8_t module_discoverable = -1;
    int8_t module_bluetooth_enabled = -1;
    int16_t module_avrcp_config = -1;
    int32_t module_profile = -1;
    uint32_t sample_rate_hz = 0;
    uint32_t position_ms = 0;
    uint32_t duration_ms = 0;
    uint8_t bits_per_sample = 0;
    uint8_t a2dp_status = 0;
    uint8_t avrcp_status = 0;
    int16_t remote_rssi_dbm = 0;
    uint8_t remote_battery_percent = 0;
    uint8_t paired_device_count = 0;
    uint8_t scan_device_count = 0;
    BluetoothOutputRoute output_route =
        BluetoothOutputRoute::DacAndBluetooth;
    char codec[16]{};
    char source[64]{};
    char title[96]{};
    char artist[96]{};
    char album[96]{};
    char module_name[48]{};
    char module_version[48]{};
    char connected_address[13]{};
    BluetoothPairedDevice paired_devices[kBluetoothPairedDeviceLimit]{};
    BluetoothScanDevice scan_devices[kBluetoothScanDeviceLimit]{};
};

// Native ESP-IDF adapter for the FSC-BT1058 (QCC5181) used by FusionEdge V2.
// It owns only UART2 and the second I2S RX channel. The DAC remains exclusively
// owned by AudioOutput, and PCM crosses the same epoch-protected producer API
// as Web and SD playback.
class BluetoothPlayer final : public PcmMirror {
public:
    explicit BluetoothPlayer(AudioOutput& output) : output_(output) {}
    ~BluetoothPlayer();
    BluetoothPlayer(const BluetoothPlayer&) = delete;
    BluetoothPlayer& operator=(const BluetoothPlayer&) = delete;

    esp_err_t begin();
    bool start(uint32_t output_epoch);
    void stop();
    bool ready() const { return ready_.load(std::memory_order_acquire); }
    bool bridgeActive() const {
        return bridge_active_.load(std::memory_order_acquire);
    }

    void toggle();
    void play();
    void pause();
    void next();
    void previous();
    void requestStatus();
    bool requestRole(BluetoothModuleRole role);

    // Role-specific settings are serialized by the Bluetooth task. Alias and
    // discoverability belong to Sink; paired-device removal belongs to Source.
    // Each mutating command is read back before settings_busy is cleared.
    bool requestSettingsRefresh();
    bool setAlias(const char* alias);
    bool setDiscoverable(bool enabled);
    bool forgetPairedDevice(const char* address);
    bool startSourceScan(uint8_t seconds = 10);
    bool connectSourceDevice(const char* address);
    bool disconnectSourceDevice();
    bool setOutputRoute(BluetoothOutputRoute route);
    void prepareOutputRoute(BluetoothOutputRoute route);

    void pushPcm(const int16_t* stereo, size_t frames,
                 uint32_t sample_rate_hz) override;
    bool localOutputEnabled() const override;

    void copySnapshot(BluetoothSnapshot& destination) const;
    bool popRemoteCommand(BluetoothRemoteCommand& command);

private:
    enum class RoleReconcileState : uint8_t {
        Assess,
        WaitDisconnect,
        WaitRoleReboot,
        WaitConfigSettle,
        WaitConfigReboot,
        Ready,
        Failed,
    };

    enum class SettingsOperation : uint8_t {
        Idle,
        RefreshPairStart,
        WaitRefreshPair,
        RefreshListStart,
        WaitRefreshList,
        RssiProbeStart,
        WaitRssiProbe,
        RemoteRssiStart,
        WaitRemoteRssi,
        AliasStart,
        WaitAliasSet,
        AliasVerifyStart,
        WaitAliasVerify,
        DiscoverableStart,
        WaitDiscoverableSet,
        DiscoverableVerifyStart,
        WaitDiscoverableVerify,
        ForgetStart,
        WaitForget,
        ScanEnableStart,
        WaitScanEnable,
        ScanStart,
        WaitScanCommand,
        ScanActive,
        ConnectEnableStart,
        WaitConnectEnable,
        ConnectStart,
        WaitConnectCommand,
        WaitConnect,
        SwitchDisconnectStart,
        WaitSwitchDisconnectCommand,
        WaitSwitchDisconnect,
        SwitchConnectTargetStart,
        WaitSwitchConnectTargetCommand,
        WaitSwitchConnectTarget,
        SwitchRollbackDisconnectStart,
        WaitSwitchRollbackDisconnectCommand,
        WaitSwitchRollbackDisconnect,
        SwitchRestorePreviousStart,
        WaitSwitchRestorePreviousCommand,
        WaitSwitchRestorePrevious,
        DisconnectStart,
        WaitDisconnectCommand,
        WaitDisconnect,
        RouteSetStart,
        WaitRouteSet,
        RouteVerifyStart,
        WaitRouteVerify,
        ReconnectStart,
        WaitReconnectCommand,
        WaitReconnect,
    };

    static void taskEntry(void* context);
    void run();
    void processUart();
    void consumeUartByte(char byte);
    void parseLine(const char* line);
    bool initI2sRx();
    void deinitI2sRx();
    bool initI2sTx();
    void deinitI2sTx();
    void sendAt(const char* command);
    void requestStreamInfo();
    void serviceStartupProbe(int64_t now_us);
    void restartStartupProbe(int64_t now_us, int64_t delay_us);
    void serviceRoleReconcile(int64_t now_us);
    bool enableBridge();
    void serviceSettingsOperation(int64_t now_us);
    void handleSettingsTerminal(bool accepted, int64_t now_us);
    void handlePairedListEntry(const char* value);
    void handleScanResult(const char* value);
    void serviceSourceRelay(int64_t now_us);
    bool startSourceRelay();
    void stopSourceRelay();
    static void sourceRelayTaskEntry(void* context);
    void sourceRelayRun();
    uint32_t sourceBufferedFrames() const;
    bool popSourcePcm(int16_t* output, size_t output_frames,
                      bool native_rate, uint32_t step_q16, uint32_t& phase_q16, int& applied_slip);
    void finishSettingsOperation(bool success);
    bool queueSettingsOperation(SettingsOperation operation);
    void clearMediaUnlocked();

    std::atomic<uint32_t> pcm_drop_count_{0};
    AudioOutput& output_;
    i2s_chan_handle_t rx_ = nullptr;
    i2s_chan_handle_t source_tx_ = nullptr;
    TaskHandle_t task_ = nullptr;
    TaskHandle_t source_relay_task_ = nullptr;
    SemaphoreHandle_t state_gate_ = nullptr;
    SemaphoreHandle_t bridge_gate_ = nullptr;
    SemaphoreHandle_t tx_gate_ = nullptr;
    QueueHandle_t remote_command_queue_ = nullptr;
    mutable BluetoothSnapshot snapshot_{};
    char line_[384]{};
    size_t line_length_ = 0;
    std::atomic<bool> ready_{false};
    std::atomic<bool> stop_task_{false};
    std::atomic<bool> bridge_active_{false};
    std::atomic<bool> bridge_start_pending_{false};
    std::atomic<uint32_t> output_epoch_{0};
    std::atomic<bool> sink_requested_{false};
    std::atomic<BluetoothModuleRole> requested_role_{BluetoothModuleRole::Unknown};
    std::atomic<uint32_t> role_request_revision_{0};
    std::atomic<BluetoothOutputRoute> output_route_{
        BluetoothOutputRoute::DacAndBluetooth};
    std::atomic<bool> source_relay_enabled_{false};
    std::atomic<bool> source_relay_stop_{false};
    std::atomic<bool> source_relay_fault_{false};
    std::atomic<uint32_t> source_input_rate_{48000};
    std::atomic<uint32_t> source_rate_revision_{0};
    int16_t* source_pcm_ring_ = nullptr;
    std::atomic<uint32_t> source_dropped_frames_{0};
    std::atomic<uint32_t> source_pcm_write_frame_{0};
    std::atomic<uint32_t> source_pcm_read_frame_{0};
    uint8_t startup_probe_step_ = 0;
    int64_t next_startup_probe_us_ = 0;
    bool startup_probe_active_ = true;
    bool startup_probe_complete_ = false;
    RoleReconcileState role_reconcile_state_ = RoleReconcileState::Assess;
    uint32_t applied_role_request_revision_ = UINT32_MAX;
    int64_t role_reconcile_due_us_ = 0;
    int64_t role_disconnect_deadline_us_ = 0;
    uint8_t role_reconcile_attempts_ = 0;
    SettingsOperation settings_operation_ = SettingsOperation::Idle;
    int64_t settings_due_us_ = 0;
    int64_t settings_deadline_us_ = 0;
    bool requested_discoverable_ = false;
    char requested_alias_[48]{};
    char requested_forget_address_[13]{};
    char requested_connect_address_[13]{};
    char source_switch_previous_address_[13]{};
    char source_switch_previous_name_[64]{};
    bool source_switch_target_reported_ = false;
    bool source_switch_previous_reported_ = false;
    uint8_t requested_scan_seconds_ = 10;
    int64_t next_source_audio_enable_us_ = 0;
    int64_t source_audio_enable_deadline_us_ = 0;
    int64_t next_source_relay_start_us_ = 0;
    bool source_audio_enable_pending_ = false;
    bool source_audio_path_ready_ = false;
    BluetoothPairedDevice paired_refresh_[kBluetoothPairedDeviceLimit]{};
    uint8_t paired_refresh_count_ = 0;
    uint8_t rssi_probe_index_ = 0;
    bool rssi_probe_matched_ = false;
    char rssi_probe_address_[13]{};
};

} // namespace audio
