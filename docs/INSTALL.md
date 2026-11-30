# Install FusionBeat on Windows

[Magyar](INSTALL.hu.md) · [Back to FusionBeat](../README.md)

1. Download the repository using **Code → Download ZIP** and extract it, or clone it with Git. Keep the sibling folders `tools` and `firmware` together.
2. Run `tools/FusionBeatInstaller.exe`. It finds the firmware beside the tools folder. If you have moved it, select the release’s `firmware` folder under **File → Firmware folder**.
3. The first build downloads Python, PlatformIO and the ESP32-S3 toolchain. Allow time, internet access and several GB of free space. To start setup in advance, use **Build → Prepare build environment**.
4. Choose your display and touch controller. In **Normal** mode, enter the GPIO numbers from your wiring and turn off peripherals you have not fitted. English is built in. Choose an optional second language and name-day calendar as desired.
5. Use **Setup WiFi** to enter a network before flashing, or use the radio’s access-point setup screen on first boot. You can also update Wi-Fi credentials on a later upload with **Full erase** off. An empty installer network list leaves saved networks alone.
6. To test the build before connecting a radio, click **Build firmware**. Finished packages are saved in `%USERPROFILE%\.fusionbeat\builds`.
7. Connect the radio with a USB data cable and choose its COM port. For a clean first installation select **Full erase**. **This deletes the device’s settings and playlist.** Leave it off for an update that should retain your data. Choose **Build + upload**.
8. To install a package already built for the same hardware, use **Build → Install existing build package…** and choose the folder containing `build-manifest.json`. Press **F1** for installer help.

## Hardware notes

- **Shared SPI bus.** Leave the display’s SDO (LCD MISO or TFT MISO) disconnected. For an XPT2046 and an SD card sharing the bus, connect touch T_DO and SD DO to the same ESP input. Use that GPIO in both installer sections. SCK and MOSI can be shared. Each device needs its own CS. FT6x36 touch uses I²C.
- **DAC clock.** If your DAC requires MCLK, enter its GPIO under **DAC and amplifier → MCLK GPIO (optional)**. For a three-wire PCM5102A module, leave it blank.
- **Modified Guition JC4827W543.** The NV3041A uses QSPI, the GT911 uses I²C, and the SD slot has a separate SPI bus. The profile assigns IR to GPIO7, WS2812 data to GPIO15, and the power button between GPIO16 and GND.
- **Encoders and buttons.** Choose direct GPIO or MCP23017 per input. Connect encoder common and the other side of each button to GND. The firmware enables the pull-ups. The Guition example uses address 0x20 and INTA on GPIO6. The first encoder uses GPA0–GPA2 and the second uses GPA3–GPA5. Open the [two-encoder example](../examples/nv3041a-two-encoders.json) with **Open profile…**. Disable absent hardware, including Bluetooth if you reuse its connector for an encoder.

## Station tools

Use `tools/FusionBeatStationManager.exe` for playlists and station logos. In `tools/MyOnlineRadioIdLookup.exe`, search for a station name or paste a Hungarian MyOnlineRadio station link. Copy the matching ID to the station’s MyOnlineRadio field in Station Manager.
