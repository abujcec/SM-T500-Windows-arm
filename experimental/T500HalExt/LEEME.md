# T500HalExt — extensión del HAL (prueba)

Objetivo: un reloj "siempre encendido" (QTimer) para que Windows pueda apagar los núcleos (`_LPI` con
power collapse).  Fase 1: comprobar que Windows carga una extensión del HAL nuestra.

- `halextt500.c` — la extensión.  `PRUEBA_CARGA=1`: pantalla azul `KMODE_EXCEPTION_NOT_HANDLED`
  (0x1E, `80000003`) en `halextt500.dll` al cargarla = funciona.
- `build.sh` — compila en Linux (clang + lld-link) y firma con un certificado de prueba con el EKU de
  extensión del HAL (`1.3.6.1.4.1.311.61.5.1`), válido desde 2020.  Hace falta `testsigning`.
- La UEFI con `halext = si` (build-uefi.yml) añade la tabla CSRT (`uefi/tools/csrt-t500.py`): grupo
  VendorId `SMTA`, DeviceId `0x0001`.

Instalación (modo disco, `K` = Windows):
```
copy halextt500.dll K:\Windows\System32\
reg load HKLM\T500W K:\Windows\System32\config\SYSTEM
reg add "HKLM\T500W\ControlSet001\Control\OSExtensionDatabase\VEN_SMTA&DEV_0001" /v HALExtension /t REG_SZ /d halextt500.dll /f
reg unload HKLM\T500W
```
Para quitarla: la UEFI normal (sin CSRT) no la carga nunca.
