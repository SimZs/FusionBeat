#include "input/remote_control.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app/event_bus.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "hal/hardware_config.h"
#include "net/edge_storage.h"

namespace {
constexpr char kTag[] = "fusionbeat_remote";
constexpr char kMappingsPath[] = "/edgefs/data/fusionbeat_ir.tsv";
constexpr char kTemporaryPath[] = "/edgefs/data/fusionbeat_ir.tsv.tmp";
constexpr int kTaskCore = 0;
// Below the LVGL task: receiving a key must never steal a display frame or
// audio/network recovery time.  The RMT ISR still captures edges in hardware.
constexpr int kTaskPriority = 2;
constexpr int kTaskStackBytes = 4096;
constexpr int64_t kRepeatWindowUs = 300000;

const std::array<input::RemoteActionInfo, app::kRemoteActionCount> kActions{{
    {app::RemoteAction::Power,          "power",           "Be-/kikapcsolás",     "Power"},
    {app::RemoteAction::PlayPause,      "play_pause",      "Lejátszás / szünet", "Play / pause"},
    {app::RemoteAction::Back,           "back",            "Vissza",              "Back"},
    {app::RemoteAction::Previous,       "previous",        "Előző",               "Previous"},
    {app::RemoteAction::Playlist,       "playlist",        "Lejátszási lista",    "Playlist"},
    {app::RemoteAction::Next,           "next",            "Következő",           "Next"},
    {app::RemoteAction::VolumeDown,     "volume_down",     "Halkítás",            "Volume down"},
    {app::RemoteAction::Source,         "source",          "Forrásválasztás",     "Source"},
    {app::RemoteAction::VolumeUp,       "volume_up",       "Hangosítás",          "Volume up"},
    {app::RemoteAction::Digit1,         "digit_1",         "1",                   "1"},
    {app::RemoteAction::Digit2,         "digit_2",         "2",                   "2"},
    {app::RemoteAction::Digit3,         "digit_3",         "3",                   "3"},
    {app::RemoteAction::Digit4,         "digit_4",         "4",                   "4"},
    {app::RemoteAction::Digit5,         "digit_5",         "5",                   "5"},
    {app::RemoteAction::Digit6,         "digit_6",         "6",                   "6"},
    {app::RemoteAction::Digit7,         "digit_7",         "7",                   "7"},
    {app::RemoteAction::Digit8,         "digit_8",         "8",                   "8"},
    {app::RemoteAction::Digit9,         "digit_9",         "9",                   "9"},
    {app::RemoteAction::Digit0,         "digit_0",         "0",                   "0"},
    {app::RemoteAction::Settings,       "settings",        "Beállítások",         "Settings"},
    {app::RemoteAction::Mute,           "mute",            "Némítás",             "Mute"},
    {app::RemoteAction::Favorites,      "favorites",       "Kedvencek",           "Favorites"},
    {app::RemoteAction::FavoriteToggle, "favorite_toggle", "Kedvenc hozzáadása",  "Toggle favorite"},
    {app::RemoteAction::Equalizer,      "equalizer",       "Hangszínszabályzó",   "Equalizer"},
    {app::RemoteAction::Output,         "output",          "Kimenetválasztás",    "Output"},
    {app::RemoteAction::Shuffle,        "shuffle",         "Keverés",             "Shuffle"},
    {app::RemoteAction::Repeat,         "repeat",          "Ismétlés",            "Repeat"},
    {app::RemoteAction::Weather,        "weather",         "Időjárás",            "Weather"},
    {app::RemoteAction::Up,             "up",              "Fel",                 "Up"},
    {app::RemoteAction::Down,           "down",            "Le",                  "Down"},
    {app::RemoteAction::Left,           "left",            "Balra",               "Left"},
    {app::RemoteAction::Right,          "right",           "Jobbra",              "Right"},
    {app::RemoteAction::Ok,             "ok",              "OK",                  "OK"},
    {app::RemoteAction::Home,           "home",            "Főképernyő",          "Home"},
}};
static_assert(kActions.size() == app::kRemoteActionCount);

size_t actionIndex(app::RemoteAction action) {
    return static_cast<size_t>(action);
}
} // namespace

