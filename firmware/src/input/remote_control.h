#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "app/remote_action.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/ir_receiver.h"

namespace input {

struct RemoteActionInfo {
    app::RemoteAction action;
    const char* key;
    const char* label_hu;
    const char* label_en;
};

struct RemoteBinding {
    hal::IrProtocol protocol = hal::IrProtocol::None;
    uint64_t code = 0;
};

struct RemoteSnapshot {
    bool enabled = false;
    bool learning = false;
    app::RemoteAction learning_action = app::RemoteAction::Power;
    uint8_t learning_slot = 0;
    bool last_valid = false;
    hal::IrFrame last{};
    uint32_t revision = 0;
    std::array<std::array<RemoteBinding, app::kRemoteCodeSlots>,
               app::kRemoteActionCount> bindings{};
};

class RemoteControl final {
public:
    RemoteControl() = default;
    ~RemoteControl();
    RemoteControl(const RemoteControl&) = delete;
    RemoteControl& operator=(const RemoteControl&) = delete;

    bool begin();
    RemoteSnapshot snapshot() const;
    bool startLearning(app::RemoteAction action, uint8_t slot);
    void cancelLearning();
    bool clear(app::RemoteAction action, uint8_t slot);
    bool replaceMappings(
        const std::array<std::array<RemoteBinding, app::kRemoteCodeSlots>,
                         app::kRemoteActionCount>& mappings);

    static const std::array<RemoteActionInfo, app::kRemoteActionCount>& actions();
    static const RemoteActionInfo* actionInfo(app::RemoteAction action);
    static bool findAction(const char* key, app::RemoteAction& action);

private:
    static void taskEntry(void* context);
    void run();
    void handleFrame(hal::IrFrame frame);
    bool loadMappings();
    bool saveMappingsLocked() const;
    static bool repeatable(app::RemoteAction action);

    mutable SemaphoreHandle_t mutex_ = nullptr;
    TaskHandle_t task_ = nullptr;
    hal::IrReceiver receiver_;
    std::array<std::array<RemoteBinding, app::kRemoteCodeSlots>,
               app::kRemoteActionCount> bindings_{};
    bool storage_ready_ = false;
    bool learning_ = false;
    app::RemoteAction learning_action_ = app::RemoteAction::Power;
    uint8_t learning_slot_ = 0;
    hal::IrFrame last_received_{};
    hal::IrFrame last_complete_{};
    int64_t last_complete_us_ = 0;
    uint32_t revision_ = 1;
    std::atomic<bool> enabled_{false};
};

} // namespace input
