# FusionEdge board for the 44-pin ESP32-S3

[Magyar](FusionEdge-ESP32_S3.hu.md) · [Back to hardware](../../README.md#hardware) · [Installation guide](../INSTALL.md)

<p align="center"><a href="../images/edge_board.png"><img src="../images/edge_board.png" alt="FusionEdge PCB layout" width="780"></a></p>

**Zoltán Unferdorben** designed this board for 3.5″ displays with resistive or capacitive touch. [Download the Gerber and drill files (ZIP)](gerbers/FusionEdge-ESP32_S3.zip).

## Supported peripherals

- One **EC11** rotary encoder
- **VS1838B** IR receiver
- **WS2812** RGB LED strip (5 V)
- **DS3231** real-time clock
- **PCM5102A** DAC
- SD card module or the SD card slot on the display
- Power button
- Dedicated GPIO for switching an external amplifier
- **FSC-BT1058** Bluetooth module

If you omit the Bluetooth module, you can wire an encoder in its place.
