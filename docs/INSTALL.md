# Install FusionBeat on Windows

[Magyar](INSTALL.hu.md) · [Back to FusionBeat](../README.md)

## First installation

1. Extract the complete release into one folder. Keep the `tools` and `firmware` folders side by side.
2. Run `tools/FusionBeatInstaller.exe`. The installer finds the bundled firmware source automatically. If you moved it, use **File → Firmware folder** to select the release’s `firmware` folder.
3. On the first build, the installer downloads Python, PlatformIO and the ESP32-S3 build tools. Allow time for the downloads and have an internet connection and several GB of free disk space available. To prepare Python and PlatformIO in advance, choose **Build → Prepare build environment**. Subsequent builds reuse the tools stored under your Windows account.
4. Select your display and touch controller. In **Normal** mode, enter the GPIO numbers for your wiring and disable any peripherals you have not installed. English is built in. You can select a second language and a name-day calendar. Use **Setup WiFi** to enter network credentials in advance. You can add a network or change its password during an update with **Full erase** turned off. Leaving the list empty skips the Wi-Fi settings write. Choose a [**Skin**](../tools/skins/README.md) from the list loaded from `tools/skins` at startup. On TFT displays without touch, a stereo VU meter takes the place of the player buttons at the bottom of the main screen.
5. To try a build without a radio connected, choose **Build firmware**. The default output folder is `%USERPROFILE%\.fusionbeat\builds`.
6. For installation, connect the radio with a USB data cable and select its COM port. **Full erase** clears the radio, including its playlist and settings. Use it for a clean first installation. Turn it off when updating to keep your settings.
7. Choose **Build + upload** to compile and flash the firmware. To install a package already built for the same hardware, choose **Build → Install existing build package…** and select the folder containing `build-manifest.json`. Press **F1** for installer help.

**Spaces in your Windows username.** Installer 0.4.2 automatically selects a short workspace without spaces in this case. Open **Tools → Storage management…** to see its location. Completed packages go into the `builds` folder there. The previous workspace stays in place. The first build may need extra disk space and an internet connection.

## wifi.csv

Save the file as UTF-8 with no header. Put one network on each line and separate the network name from the password with a **tab**. Leave the password blank for an open network. The radio can store up to eight networks in total.

- **Over USB**, choose **Setup WiFi → Import wifi.csv…**. Review the list and click **Apply**. The installer keeps the list until you close it. Uploading can update passwords for the listed networks. Turn off **Full erase** to keep your other saved networks.
- **In a browser**, choose **Import wifi.csv** under **Settings → Network** in the WebUI or on the first-boot setup page. Review the names of the new networks before confirming. The radio skips saved networks even if the file contains a different password.

Only import over a trusted network because the browser sends passwords over HTTP. Keep your personal `wifi.csv` file private.

## Storage management

Starting with **FusionBeat Installer 0.4.1**, open **Tools → Storage management…** to see how much space firmware packages and build caches use and how much you can free up (**Reclaimable**).

Folders marked **Keep** stay in place. Review the folders marked **Delete**, then click **Clean up**. The installer asks for confirmation before permanently deleting those folders.

After each successful build, the installer keeps the three most recent firmware packages per profile and the build caches for the current and previously used firmware versions. It removes older packages and caches. If a build fails, the installer removes intermediate files for the affected build environment. Saved profiles, firmware source files, recovery backups and development tools stay in place.

**To keep a package for later installation without rebuilding**, copy the entire package folder, including `build-manifest.json`, to a location outside the installer’s `builds` folder.

## SSD1322 OLED

Select **SSD1322 OLED · 256×64** under **Hardware profile**. The installer automatically selects **SSD1322 256x64 OLED**. The **Skin** field is disabled because this profile supports a single skin. Use a rotary encoder or an infrared remote to control the radio.

The [reference profile](../tools/profiles/ssd1322_reference.json) uses separate SPI buses for the display and the microSD card. The pin numbers below are ESP32-S3 GPIOs.

| Device | SPI host | SCK | MOSI | MISO | CS | D/C |
| --- | --- | --- | --- | --- | --- | --- |
| SSD1322 | 2 | 12 | 11 | — | 10 | 9 |
| microSD | 1 | 42 | 2 | 17 | 1 | — |

When updating the installer, copy the `profiles` and `skins` folders along with the EXE. If the **Skin** field shows Classic, check the profile’s `capabilities.allowed_skins` list. Its only entry should be `ssd1322-oled`.

## Guition JC4827W543C (NV3041A and GT911)

The 480 × 272 profile is for the [modified Guition JC4827W543C](Boards/JC4827W543C.md) with 16 MB of flash and 8 MB of PSRAM. The display uses four QSPI data lines, touch uses I²C, and the microSD slot uses a separate SPI bus. Connect the IR receiver output to GPIO7, the WS2812 data input to GPIO15, and the power button between GPIO16 and GND. The LED strip starts switched off after a clean installation.

