# Telepítés Windows alatt

[English](INSTALL.md) · [Vissza a bemutatóhoz](../README.hu.md)

## Első telepítés

1. Csomagold ki a teljes kiadást egy mappába. A `tools` és a `firmware` mappa egymás mellé kerüljön.
2. Indítsd el a `tools/FusionBeatInstaller.exe` programot. A telepítő automatikusan megtalálja a mellékelt firmware-forrást. Ha máshová tetted, a **File → Firmware folder** menüben jelölheted ki az adott kiadás `firmware` mappáját.
3. Az első fordításkor a telepítő automatikusan letölti a Pythont és a PlatformIO-t, majd az ESP32-S3 fordítóeszközeit. Ehhez internetkapcsolat, több GB szabad lemezterület és idő kell. A **Build → Prepare build environment** menüponttal a Python és a PlatformIO letöltését előre is elindíthatod. Később a program a saját Windows-fiókodban tárolt eszközöket használja.
4. Válaszd ki a rádiód kijelzőjét és érintésvezérlőjét. A **Normal** módban add meg a bekötéshez használt GPIO-k számát, és kapcsold ki azokat a perifériákat, amelyeket nem építettél be. Opcionálisan választhatsz másodlagos nyelvet és névnaptárat. Az angol nyelv be van építve. A **Setup WiFi** gombbal előre megadhatod a hálózatodat. Frissítéskor kikapcsolt **Full erase** mellett is hozzáadhatsz hálózatot vagy módosíthatod a jelszavát. Üres lista esetén a telepítő kihagyja a Wi-Fi-adatok írását. A [**Skin**](../tools/skins/README.hu.md) mezőben választhatsz a rendelkezésre álló megjelenések között. A telepítő induláskor a `tools/skins` mappából olvassa a választékot. Érintésvezérlés nélküli TFT-kijelzőn a főképernyő alsó gombsora helyén sztereó VU-méter jelenik meg.
5. Ha először csak kipróbálnád a fordítást, válaszd a **Build firmware** gombot. A lefordított csomag alapértelmezés szerint a `%USERPROFILE%\.fusionbeat\builds` mappába kerül. Ehhez még nem kell rádió.
6. Telepítéshez csatlakoztasd a rádiót USB-adatkábellel, és válaszd ki a COM-portját. A **Full erase** teljesen törli a rádiót, a lejátszási listával és a beállításokkal együtt. Első, tiszta telepítéshez használd. A beállításaid megtartásához frissítés előtt kapcsold ki!
7. A **Build + upload** lefordítja és feltölti a firmware-t. Egy korábban elkészült, azonos hardverhez való csomagot a **Build → Install existing build package…** menüponttal telepíthetsz. Itt a `build-manifest.json` fájlt tartalmazó mappát válaszd. A részletes súgót az **F1** nyitja meg.

**Szóköz a Windows-felhasználónévben.** A 0.4.2-es telepítő ilyen esetben automatikusan rövid, szóközmentes munkamappát választ. Az aktuális útvonalat a **Tools → Storage management…** ablakban találod. A kész csomagok ezen belül a `builds` mappába kerülnek. A régi munkamappa megmarad. Az első fordításnál szükség lehet további lemezterületre és internetkapcsolatra.

## wifi.csv

Mentsd a fájlt UTF-8 kódolással, fejléc nélkül. Soronként egy hálózatot adj meg. A hálózat nevét és a jelszót egy **tabulátor** válassza el. Nyílt hálózatnál hagyd üresen a jelszót. A rádió összesen nyolc hálózatot tud tárolni.

- **USB-s telepítéskor** válaszd a **Setup WiFi → Import wifi.csv…** lehetőséget. Ellenőrizd a sorokat, majd kattints az **Apply** gombra. A lista a telepítő bezárásáig marad meg. Feltöltéskor a megadott hálózatok jelszava frissülhet. A többi hálózat megtartásához kapcsold ki a **Full erase** opciót.
- **A böngészőben** válaszd a **wifi.csv importálása** gombot a WebUI **Beállítások → Hálózat** részében vagy az első indítás beállítóoldalán. Jóváhagyás előtt látod az új hálózatok nevét. A rádió kihagyja a már mentett hálózatokat akkor is, ha a fájlban más a jelszavuk.

Csak megbízható hálózaton importálj, mert a böngésző HTTP-n küldi el a jelszavakat. A saját `wifi.csv` fájlodat ne oszd meg.

## Tárhelykezelés

A telepítő **0.4.1-es verziójától** a **Tools → Storage management…** menüpontban láthatod, mennyi helyet foglalnak a kész firmware-csomagok és a fordítási gyorsítótárak, illetve mennyi helyet szabadíthatsz fel (**Reclaimable**).

A **Keep** jelölésű mappák megmaradnak. Nézd át a **Delete** jelölésű mappákat, majd kattints a **Clean up** gombra. A telepítő megerősítés után végleg törli ezeket a mappákat.

