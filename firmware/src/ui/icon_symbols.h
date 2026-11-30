#pragma once

#include "lvgl.h"

LV_FONT_DECLARE(fusionbeat_stars_18);
LV_FONT_DECLARE(fusionbeat_settings_32);
LV_FONT_DECLARE(fusionbeat_battery_source_18);

namespace ui::icon {

// DejaVu Sans, see DEJAVU-LICENSE.txt.
inline constexpr char star_outline[] = "\u2606";
inline constexpr char star_filled[] = "\u2605";

// Google Material Symbols Outlined, FILL 0, weight 400, grade 0, optical size 24.
// Rasterized at 32 px for the settings tiles. See MATERIAL-SYMBOLS-LICENSE.txt.
inline constexpr char language[] = "\uea07";
inline constexpr char desktop_windows[] = "\ue30c";
inline constexpr char globe_location_pin[] = "\uf35d";
inline constexpr char alarm[] = "\ue855";
inline constexpr char network_manage[] = "\uf7ab";
inline constexpr char settings_bluetooth[] = "\ue8bb";
inline constexpr char tune[] = "\ue429";
inline constexpr char partly_cloudy_day[] = "\uf172";
inline constexpr char lightstrip[] = "\U000fff75";
inline constexpr char library_music[] = "\ue030";
inline constexpr char dashboard_customize[] = "\ue99b";
inline constexpr char info[] = "\ue88e";

// Material Symbols Outlined, rasterized at 18 px for the battery indicator.
inline constexpr char radio[] = "\ue03e";
inline constexpr char mobile_charge[] = "\uf2e3";
inline constexpr char headphones[] = "\uf01f";

} // namespace ui::icon