namespace input {

RemoteControl::~RemoteControl() {
    if (task_) vTaskDelete(task_);
    if (mutex_) vSemaphoreDelete(mutex_);
}

const std::array<RemoteActionInfo, app::kRemoteActionCount>& RemoteControl::actions() {
    return kActions;
}

const RemoteActionInfo* RemoteControl::actionInfo(app::RemoteAction action) {
    const size_t index = actionIndex(action);
    return index < kActions.size() ? &kActions[index] : nullptr;
}

bool RemoteControl::findAction(const char* key, app::RemoteAction& action) {
    if (!key) return false;
    for (const auto& item : kActions) {
        if (std::strcmp(item.key, key) == 0) {
            action = item.action;
            return true;
        }
    }
    return false;
}

bool RemoteControl::begin() {
#if !FUSIONBEAT_HAS_IR
    ESP_LOGI(kTag, "IR remote disabled by myhardware.h");
    return true;
#else
    if (task_) return true;
    mutex_ = xSemaphoreCreateMutex();
    if (!mutex_) return false;
    storage_ready_ = net::mountEdgeStorage() == ESP_OK;
    if (storage_ready_) loadMappings();
    if (xTaskCreatePinnedToCore(taskEntry, "ir_remote", kTaskStackBytes, this,
                                kTaskPriority, &task_, kTaskCore) != pdPASS) {
        task_ = nullptr;
        return false;
    }
    return true;
#endif
}

RemoteSnapshot RemoteControl::snapshot() const {
    RemoteSnapshot result{};
    result.enabled = enabled_.load(std::memory_order_acquire);
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) != pdTRUE) return result;
    result.learning = learning_;
    result.learning_action = learning_action_;
    result.learning_slot = learning_slot_;
    result.last_valid = last_received_.protocol != hal::IrProtocol::None;
    result.last = last_received_;
    result.revision = revision_;
    result.bindings = bindings_;
    xSemaphoreGive(mutex_);
    return result;
}

bool RemoteControl::startLearning(app::RemoteAction action, uint8_t slot) {
    if (!enabled_.load(std::memory_order_acquire) || actionIndex(action) >= kActions.size() ||
        slot >= app::kRemoteCodeSlots || !mutex_ ||
        xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    learning_ = true;
    learning_action_ = action;
    learning_slot_ = slot;
    ++revision_;
    xSemaphoreGive(mutex_);
    const auto* info = actionInfo(action);
    ESP_LOGI(kTag, "learning armed: action=%s slot=%u",
             info ? info->key : "?", static_cast<unsigned>(slot + 1));
    return true;
}

void RemoteControl::cancelLearning() {
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) != pdTRUE) return;
    if (learning_) {
        learning_ = false;
        ++revision_;
    }
    xSemaphoreGive(mutex_);
}

bool RemoteControl::replaceMappings(
    const std::array<std::array<RemoteBinding, app::kRemoteCodeSlots>,
                     app::kRemoteActionCount>& mappings) {
    if (!mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(250)) != pdTRUE) return false;
    const auto previous = bindings_;
    bindings_ = mappings;
    learning_ = false;
    ++revision_;
    const bool saved = !storage_ready_ || saveMappingsLocked();
    if (!saved) bindings_ = previous;
    xSemaphoreGive(mutex_);
    if (saved) ESP_LOGI(kTag, "complete IR profile saved in one transaction");
    return saved;
}

bool RemoteControl::clear(app::RemoteAction action, uint8_t slot) {
    if (actionIndex(action) >= kActions.size() || slot >= app::kRemoteCodeSlots ||
        !mutex_ || xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) != pdTRUE) return false;
    bindings_[actionIndex(action)][slot] = {};
    if (learning_ && learning_action_ == action && learning_slot_ == slot) learning_ = false;
    ++revision_;
    const bool saved = !storage_ready_ || saveMappingsLocked();
    xSemaphoreGive(mutex_);
    return saved;
}

void RemoteControl::taskEntry(void* context) {
    static_cast<RemoteControl*>(context)->run();
}

void RemoteControl::run() {
#if FUSIONBEAT_HAS_IR
    const esp_err_t status = receiver_.begin();
    if (status != ESP_OK) {
        ESP_LOGE(kTag, "IR receiver init failed: %s", esp_err_to_name(status));
        task_ = nullptr;
        vTaskDelete(nullptr);
        return;
    }
    enabled_.store(true, std::memory_order_release);
    ESP_LOGI(kTag, "remote registry ready: %u actions, %u code slots/action",
             static_cast<unsigned>(kActions.size()),
             static_cast<unsigned>(app::kRemoteCodeSlots));
    while (true) {
        hal::IrFrame frame{};
        if (receiver_.wait(frame, portMAX_DELAY)) handleFrame(frame);
    }
#endif
}

bool RemoteControl::repeatable(app::RemoteAction action) {
    switch (action) {
    case app::RemoteAction::VolumeDown:
    case app::RemoteAction::VolumeUp:
    case app::RemoteAction::Previous:
    case app::RemoteAction::Next:
    case app::RemoteAction::Up:
    case app::RemoteAction::Down:
    case app::RemoteAction::Left:
    case app::RemoteAction::Right:
        return true;
    default:
        return false;
    }
}

