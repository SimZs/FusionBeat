# Saját lejátszófelület

[English](README.md) · [Vissza a bemutatóhoz](../../README.hu.md) · [Telepítési útmutató](../../docs/INSTALL.hu.md)

1. Másold a teljes `classic` vagy `fusionbeat-big` könyvtárat új néven az EXE melletti `skins` mappába.
2. A másolat `skin.json` fájljában adj egyedi `id`-t (például `studio`) és megjelenítési nevet. Az `api_version` értéke 1. A meglévő mentésekben a Classic azonosítója `builtin`, a FusionBeat BIG azonosítója `jani`.
3. A főképernyőt a `player_layout.inc` építi fel LVGL-hívásokkal. Itt vannak az elemek méretei, színei, pozíciói és a gombok eseménykötései. A `meter_state.inc` kezeli a VU-méter üzemmódját, a `src/vu_meter.cpp` rajzolja a sávokat.
4. LVGL Pro esetén az adott firmware LVGL-verziójával kompatibilis export vezérlőinek, képeinek és betűkészleteinek forrásfájljait tedd a skin `src/` alkönyvtárába, a belső könyvtárszerkezetükkel együtt. Minden itt található `.c` és `.cpp` fájl külön fordul. A szimulátor és a hozzá tartozó `main` függvény maradjon az exportkönyvtáron kívül.
5. A skin gyökerébe tett opcionális `skin_export.h` a lejátszó építése előtt elérhető. Innen a C fejléc például így vehető fel:

   ```cpp
   extern "C" {
   #include "src/generated/player.h"
   }
   ```

   A `player_layout.inc`-ben hívd meg az export tényleges létrehozó függvényét a megfelelő szülővel. Például egy `create_station_label(parent)` függvénynél a meglévő állomásfelirat létrehozását cseréld a generált hívásra. A rádió adatfrissítéséhez és az enkóderhez tartsd meg a megfelelő objektumváltozókat, a `bind_value`, `bind_control`, `bindAction` és fókuszkötéseket. A FusionBeat inicializálja az LVGL-t és kezeli a közös menüket.
   Teljes képernyőkészlethez a skin gyökerébe tett opcionális `screens.inc` adhat saját `bool build_builtin_landscape_skin(ui::skin::BuildContext& context)` belépési pontot. A beépített megvalósítás a firmware `src/ui/ui_task.cpp` fájljában mutatja a közös oldalak felépítési sorrendjét.

6. A kompatibilis profilokban add hozzá az új skin azonosítóját a `capabilities.allowed_skins` listához. Indítsd újra a telepítőt, válaszd ki az új nevet a **Skin** mezőben, és indítsd a **Build** műveletet. Meglévő skin forrásának szerkesztése a következő fordításkor érvényesül.

## A profilok és a skinek párosítása

A telepítő a [hardverprofilok](../profiles) alapján szűri a telepített skineket. Az `assets.skin` tárolja a mentett választást. Az [SSD1322 OLED](../../docs/INSTALL.hu.md#ssd1322-oled) teljes képernyőit az [SSD1322/screens.inc](SSD1322/screens.inc) fájlban szerkesztheted.

| Felbontás | `capabilities.allowed_skins` |
| --- | --- |
| 256 × 64 OLED | `["ssd1322-oled"]` |
| 320 × 240 | `["builtin"]` |
| 480 × 272, 480 × 320 | `["builtin", "jani"]` |
