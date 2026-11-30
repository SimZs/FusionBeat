#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "app/ui_contract.h"

struct _lv_obj_t;
using lv_obj_t = _lv_obj_t;

namespace ui::skin {

using app::ui_contract::ControlId;
using app::ui_contract::OverlayId;
using app::ui_contract::PageId;
using app::ui_contract::ValueId;

// A semantic control/value may appear on several generated screens (for
// example Back or the header clock).  Keep every corresponding object in one
// allocation-free list so the adapter can attach/render all of them.
struct ObjectList {
    static constexpr size_t kMaximumObjects = 12;
    std::array<lv_obj_t*, kMaximumObjects> objects{};
    uint8_t count = 0;

    bool add(lv_obj_t* object) {
        if (!object) return false;
        for (uint8_t index = 0; index < count; ++index) {
            if (objects[index] == object) return true;
        }
        if (count >= objects.size()) return false;
        objects[count++] = object;
        return true;
    }
    bool empty() const { return count == 0; }
};

// The only LVGL-specific object table an imported/generated skin must fill.
// An empty list is valid only for capability-optional bindings that the
// hardware variant does not expose.
struct Bindings {
    std::array<lv_obj_t*, app::ui_contract::index(PageId::Count)> pages{};
    std::array<lv_obj_t*, app::ui_contract::index(OverlayId::Count)> overlays{};
    std::array<ObjectList, app::ui_contract::index(ControlId::Count)> controls{};
    std::array<ObjectList, app::ui_contract::index(ValueId::Count)> values{};
};

enum class BindingKind : uint8_t { Page, Overlay, Control, Value };

struct ValidationIssue {
    BindingKind kind = BindingKind::Page;
    uint8_t index = 0;
    const char* semantic_name = nullptr;
};

// Returns the first missing required binding.  This makes a generated skin
// fail clearly during integration instead of crashing later on a null object.
bool validate(const Bindings& bindings, const app::ui_contract::Capabilities& capabilities,
              ValidationIssue* issue = nullptr);

const char* pageName(PageId page);
const char* overlayName(OverlayId overlay);
const char* controlName(ControlId control);
const char* valueName(ValueId value);

} // namespace ui::skin
