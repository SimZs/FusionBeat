#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "lvgl.h"

#include "ui/skin_contract.h"

namespace ui::skin {

// Runtime bridge between an editor-generated LVGL object tree and the stable
// FusionBeat UI contract.  The bridge owns no widgets and performs no audio,
// network or storage work: it only records semantic object bindings and routes
// LVGL events to controller-owned actions.
class Adapter {
public:
    using ActionId = app::ui_contract::ActionId;
    using ActionHandler = void (*)(ActionId action, lv_obj_t* source,
                                   lv_event_code_t event_code, void* context);

    static constexpr uint16_t kApiVersion = 1;
    static constexpr size_t kMaximumActionRoutes = 96;

    void clear();
    void setActionHandler(ActionHandler handler, void* context = nullptr);

    bool bindPage(PageId page, lv_obj_t* object);
    bool bindOverlay(OverlayId overlay, lv_obj_t* object);
    bool bindControl(ControlId control, lv_obj_t* object);
    bool bindValue(ValueId value, lv_obj_t* object);

    // Use this for ordinary buttons exported by any LVGL editor.  Sliders or
    // other widgets may select a different LVGL event code while still using
    // the same semantic ActionId.
    bool bindAction(lv_obj_t* object, ActionId action,
                    lv_event_code_t event_code = LV_EVENT_CLICKED);

    bool validate(const app::ui_contract::Capabilities& capabilities,
                  ValidationIssue* issue = nullptr) const;

    Bindings& bindings() { return bindings_; }
    const Bindings& bindings() const { return bindings_; }

    lv_obj_t* page(PageId page) const;
    lv_obj_t* overlay(OverlayId overlay) const;
    const ObjectList& controls(ControlId control) const;
    const ObjectList& values(ValueId value) const;

    // Widget-neutral helpers used by the controller and available to imported
    // skins.  Incompatible objects are ignored and reported through the
    // boolean return value instead of being cast unsafely.
    bool setText(ValueId value, const char* text) const;
    bool setNumericValue(ValueId value, int32_t number,
                         lv_anim_enable_t animation = LV_ANIM_OFF) const;
    void setValueState(ValueId value, lv_state_t state, bool enabled) const;
    void setValueHidden(ValueId value, bool hidden) const;
    void setControlAvailability(ControlId control,
                                app::ui_contract::Availability availability) const;

private:
    struct ActionRoute {
        Adapter* adapter = nullptr;
        ActionId action = ActionId::Count;
    };

    static void actionEvent(lv_event_t* event);

    Bindings bindings_{};
    std::array<ActionRoute, kMaximumActionRoutes> action_routes_{};
    size_t action_route_count_ = 0;
    ActionHandler action_handler_ = nullptr;
    void* action_context_ = nullptr;
};

} // namespace ui::skin
