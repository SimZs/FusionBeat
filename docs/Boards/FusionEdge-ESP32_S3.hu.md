# FusionEdge-panel 44 lábú ESP32-S3-hoz

[English](FusionEdge-ESP32_S3.md) · [Vissza a bemutatóhoz](../../README.hu.md#hardver) · [Telepítési útmutató](../INSTALL.hu.md)

<p align="center"><a href="../images/edge_board.png"><img src="../images/edge_board.png" alt="A FusionEdge-panel nyomtatott áramköri terve" width="780"></a></p>

A panelt **Unferdorben Zoltán** tervezte 3,5″-os, rezisztív vagy kapacitív érintőpaneles kijelzőkhöz. [A panel Gerber- és fúrófájljainak letöltése (ZIP)](gerbers/FusionEdge-ESP32_S3.zip).

## Csatlakoztatható perifériák

- Egy **EC11** forgóenkóder
- **VS1838B** infravevő
- **WS2812** RGB LED-szalag (5 V)
- **DS3231** óramodul
- **PCM5102A** DAC
- SD-kártyamodul vagy a kijelzőre szerelt SD-kártya-foglalat
- Be- és kikapcsológomb
- Külön GPIO-kivezetés külső erősítő kapcsolásához
- **FSC-BT1058** Bluetooth-modul

Ha elhagyod a Bluetooth-modult, a helyére enkódert köthetsz.
