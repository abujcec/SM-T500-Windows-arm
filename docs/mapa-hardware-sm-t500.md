# Mapa de hardware del SM-T500 (gta4lwifi, SM6115) — 2026-12-12

Fuentes: DTB base de la tablet, la superposición de Samsung del `dtbo` (entrada 0, "Bengal QRD", board-id 0x1000b), el dmesg de TWRP y lo que han visto los drivers en Windows (escaneo I2C por software, SPMI, xHCI).
Leyenda: **✔** visto funcionando en Windows · **·** declarado en el DT pero no montado o sin probar · **✖** no accesible.

## Buses serie del QUP (wrapper 0, 0x04A80000)

| SE | Dirección | Pines | Uso según el DT | Qué hay de verdad |
|---|---|---|---|---|
| SE0 | 0x04A80000 | GPIO 0-3 | SPI | **✔ Táctil Himax HX83102E** (`himax_ts@0`; IRQ GPIO 80). Focaltech/Novatek: alternativas no montadas |
| SE1 | 0x04A84000 | GPIO 4 SDA / 5 SCL | I2C | **✔ 4 amplificadores de audio Foursemi FS18xx** en 0x34, 0x35, 0x36, 0x37 (contestan). · NFC `nq@28`, `smb1355@8/@c`, `wsa881x@e/@44`: no contestan (no montados) |
| SE2 | 0x04A88000 | GPIO 6 SDA / 7 SCL | I2C | **✔ Medidor de batería CW2017** en 0x63 (IRQ GPIO 97). · `synaptics_tcm@20`: no montado. En modo FIFO el SE se cuelga (en Android va con DMA GPI); se usa I2C por software |
| SE3 | 0x04A8C000 | GPIO 8-11 (bloque EAST) | UART de alta velocidad | **✔ Bluetooth WCN3988** (T500Bt) |
| SE4 | 0x04A90000 | GPIO 12/13 | **UART de depuración** (consola) | Pines en función qup4. No tocar |
| SE5 | 0x04A94000 | GPIO 14-17 | SPI desactivado en el DT del AP | **✖ Tocar sus pines reinicia la tablet**: no es del AP. Muy probablemente el bus de sensores del ADSP (protegido) |

Pines: SE1, SE2, SE4 y SE5 en el bloque WEST del TLMM (0x00500000). SE3 en el bloque EAST (0x00D00000). Reset del táctil: GPIO 31, en EAST; escribir su CTL reinicia la tablet.

## Sensores (los lleva el ADSP, no el procesador principal)
- Acelerómetro + giroscopio **Bosch BMI26x**, brújula **AK0991x**, luz **STK3x2x** (validación CPU-Z de un SM-T500). Configuración de Samsung: I2C, dirección 0x68, IRQ GPIO 32, alimentación `sensor_vddio`.
- **No están en ningún bus del AP**: el escaneo de SE1 y SE2 no los encuentra. En Android los maneja el firmware del ADSP. En Windows el ADSP no arranca y su bus (SE5, casi seguro) está protegido.
- Por eso el **giro automático no es viable** sin arrancar el ADSP con su firmware y su pila de sensores (proyecto muy grande). El giro manual desde Configuración sí funciona.

## PMIC (SPMI, árbitro v5 en 0x01C40000, EE 0)
| SID | Chip | Notas |
|---|---|---|
| 0, 1 | PM6125 | PMIC principal (reguladores, GPIO del PMIC: tecla Volumen+ en el GPIO 5 del PM6125) |
| 2, 3 | PMI632 | **✔ Cargador** (CHGR 0x1000, DCDC/OTG 0x1100, BATIF 0x1200, USBIN 0x1300, Type-C 0x1500, MISC 0x1600), **✔ medidor QG** (0x4800), BCL (0x3D00), LCDB (alimentación de la pantalla), PWM |

APID de EE0 usados: CHGR 142, DCDC 143, BATIF 144, USBIN 145, TYPEC 146, MISC 147, QG 159. Detalles en `claude/pmic-usb-c-carga.md`.

## Otros bloques
| Bloque | Dirección / datos | Estado en Windows |
|---|---|---|
| eMMC (SDHCI, sdhc_1) | 0x04744000 | ✔ |
| microSD (sdhc_2) | 0x04784000, detección por GPIO | ✔ (T500Sd; detección de la bandeja en GPIO 88) |
| USB (dwc3 / xHCI) | 0x04E00000, IRQ GIC SPI 255 (ACPI 0x11F) | ✔ host, en caliente (sin suspensión selectiva) |
| Pantalla | panel HX83102E LIDE/HSD por DSI (TDDI: el mismo chip lleva el táctil), framebuffer de la UEFI 1200×2000 | ✔ BasicDisplay (giro manual 0/90/180/270) |
| Audio | Bolero (macros RX/TX/VA), códec WCD937x, amplificadores FS18xx en SE1 | · sin driver |
| Cámaras | CCI 0, 4 sensores, flash | · sin driver |
| Wi-Fi / Bluetooth | WCN (Wi-Fi interno del SoC) / UART SE3 | Wi-Fi: · sin driver. Bluetooth: ✔ |
| GPU | Adreno 610 | · sin driver (solo BasicDisplay) |
| Teclas | Volumen+ (PM6125 GPIO 5), Volumen− y encendido (PON del PMIC) | · sin probar |
| Samsung | `guardianm`, `afc` (carga rápida AFC) | · |
