# Telepítés Windows alatt

[English](INSTALL.md) · [Vissza a bemutatóhoz](../README.hu.md)

## Első telepítés

1. Csomagold ki a teljes kiadást egy mappába. A `tools` és a `firmware` egymás mellett legyen.
2. Indítsd el a `tools/FusionBeatInstaller.exe` programot. A telepítő automatikusan megtalálja a mellékelt firmware-forrást. Ha máshová tetted, a **File → Firmware folder** menüben jelölheted ki az adott kiadás `firmware` mappáját.
3. Az első fordítás automatikusan letölti a Python és PlatformIO környezetet, majd az ESP32-S3 fordítóeszközeit. Ehhez internetkapcsolat, több GB szabad lemezterület és idő kell. A **Build → Prepare build environment** menüponttal a Python és a PlatformIO letöltését előre is elindíthatod. Később a program a saját Windows-fiókodban tárolt eszközöket használja.
4. Válaszd ki a rádiód kijelzőjét és érintésvezérlőjét. Normal módban add meg a bekötésed szerinti GPIO-kat, és kapcsold ki a hiányzó perifériákat. Opcionálisan választhatsz másodlagos nyelvet és névnaptárat. Az angol nyelv be van építve. A **Setup WiFi** gombbal előre megadhatod a hálózatodat. Frissítéskor kikapcsolt **Full erase** mellett is hozzáadhatsz hálózatot vagy módosíthatod a jelszavát. Üres lista esetén a telepítő kihagyja a Wi-Fi-adatok írását.
5. Ha először csak kipróbálnád a fordítást, válaszd a **Build firmware** gombot. A kész csomag a `%USERPROFILE%\.fusionbeat\builds` mappába kerül. Ehhez még nem kell rádió.
6. Telepítéshez csatlakoztasd a rádiót USB-adatkábellel, és válaszd ki a COM-portját. A **Full erase** teljesen törli a rádiót, a lejátszási listával és a beállításokkal együtt. Tiszta első telepítéskor használd. A beállításaid megtartásához frissítés előtt kapcsold ki.
7. A **Build + upload** lefordítja és feltölti a firmware-t. Egy korábban elkészült, azonos hardverhez való csomagot a **Build → Install existing build package…** menüponttal telepíthetsz. Itt a `build-manifest.json` fájlt tartalmazó mappát válaszd. A részletes súgót az **F1** nyitja meg.

## Guition NV3041A + GT911

A 480×272-es profil a 16 MB flashsel és 8 MB PSRAM-mal szerelt, módosított Guition JC4827W543 panelhez készült. A kijelző négy QSPI-adatvonalat használ, az érintő I²C-n, a microSD külön SPI-buszon működik. Az infravevő kimenete a GPIO7-re, a WS2812 adatbemenete a GPIO15-re kerül. A power gombot a GPIO16 és a GND közé kösd. Tiszta telepítés után a LED-szalag kikapcsolva indul.

A profil egy MCP23017-re kötött enkódert tartalmaz. A bővítő címe 0x20, az INTA a GPIO6-ra megy. Az A, B és gomb jelek rendre a GPA0, GPA1 és GPA2 lábakra kerülnek. Ha nincs bővítő a panelen, kapcsold ki a **Rotary encoder** opciót.

## Egy adatvonalas SPI-kijelző bekötése

A kijelző **SDO** (más néven **LCD MISO** vagy **TFT MISO**) lábát hagyd szabadon. A FusionBeat a MOSI vonalon küldi a képet a kijelzőre. Egyes modulok az SDO lábukkal zavarhatják az osztott buszon az érintés vagy az SD-kártya olvasását.

Ha az XPT2046 és az SD-kártya közös SPI buszt használ, az érintővezérlő **T_DO** és a kártya **SD MISO** (DO) lábát ugyanarra az ESP32-bemenetre kösd. Ennek a GPIO-számát add meg a **Touch controller** és az **SD card** alatt. Az SCK és a MOSI közös lehet, a három eszköz CS lábához külön GPIO kell. Az FT6x36 érintővezérlő I²C-n kommunikál.

## DAC és MCLK

A **DAC and amplifier → MCLK GPIO (optional)** mezőbe annak a szabad ESP-kimenetnek a számát írd, amelyet a DAC MCLK lábára kötöttél. A CS4344-hez a DATA az SDIN-re, a BCLK a DEM/SCLK-ra, az LRCK az LRCK-ra, az MCLK az MCLK-ra csatlakozik. A firmware a mintavételi frekvenciához igazítja az órajelet. Háromvezetékes PCM5102A-modulnál hagyd üresen a mezőt. A `-1` is kikapcsolt állapotot jelent.

## Állomások kezelése

- A `tools/FusionBeatStationManager.exe` a lejátszási listák és az állomáslogók kezelésére szolgál.
- A `tools/MyOnlineRadioIdLookup.exe` keresőmezőjébe írd be például, hogy **petőfi**, majd nyomj Entert. Jelölj ki egy találatot, és válaszd az **ID másolása** gombot. Az azonosítót a Station Managerben a megfelelő adó MyOnlineRadio mezőjébe illesztheted. A kereső a magyar MyOnlineRadio állomáslinkjeit is elfogadja.

## Enkóderek és nyomógombok

A **Rotary encoder 1** és **Rotary encoder 2** részekben külön állítható a bekötés. Az `ec11` közvetlen ESP GPIO-t, az `mcp23017` a bővítő lábát jelenti. A Bluetooth-csatlakozó újrafelhasználásához kapcsold ki a profil Bluetooth-modulját.

A **Panel buttons** alatt minden gombhoz választhatsz bekötést. Az `off` kikapcsolja az adott gombot. A **Shared MCP23017** résznél egyszer kell megadni a címet és az INTA vezeték ESP GPIO-ját. Az A0–A6 lábszáma 0–6, a B0–B6 lábszáma 8–14. Az enkóder közös pontja és a gombok másik érintkezője GND-re kerül. A belső felhúzást a firmware kapcsolja be.

A második enkóder a főképernyőről megnyitja a lejátszási listát. Tekerd a kívánt sorra, majd nyomd meg az állomás vagy zeneszám kiválasztásához. Böngészés közben az aktuális lejátszás folytatódik.

A teljes Guition-kiosztást az **Open profile…** gombbal töltheted be az [NV3041A mintaprofilból](../examples/nv3041a-two-encoders.json). Az első enkóder az A0–A2, a második az A3–A5 lábakon van. A PLAY az A6-ra, a többi gomb sorrendben a B0–B6 lábakra kerül.
