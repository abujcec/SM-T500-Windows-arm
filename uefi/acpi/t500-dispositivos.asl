/*
 * t500-dispositivos.asl - tabla SSDT "T500DEV" (20-dic): los dispositivos de los drivers propios del SM-T500,
 * para que Windows los encuentre y les instale el driver solo (antes eran dispositivos raiz ROOT\... creados
 * con T500Instalar).  No llevan recursos: cada driver mapea el hardware que usa (SPMI, GCC, TLMM...).
 *   SMTA0001  T500Pmic        bateria, carga, USB-C, botones, hora
 *   SMTA0002  T500Plataforma  gobernador de la CPU y brillo
 *   SMTA0003  T500UsbC        conector USB-C (UcmCx)
 *   SMTA0004  T500Rpm         alimentaciones por el RPM (para T500Bt y T500Sd)
 *   SMTA0005  T500Bt          Bluetooth
 *   (SMTA0006, T500Sd, la ranura microSD, va en t500-microsd.asl)
 * Compilar:  iasl -p T500Dev uefi/acpi/t500-dispositivos.asl  (el .aml va en uefi/overlay/.../gta4lwifi/T500Dev.aml)
 */
DefinitionBlock ("T500Dev.aml", "SSDT", 2, "SAMSNG", "T500DEV", 1)
{
    Scope (\_SB)
    {
        Device (TPMI)
        {
            Name (_HID, "SMTA0001")
            Name (_UID, 0)
            Name (_DDN, "PMIC del SM-T500")
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (TPLA)
        {
            Name (_HID, "SMTA0002")
            Name (_UID, 0)
            Name (_DDN, "Plataforma del SM-T500")
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (TUSC)
        {
            Name (_HID, "SMTA0003")
            Name (_UID, 0)
            Name (_DDN, "Conector USB-C del SM-T500")
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (TRPM)
        {
            Name (_HID, "SMTA0004")
            Name (_UID, 0)
            Name (_DDN, "Alimentaciones (RPM) del SM-T500")
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }

        Device (TBLU)
        {
            Name (_HID, "SMTA0005")
            Name (_UID, 0)
            Name (_DDN, "Bluetooth del SM-T500")
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }
    }
}
