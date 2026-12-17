# Creating a player skin

[Magyar](README.hu.md) · [Back to FusionBeat](../../README.md) · [Installation guide](../../docs/INSTALL.md)

1. Copy the complete `classic` or `fusionbeat-big` directory under a new name into the `skins` folder next to the installer executable.
2. In the copy’s `skin.json`, give it a unique `id` (for example, `studio`) and a display name. Set `api_version` to 1. Existing profiles use `builtin` for Classic and `jani` for FusionBeat BIG.
3. The `player_layout.inc` file builds the main screen using LVGL. Edit it to change sizes, colours, positions and button event bindings. The `meter_state.inc` file manages the VU meter mode and `src/vu_meter.cpp` draws its bars.
4. For an LVGL Pro export, use a version compatible with the firmware’s LVGL version. Place the exported widget, image and font sources under the skin’s `src/` directory, preserving their directory structure. Each `.c` and `.cpp` file there is compiled separately. Keep the simulator and its `main` function outside this directory.
5. An optional `skin_export.h` at the skin root is included before the player is built. To include a generated C header, use:

   ```cpp
   extern "C" {
   #include "src/generated/player.h"
   }
   ```

   In `player_layout.inc`, call the exported creation function with the appropriate parent. For example, replace the code that creates the station label with the generated `create_station_label(parent)` call. Keep the corresponding object references, `bind_value`, `bind_control`, `bindAction` and focus bindings so the radio can update the screen and navigate it with an encoder. FusionBeat initializes LVGL and manages the shared menus.

   To provide a full set of screens, add an optional `screens.inc` at the skin root with a `bool build_builtin_landscape_skin(ui::skin::BuildContext& context)` entry point. The built-in implementation in `firmware/src/ui/ui_task.cpp` shows the order in which the shared pages are created.
6. Add the new skin ID to `capabilities.allowed_skins` in each compatible profile. Restart the installer, select the new name in **Skin**, and choose **Build**. Edits to an existing skin take effect on the next build.

## Matching profiles to skins

The installer filters installed skins by [hardware profile](../profiles). The `assets.skin` field stores the saved choice. To edit the screens for the [SSD1322 OLED](../../docs/INSTALL.md#ssd1322-oled), open [SSD1322/screens.inc](SSD1322/screens.inc).

| Resolution | `capabilities.allowed_skins` |
| --- | --- |
| 256 × 64 OLED | `["ssd1322-oled"]` |
| 320 × 240 | `["builtin"]` |
| 480 × 272, 480 × 320 | `["builtin", "jani"]` |