Minden sikeres fordítás után a telepítő automatikusan megtartja profilonként a három legutóbbi firmware-csomagot, valamint az aktuális és az előzőleg használt firmware-verzió fordítási gyorsítótárát. A régebbi csomagokat és gyorsítótárakat törli. Sikertelen fordításkor eltávolítja az érintett fordítási környezet köztes fájljait. A mentett profilok, a firmware forrásfájljai, a helyreállítási mentések és a fejlesztőeszközök megmaradnak.

**Ha egy csomagot később is szeretnél újrafordítás nélkül telepíteni**, másold át a teljes, `build-manifest.json` fájlt is tartalmazó csomagmappát a telepítő által használt `builds` könyvtáron kívülre.

## SSD1322 OLED

A **Hardware profile** listában válaszd az **SSD1322 OLED · 256×64** profilt. A **Skin** mezőben automatikusan az **SSD1322 256x64 OLED** jelenik meg. Ennél a profilnál egyetlen skin használható, ezért a mező inaktív. A rádiót enkóderrel vagy infravörös távirányítóval kezelheted.

A [gyári profil](../tools/profiles/ssd1322_reference.json) a kijelzőhöz és a microSD-kártyához külön SPI-buszt használ. A táblázatban az ESP32-S3 GPIO-számai szerepelnek.

| Eszköz | SPI host | SCK | MOSI | MISO | CS | D/C |
| --- | --- | --- | --- | --- | --- | --- |
| SSD1322 | 2 | 12 | 11 | — | 10 | 9 |
| microSD | 1 | 42 | 2 | 17 | 1 | — |

A telepítő frissítésekor az EXE-vel együtt másold át a `profiles` és a `skins` mappát is. Ha a **Skin** mezőben a Classic jelenik meg, ellenőrizd a profil `capabilities.allowed_skins` listáját. Az OLED-profilban csak a `ssd1322-oled` azonosító szerepelhet.

## Guition JC4827W543C (NV3041A és GT911)

A 480×272-es profil a 16 MB flashmemóriával és 8 MB PSRAM-mal szerelt, [módosított Guition JC4827W543C panelhez](Boards/JC4827W543C.hu.md) készült. A kijelző négy QSPI-adatvonalat használ, az érintővezérlő I²C-n, a microSD külön SPI-buszon működik. Az infravevő kimenete a GPIO7-re, a WS2812 adatbemenete a GPIO15-re kerül. A bekapcsológombot a GPIO16 és a GND közé kösd. Tiszta telepítés után a LED-szalag kikapcsolva indul.

A profil egy MCP23017-re kötött enkódert tartalmaz. A bővítő címe `0x20`, az INTA kimenete a GPIO6-ra csatlakozik. Az enkóder A jelét a GPA0-ra, a B jelét a GPA1-re, a nyomógombját pedig a GPA2-re kösd. Ha nincs bővítő a panelen, kapcsold ki a **Rotary encoder** opciót.

## SPI-kijelző bekötése közös adatbuszra

A kijelző **SDO** (más néven **LCD MISO** vagy **TFT MISO**) lábát hagyd szabadon. A FusionBeat a MOSI-vonalon küldi a képet a kijelzőre. Egyes modulok az SDO lábukkal zavarhatják az osztott buszon az érintés vagy az SD-kártya olvasását.

Ha az XPT2046 és az SD-kártya közös SPI-buszt használ, az érintővezérlő **T_DO** és a kártya **SD MISO** (DO) lábát ugyanarra az ESP32-bemenetre kösd. Ennek a GPIO-számát add meg a **Touch controller** és az **SD card** alatt. Az SCK és a MOSI közös lehet, a három eszköz CS-lábához külön GPIO kell. Az FT6x36 érintővezérlő I²C-n kommunikál.

## DAC és MCLK

A **DAC and amplifier → MCLK GPIO (optional)** mezőbe annak a szabad ESP-kimenetnek a számát írd, amelyet a DAC MCLK-lábára kötöttél. CS4344 esetén az ESP DATA jelét a DAC SDIN lábára, a BCLK-t a DEM/SCLK-ra, az LRCK-t az LRCK-ra, az MCLK-t pedig az MCLK-ra kösd. A firmware a mintavételi frekvenciához igazítja az órajelet. Háromvezetékes PCM5102A-modulnál hagyd üresen a mezőt. A `-1` is kikapcsolt állapotot jelent.

## Állomások kezelése

