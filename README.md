# Windows 11 ARM64 en la Galaxy Tab A7 Wi-Fi (SM-T500)

Windows 11 Pro ARM64 (22631.7714) instalado directamente en una Samsung Galaxy Tab A7 Wi-Fi **SM-T500**: no es un emulador ni un escritorio remoto. Usa una UEFI basada en Mu-Silicium y drivers escritos para esta tablet, porque no hay drivers de Windows para su procesador.

**👉 Guía de instalación desde cero: [docs/TUTORIAL.md](docs/TUTORIAL.md)** · *English quick start at the end of the guide.*
**Descargas:** UEFI y drivers en [Releases](../../releases) o en [binarios/](binarios/).

> ⚠️ Se borra Android y todos los datos de la tablet. Desbloquear el bootloader activa Knox para siempre. Proyecto experimental: lo haces bajo tu responsabilidad.

**Índice:** [La tablet](#la-tablet) · [Qué funciona](#qué-funciona) · [Qué necesitas](#qué-necesitas) · [Instalación](#instalación-en-resumen) · [Uso diario](#uso-diario) · [Cómo funciona](#cómo-funciona) · [Contenido](#contenido) · [Compilar](#compilar) · [Preguntas frecuentes](#preguntas-frecuentes) · [Ayudar](#ayudar) · [Créditos y fuentes](#créditos-y-fuentes)

## La tablet

| | |
|---|---|
| Modelo | Samsung Galaxy Tab A7 Wi-Fi, SM-T500 (nombre en clave `gta4lwifi`) |
| Procesador | Snapdragon 662 (SM6115, "bengal"), 8 núcleos |
| Pantalla | 1200×2000, panel con táctil Himax HX83102E |
| Gráfica | Adreno 610 (sin aceleración en Windows) |
| Disco | eMMC; Windows ocupa la partición de datos de Android, unos 52 GB |

Los detalles de cada chip están en el [mapa del hardware](docs/mapa-hardware-sm-t500.md).

## Qué funciona

| | Estado | Notas |
|---|:---:|---|
| Pantalla táctil | ✅ | Paneles Himax HX83102E, 10 dedos |
| USB | ✅ | Teclado, ratón, hub y red USB, también en caliente |
| Batería y carga | ✅ | Porcentaje real, USB-C 3 A y QC 9 V, carga con la tablet apagada |
| Botones, hora y temperatura | ✅ | |
| Brillo | ✅ | Con un icono propio junto al reloj |
| CPU | ✅ | 8 núcleos, con modos de ahorro a máximo |
| Suspensión y apagado | ✅ | La hibernación está desactivada |
| Recuperación de Windows (WinRE) | ✅ | Con táctil y USB |
| Bluetooth | ✅ | Teclado, ratón, altavoces e Internet desde el móvil. Se instala aparte |
| Ranura microSD | ✅ | Unos 22 MB/s de lectura y 9 de escritura, con cambio de tarjeta en marcha. Se instala con el Bluetooth |
| Wi-Fi | ❌ | Alternativa: adaptador de red USB o Internet desde el móvil por USB o Bluetooth |
| Sonido de la tablet | ❌ | Alternativa: altavoces o auriculares Bluetooth |
| Aceleración gráfica (GPU) | ❌ | El escritorio lo dibuja la CPU: los juegos 3D no son viables |
| Cámaras | ❌ | |
| Giro automático | ❌ | Se gira a mano en *Configuración → Pantalla* |

**Actualizaciones:** la versión 23H2 ya solo recibe las de Microsoft Defender, que se instalan con normalidad. Las versiones 24H2 y posteriores no funcionan en este procesador.

## Qué necesitas

- Una SM-T500 (la Wi-Fi; la SM-T505 LTE no está probada) con un panel táctil Himax (`hx83102e`; la guía explica cómo mirarlo).
- Un PC con Windows 10 u 11 y un cable USB-C de datos.
- La ISO de Windows 11 **22631.7714 ARM64** de [uupdump.net](https://uupdump.net/) (este repositorio no distribuye Windows).

## Instalación en resumen

Esto es solo una vista general. Sigue la [guía completa](docs/TUTORIAL.md), que explica cada paso y qué hacer si algo falla.

1. Desbloquear el bootloader e instalar TWRP.
2. `1-info.cmd` y `2-backup.cmd`: comprobar la tablet y hacer la **copia de seguridad**. Las particiones `efs` y `persist` son únicas de cada tablet: guárdalas bien y no las compartas.
3. Descargar Windows y copiar el firmware del táctil de tu propia tablet.
4. `windows\preparar-imagen.cmd`: crear la imagen de instalación a partir de tu ISO.
5. Flashear la UEFI en la partición `boot`.
6. `3-massstorage.cmd` y `5-montar.cmd -Formatear`: ver la tablet como un disco en el PC y formatearla.
7. `windows\apply-windows.cmd`: instalar Windows y reiniciar. El primer arranque tarda unos 10 minutos.
8. Opcional, `6-bluetooth.cmd`: añadir el Bluetooth y la ranura microSD.

## Uso diario

- **Brillo:** icono del sol junto al reloj, o Ctrl+Alt+Flecha arriba/abajo.
- **Velocidad de la CPU:** automática; máxima con el cargador y normal con batería. Para cambiarla, `C:\T500\cpu-modo` como administrador.
- **microSD:** aparece sola al meter la bandeja. Expúlsala antes de sacarla, como un pendrive.
- **Registros:** con `Log` = 1 en `HKLM\SYSTEM\CurrentControlSet\Services\<driver>\Parameters`, cada driver escribe `C:\Windows\<driver>.log`.

## Cómo funciona

1. **La UEFI** ocupa el sitio del arranque de Android (`boot`). Prepara la memoria y la pantalla, y describe el hardware a Windows con tablas ACPI.
2. **El arranque de Windows** está en la partición `cache` y Windows en `userdata`. La tabla de particiones no se modifica.
3. **Dos parches** en `partmgr.sys` y `volmgr.sys` hacen que Windows acepte esa tabla de particiones. Se aplican en tu PC, sobre tu propia imagen.
4. **Los drivers** manejan directamente los chips de la tablet: táctil, batería, CPU, USB-C, alimentación, Bluetooth y microSD. Cada uno está explicado en [drivers/README.md](drivers/README.md).

## Contenido

```
1-info.cmd ... 6-bluetooth.cmd   Los pasos que se ejecutan en el PC (su código está en scripts/)
docs/                            Guía de instalación, mapa del hardware, lo que falta y diario del proyecto
binarios/                        UEFI lista para flashear y paquetes de drivers
windows/                         preparar-imagen (crea la imagen a partir de tu ISO), instalación y WinRE
drivers/                         Código de los drivers, uno por carpeta (ver drivers/README.md)
uefi/                            Lo propio del SM-T500 para Mu-Silicium: port, tablas ACPI y herramientas
tools/                           Utilidades: brillo, prueba de la microSD, actualizar un driver
experimental/                    Pruebas aparcadas; nada de aquí se instala
.github/workflows/               Compilación de los drivers y de la UEFI en GitHub Actions
```

Este repositorio **no distribuye Windows ni ficheros de Microsoft**: `windows\preparar-imagen.cmd` parchea la imagen que descarga cada uno, en su PC. El firmware del táctil y del Bluetooth tampoco se incluye: se copia de la propia tablet.

## Compilar

- **UEFI:** *Actions → Compilar UEFI gta4lwifi (SM-T500) → Run workflow* (`lpi = none`).
- **Drivers:** *Actions → Compilar drivers (ARM64)* (también solo, con cada cambio en `drivers/`). Salen con firma de prueba (por eso la instalación activa `testsigning`).

Los paquetes compilados quedan como artefactos de cada ejecución. Lo que se añade a Mu-Silicium está explicado en [uefi/README.md](uefi/README.md).

## Preguntas frecuentes

**¿Puedo volver a Android?** Sí, instalando con Odin el firmware oficial del SM-T500. Los datos anteriores no se recuperan y Knox queda activado.

**¿Puedo tener Android y Windows a la vez?** No con este método: Windows ocupa la partición de datos de Android y la UEFI, su arranque.

**¿Vale para la SM-T505 (LTE)?** No está probada. No uses esta UEFI en ella sin adaptarla.

**¿Vale cualquier versión de Windows 11?** No. El parche solo reconoce la 22631.7714 y la 22621.1.

**¿Por qué hace falta el firmware de mi tablet?** El del táctil y el del Bluetooth son de sus fabricantes y no se pueden publicar. Los scripts los copian de tu tablet, donde ya están.

**El táctil no responde.** Mira qué panel tienes (paso 4 de la guía). Los Novatek (`nt36523`) y FocalTech (`ft8201ab`) no son compatibles.

## Ayudar

Si lo pruebas, cuéntalo en [Issues](../../issues), aunque funcione todo. Es útil incluir el panel de tu tablet, la versión de la UEFI y los drivers, qué falla y los registros de los drivers.

**No subas** la carpeta `backup\`, `efs`, `persist` ni los ficheros de firmware: contienen datos únicos de tu tablet o material de los fabricantes.

Lo que más falta hace es Wi-Fi, sonido y GPU. Qué hace falta para cada cosa, con datos y orden recomendado: [docs/lo-que-falta.md](docs/lo-que-falta.md).

## Créditos y fuentes

Este proyecto se apoya en el trabajo de mucha gente. Lo más importante:

**Base del proyecto**

- [Mu-Silicium](https://github.com/Project-Silicium/Mu-Silicium): la UEFI. Partimos de su port `gta4l` (Galaxy Tab A7 LTE).
- [Silicium-ACPI](https://github.com/Project-Silicium/Silicium-ACPI) y [Device-Binaries](https://github.com/Project-Silicium/Device-Binaries): tablas ACPI del SM6115 y binarios de la plataforma.
- [Guías de Project Silicium](https://github.com/Project-Silicium/Guides): instalación de Windows en dispositivos con Snapdragon.

**Cómo funciona el hardware**

- [Kernel de Android de la tablet](https://github.com/LineageOS/android_kernel_samsung_sm6115) (Samsung y Qualcomm, publicado por LineageOS): protocolo del táctil Himax, cargador, batería, USB-C, panel y formatos de vídeo.
- [Linux](https://github.com/torvalds/linux): la referencia principal del chip SM6115. De ahí salen los relojes, los pines, el SPI y la UART (GENI), el RPM y GLINK, la microSD, el Bluetooth (`btqca`, `hci_qca`), las llamadas a TrustZone y Venus.
- [Soporte de la Lenovo Tab P11 en Linux](https://github.com/torvalds/linux/blob/master/arch/arm64/boot/dts/qcom/sm6115p-lenovo-j606f.dts): la tablet más parecida a esta.
- [postmarketOS: Snapdragon 460/662](https://wiki.postmarketos.org/wiki/Qualcomm_Snapdragon_460/662_(SM4250/SM6115)): qué funciona en Linux con este chip.

**Windows**

- [Documentación de drivers de Microsoft](https://learn.microsoft.com/windows-hardware/drivers/) y sus [ejemplos](https://github.com/microsoft/Windows-driver-samples) (`experimental/T500Display` parte de uno).
- [UUP dump](https://uupdump.net/): para obtener la ISO de Windows ARM64.

**Personas**

- abujcec y quienes lo han probado en sus tablets ([issue #1](../../issues/1)).

Cada proyecto conserva su propia licencia. El firmware de Qualcomm, Samsung y Himax es de sus dueños y no se incluye aquí.
