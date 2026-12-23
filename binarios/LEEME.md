# UEFI y drivers para la Galaxy Tab A7 Wi-Fi (SM-T500, gta4lwifi)

Guía de instalación completa: [../docs/TUTORIAL.md](../docs/TUTORIAL.md) (English quick start at the end).
También están en la página de **Releases** del repositorio.

| Fichero | Qué es |
|---|---|
| `Mu-gta4lwifi-SM-T500-2026-12-20.img` | **UEFI actual** (se flashea en la partición `boot`). Mapa de memoria del SM-T500, táctil por SPI con su interrupción, zona térmica de la CPU, dispositivos ACPI `SMTA0001-3` para que Windows instale solo los drivers de batería, CPU y USB-C, y pantalla de carga con la tablet apagada (carga rápida USB-C 3 A). |
| `Mu-gta4lwifi-SM-T500-2026-12-20-microsd-experimental.img` | Igual, más la ranura **microSD** (SDC2) en ACPI. **Experimental:** Windows ve la controladora, pero la tarjeta aún no está alimentada. |
| `SM-T500-drivers-2026-12-20.zip` | Drivers de Windows (ARM64, firma de prueba): HimaxSpiTouch (táctil), T500Pmic (batería, carga, Type-C, botones, reloj), T500Plataforma (gobernador de CPU con modos, brillo), T500UsbC (conector USB-C) y T500Pep. `preparar-imagen` los usa solo. |

SHA256:
- `Mu-gta4lwifi-SM-T500-2026-12-20.img` `d6a600221c3cfac8101f35bc32a320cdd00799d3cb5c6bae3e3be605e50d8f6a`
- `Mu-gta4lwifi-SM-T500-2026-12-20-microsd-experimental.img` `b8e2ae499e8ef94fe9440dd6fd4bae4cbb434c916948b6f783a78834fce0968f`
- `SM-T500-drivers-2026-12-20.zip` `cdc5f64de0fb0b5d24f3cac6e65f80125bdc28c7f9823a3d3bb01f954909a7ca`
- `SM-T500-bluetooth-2026-12-22.zip` `6aff139f0051554e88264b0aeebf6c533eabff8d7360ed60de1c30d52d6139b3` (driver del Bluetooth e instalador; sin el firmware, que se saca de cada tablet) **Sustituido por el siguiente.**
- `SM-T500-bluetooth-microsd-2026-12-22.zip` `6e6b6c3b119fd548c20b4e9537472f348252b8650354ed1f09927768cad06396` (UEFI con la ranura microSD y drivers T500Rpm, T500Bt y T500Sd con su instalador; sin el firmware del Bluetooth, que se saca de cada tablet)

Flashear desde TWRP (haz antes la copia de seguridad del paso 2 de la guía):

```
adb push Mu-gta4lwifi-SM-T500-2026-12-20.img /tmp/uefi.img
adb shell "dd if=/tmp/uefi.img of=/dev/block/by-name/boot bs=1048576 && sync"
```

Para volver a Android: lo mismo con tu `backup\boot.img`.

Compilarla tú: `.github/workflows/build-uefi.yml` (`lpi=none`). Las imágenes compiladas desde Mu-Silicium sin el
`uefi/overlay/` de este repositorio se cuelgan nada más arrancar bootmgfw: en el `AcpiTables.inf` original de gta4lwifi
el FILE_GUID no es `gEfiAcpiTableStorageGuid` y Windows arranca sin ACPI.