void RemoteControl::handleFrame(hal::IrFrame frame) {
    const int64_t now = esp_timer_get_time();
    if (frame.repeat) {
        if (last_complete_.protocol == hal::IrProtocol::None ||
            now - last_complete_us_ > kRepeatWindowUs) return;
        frame = last_complete_;
        frame.repeat = true;
        last_complete_us_ = now;
    } else {
        last_complete_ = frame;
        last_complete_us_ = now;
    }

    app::RemoteAction matched = app::RemoteAction::Count;
    bool learned = false;
    if (mutex_ && xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        last_received_ = frame;
        if (learning_ && !frame.repeat) {
            bindings_[actionIndex(learning_action_)][learning_slot_] =
                {frame.protocol, frame.code};
            matched = learning_action_;
            learning_ = false;
            ++revision_;
            learned = true;
            saveMappingsLocked();
        } else if (!learning_) {
            for (size_t action = 0; action < bindings_.size() &&
                                    matched == app::RemoteAction::Count; ++action) {
                for (const auto& binding : bindings_[action]) {
                    if ((binding.protocol == frame.protocol && binding.code == frame.code) ||
                        (frame.legacy_hash && binding.protocol == hal::IrProtocol::RawHash &&
                         binding.code == frame.legacy_hash)) {
                        matched = static_cast<app::RemoteAction>(action);
                        break;
                    }
                }
            }
        }
        xSemaphoreGive(mutex_);
    }

    const auto* info = actionInfo(matched);
    if (learned) {
        ESP_LOGI(kTag, "learned %s: %s 0x%016llX",
                 info ? info->key : "?", hal::irProtocolName(frame.protocol),
                 static_cast<unsigned long long>(frame.code));
        return; // Learning a key must not execute it as well.
    }
    if (matched == app::RemoteAction::Count) {
        if (!frame.repeat) {
            ESP_LOGI(kTag, "unmapped: %s 0x%016llX symbols=%u",
                     hal::irProtocolName(frame.protocol),
                     static_cast<unsigned long long>(frame.code), frame.symbol_count);
        }
        return;
    }
    if (frame.repeat && !repeatable(matched)) return;
    app::UiEvent event{};
    event.kind = app::UiEventKind::RemoteAction;
    event.remote_action = matched;
    event.remote_repeat = frame.repeat;
    if (!app::post_ui(event)) {
        ESP_LOGW(kTag, "UI queue full; remote action dropped: %s", info ? info->key : "?");
    }
}

bool RemoteControl::loadMappings() {
    FILE* file = std::fopen(kMappingsPath, "rb");
    if (!file) {
        ESP_LOGI(kTag, "no FusionBeat IR mapping yet; WebUI learning is ready");
        return true;
    }
    char line[128];
    size_t loaded = 0;
    while (std::fgets(line, sizeof(line), file)) {
        if (line[0] == '#') continue;
        char* key = std::strtok(line, "\t\r\n");
        char* slot_text = std::strtok(nullptr, "\t\r\n");
        char* protocol_text = std::strtok(nullptr, "\t\r\n");
        char* code_text = std::strtok(nullptr, "\t\r\n");
        app::RemoteAction action{};
        if (!key || !slot_text || !protocol_text || !code_text || !findAction(key, action)) continue;
        const long slot = std::strtol(slot_text, nullptr, 10);
        const long protocol = std::strtol(protocol_text, nullptr, 10);
        const uint64_t code = std::strtoull(code_text, nullptr, 0);
        if (slot < 0 || slot >= static_cast<long>(app::kRemoteCodeSlots) ||
            protocol <= static_cast<long>(hal::IrProtocol::None) ||
            protocol > static_cast<long>(hal::IrProtocol::RawHash) || !code) continue;
        bindings_[actionIndex(action)][slot] =
            {static_cast<hal::IrProtocol>(protocol), code};
        ++loaded;
    }
    std::fclose(file);
    ESP_LOGI(kTag, "loaded %u learned IR codes", static_cast<unsigned>(loaded));
    return true;
}

bool RemoteControl::saveMappingsLocked() const {
    if (!storage_ready_) return false;
    FILE* file = std::fopen(kTemporaryPath, "wb");
    if (!file) return false;
    bool ok = std::fputs("# FusionBeat IR mappings v1\n", file) >= 0;
    for (size_t action = 0; ok && action < bindings_.size(); ++action) {
        for (size_t slot = 0; slot < app::kRemoteCodeSlots; ++slot) {
            const RemoteBinding& binding = bindings_[action][slot];
            if (binding.protocol == hal::IrProtocol::None) continue;
            if (std::fprintf(file, "%s\t%u\t%u\t0x%016llX\n",
                             kActions[action].key, static_cast<unsigned>(slot),
                             static_cast<unsigned>(binding.protocol),
                             static_cast<unsigned long long>(binding.code)) < 0) {
                ok = false;
                break;
            }
        }
    }
    if (ok) ok = std::fflush(file) == 0;
    if (std::fclose(file) != 0) ok = false;
    if (ok) ok = std::rename(kTemporaryPath, kMappingsPath) == 0;
    if (!ok) {
        std::remove(kTemporaryPath);
        ESP_LOGE(kTag, "could not persist IR mappings");
    }
    return ok;
}

} // namespace input
