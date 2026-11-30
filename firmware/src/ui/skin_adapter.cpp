#include "ui/skin_adapter.h"

#include <algorithm>

namespace ui::skin {

void Adapter::clear() {
    bindings_ = {};
    action_routes_ = {};
    action_route_count_ = 0;
}

void Adapter::setActionHandler(ActionHandler handler, void* context) {
    action_handler_ = handler;
    action_context_ = context;
}

bool Adapter::bindPage(PageId page_id, lv_obj_t* object) {
    const size_t item = app::ui_contract::index(page_id);
    if (!object || item >= bindings_.pages.size()) return false;
    lv_obj_t*& slot = bindings_.pages[item];
    if (slot && slot != object) return false;
    slot = object;
    return true;
}

bool Adapter::bindOverlay(OverlayId overlay_id, lv_obj_t* object) {
    const size_t item = app::ui_contract::index(overlay_id);
    if (!object || item >= bindings_.overlays.size()) return false;
    lv_obj_t*& slot = bindings_.overlays[item];
    if (slot && slot != object) return false;
    slot = object;
    return true;
}

bool Adapter::bindControl(ControlId control, lv_obj_t* object) {
    const size_t item = app::ui_contract::index(control);
    return item < bindings_.controls.size() && bindings_.controls[item].add(object);
}

bool Adapter::bindValue(ValueId value, lv_obj_t* object) {
    const size_t item = app::ui_contract::index(value);
    return item < bindings_.values.size() && bindings_.values[item].add(object);
}

bool Adapter::bindAction(lv_obj_t* object, ActionId action,
                         lv_event_code_t event_code) {
    if (!object || action == ActionId::Count || !action_handler_ ||
        action_route_count_ >= action_routes_.size()) {
        return false;
    }
    ActionRoute& route = action_routes_[action_route_count_++];
    route.adapter = this;
    route.action = action;
    lv_obj_add_event_cb(object, actionEvent, event_code, &route);
    return true;
}

bool Adapter::validate(const app::ui_contract::Capabilities& capabilities,
                       ValidationIssue* issue) const {
    return ui::skin::validate(bindings_, capabilities, issue);
}

lv_obj_t* Adapter::page(PageId page_id) const {
    const size_t item = app::ui_contract::index(page_id);
    return item < bindings_.pages.size() ? bindings_.pages[item] : nullptr;
}

lv_obj_t* Adapter::overlay(OverlayId overlay_id) const {
    const size_t item = app::ui_contract::index(overlay_id);
    return item < bindings_.overlays.size() ? bindings_.overlays[item] : nullptr;
}

const ObjectList& Adapter::controls(ControlId control) const {
    static const ObjectList empty{};
    const size_t item = app::ui_contract::index(control);
    return item < bindings_.controls.size() ? bindings_.controls[item] : empty;
}

const ObjectList& Adapter::values(ValueId value) const {
    static const ObjectList empty{};
    const size_t item = app::ui_contract::index(value);
    return item < bindings_.values.size() ? bindings_.values[item] : empty;
}

bool Adapter::setText(ValueId value, const char* text) const {
    bool compatible = true;
    for (lv_obj_t* object : values(value).objects) {
        if (!object) continue;
        if (!lv_obj_has_class(object, &lv_label_class)) {
            compatible = false;
            continue;
        }
        lv_label_set_text(object, text ? text : "");
    }
    return compatible;
}

bool Adapter::setNumericValue(ValueId value, int32_t number,
                              lv_anim_enable_t animation) const {
    bool compatible = true;
    for (lv_obj_t* object : values(value).objects) {
        if (!object) continue;
        if (lv_obj_has_class(object, &lv_slider_class)) {
            lv_slider_set_value(object, number, animation);
        } else if (lv_obj_has_class(object, &lv_bar_class)) {
            lv_bar_set_value(object, number, animation);
        } else if (lv_obj_has_class(object, &lv_arc_class)) {
            lv_arc_set_value(object, number);
        } else {
            compatible = false;
        }
    }
    return compatible;
}

void Adapter::setValueState(ValueId value, lv_state_t state, bool enabled) const {
    for (lv_obj_t* object : values(value).objects) {
        if (!object) continue;
        if (enabled) lv_obj_add_state(object, state);
        else lv_obj_remove_state(object, state);
    }
}

void Adapter::setValueHidden(ValueId value, bool hidden) const {
    for (lv_obj_t* object : values(value).objects) {
        if (object) lv_obj_set_hidden(object, hidden);
    }
}

void Adapter::setControlAvailability(
    ControlId control, app::ui_contract::Availability availability) const {
    for (lv_obj_t* object : controls(control).objects) {
        if (!object) continue;
        lv_obj_set_hidden(object,
                          availability == app::ui_contract::Availability::Hidden);
        if (availability == app::ui_contract::Availability::Disabled) {
            lv_obj_add_state(object, LV_STATE_DISABLED);
        } else {
            lv_obj_remove_state(object, LV_STATE_DISABLED);
        }
    }
}

void Adapter::actionEvent(lv_event_t* event) {
    auto* route = static_cast<ActionRoute*>(lv_event_get_user_data(event));
    if (!route || !route->adapter || !route->adapter->action_handler_) return;
    route->adapter->action_handler_(route->action, lv_event_get_target_obj(event),
                                    lv_event_get_code(event),
                                    route->adapter->action_context_);
}

} // namespace ui::skin
