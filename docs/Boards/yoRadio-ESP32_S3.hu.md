# yoRadio-panel 44 lábú ESP32-S3-hoz

[English](yoRadio-ESP32_S3.md) · [Vissza a bemutatóhoz](../../README.hu.md#hardver) · [Telepítési útmutató](../INSTALL.hu.md)

<p align="center"><a href="../images/yoradio_board.png"><img src="../images/yoradio_board.png" alt="A yoRadio-panel nyomtatott áramköri terve" width="780"></a></p>

A panelt **Unferdorben Zoltán** tervezte 3,5″-os, rezisztív érintőpaneles kijelzőkhöz. [A panel Gerber- és fúrófájljainak letöltése (ZIP)](gerbers/yoRadio-ESP32_S3.zip).

## Csatlakoztatható perifériák

- Két **EC11** forgóenkóder
- **VS1838B** infravevő
- **WS2812** RGB LED-szalag (5 V)
- **DS3231** óramodul
- **PCM5102A** DAC
- SD-kártyamodul vagy a kijelzőre szerelt SD-kártya-foglalat
- Be- és kikapcsológomb
- Külön GPIO-kivezetés külső erősítő kapcsolásához
- **FSC-BT1058** Bluetooth-modul (két további GPIO kivezetésével)
