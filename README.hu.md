# FusionBeat

[English](README.md) · Magyar

<img width="998" height="624" alt="beat_logo_originsize" src="https://github.com/user-attachments/assets/7622f19c-3a90-4e0a-a94d-d80ed6fc79db" />

A FusionBeat érintőkijelzős internetrádió ESP32-S3 alapokon. Hallgathatsz webes rádióadókat, böngészhetsz egy DLNA-zenetárban, vagy lejátszhatsz zenét microSD-kártyáról. Az FSC-BT1058 modullal a telefonod zenéjét is lejátszhatod a rádión, illetve a rádió hangját Bluetooth-fejhallgatóra küldheted. Wi-Fi nélkül a csökkentett módban használhatod a rendelkezésre álló SD- és Bluetooth-bemenetet.

**[Telepítés Windows alatt](docs/INSTALL.hu.md)**

## Hardver

A telepítőben válaszd ki a paneledhez tartozó **kijelző- és érintésvezérlőt**, majd add meg a bekötésed szerinti GPIO-kat.

| Fekvő felbontás | Kijelző | Érintésvezérlő |
| --- | --- | --- |
| 320 × 240 | ILI9341 vagy ST7789 | XPT2046 |
| 480 × 320 | ST7796 vagy ILI9488 | FT6x36 vagy XPT2046 |
| 480 × 272 | NV3041A a módosított Guition JC4827W543 panelen | GT911 |

A Guition-profil a 16 MB flashsel és 8 MB PSRAM-mal szerelt, módosított panelhez készült. A rádiót enkóderekkel, nyomógombokkal, infravevővel és WS2812 LED-szalaggal bővítheted. A kijelző, az érintő és az SD-kártya közös SPI-buszához a [bekötési útmutatóban](docs/INSTALL.hu.md) találsz segítséget.

## Szoftver

A rádió megjeleníti az elérhető állomáslogót, számadatokat és albumborítót. Az állomásokat a rádió WebUI-ján szerkesztheted. A windowsos Station Managerrel lejátszási listákat és állomáslogókat is feltölthetsz.

| Mappa | Tartalom |
| --- | --- |
| [firmware](firmware/) | ESP-IDF firmware és PlatformIO fordítási környezetek |
| [tools](tools/) | Windows-telepítő, Station Manager és MyOnlineRadio ID-kereső |
| [examples](examples/) | Hardverkonfigurációs minta |
| [language_packs](language_packs/) és [namedays](namedays/) | Választható nyelvek és névnaptárak |
| [HA](HA/README.md) | Home Assistant-integráció |
