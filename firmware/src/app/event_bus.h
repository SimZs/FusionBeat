#pragma once

#include "app/model.h"
#include "freertos/FreeRTOS.h"

namespace app {
using UiEventObserver = void (*)(const UiEvent& event, void* context);

bool init_queues();
// Zero when inactive. Only the UI task acknowledges a displayed session.
uint32_t station_manager_session();
void acknowledge_station_manager(uint32_t session);
bool station_manager_presented();
bool post_ui(const UiEvent& event);
bool receive_ui(UiEvent& event, TickType_t timeout);
bool post_command(const Command& command);
// The controller's regular queue is not consumed until provisioning finishes.
bool take_boot_language(LanguageIndex& language, bool finish_boot = false);
bool receive_command(Command& command, TickType_t timeout);
uint32_t dropped_ui_events();
// Optional, non-owning observer for lightweight side effects derived from UI
// events. The callback runs in the posting task and therefore must never
// block; AlbumArtworkService only copies metadata into an overwrite queue.
void set_ui_event_observer(UiEventObserver observer, void* context);
// Additional non-owning observers may be registered by services which need a
// read-only projection of the UI state (for example the WebUI).  Callbacks run
// in the producer task just like the legacy observer and must remain bounded,
// allocation-free and non-blocking.
bool add_ui_event_observer(UiEventObserver observer, void* context);
void remove_ui_event_observer(UiEventObserver observer, void* context);
} // namespace app