The profile includes one encoder on an MCP23017 at address `0x20`, with INTA connected to GPIO6. Connect encoder A to GPA0, B to GPA1 and the push button to GPA2. If the board has no expander, disable **Rotary encoder**.

## Wiring an SPI display on a shared bus

Leave the display’s **SDO** pin (also labelled **LCD MISO** or **TFT MISO**) disconnected. FusionBeat sends pixels over MOSI. On some modules the display’s SDO signal can interfere with reads from the touch controller or SD card.

If the XPT2046 and the SD card share an SPI bus, connect touch **T_DO** and card **SD MISO** (DO) to the same ESP32 input. Enter that GPIO under both **Touch controller** and **SD card**. The devices can share SCK and MOSI. Each of the three devices needs its own CS pin. FT6x36 touch uses I²C.

## DAC and MCLK

Under **DAC and amplifier → MCLK GPIO (optional)**, enter the free ESP output connected to your DAC’s MCLK pin. For the CS4344, connect ESP DATA to DAC SDIN, BCLK to DEM/SCLK, LRCK to LRCK and MCLK to MCLK. The firmware adjusts the clock to the sample rate. For a three-wire PCM5102A module, leave the field blank. A value of `-1` also disables MCLK.

## Managing stations

- Use `tools/FusionBeatStationManager.exe` to manage playlists and station logos. [Station Manager guide](../tools/stationmanager_readme.md)
- If a track title is missing or incorrect, edit **META ID / URL** in the WebUI **Playlist editor** or in Station Manager. Leave the field blank to use metadata embedded in the stream.
- For **Icecast**, use [Find META URL](../tools/stationmanager_readme.md#find-meta-url) in Station Manager to find a status URL. Choose **Write to radio** to send the updated playlist to the radio.
- For **MyOnlineRadio**, open `tools/MyOnlineRadioIdLookup.exe`, enter a station name such as **Petőfi** or a Hungarian MyOnlineRadio station link and press Enter. Select a result, choose **Copy ID** and paste the number into **META ID / URL**. In the WebUI, choose **Save** to apply the change.

## Rotary encoders and push buttons

Configure **Rotary encoder 1** and **Rotary encoder 2** separately. Choose `ec11` for direct ESP GPIO wiring or `mcp23017` for an encoder on the expander. Disable the Bluetooth module in the profile if you reuse its connector for an encoder.

Under **Panel buttons**, select the wiring for each button. Choose `off` to disable a button. Under **Shared MCP23017**, enter the I²C address and the ESP GPIO connected to INTA once for the expander. Pins A0–A6 are numbered 0–6 and B0–B6 are numbered 8–14. Connect encoder common and the other contact of each button to GND. The firmware enables the internal pull-ups.

From the main screen, the second encoder opens the playlist. Turn it to browse and press it to select a station or track. Playback continues while you browse.

## Battery measurement and charge indicators

The **Guition JC3248W535EN (3.5″)** reference profile has battery measurement disabled by default. Its preset ADC pin is GPIO5, which the power button uses by default. Before enabling measurement, disable the button in the profile or rewire it to a free GPIO and update the pin assignment. The installer shows a warning in both sections if the pins conflict. If you load an older saved profile, also check **ADC GPIO**.

To display the radio’s battery level, turn on **Enabled** under **Battery measurement**. Feed the battery voltage to the ESP32-S3 analog input through a resistor divider.

- **ADC GPIO** — the analog input connected to the junction of the two resistors.
- **Top resistor (ohm)** — the resistance between battery positive and the measurement point, in ohms.
- **Bottom resistor (ohm)** — the resistance between the measurement point and GND, in ohms.

The firmware estimates charge from the measured cell voltage, from 0% at 3.2 V to 100% at 4.2 V. In **Expert** mode, **ADC attenuation** sets the analog input attenuation. If the radio consistently differs from a multimeter reading at the battery, use **Voltage offset (mV)** to correct the difference.

**Calibration in the WebUI**

1. Keep the actual resistor values in your profile. Leave the radio running and wait for the reading to stabilize.
2. Open **Settings → Battery calibration** and select **Refresh reading**.
3. Measure the voltage across the battery terminals with a multimeter. Enter the reading in volts (for example **3.46** or **3,46**) and select **Calibrate**.

The radio applies the stored multiplier before adding the profile’s fixed voltage offset. Calibrate again if you change the ADC pin, attenuation, divider values or offset. Select **Reset calibration** to remove the correction. This does not affect charge levels reported by Bluetooth devices.

The main screen header shows a battery icon and a percentage. The adjacent source icon identifies the battery being displayed.

| Source icon | Battery shown |
| --- | --- |
| Radio | The radio’s own battery. Tap the indicator to see the measured voltage as well as the charge level. |
| Phone | The connected phone while it streams audio to the radio over Bluetooth. |
| Headphones | The connected Bluetooth headphones or speaker while the radio sends audio to that device. |

A Bluetooth device must report its battery level for its indicator to appear. Bluetooth reporting also works with local battery measurement disabled. When both readings are available, the header alternates between them every five seconds.
