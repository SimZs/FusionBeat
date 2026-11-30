# FusionBeat

English · [Magyar](README.hu.md)

<img width="998" height="624" alt="beat_logo_originsize" src="https://github.com/user-attachments/assets/7622f19c-3a90-4e0a-a94d-d80ed6fc79db" />

FusionBeat turns an ESP32-S3 into a touchscreen internet radio. Play a web station, browse a DLNA music library or listen from a microSD card. With an FSC-BT1058 module you can play music from a phone or send radio audio to Bluetooth headphones. Without Wi-Fi, reduced mode keeps the available SD and Bluetooth inputs accessible.

**[Install FusionBeat on Windows](docs/INSTALL.md)**

## Hardware

Choose the display **and** touch controller that match your board, then enter the GPIO numbers for your wiring in the installer.

| Landscape resolution | Display | Touch |
| --- | --- | --- |
| 320 × 240 | ILI9341 or ST7789 | XPT2046 |
| 480 × 320 | ST7796 or ILI9488 | FT6x36 or XPT2046 |
| 480 × 272 | NV3041A on the modified Guition JC4827W543 | GT911 |

The Guition profile targets the modified board with 16 MB flash and 8 MB PSRAM. Optional controls include rotary encoders, pushbuttons, an IR receiver and a WS2812 strip. See the [wiring notes](docs/INSTALL.md#hardware-notes) before sharing the SPI bus with a touch controller or SD card.

## Software

The radio displays station logos, track information and album art when available. Manage stations from the radio’s WebUI or use the Windows Station Manager to edit playlists and upload logos.

| Folder | Contents |
| --- | --- |
| [firmware](firmware/) | ESP-IDF firmware and PlatformIO build environments |
| [tools](tools/) | Windows installer, Station Manager and MyOnlineRadio ID lookup |
| [examples](examples/) | Example hardware configuration |
| [language_packs](language_packs/) and [namedays](namedays/) | Optional interface languages and name-day calendars |
| [HA](HA/README.md) | Home Assistant integration |
