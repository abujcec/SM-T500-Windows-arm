# Instalar Windows 11 ARM64 en el Galaxy Tab A7 Wi-Fi (SM-T500) desde cero

Guía completa, desde una tablet con Android de fábrica hasta el escritorio de Windows.
Está probada en una tablet SM-T500 con bootloader `T500XXS8CXG1` y Windows 11 Pro **22631.7714** ARM64.

> **Antes de empezar**
> - Se **borra Android** y todos los datos de la tablet. Para volver a Android hay que flashear el firmware oficial con Odin.
> - Desbloquear el bootloader activa Knox para siempre y puede anular la garantía.
> - Es un proyecto experimental: lo haces bajo tu responsabilidad.
> - **Qué funciona:** pantalla táctil, USB (teclado, ratón, hub, detección en caliente), batería con % real, carga (también con la tablet apagada), botones, hora, brillo, los 8 núcleos con gobernador propio, suspensión y apagado. Bluetooth y ranura microSD, instalándolos aparte (paso 10).
> - **Qué no funciona:** Wi-Fi, sonido de la tablet, cámaras, GPU (sin aceleración), giro automático. Para tener Internet: un adaptador de red USB compatible con Windows ARM64 o el móvil compartiendo Internet.

## Qué necesitas

- La tablet **SM-T500** (la versión Wi-Fi; no sirve para la SM-T505 LTE sin adaptar).
- Un PC con **Windows 10 u 11** (64 bits), con unos 15 GB libres.
- Un cable USB-C que transmita datos.
- Recomendable: hub USB-C con teclado (o teclado USB-C) para la configuración inicial.
- Descargas:
  - Este repositorio: botón **Code → Download ZIP**. Descomprímelo en una ruta **sin espacios**, por ejemplo `C:\sm-t500`.
  - [Android platform-tools](https://developer.android.com/tools/releases/platform-tools) (adb). Descomprímelas dentro de la carpeta del kit, de modo que quede `C:\sm-t500\platform-tools\adb.exe`. (Si ya tienes `adb` en el PATH no hace falta: escribe `adb` en vez de `platform-tools\adb` en los comandos de esta guía.)
  - **Odin** para Windows y los **drivers USB de Samsung**.
  - Un **TWRP para el SM-T500 (gta4lwifi)** en formato `.tar` para Odin.
  - La ISO de Windows (paso 3).

En esta guía la carpeta del kit es `C:\sm-t500`. Todos los comandos se escriben en una consola **de administrador** (CMD o PowerShell) abierta en esa carpeta: `cd C:\sm-t500`.

## 1. Desbloquear el bootloader e instalar TWRP

Es el procedimiento habitual de Samsung. Si tu TWRP trae instrucciones propias, síguelas.

1. En Android: *Ajustes → Información de la tablet → Información de software*, pulsa 7 veces en *Número de compilación*. En *Opciones de desarrollador*, activa **Desbloqueo OEM**.
2. Apaga la tablet. Mantén **Volumen + y Volumen −** y conecta el cable al PC. En la pantalla azul, **mantén Volumen +** para desbloquear (borra la tablet).
3. Al reiniciar, completa el asistente de Android, conéctate a internet y comprueba que *Desbloqueo OEM* sigue activo.
4. Vuelve al modo Download (paso 2, pulsación corta de Volumen +). En Odin, pon el `.tar` de TWRP en **AP**, desmarca *Auto Reboot* y pulsa *Start*.
5. Cuando termine, sal del modo Download y entra directamente en TWRP: mantén **Volumen + y Encendido** hasta que aparezca. (Si arranca Android antes, puede sustituir TWRP y habrá que repetirlo.)

**Para entrar en TWRP más adelante:** apaga la tablet y mantén **Volumen + y Encendido**.

## 2. Comprobar la tablet y hacer copia de seguridad (obligatorio)

Con la tablet en TWRP y conectada al PC:

```
1-info.cmd
2-backup.cmd
```

- `1-info.cmd` crea la carpeta `info\`. En `info\arranque-resumen.txt` mira `ro.boot.bootloader`: el número tras la `S` o la `U` es la versión del bootloader (la probada es la 8, `T500XXS8…`).
- `2-backup.cmd` crea la carpeta `backup\` con todas las particiones pequeñas (boot, recovery, vbmeta, **efs**, **persist**, modem…) y una copia de la tabla de particiones.
- **Copia `backup\` a otro disco o a la nube.** `efs` y `persist` son únicas de tu tablet: no se pueden recuperar de ningún sitio. **No las compartas ni las subas a un sitio público.**

## 3. Descargar Windows 11 22631.7714 ARM64

El parche de arranque solo reconoce esa compilación exacta (y la 22621.1). No uses 24H2 ni posteriores.

1. En [uupdump.net](https://uupdump.net/) busca `22631.7714` y elige la de **arm64**.
2. Elige tu idioma y la edición **Windows Pro**. Método: *Descargar y convertir a ISO*.
3. Descomprime el paquete en una ruta sin espacios y ejecuta `uup_download_windows.cmd`. Al final tendrás un fichero `.ISO`.
   - Ejecútalo **como administrador** y con la *Protección en tiempo real* de Windows Defender desactivada mientras dure (si el antivirus bloquea un archivo de la imagen montada, el convertidor se salta las actualizaciones sin parar).
   - Tarda 30-60 minutos. En la parte *Updating install.wim* no debe salir ningún `Error:`.
   - Si una conversión anterior se canceló, antes limpia: `dism /Unmount-Image /MountDir:C:\MountUUP /Discard`, `dism /Cleanup-Mountpoints`, reinicia el PC y borra `C:\MountUUP`.
4. **Comprueba la versión** antes de seguir: monta la ISO (doble clic) y ejecuta `dism /Get-WimInfo /WimFile:X:\sources\install.wim /Index:1` (X = letra de la ISO). Debe poner *Versión 10.0.22631* y *Compilación de Service Pack 7714*. El nombre del fichero ISO suele decir `22621.1…` aunque dentro esté la 7714: lo que cuenta es lo que dice `dism`. Si sale 22621.1, las actualizaciones no se integraron: repite la conversión.

## 4. Copiar el firmware del táctil

El táctil necesita un fichero de firmware de la propia tablet (no se puede publicar en el repositorio), y **depende de la pantalla que lleve tu tablet**: el SM-T500 se fabricó con varios paneles. Con la tablet en TWRP, mira cuál es el tuyo:

```
platform-tools\adb shell grep -o mdss_dsi_[a-z0-9_]* /proc/cmdline
```

Sale algo como `mdss_dsi_hx83102e_lide_hsd_video`. Lo que va entre `hx83102e_` y `_video` (aquí `lide_hsd`) es tu panel. Copia su firmware **siempre con el nombre `Himax_firmware_lide_hsd.bin`**, que es el que busca el driver (cambia `lide_hsd` en la segunda línea por el tuyo, por ejemplo `hlt_auo`):

```
platform-tools\adb shell mount /vendor
platform-tools\adb pull /vendor/firmware/Himax_firmware_lide_hsd.bin Himax_firmware_lide_hsd.bin
```

Paneles probados: `lide_hsd` y `hlt_auo`. Si tu panel no empieza por `hx83102e` (por ejemplo `nt36523_…` o `ft8201ab_…`), el chip táctil es Novatek o FocalTech y este driver no sirve: usa teclado y ratón USB.

Si `mount` dice `not in fstab` o que ya está montada, no pasa nada: sigue con el `adb pull`. Si el `pull` falla, en TWRP ve a *Montar*, marca **Vendor** y repítelo. Debe quedar `Himax_firmware_lide_hsd.bin` en la carpeta del kit.
(La partición vendor no se borra en esta guía, así que también se puede hacer más tarde.)

## 5. Preparar la imagen de Windows (en el PC)

```
windows\preparar-imagen.cmd C:\ruta\de\la\ISO.iso Himax_firmware_lide_hsd.bin
```

Tarda unos 10-20 minutos. Crea `imagen\install.wim` a partir de tu ISO y le añade:

- `partmgr.sys` y `volmgr.sys` parcheados (sin esto Windows no encuentra su propio disco: error 0x7B o rueda infinita);
- la indicación de cuál es la partición de sistema (`Control\Syspart`), sin la que Windows no puede abrir su configuración de arranque y la instalación no termina;
- los drivers del táctil (con su firmware), batería/carga, CPU/brillo y USB-C, y el PEP (`T500Pep`). Con la UEFI del 20-12-2026 o posterior Windows los instala solo durante la instalación; con una anterior los instala `SetupComplete.cmd`;
- `SetupComplete.cmd`, que Windows ejecuta al terminar la instalación, antes del asistente: certificados de los drivers, ajustes de energía (sin hibernación ni suspensión del USB) y activación del entorno de recuperación (WinRE);
- WinRE preparado: con táctil, USB y acceso al disco, para poder usar *Restablecer este equipo* o la reparación de inicio;
- el asistente inicial normal de Windows, con la opción **«No tengo Internet»** para crear una cuenta local (la tablet no tiene WiFi; también sirve compartir Internet desde el móvil por USB).

Si prefieres saltarte el asistente, abre antes **`windows\automatica.ini`** con el Bloc de notas y pon tus respuestas (usuario, contraseña, inicio de sesión automático, nombre del equipo, idioma, teclado, zona horaria). Por defecto: usuario **tablet**, contraseña **Cambiar123**, español de España. Después usa PowerShell como administrador con `-Automatica`:

```
powershell -ExecutionPolicy Bypass -File windows\preparar-imagen.ps1 -Origen C:\ruta\de\la\ISO.iso -Firmware Himax_firmware_lide_hsd.bin -Automatica
```

El registro queda en `imagen\preparar-imagen.log`.

## 6. Flashear la UEFI

La UEFI sustituye a la partición `boot` de Android. Con la tablet en TWRP:

```
platform-tools\adb push binarios\Mu-gta4lwifi-SM-T500-2026-12-20.img /tmp/uefi.img
platform-tools\adb shell "dd if=/tmp/uefi.img of=/dev/block/by-name/boot bs=1048576 && sync"
```

(Usa la imagen `.img` más reciente de `binarios\`.) A partir de aquí Android ya no arranca; TWRP sigue funcionando.
Para deshacerlo: lo mismo con `backup\boot.img`.

## 7. Poner la tablet en modo disco y formatear

1. En TWRP ve a **Montar** y **desmarca todas** las particiones.
2. En el PC: `3-massstorage.cmd` (escribe `SI`). La conexión adb se corta: es normal. El PC verá un disco de unos 60 GB con muchas particiones.
   **Si Windows ofrece inicializar o formatear algún disco, cancela siempre.**
3. La primera vez, formatea y pon letras:
   ```
   5-montar.cmd -Formatear
   ```
   Escribe `BORRAR`. Formatea la partición 76 (`cache`, 200 MB) como ESP en FAT32 y la 80 (`userdata`, unos 52 GB) como Windows en NTFS. Al final muestra las letras, por ejemplo `ESP = J:  Windows = K:`.

   Las siguientes veces que entres en modo disco basta con `5-montar.cmd` (sin `-Formatear`).

## 8. Instalar Windows

Con las letras del paso anterior (Windows primero, ESP después):

```
windows\apply-windows.cmd imagen\install.wim K J
```

Comprueba que las letras son las de la tablet y pulsa una tecla. Aplica la imagen, crea el arranque en la ESP y activa `testsigning` (necesario para los drivers de prueba).

Cuando termine, en TWRP pulsa **Reiniciar → Sistema** (o mantén Encendido para apagar y vuelve a encender).

## 9. Primer arranque

1. Aparece el logo de Samsung, la UEFI y la rueda de Windows. **El primer arranque tarda unos 10 minutos**; no la apagues.
2. Si al final aparece **"Windows no puede actualizar la configuración de arranque"** (no debería: pasaba con versiones anteriores del kit), vuelve a preparar la imagen añadiendo `-QuitarSpecializeBcd` y reinstala, o haz esto:
   - Mantén Encendido para apagar y entra en TWRP (Volumen + y Encendido).
   - Modo disco: `3-massstorage.cmd` y `5-montar.cmd`.
   - `windows\arreglar-setup.cmd K` (la letra de Windows).
   - Reinicia la tablet.
3. Aparece el asistente de Windows (región, teclado, nombre y contraseña). Cuando pida conexión a Internet, pulsa **«No tengo Internet»** y luego **«Continuar con la configuración limitada»** para crear una cuenta local. El teclado en pantalla sale solo al tocar un cuadro de texto; también vale un teclado USB enchufado antes de encender.
   (Con `-Automatica` no hay asistente: entra directamente con el usuario de `windows\automatica.ini`.)
4. Llega al escritorio con todo instalado. El registro de los ajustes queda en `C:\T500\primer-inicio.log` y el de WinRE en `C:\T500\activar-winre.log`.

## 10. Después de instalar

- Si usaste `-Automatica`, **cambia la contraseña** del usuario `tablet`.
- **Windows Update** funciona como en cualquier PC, con las actualizaciones automáticas. La versión 23H2 ya no recibe actualizaciones acumulativas (la de noviembre de 2026 fue la última), así que solo llegan las de **Microsoft Defender** y algún driver opcional (por ejemplo, el USB de Samsung si conectas un móvil, que no hace falta). Las versiones nuevas (24H2 y posteriores) no funcionan en este procesador.
  Si algún día una actualización cambiara `partmgr.sys`/`volmgr.sys`, Windows dejaría de arrancar (pantalla azul `INACCESSIBLE_BOOT_DEVICE`): ver *Problemas frecuentes*.
- **Internet sin Wi-Fi:** un adaptador USB → Ethernet (los de chip Realtek RTL8153 o ASIX AX88179 funcionan sin instalar nada) o el móvil compartiendo Internet por USB (*Módem USB*). En algunos Samsung con One UI 8 el Módem USB se apaga solo: en el móvil marca `*#0808#`, elige **RNDIS + DM + MODEM**, reinicia y vuelve a conectarlo (después déjalo otra vez en MTP + ADB).
- Si los drivers del paso 9 no se instalaron, ejecuta `C:\T500\primer-inicio.cmd` como administrador.
- **Bluetooth y ranura microSD.** Se instalan aparte porque el Bluetooth necesita el firmware de tu propia tablet, que no se puede publicar:
  1. Descomprime en el PC `binarios\SM-T500-bluetooth-microsd-2026-12-22.zip`.
  2. Con la tablet en TWRP, ejecuta su `6-bluetooth.cmd`. En la tablet solo lee; deja `apbtfw11.tlv` y `apnv11.bin` en `bluetooth-microsd\firmware`.
  3. Flashea la UEFI del paquete (carpeta `uefi`), como en el paso de la UEFI.
  4. Pasa la carpeta `bluetooth-microsd` a la tablet y, en Windows, ejecuta `instalar-bt-sd.cmd` como administrador. Reinicia.

  Cada tablet se crea su propia dirección Bluetooth la primera vez; al reinstalar Windows cambia y hay que volver a emparejar. La tarjeta aparece sola al meter la bandeja y desaparece al sacarla: expúlsala antes desde el icono de junto al reloj.
- **Los primeros minutos (hasta una hora) tras instalar Windows va lento**: está terminando tareas en segundo plano (aplicaciones de la Store, indexado, primer análisis de Defender). Es normal; después va fluido.
- **Brillo:** icono del sol junto al reloj (puede estar en la flecha de iconos ocultos): clic = barra de brillo, clic derecho = niveles; también Ctrl+Alt+Flecha arriba/abajo. El brillo cambia con el modo de la CPU (30 % en ahorro, 50 % normal, 70 % rendimiento, 80 % máximo); si lo cambias tú, se recuerda para ese modo. (`BrilloPorModo` = 0 en `T500Plataforma\Parameters` lo desactiva.)
- **Velocidad del procesador (modos).** El driver `T500Plataforma` decide a qué velocidad van los núcleos. Hay 5 modos:

  | Modo | Qué hace | Para qué |
  |---|---|---|
  | 5 · Automático (por defecto) | Con el cargador puesto, el 3 (máximo); con batería, el 1 (normal). Cambia solo al enchufar o desenchufar | Uso diario sin pensar en ello |
  | 0 · Ahorro | Sube poco y con techo (núcleos pequeños hasta ~1,3 GHz, grandes hasta la mitad); baja enseguida; límite 75 °C | Más batería, leer, vídeo ligero |
  | 1 · Normal | Sube y baja según la carga | Equilibrio entre batería y fluidez |
  | 2 · Rendimiento | Sube antes y tarda más en bajar; nunca baja del todo | Más fluido, algo más de consumo |
  | 3 · Máximo | Todos los núcleos siempre a la máxima velocidad | Lo más fluido; gasta más batería y calienta más (en las pruebas no pasó de 62 °C) |
  | 4 · Personalizado | Cada ajuste por separado (`CpuMargen`, `CpuSatur`, `CpuBajada`, `CpuMin0/1`, `CpuMax0/1`, `CpuSalto`, `CpuArrastre`, `CpuHotC`; detalles en `drivers\T500Plataforma\src\cpugov.c`) | Para experimentar |

  Si activas el **Ahorro de batería de Windows** (en el centro de actividades o en *Configuración → Sistema → Energía y batería*), la CPU pasa al modo 0 mientras esté activo, sea cual sea el modo elegido (salvo el 4).
  En el automático se puede cambiar qué modo usa en cada caso con los valores `CpuAutoAC` (con cargador, 3), `CpuAutoBat` (con batería, 1) y `CpuAutoAhorro` (con ahorro de batería, 0).
  En todos los modos, si la CPU pasa de su temperatura límite (85 °C, 75 °C en ahorro), baja la velocidad hasta que se enfría.
  Con batería y el modo 3 fijo, la tablet dura bastante poco (unas 2-3 horas): el automático es la mejor opción para el día a día.
  **Cómo cambiarlo:** en CMD de administrador en la tablet, `C:\T500\cpu-modo 3` (o el número que quieras; `cpu-modo 5` vuelve al automático). Se aplica en 2 segundos, sin reiniciar. `C:\T500\cpu-modo` sin número muestra el modo actual. También se puede con `regedit`: `HKLM\SYSTEM\CurrentControlSet\Services\T500Plataforma\Parameters`, valor `CpuModo` (DWORD).
- Otros ajustes (`regedit`, en `HKLM\SYSTEM\CurrentControlSet\Services\...\Parameters`):
  - `Log` = 1 en cualquiera de los drivers activa su registro en `C:\Windows\<driver>.log`.
- Windows sale en **horizontal** desde el asistente (`windows\pantalla-horizontal.reg`, que pone `preparar-imagen`). La rueda del arranque sale en vertical: la dibuja la UEFI. Se puede cambiar en *Configuración → Pantalla → Orientación*.
- Para entrar en el entorno de recuperación: `shutdown /r /o /t 0` (o *Configuración → Sistema → Recuperación → Inicio avanzado*). Si cambias la orientación de la pantalla y quieres la misma en WinRE: `windows\preparar-winre.cmd <letra>` desde el PC.

## Problemas frecuentes

| Síntoma | Qué hacer |
|---|---|
| Pantalla negra tras flashear la UEFI | Entra en TWRP y vuelve a flashear `backup\boot.img`. Prueba otra imagen de `binarios\`. |
| Pantalla azul `INACCESSIBLE_BOOT_DEVICE` (0x7B) o rueda que no termina | `partmgr.sys`/`volmgr.sys` sin parchear. En modo disco: `powershell -ExecutionPolicy Bypass -File windows\parchear-sistema.ps1 -Windows K:\Windows` |
| Se queda en la rueda tras instalar drivers | En modo disco desactiva el último driver: `reg load HKLM\T K:\Windows\System32\config\SYSTEM`, `reg add HKLM\T\ControlSet001\Services\T500Pep /v Start /t REG_DWORD /d 4 /f` (o `T500UsbC`), `reg unload HKLM\T` |
| El táctil no responde | Falta `C:\Windows\System32\drivers\Himax_firmware_lide_hsd.bin` (paso 4). |
| Menú Inicio o Configuración no abren | La fase *specialize* no terminó: la imagen no se preparó con `preparar-imagen.cmd`. Vuelve a instalar. |
| El PC no ve el disco en modo disco | En el Administrador de dispositivos desinstala "Android ADB Interface", desconecta y conecta el cable. Si sigue sin verse: reinicia a TWRP y `adb shell cat /cache/ms.log`. |
| Volver a Android | Odin con el firmware oficial del SM-T500 (BL, AP, CP, CSC). |

## Cómo funciona (resumen técnico)

- **UEFI:** Mu-Silicium (port gta4lwifi) compilada desde este repositorio (`.github/workflows/build-uefi.yml` + `uefi/`), con el mapa de memoria corregido según el DTB de Samsung, ACPI del táctil y la pantalla de carga con la tablet apagada.
- **Disco:** no se puede cambiar la tabla de particiones del eMMC, así que Windows usa `userdata` (80) y la ESP usa `cache` (76). Windows necesita dos parches: `partmgr.sys` (la GPT tiene GUID repetidos y el disco quedaría offline) y `volmgr.sys` (reconocer el tipo de partición de Samsung). `windows\parchear-sistema.ps1` los aplica sobre los ficheros de tu propia imagen y los firma con un certificado de prueba generado en tu PC.
- **Drivers propios** (código en `drivers\`): HimaxSpiTouch (táctil SPI), T500Pmic (batería, carga, Type-C, botones, RTC), T500Plataforma (frecuencia de CPU y brillo), T500UsbC (conector USB-C para Windows), T500Pep (PEP), T500Rpm (alimentación), T500Bt (Bluetooth) y T500Sd (ranura microSD).
- Estado detallado: `estado-sm-t500.txt`.

---

## English quick start

Windows 11 22631.7714 ARM64 on the Galaxy Tab A7 Wi-Fi (SM-T500). Erases Android. Run everything from an **elevated** prompt in the kit folder.

1. Unlock the bootloader, flash TWRP with Odin (AP), boot into TWRP (Vol+ & Power).
2. `1-info.cmd`, `2-backup.cmd` — keep `backup\` safe and private (efs/persist are unique).
3. Get the **22631.7714 arm64 Pro** ISO from uupdump.net (the patcher only knows this build and 22621.1).
4. Touch firmware depends on the panel: `adb shell grep -o mdss_dsi_[a-z0-9_]* /proc/cmdline` gives e.g. `mdss_dsi_hx83102e_hlt_auo_video`; then `adb shell mount /vendor` (an error is fine) and `adb pull /vendor/firmware/Himax_firmware_hlt_auo.bin Himax_firmware_lide_hsd.bin` (always save it with the `lide_hsd` name). Panels `nt36523_*`/`ft8201ab_*` have a different touch chip and are not supported.
5. `windows\preparar-imagen.cmd <ISO> Himax_firmware_lide_hsd.bin` → `imagen\install.wim` (patched partmgr/volmgr, Syspart fix, drivers, WinRE, normal OOBE with "I don't have Internet"; `-Automatica` skips OOBE using the answers in `windows\automatica.ini`; default user `tablet` / `Cambiar123`).
6. Flash the UEFI from `binarios\` to the `boot` partition with `adb push` + `dd`.
7. TWRP → Mount → untick everything; `3-massstorage.cmd`; `5-montar.cmd -Formatear` (formats partitions 76 = ESP and 80 = Windows, prints the drive letters).
8. `windows\apply-windows.cmd imagen\install.wim <win> <esp>`; reboot.
9. First boot takes ~10 min. If "Windows could not update the boot configuration" appears (it should not), rebuild the image with `-QuitarSpecializeBcd`, or: TWRP, disk mode, `5-montar.cmd`, `windows\arreglar-setup.cmd <win>`, reboot. Drivers are installed during setup (`SetupComplete.cmd` → `C:\T500\primer-inicio.cmd`). Do not install Windows updates.
10. Bluetooth and microSD slot (optional): unzip `binarios\SM-T500-bluetooth-microsd-2026-12-22.zip` and follow its `README.txt` (extract the Bluetooth firmware from your own tablet, flash the included UEFI, run `instalar-bt-sd.cmd` as administrator, reboot).
