# FusionBeat

[English](README.md) · Magyar

<p align="center"><img src="docs/images/beat_logo_originsize.png" alt="FusionBeat logó" width="400"></p>

A FusionBeat ESP32-S3-ra épülő, érintőkijelzővel is használható internetrádió. Hallgathatsz rádióadókat az interneten, böngészhetsz a DLNA-zenetáradban, és lejátszhatsz zenét microSD-kártyáról. Az FSC-BT1058 modullal a telefonod zenéjét is lejátszhatod a rádión, a rádió hangját pedig Bluetooth-fejhallgatóra küldheted. Wi-Fi nélkül csökkentett módban használhatod az elérhető SD- és Bluetooth-bemenetet.

**Minimális hardverkövetelmény:** ESP32-S3 N16R8, 16 MB flashmemóriával és 8 MB PSRAM-mal.

**[Telepítés Windows alatt](docs/INSTALL.hu.md)** · **[A Station Manager használata](tools/stationmanager_readme.hu.md)** · **[Változásnapló](#változásnapló)**

## Funkciók és újdonságok

- Natív ESP-IDF firmware, LVGL 9.6.0-val kialakított kezelőfelülettel.
- Alkalmazásfüggetlen adatmodell. A felület vizuális LVGL-szerkesztővel is átalakítható. Az ajánlott szerkesztő az LVGL Pro.
- Akár 2 Mbit/s bitrátájú, 48 kHz-es, 24 bites sztereó FLAC-adások lejátszása.
- Világos és sötét téma. Az időjárási hely beállítása után a rádió napszak szerint is válthat közöttük. A képernyő fényereje szintén napszakhoz igazítható.
- Automatikus hangerő-kiegyenlítés (Auto Gain). A rádió a mért hangosság alapján mérsékli az adók és a zeneszámok közötti hangerőkülönbséget.
- Automatikus hangszínszabályozás (Auto EQ). Állomásváltáskor a rádió a lejátszási listában megadott zenei stílushoz tartozó hangszínbeállítást alkalmazza.
- [Időzóna kiválasztása](#időzóna-kiválasztása) kontinens és város szerint, az aktuális UTC-eltolással.
- A pontos idő bemondása beállítható időközönként, automatikus átállás a téli és a nyári időszámítás között.
- Ébresztőóra négy beállítható időponttal, választható hangforrással és szundifunkcióval. A rádió a beállított ébresztéshez mélyalvásból is felébred.
- Ötnapos időjárás-előrejelzés API-kulcs nélkül, [választható mértékegységekkel](#időjárási-mértékegységek).
- Állomáslogók automatikus megjelenítése. A logókat előzetesen a Station Managerrel töltheted le és küldheted a rádióra.
- Albumborító keresése és megjelenítése API-kulcs nélkül, az adás metaadataiban szereplő előadó és dalcím alapján.
- DLNA-szerverek automatikus felderítése és a lejátszás indítása közvetlenül a rádióról.
- Bluetooth-kapcsolat LDAC- és aptX-támogatással, FSC-BT1058 modul használatával.
- Az MCP23017 I/O-bővítőre két enkóder és nyolc nyomógomb is csatlakoztatható. A bővítő különösen hasznos, ha Bluetooth-modult is használsz.
- RGB LED-szalag vezérlése választható effektekkel.
- MQTT és Home Assistant-integráció automatikus eszközfelderítéssel, valamint a rádió elérése a Home Assistant oldalsávjából.
- Vezeték nélküli firmware-frissítés (OTA), valamint rádiólogók és lejátszási listák feltöltése hálózaton keresztül.
- A rádió kezelőfelülete és a WebUI 11 nyelvre van lefordítva. A webes felületről letölthető nyelvi mintafájl tovább bővíthető.
- Hat választható [névnaptár](namedays/README.hu.md), amelyek a webes felületen is cserélhetők.

## Hardver

### Tesztelt kijelzők

| Kijelző | Képátló | Felbontás | Csatoló |
| --- | --- | --- | --- |
| [ILI9341](https://aliexpress.com/item/1005004502250619.html) | 2,8″ | 320 × 240 | SPI |
| [ST7789](https://aliexpress.com/item/32960241206.html) | 2,8″ | 320 × 240 | SPI |
| [ILI9488](https://aliexpress.com/item/1005001999296476.html) | 3,5″ | 480 × 320 | SPI |
| [ILI9488 kapacitív érintőpanellel](https://www.aliexpress.com/item/1005006688870484.html) | 3,5″ | 480 × 320 | SPI |
| [ST7796](https://www.aliexpress.com/item/1005008871784622.html) | 4,0″ | 480 × 320 | SPI |
| [ST7796 kapacitív érintőpanellel](https://www.aliexpress.com/item/1005005995931721.html) | 3,5″ | 480 × 320 | SPI |
| [Guition JC4827W543C](https://www.aliexpress.com/item/1005006729377800.html) | 4,3″ | 480 × 272 | QSPI |
| [Guition JC3248W535C](https://www.aliexpress.com/item/1005007566332450.html) | 3,5″ | 480 × 320 | QSPI |
| [SSD1322 OLED](docs/INSTALL.hu.md#ssd1322-oled) | — | 256 × 64 | SPI |

A [Waveshare ESP32-S3-Touch-LCD-3.5B profilja](tools/profiles/waveshare_35b_reference.json) egyelőre kísérleti. A firmware lefordult, a fizikai panelen még ellenőrizni kell a működését. Köszönjük Szabó Lászlónak az [alapul szolgáló fejlesztést](https://github.com/SimZs/FusionBeat/pull/4)!

Az **SSD1322** szürkeárnyalatos OLED kijelzőhöz a telepítő automatikusan kiválasztja a [saját skint](tools/skins/SSD1322). A rádiót enkóderrel vagy infravörös távirányítóval kezelheted.

**A 4,3″-os Guition JC4827W543C gyári N4R8 modulját cserélni kell.** A lépéseket a [JC4827W543C átalakítási útmutatójában](docs/Boards/JC4827W543C.hu.md) találod.

### Ajánlott nyomtatott áramkörök és bekötési útmutatók

- [yoRadio-panel 44 lábú ESP32-S3-hoz](docs/Boards/yoRadio-ESP32_S3.hu.md)
- [FusionEdge-panel 44 lábú ESP32-S3-hoz](docs/Boards/FusionEdge-ESP32_S3.hu.md)
- [FusionBeat-panel 44 lábú ESP32-S3-hoz](docs/Boards/FusionBeat-ESP32_S3.hu.md)
- [Guition JC4827W543C – átalakítás és bekötés](docs/Boards/JC4827W543C.hu.md)
- [Guition JC3248W535C – átalakítás és bekötés](docs/Boards/JC3248W535C.hu.md)

### Távirányítók és kiegészítők

- [Univerzális távirányító Android TV-boxhoz](https://www.aliexpress.com/item/1005009338497477.html)
- [Univerzális tévétávirányító](https://www.hestore.hu/prod_10048823.html)
- [Bevásárlólista – enkóder, infravevő és további kiegészítők](docs/accessories/accessories-list.hu.md)

## Szoftver

Az állomásokat közvetlenül a rádió webes felületén szerkesztheted. A Windows alatt futó Station Managerrel lejátszási listákat és állomáslogókat tölthetsz fel. A beépített Radio Browser keresővel kategóriák szerint böngészhetsz a világ rádióadói között.

Ha az adásból hiányzik a dalcím, vagy mindig ugyanaz a szám látszik, a WebUI és a Station Manager **META ID / URL** mezőjében megadhatsz egy MyOnlineRadio-azonosítót vagy egy Icecast státuszcímet. A Station Manager [Find META URL](tools/stationmanager_readme.hu.md#find-meta-url) funkciója a kijelölt állomásokhoz vagy a teljes listához keres ilyen címeket. A kitöltött mezőket kihagyja.

| Mappa | Tartalom |
| --- | --- |
| [firmware](firmware/) | ESP-IDF firmware és PlatformIO fordítási környezetek |
| [tools](tools/) | Windows-telepítő, Station Manager és MyOnlineRadio ID-kereső |
| [examples](examples/) | Hardverkonfigurációs minta |
| [language_packs](language_packs/) és [namedays](namedays/README.hu.md) | Választható nyelvek és névnaptárak |
| [HA](HA/README.md) | Home Assistant-integráció |

### Wi-Fi-hálózatok importálása

A yoRadio `wifi.csv` fájlját telepítés előtt a **Setup WiFi → Import wifi.csv…** gombbal olvashatod be. Ha már használod a rádiót, a WebUI **Beállítások → Hálózat** részében vagy a rádió saját Wi-Fi-hálózatán megnyíló beállítóoldalon is importálhatsz. A webes import csak új hálózatokat vesz fel, a mentett jelszavakat érintetlenül hagyja. [Fájlformátum és mentés](docs/INSTALL.hu.md#wificsv)

### Akkumulátor kalibrálása

Ha a profilban engedélyezted az [analóg akkumulátormérést](docs/INSTALL.hu.md#akkumulátormérés-és-töltöttségjelzés), a WebUI **Beállítások → Akkumulátor kalibrálása** menüjében pontosíthatod a kijelzett feszültséget és töltöttséget. A működő rádiónál mérd meg multiméterrel az akkumulátor feszültségét, írd be voltban (például **3,46**), majd válaszd a **Kalibrálás** gombot. A korrekció újraindítás után is megmarad. A **Kalibráció törlése** gombbal visszaállhatsz a profil szerinti mérésre.

### Képernyőkép mentése

Nyisd meg a rádión azt a képernyőt, amelyet meg szeretnél mutatni. A WebUI-ban válaszd a **Beállítások → Névjegy → Képernyőkép mentése** gombot. A böngésző néhány másodperc alatt PNG-fájlba menti a képet a kijelző eredeti felbontásában. Lejátszás közben is használhatod. Ha kevés a szabad memória vagy alacsony a hangpuffer szintje, várj néhány másodpercet, majd próbáld újra.

### Képernyővédő

A **Beállítások → Kijelző** menüben válassz időtartamot. A **(szünetben)** jelölésű lehetőségeknél az időzítés a lejátszás leállításakor vagy szüneteltetésekor indul. Amikor újra elindítod a zenét, visszatér a lejátszó. A fényerő csökkentésének külön időzítője van.

A WebUI **Beállítások → Kijelző és felület** részében ugyanezt a **Csak leállításkor vagy szünetben** kapcsolóval állíthatod be. Két további lehetőség csak a WebUI-ban érhető el.

- **Képernyővédő órastílusa** – Klasszikus, Hétszegmenses vagy Lapozós. A Lapozós a régi repülőtéri kijelzők osztott számlapjait idézi.
- **Óra mozgatása** – alapból be van kapcsolva. Ha kikapcsolod, az óra középen marad. OLED-kijelzőn a beégés kockázatának csökkentésére érdemes bekapcsolva hagyni.

### Időzóna kiválasztása

A rádió kijelzőjén a **Beállítások → Időzóna** menüben, a WebUI-ban a **Beállítások → Óra és időzóna** résznél válassz először kontinenst, majd várost. Ha a településed nincs a listán, válassz olyan várost, ahol az óraátállítás szabályai is megegyeznek a helyiekkel.

A város neve mellett az időszinkronizálás után az aktuális UTC-eltolás látható. Budapestnél ez télen **UTC+01:00**, nyáron **UTC+02:00**. A rádió automatikusan átáll a nyári és a téli időszámítás között.

A kijelzőn a menüből kilépve mentheted a választást. A WebUI-ban kattints az **Alkalmazás** gombra.

### Időjárási mértékegységek

A rádió kijelzőjén és a WebUI-ban is a **Beállítások → Időjárás → Mértékegységek** menüben választhatsz. Az alapértelmezett **Automatikus** mód a kiválasztott település országa alapján állítja be a mértékegységeket, a felület nyelvétől függetlenül.

| Kézi beállítás | Automatikus módban | Hőmérséklet és hőérzet | Szélsebesség | Légnyomás |
|---|---|---|---|---|
| Metrikus | Kanada és minden más ország az USA és Oroszország kivételével | °C | km/h | hPa |
| US | Egyesült Államok | °F | mph | inHg |
| RU | Oroszország | °C | m/s | Hgmm |

Bármelyik módot kiválaszthatod kézzel is. A rádió azonnal átváltja a már letöltött előrejelzést, és újraindítás után is megőrzi a választásodat.

## Változásnapló

A két gomb magyar feliratához elegendő az OTA firmware-frissítés, ha a rádión már a magyar nyelvet használod. Más másodlagos nyelvhez töltsd fel a friss [nyelvi fájlt](language_packs/) is a WebUI-ban.

| Dátum | Verzió vagy forrásazonosító | Változás |
|---|---|---|
| 2026-12-28 | **[261228-about-lang](https://github.com/SimZs/FusionBeat/commit/c041677)** | A WebUI Névjegy oldalán az **Újraindítás** és a **Képernyőkép mentése** gomb a kiválasztott nyelven jelenik meg. A kijelzőn is lefordítottuk az újraindítás gombját. Mind a 11 nyelvi csomag frissült. Régebbi magyar csomag használatakor a firmware a hiányzó feliratokat a beépített magyar szövegekkel pótolja. |
| 2026-12-28 | **[261228-screenshot](https://github.com/SimZs/FusionBeat/commit/c6ebab1)** | PNG-képernyőkép a WebUI-ból. Javult az ékezetes dalcímek kezelése az ICY, az Icecast és a MyOnlineRadio adatainál. A Station Manager írásakor is megjelenik az áttetsző mentési üzenet. Javított WebUI-feliratok az IR-távirányítónál és az ébresztéseknél, 11 frissített nyelvi fájl és kísérleti Waveshare 3.5B profil. |
| 2026-12-28 | **[261228-dlna](https://github.com/SimZs/FusionBeat/commit/3afd8b0)** | A rádió kisebb részletekben kéri le a nagy DLNA-albumokat, így a Windows Media Player hosszú számlistáit is be tudja olvasni. A kijelző és a WebUI elrejti a lejátszásgombot az üresnek vagy csak képeket, videókat tartalmazónak felismert mappáknál. |
| 2026-12-28 | **[261228-battery-cal](https://github.com/SimZs/FusionBeat/commit/2317869)** | A rádió saját akkumulátorának mérése a WebUI-ban multiméterrel kalibrálható. A profil ellenállásértékei változatlanok. Mind a 11 nyelvi csomag frissült. |
| 2026-12-28 | **[261228-screensaver-wifi](https://github.com/SimZs/FusionBeat/commit/1b938f5)** | Három órastílus, kikapcsolható óramozgás és csak szünetben vagy leállításkor induló képernyővédő. A WebUI és az első indítás beállítóoldala is fogadja a `wifi.csv` fájlt. Mind a 11 nyelvi csomag frissült. |
| 2026-12-28 | **[Installer 0.5.0](https://github.com/SimZs/FusionBeat/commit/1b938f5)** | yoRadio Wi-Fi-import, a JC3248W535EN profilban alapból kikapcsolt akkumulátormérés a GPIO5-ön, azonnali figyelmeztetés a bekapcsológombbal való ütközésre. |
| 2026-12-27 | Installer 0.4.3 | Javítja a PlatformIO útvonalkezelését, ha a munkamappa neve `-L` karakterpárt tartalmaz (például `C:\FB-Luc`). Az érintett fájlról biztonsági mentést készít. A korábbi kézi javítást megtartja. |
| 2026-12-27 | Installer 0.4.2 | Szóközös Windows-felhasználónévnél automatikusan rövid munkamappát választ. Javítottuk a zárolási hibát a közvetlenül a meghajtó gyökerében létrehozott munkamappáknál is. |
| 2026-12-27 | [261227-time-zones](https://github.com/SimZs/FusionBeat/commit/cc965f4) | Kontinens és város szerinti időzóna-választás UTC-eltolással a kijelzőn és a WebUI-ban. Frissült mind a 11 nyelvi csomag. |
| 2026-12-27 | [261227-led-strip](https://github.com/SimZs/FusionBeat/commit/4088a38) | Új Lüktető hullám effekt, a zenét pontosabban követő LED-szalag és külön fényjelzés szünetben és puffereléskor. |
| 2026-12-23 | [261222-weather-units](https://github.com/SimZs/FusionBeat/commit/11865a3) | Automatikus és kézi mértékegység-választás az időjáráshoz a kijelzőn és a WebUI-ban. |
| 2026-12-21 | [261221-bt-lazy-i2s-rx](https://github.com/SimZs/FusionBeat/commit/046400d) | A Bluetooth-bemenet csak használat közben foglal I²S-puffereket. |
| 2026-12-21 | [261221-ili9488-psram-tts](https://github.com/SimZs/FusionBeat/commit/e875ea5) | Több szabad belső memória az ILI9488-on. Az időbemondás pufferigénye a stream bitrátájához igazodik. |
| 2026-12-21 | [Station Manager 0.7](https://github.com/SimZs/FusionBeat/commit/285f713) | A META Manager ellenőrzi a stream saját metaadatait, és segít másik forrást keresni. |
| 2026-12-20 | [261220-icecast-meta](https://github.com/SimZs/FusionBeat/commit/c077970) | Icecast META URL támogatás a firmware-ben és a WebUI-ban. A Station Manager 0.6 segít megkeresni a címeket. |

[Teljes változástörténet](https://github.com/SimZs/FusionBeat/commits/main/)

## Köszönetnyilvánítás

Köszönöm mindenkinek, aki idejét és tudását adta a FusionBeat fejlesztéséhez. Külön köszönöm azoknak, akik a tervezéstől a tesztelésig kitartóan dolgoztak a projekten.

- **Nagy János** részt vett a firmware fejlesztésében, a Bluetooth-hibák javításában és az albumborítók letöltésének megbízhatóbbá tételében. Ő tervezte és készítette el a **FusionBeat BIG** skint. Az SSD1322 OLED kijelző támogatását és a hozzá tartozó kezelőfelületet is neki köszönhetjük.
- **Nagy Tamás** kitartóan tesztelte a rádiót a fejlesztés során.
- **Unferdorben Zoltán** a tesztelés mellett megtervezte és továbbfejlesztette a Fusion rádiókhoz ajánlott nyomtatott áramköri lapot, valamint a Bluetooth-adapter paneljét.
- **Scott Barber** ötletéből született meg a **Station Manager**, és a programot is ő fejlesztette.

## Kereskedelmi felhasználás

A FusionBeat szeretetből, a rádióépítő közösség számára készül. Örömmel látom, ha minél többen építenek saját készüléket, fejlesztik tovább a projektet, és megosztják egymással tapasztalataikat.

**Amennyiben a FusionBeat felhasználásával kereskedelmi forgalomba szánt terméket szeretnél készíteni vagy értékesíteni, kérlek, előzetesen vedd fel velem a kapcsolatot.**

Nyitott vagyok az együttműködésre, ugyanakkor szeretném biztosítani, hogy a FusionBeat nevéhez kapcsolódó kereskedelmi termékek műszaki színvonala és megjelenése méltó legyen a projektbe fektetett munkához.

Köszönöm, hogy ezt tiszteletben tartod.

[FusionBeat közösségi felhasználási licenc](LICENSE.hu.md)
