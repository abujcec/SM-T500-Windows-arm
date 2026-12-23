# Drivers del SM-T500 (Windows 11 ARM64)

Cada carpeta es un driver completo: su `.sln`, su `.inf` y su código en `src/`. Lo único compartido está en `common/`.

| Driver | Qué hace | Dispositivo de la UEFI |
|---|---|---|
| [HimaxSpiTouch](HimaxSpiTouch) | Pantalla táctil (Himax HX83102E por SPI) | `ACPI\HMXT8310` |
| [T500Pmic](T500Pmic) | Batería, carga, detección USB-C, botones y hora | `ACPI\SMTA0001` |
| [T500Plataforma](T500Plataforma) | Velocidad de la CPU (modos) y brillo | `ACPI\SMTA0002` |
| [T500UsbC](T500UsbC) | Conector USB-C para Windows | `ACPI\SMTA0003` |
| [T500Rpm](T500Rpm) | Alimentación: el único que habla con el RPM | `ACPI\SMTA0004` |
| [T500Bt](T500Bt) | Bluetooth (WCN3988) | `ACPI\SMTA0005` |
| [T500Sd](T500Sd) | Ranura microSD | `ACPI\SMTA0006` |
| [T500Pep](T500Pep) | PEP: energía y reposo de la CPU (servicio de arranque) | — |

## Quién depende de quién

- **T500Bt** y **T500Sd** piden la corriente a **T500Rpm** (`common/t500rpm.h`). Sin él no funcionan.
- **T500UsbC** recibe el estado del conector de **T500Pmic** (`common/t500typec.h`).
- Los demás son independientes.

## Instalar o actualizar

*Actions → Compilar drivers (ARM64)* genera el paquete `SM-T500-drivers` con todos y `instalar.cmd`. En la tablet, como administrador:

```
instalar.cmd                 todos
instalar.cmd T500Bt T500Sd   solo esos
```

En una instalación nueva, `windows\preparar-imagen` ya mete los básicos.

## Registros

Con `Log` = 1 en `HKLM\SYSTEM\CurrentControlSet\Services\<driver>\Parameters`, cada uno escribe `C:\Windows\<driver>.log`.
