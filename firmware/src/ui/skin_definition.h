#pragma once

#include <cstdint>

#include "lvgl.h"

#include "app/ui_contract.h"
#include "ui/skin_adapter.h"

namespace ui::skin {

struct BuildContext {
    using PageFocusHandler = void (*)(app::ui_contract::PageId page,
                                      lv_obj_t* object, void* context);
    using OverlayFocusHandler = void (*)(app::ui_contract::OverlayId overlay,
                                         lv_obj_t* object, void* context);

    Adapter& adapter;
    lv_display_t* display = nullptr;
    lv_obj_t* root = nullptr;
    app::ui_contract::Capabilities capabilities{};
    uint16_t width = 0;
    uint16_t height = 0;
    PageFocusHandler add_page_focus = nullptr;
    OverlayFocusHandler add_overlay_focus = nullptr;
    void* focus_context = nullptr;

    bool bindPageControl(app::ui_contract::PageId page,
                         app::ui_contract::ControlId control, lv_obj_t* object,
                         app::ui_contract::ActionId action,
                         lv_event_code_t event_code = LV_EVENT_CLICKED) {
        const bool bound = adapter.bindControl(control, object) &&
                           adapter.bindAction(object, action, event_code);
        if (bound && add_page_focus) add_page_focus(page, object, focus_context);
        return bound;
    }

    bool bindOverlayControl(app::ui_contract::OverlayId overlay,
                            app::ui_contract::ControlId control,
                            lv_obj_t* object,
                            app::ui_contract::ActionId action,
                            lv_event_code_t event_code = LV_EVENT_CLICKED) {
        const bool bound = adapter.bindControl(control, object) &&
                           adapter.bindAction(object, action, event_code);
        if (bound && add_overlay_focus) {
            add_overlay_focus(overlay, object, focus_context);
        }
        return bound;
    }

    void focusPageObject(app::ui_contract::PageId page, lv_obj_t* object) const {
        if (add_page_focus) add_page_focus(page, object, focus_context);
    }

    void focusOverlayObject(app::ui_contract::OverlayId overlay,
                            lv_obj_t* object) const {
        if (add_overlay_focus) add_overlay_focus(overlay, object, focus_context);
    }
};

using BuildCallback = bool (*)(BuildContext& context);

// A generated skin exports one immutable definition.  The firmware keeps only
// one selected definition in the binary, so skins cost no runtime registry or
// dynamic-loader memory.
struct Definition {
    uint16_t api_version = Adapter::kApiVersion;
    const char* id = nullptr;
    const char* display_class = nullptr;
    BuildCallback build = nullptr;
};

enum class BuildResult : uint8_t {
    Ok,
    IncompatibleApi,
    InvalidDefinition,
    BuildFailed,
    MissingBinding,
};

BuildResult buildAndValidate(const Definition& definition, BuildContext& context,
                             ValidationIssue* issue = nullptr);

} // namespace ui::skin
