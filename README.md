# FusionBeat

English · [Magyar](README.hu.md)

<p align="center"><img src="docs/images/beat_logo_originsize.png" alt="FusionBeat logo" width="400"></p>

FusionBeat is an ESP32-S3 internet radio with optional touchscreen controls. Listen to internet stations, browse your DLNA music library or play tracks from a microSD card. With an FSC-BT1058 module, you can stream music from your phone to the radio or listen to the radio through Bluetooth headphones. Without Wi-Fi, start in reduced mode to use the available SD and Bluetooth inputs.

**Minimum hardware:** ESP32-S3 N16R8 with 16 MB of flash and 8 MB of PSRAM.

**[Install FusionBeat on Windows](docs/INSTALL.md)** · **[Use Station Manager](tools/stationmanager_readme.md)** · **[Changelog](#changelog)**

## Features

- Native ESP-IDF firmware with a user interface built using LVGL 9.6.0.
- An application-independent data model lets you redesign the interface with a visual LVGL editor. LVGL Pro is the recommended editor.
- Playback of stereo FLAC streams at up to 2 Mbit/s, 48 kHz and 24 bits.
- Light and dark themes. Once you set your location for the weather forecast, the radio can switch themes by time of day. You can also set different display brightness levels for day and night.
- **Auto Gain** measures loudness and reduces volume differences between stations and tracks.
- **Auto EQ** applies the equalizer preset for the genre assigned to each station in your playlist.
- [Select a time zone](#selecting-a-time-zone) by continent and city and see the current UTC offset.
- Spoken time announcements at configurable intervals and automatic daylight saving time changes.
- Four programmable alarms with selectable audio sources and snooze. The radio can wake from deep sleep for a scheduled alarm.
- Five-day weather forecasts with [selectable units](#weather-units), no API key required.
- Automatic station logo display. Use Station Manager to download the logos and send them to the radio.
- Album artwork lookup and display using the artist and track title from the stream metadata, without an API key.
- Automatic DLNA server discovery and playback directly from the radio.
- Bluetooth with LDAC and aptX support through the FSC-BT1058 module.
- Support for two rotary encoders and eight push buttons on an MCP23017 I/O expander. The expander is particularly useful when a Bluetooth module is also installed.
- RGB LED strip control with selectable effects.
- MQTT and Home Assistant integration with automatic device discovery and access to the radio from the Home Assistant sidebar.
- Over-the-air firmware updates and network uploads for playlists and station logos.
- The radio interface and WebUI have translations in 11 languages. Download the language template from the WebUI to extend it.
- Six [name-day calendars](namedays/README.md), which you can replace through the WebUI.

## Hardware

### Tested displays

| Display | Diagonal | Resolution | Interface |
| --- | --- | --- | --- |
| [ILI9341](https://aliexpress.com/item/1005004502250619.html) | 2.8″ | 320 × 240 | SPI |
| [ST7789](https://aliexpress.com/item/32960241206.html) | 2.8″ | 320 × 240 | SPI |
| [ILI9488](https://aliexpress.com/item/1005001999296476.html) | 3.5″ | 480 × 320 | SPI |
| [ILI9488 with capacitive touch](https://www.aliexpress.com/item/1005006688870484.html) | 3.5″ | 480 × 320 | SPI |
| [ST7796](https://www.aliexpress.com/item/1005008871784622.html) | 4.0″ | 480 × 320 | SPI |
| [ST7796 with capacitive touch](https://www.aliexpress.com/item/1005005995931721.html) | 3.5″ | 480 × 320 | SPI |
| [Guition JC4827W543C](https://www.aliexpress.com/item/1005006729377800.html) | 4.3″ | 480 × 272 | QSPI |
| [Guition JC3248W535C](https://www.aliexpress.com/item/1005007566332450.html) | 3.5″ | 480 × 320 | QSPI |
| [SSD1322 OLED](docs/INSTALL.md#ssd1322-oled) | — | 256 × 64 | SPI |

The [Waveshare ESP32-S3-Touch-LCD-3.5B profile](tools/profiles/waveshare_35b_reference.json) is experimental. The firmware builds successfully and still needs testing on the board. Thanks to László Szabó for the [original contribution](https://github.com/SimZs/FusionBeat/pull/4).

For the **SSD1322** grayscale OLED display, the installer automatically selects the [dedicated skin](tools/skins/SSD1322). Use a rotary encoder or an infrared remote to control the radio.

**The factory N4R8 module on the 4.3″ Guition JC4827W543C must be replaced.** See the [JC4827W543C modification guide](docs/Boards/JC4827W543C.md).

### Recommended boards and wiring guides

- [yoRadio board for the 44-pin ESP32-S3](docs/Boards/yoRadio-ESP32_S3.md)
- [FusionEdge board for the 44-pin ESP32-S3](docs/Boards/FusionEdge-ESP32_S3.md)
- [FusionBeat board for the 44-pin ESP32-S3](docs/Boards/FusionBeat-ESP32_S3.md)
- [Guition JC4827W543C modifications and wiring](docs/Boards/JC4827W543C.md)
- [Guition JC3248W535C modifications and wiring](docs/Boards/JC3248W535C.md)

### Remote controls and accessories

- [Universal remote for Android TV boxes](https://www.aliexpress.com/item/1005009338497477.html)
- [Universal TV remote](https://www.hestore.hu/prod_10048823.html)
- [Parts list with encoders, IR receivers and other accessories](docs/accessories/accessories-list.md)

## Software

Edit stations directly in the radio’s WebUI. Station Manager for Windows lets you upload playlists and station logos. Its built-in Radio Browser search lets you browse stations around the world by category.

If a stream shows no track title or keeps displaying the same song, enter a MyOnlineRadio ID or an Icecast status URL in **META ID / URL** in the WebUI or Station Manager. Use [Find META URL](tools/stationmanager_readme.md#find-meta-url) in Station Manager to search for Icecast sources for selected stations or the entire playlist. The search skips entries that already have an ID or URL.

| Folder | Contents |
| --- | --- |
| [firmware](firmware/) | ESP-IDF firmware and PlatformIO build environments |
| [tools](tools/) | Windows installer, Station Manager and MyOnlineRadio ID Lookup |
| [examples](examples/) | Sample hardware configuration |
| [language_packs](language_packs/) and [namedays](namedays/README.md) | Optional languages and name-day calendars |
| [HA](HA/README.md) | Home Assistant integration |

### Importing Wi-Fi networks

Before installation, use **Setup WiFi → Import wifi.csv…** to load a yoRadio `wifi.csv` file. On an existing radio, import it under **Settings → Network** in the WebUI or from the first-boot setup page. Web import adds new networks and leaves saved passwords unchanged. [File format and saving networks](docs/INSTALL.md#wificsv)

### Battery calibration

If your profile has [analog battery measurement](docs/INSTALL.md#battery-measurement-and-charge-indicators) enabled, open **Settings → Battery calibration** in the WebUI to adjust the voltage and charge level shown on the radio. With the radio running, measure the battery voltage with a multimeter, enter the value in volts (for example **3.46**) and select **Calibrate**. The correction survives restarts. Select **Reset calibration** to return to the profile settings.

### Save a screenshot

Open the screen you want to share on the radio. In the WebUI, select **Settings → About → Save screenshot**. After a few seconds, your browser saves a PNG at the display’s native resolution. You can do this during playback. If memory is low or the audio buffer is running low, wait a few seconds and try again.

### Screensaver

Choose a timeout under **Settings → Display**. Options marked **(idle only)** start the timer when you stop or pause playback. The player returns as soon as playback resumes. Backlight dimming has its own timer.

In the WebUI, go to **Settings → Display and interface** and select **Only when stopped or paused** for the same behavior. Two more controls are available exclusively in the WebUI.

- **Screensaver clock style** – choose Classic, Seven-segment or Split-flap. Split-flap uses the divided digits of a traditional airport departure board.
- **Move the clock** – enabled by default. Turn it off to keep the clock centered. On OLED displays, we recommend keeping it on to reduce the risk of burn-in.

### Selecting a time zone

Open **Settings → Time zone** on the radio or **Settings → Clock and time zone** in the WebUI. Select a continent, then a city. If your town is missing, choose a city that shares your time zone and daylight saving rules.

Once the clock has synchronized, each city shows its current UTC offset. For example, Budapest shows **UTC+01:00** in winter and **UTC+02:00** in summer. The radio handles daylight saving changes automatically.

On the radio, leave the menu to save your selection. In the WebUI, click **Apply**.

### Weather units

Open **Settings → Weather → Units** on the radio or in the WebUI. The default **Automatic** mode uses the country of the selected location, regardless of the interface language.

| Manual setting | Used automatically in | Temperature and feels like | Wind speed | Pressure |
|---|---|---|---|---|
| Metric | Canada and all other countries except the US and Russia | °C | km/h | hPa |
| US | United States | °F | mph | inHg |
| RU | Russia | °C | m/s | mmHg |

You can also choose any of the three systems manually. The radio immediately converts the current forecast and remembers your choice after a restart.

## Changelog

If your radio already uses Hungarian, an OTA firmware update is enough for both button labels. For other languages besides English, also upload the updated [language file](language_packs/) through the WebUI.

| Date | Version or source ID | Change |
|---|---|---|
| 2026-12-28 | **[261228-about-lang](https://github.com/SimZs/FusionBeat/commit/c041677)** | The WebUI now shows **Restart** and **Save screenshot** in the selected language on the About page. The Restart button on the radio is also translated. All 11 language packs have been updated. Older Hungarian packs now use the built-in Hungarian text for missing labels. |
| 2026-12-28 | **[261228-screenshot](https://github.com/SimZs/FusionBeat/commit/c6ebab1)** | Save PNG screenshots from the WebUI. Improved handling of accented track titles from ICY, Icecast and MyOnlineRadio. A translucent message now appears when Station Manager writes to the radio. Corrected WebUI labels for IR controls and alarms, updated all 11 language packs and added an experimental Waveshare 3.5B profile. |
| 2026-12-28 | **[261228-dlna](https://github.com/SimZs/FusionBeat/commit/3afd8b0)** | The radio fetches large DLNA listings in smaller batches so it can load long albums from Windows Media Player. The display and WebUI hide the play button for folders identified as empty or containing only photos or videos. |
| 2026-12-28 | **[261228-battery-cal](https://github.com/SimZs/FusionBeat/commit/2317869)** | Calibrate the radio’s battery reading in the WebUI using a multimeter. Profile resistor values are unchanged. Updated all 11 language packs. |
| 2026-12-28 | **[261228-screensaver-wifi](https://github.com/SimZs/FusionBeat/commit/1b938f5)** | Three clock styles, optional clock movement and an idle-only screensaver. Both the WebUI and the first-boot setup page accept `wifi.csv`. Updated all 11 language packs. |
| 2026-12-28 | **[Installer 0.5.0](https://github.com/SimZs/FusionBeat/commit/1b938f5)** | Import yoRadio Wi-Fi networks. The JC3248W535EN profile now uses GPIO5 for battery measurement (off by default). The installer flags conflicts with the power button as you edit. |
| 2026-12-27 | Installer 0.4.3 | Fixes PlatformIO linker paths when a workspace name contains `-L` (for example, `C:\FB-Luc`). Backs up the affected file and preserves the earlier manual fix. |
| 2026-12-27 | Installer 0.4.2 | Automatically selects a short workspace if the Windows user path contains spaces. Fixes lock file permission errors for workspaces directly under a drive root. |
| 2026-12-27 | [261227-time-zones](https://github.com/SimZs/FusionBeat/commit/cc965f4) | Select a continent and city and see the UTC offset on the display and in the WebUI. All 11 language packs updated. |
| 2026-12-27 | [261227-led-strip](https://github.com/SimZs/FusionBeat/commit/4088a38) | New Pulse Wave effect, more responsive LED animations and distinct patterns for pause and buffering. |
| 2026-12-23 | [261222-weather-units](https://github.com/SimZs/FusionBeat/commit/11865a3) | Automatic and manual weather units on the display and in the WebUI. |
| 2026-12-21 | [261221-bt-lazy-i2s-rx](https://github.com/SimZs/FusionBeat/commit/046400d) | Bluetooth input allocates I²S buffers only while in use. |
| 2026-12-21 | [261221-ili9488-psram-tts](https://github.com/SimZs/FusionBeat/commit/e875ea5) | More free internal memory on ILI9488 displays. Time announcements use a buffer threshold based on the stream bitrate. |
| 2026-12-21 | [Station Manager 0.7](https://github.com/SimZs/FusionBeat/commit/285f713) | META Manager checks the stream’s own metadata and helps find alternative sources. |
| 2026-12-20 | [261220-icecast-meta](https://github.com/SimZs/FusionBeat/commit/c077970) | Icecast META URLs supported in the firmware and WebUI. Station Manager 0.6 helps discover them. |

[Full commit history](https://github.com/SimZs/FusionBeat/commits/main/)

## Acknowledgements

Thank you to everyone who contributed their time and expertise to FusionBeat. I am especially grateful to the people who stayed with the project through design, development and testing.

- **János Nagy** contributed to the firmware, helped fix Bluetooth issues and made album artwork downloads more reliable. He designed and built the **FusionBeat BIG** skin and added SSD1322 OLED support with a dedicated interface.
- **Tamás Nagy** tested the radio throughout development.
- **Zoltán Unferdorben** tested the radio and designed and refined both the recommended PCB for the Fusion radios and the Bluetooth adapter board.
- **Scott Barber** came up with the idea for **Station Manager** and developed the application.

## Commercial use

FusionBeat is a labor of love for the radio-building community. I love seeing people build their own radios, improve the project and share what they learn along the way.

**If you plan to use FusionBeat in a product you intend to manufacture or sell commercially, please contact me first.**

I welcome collaboration and want to make sure that the engineering, build quality and appearance of products associated with the FusionBeat name reflect the care that goes into this project.

Thank you for respecting this request.

[FusionBeat Community License](LICENSE.md)