- A `tools/FusionBeatStationManager.exe` a lejátszási listák és az állomáslogók kezelésére szolgál. [Részletes bemutató](../tools/stationmanager_readme.hu.md)
- Ha hiányzik vagy hibás a dalcím, a WebUI **Playlist editor** nézetében vagy a Station Managerben töltsd ki az állomás **META ID / URL** mezőjét. Üresen hagyva a rádió az adásba ágyazott adatokat használja.
- **Icecast** esetén a Station Manager [Find META URL](../tools/stationmanager_readme.hu.md#find-meta-url) menüjében kereshetsz működő státuszcímet. A keresés után a **Write to radio** gombbal küldheted át a módosított listát.
- **MyOnlineRadio** esetén a `tools/MyOnlineRadioIdLookup.exe` keresőmezőjébe írj be egy nevet (például **Petőfi**) vagy egy magyar MyOnlineRadio-állomáslinket, majd nyomj Entert. Jelöld ki a találatot, kattints a **Copy ID** gombra, és illeszd be a számot a **META ID / URL** mezőbe. A WebUI-ban a **Mentés** gombbal rögzítsd a változást.

## Enkóderek és nyomógombok

A **Rotary encoder 1** és **Rotary encoder 2** részekben külön állítható a bekötés. Az `ec11` beállítással az enkódert közvetlenül az ESP GPIO-lábaira, az `mcp23017` beállítással pedig a bővítőre kötheted. A Bluetooth-csatlakozó újrafelhasználásához kapcsold ki a profil Bluetooth-modulját.

A **Panel buttons** alatt minden gombhoz választhatsz bekötést. Az `off` kikapcsolja az adott gombot. A **Shared MCP23017** résznél egyszer kell megadni a címet és az INTA vezetékhez használt ESP GPIO-láb számát. Az A0–A6 lábszáma 0–6, a B0–B6 lábszáma 8–14. Az enkóder közös pontja és a gombok másik érintkezője GND-re kerül. A belső felhúzást a firmware kapcsolja be.

A második enkóder a főképernyőről megnyitja a lejátszási listát. Tekerd a kívánt sorra, majd nyomd meg az állomás vagy zeneszám kiválasztásához. Böngészés közben az aktuális lejátszás folytatódik.

## Akkumulátormérés és töltöttségjelzés

A **Guition JC3248W535EN (3,5″)** referenciaprofiljában az akkumulátormérés alapból ki van kapcsolva. A méréshez a GPIO5 van előre beállítva, amelyet alaphelyzetben a bekapcsológomb használ. A mérés engedélyezése előtt kapcsold ki a gombot a profilban, vagy kösd át egy szabad GPIO-ra, és módosítsd a kiosztást is. Az ütközést a telepítő mindkét résznél jelzi. Korábban mentett profilnál ellenőrizd az **ADC GPIO** értékét is.

Ha a rádió saját akkumulátorának töltöttségét is szeretnéd látni, a telepítő **Battery measurement** részében kapcsold be az **Enabled** opciót. Az akkumulátor feszültségét ellenállásosztón keresztül vezesd az ESP32-S3 analóg bemenetére.

- **ADC GPIO** – annak az analóg bemenetnek a GPIO-száma, amelyre a két ellenállás közös pontját kötötted.
- **Top resistor (ohm)** – az akkumulátor pozitív pólusa és a mérési pont közötti ellenállás értéke ohmban.
- **Bottom resistor (ohm)** – a mérési pont és a GND közötti ellenállás értéke ohmban.

A firmware a mért cellafeszültségből becsüli a töltöttséget (3,2 V-nál 0%, 4,2 V-nál 100%). **Expert** módban az **ADC attenuation** mezőben az analóg bemenet csillapítását állíthatod be. Ha a rádión kijelzett feszültség és a multiméterrel mért akkumulátorfeszültség között állandó eltérést tapasztalsz, a **Voltage offset (mV)** mezőben korrigálhatod.

**Kalibrálás a WebUI-ban**

1. Hagyd meg a profilban a tényleges ellenállásértékeket. Várd meg, hogy a működő rádión stabil legyen a mérés.
2. Nyisd meg a **Beállítások → Akkumulátor kalibrálása** panelt, és válaszd a **Mérés frissítése** gombot.
3. Mérd meg multiméterrel az akkumulátor kapcsain a feszültséget. Írd be voltban (például **3,46** vagy **3.46**), majd nyomd meg a **Kalibrálás** gombot.

A rádió a mentett szorzóval korrigálja a mérést, majd hozzáadja a profil rögzített feszültségeltolását. Ha megváltoztatod az ADC-lábat, a csillapítást, az osztó értékeit vagy az eltolást, kalibrálj újra. A **Kalibráció törlése** gombbal eltávolíthatod a korrekciót. A Bluetooth-eszközök által közölt töltöttség nem változik.

A főképernyő fejlécében az akkumulátorikon mellett százalékos érték látható. A mellette lévő **forrásikon** mutatja, hogy a három lehetséges kijelzés közül éppen melyiket látod:

| Forrásikon | Melyik akkumulátort mutatja? |
| --- | --- |
| Rádió | A rádió saját akkumulátorát. A jelzőre koppintva a töltöttség mellett a mért feszültséget is megnézheted. |
| Telefon | A csatlakoztatott telefonét, amikor Bluetooth-on a telefonról játszol le zenét a rádión. |
| Fejhallgató | A csatlakoztatott Bluetooth-fejhallgatóét vagy hangszóróét, amikor arra küldöd a rádió hangját. |

A két Bluetooth-kijelzéshez a csatlakoztatott eszköznek közölnie kell a töltöttségét. Ezek akkor is működnek, ha a rádió saját akkumulátormérése ki van kapcsolva. Ha a helyi és a Bluetooth-eszköz töltöttsége is elérhető, a fejléc öt másodpercenként vált a két érték között.
