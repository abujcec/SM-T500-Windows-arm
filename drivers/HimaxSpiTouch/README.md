# HimaxSpiTouch — pantalla táctil (Himax HX83102E por SPI)

Driver KMDF propio, sin SpbCx ni GpioClx (no existen para el SM6115): maneja directamente el controlador SPI (QUP0 SE0),
los GPIO y los relojes. Hasta 10 dedos, por interrupción.

| Archivo | Qué hace |
|---|---|
| `driver.c` | PnP, energía e hilo de trabajo |
| `clocks.c` | Relojes del QUP0/SE0 |
| `tlmm.c` | GPIO 80 (interrupción) y reset |
| `geni_spi.c` | Controlador SPI GENI |
| `himax.c` | Protocolo del chip |
| `fwload.c`, `fileio.c` | Carga del firmware en cada encendido |
| `report.c`, `hid_desc.h`, `vhf.c` | Informe HID y dispositivo HID virtual |

Necesita `C:\Windows\System32\drivers\Himax_firmware_lide_hsd.bin`, que se copia de la propia tablet (ver la guía).
El protocolo se tomó del kernel de Android de la tablet (`android_kernel_samsung_sm6115`, `hxchipset/`).
