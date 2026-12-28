#include "app/event_bus.h"

#include <atomic>
#include "esp_heap_caps.h"
#include "freertos/queue.h"

namespace {
QueueHandle_t ui_queue = nullptr;
QueueHandle_t command_queue = nullptr;
StaticQueue_t ui_queue_control{};
StaticQueue_t command_queue_control{};
std::atomic<uint32_t> dropped{0};
// Single producer (main task), independent of the bounded UI queue.
uint32_t manager_sequence = 0;
std::atomic<uint32_t> manager_requested{0};
std::atomic<uint32_t> manager_displayed{0};
constexpr int kNoLanguageRequest = -1;
constexpr int kBootFinished = -2;
std::atomic<int> boot_language{kNoLanguageRequest};
constexpr size_t kUiObserverCount = 4;
std::atomic<app::UiEventObserver> ui_observers[kUiObserverCount]{};
std::atomic<void*> ui_observer_contexts[kUiObserverCount]{};
portMUX_TYPE ui_observer_mux = portMUX_INITIALIZER_UNLOCKED;
}

namespace app {
bool init_queues() {
    if (ui_queue && command_queue) return true;
    constexpr size_t ui_depth = 24;
    constexpr size_t command_depth = 8;
    constexpr size_t ui_bytes = ui_depth * sizeof(UiEvent);
    // Only tasks copy these payloads. Keep the scheduler's queue controls
    // internal and use PSRAM for the lifetime of the two application queues.
    auto* storage = static_cast<uint8_t*>(heap_caps_malloc_prefer(
        ui_bytes + command_depth * sizeof(Command), 2,
        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!storage) return false;
    ui_queue = xQueueCreateStatic(ui_depth, sizeof(UiEvent), storage, &ui_queue_control);
    command_queue = xQueueCreateStatic(command_depth, sizeof(Command), storage + ui_bytes,
                                       &command_queue_control);
    return ui_queue != nullptr && command_queue != nullptr;
}

uint32_t station_manager_session() {
    return manager_requested.load(std::memory_order_acquire);
}

void acknowledge_station_manager(uint32_t session) {
    manager_displayed.store(session, std::memory_order_release);
}

bool station_manager_presented() {
    const auto session = station_manager_session();
    return session && session == manager_displayed.load(std::memory_order_acquire);
}

bool post_ui(const UiEvent& event) {
    if (event.kind == UiEventKind::StationManagerSessionChanged) {
        if (event.station_manager_active && ++manager_sequence == 0) ++manager_sequence;
        manager_requested.store(event.station_manager_active ? manager_sequence : 0,
                                std::memory_order_release);
    }
    const bool queued = ui_queue && xQueueSend(ui_queue, &event, 0) == pdTRUE;
    // State projections (WebUI, MQTT and artwork lookup) must still see the
    // newest event if the bounded LVGL queue is momentarily full. They are
    // non-owning, fixed-size observers and never call LVGL or block here.
    for (size_t index = 0; index < kUiObserverCount; ++index) {
        UiEventObserver observer =
            ui_observers[index].load(std::memory_order_acquire);
        if (observer) {
            observer(event, ui_observer_contexts[index].load(
                                std::memory_order_acquire));
        }
    }
    if (queued) {
        return true;
    }
    ++dropped;
    return false;
}

bool receive_ui(UiEvent& event, TickType_t timeout) {
    return ui_queue && xQueueReceive(ui_queue, &event, timeout) == pdTRUE;
}

bool post_command(const Command& command) {
    if (command.kind == CommandKind::SetLanguage && command_queue) {
        // Coalesce rapid selections while the boot loop owns the settings.
        // If it just closed the slot, fall through to the regular queue.
        int pending = boot_language.load();
        while (pending != kBootFinished) {
            if (boot_language.compare_exchange_weak(pending, command.language_index)) return true;
        }
    }
    return command_queue && xQueueSend(command_queue, &command, 0) == pdTRUE;
}

bool take_boot_language(LanguageIndex& language, bool finish_boot) {
    const int pending = boot_language.exchange(finish_boot ? kBootFinished : kNoLanguageRequest);
    if (pending < 0) return false;
    language = static_cast<LanguageIndex>(pending);
    return true;
}

bool receive_command(Command& command, TickType_t timeout) {
    return command_queue && xQueueReceive(command_queue, &command, timeout) == pdTRUE;
}

uint32_t dropped_ui_events() { return dropped.load(); }

void set_ui_event_observer(UiEventObserver observer, void* context) {
    // Publish the context first so a newly visible callback can never observe
    // an older service instance.
    taskENTER_CRITICAL(&ui_observer_mux);
    ui_observer_contexts[0].store(context, std::memory_order_release);
    ui_observers[0].store(observer, std::memory_order_release);
    taskEXIT_CRITICAL(&ui_observer_mux);
}

bool add_ui_event_observer(UiEventObserver observer, void* context) {
    if (!observer) return false;
    bool added = false;
    taskENTER_CRITICAL(&ui_observer_mux);
    for (size_t index = 1; index < kUiObserverCount; ++index) {
        if (ui_observers[index].load(std::memory_order_acquire) == observer &&
            ui_observer_contexts[index].load(std::memory_order_acquire) == context) {
            added = true;
            break;
        }
    }
    if (!added) {
        for (size_t index = 1; index < kUiObserverCount; ++index) {
            if (ui_observers[index].load(std::memory_order_acquire)) continue;
            // Registration is serialized: publish the matching context first,
            // then make the callback visible to lock-free event posting.
            ui_observer_contexts[index].store(context, std::memory_order_release);
            ui_observers[index].store(observer, std::memory_order_release);
            added = true;
            break;
        }
    }
    taskEXIT_CRITICAL(&ui_observer_mux);
    return added;
}

void remove_ui_event_observer(UiEventObserver observer, void* context) {
    taskENTER_CRITICAL(&ui_observer_mux);
    for (size_t index = 1; index < kUiObserverCount; ++index) {
        if (ui_observers[index].load(std::memory_order_acquire) != observer ||
            ui_observer_contexts[index].load(std::memory_order_acquire) != context) {
            continue;
        }
        ui_observers[index].store(nullptr, std::memory_order_release);
        ui_observer_contexts[index].store(nullptr, std::memory_order_release);
    }
    taskEXIT_CRITICAL(&ui_observer_mux);
}
} // namespace app
