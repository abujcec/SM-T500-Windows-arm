/*
 * t500-microsd.asl - tabla SSDT "T500SD": la ranura microSD.
 *   SDC2  la controladora, igual que la del eMMC (QCOM24BF, como SDC1), para el driver SD de Windows.  Datos del DTB
 *         de Android (bengal): SDHC2 en 0x04784000, interrupcion hc 382 (GSIV).  Solo existe cuando lo dice T500Sd.
 *   TSDC  dispositivo de nuestro driver T500Sd (SMTA0006), con la interrupcion pwr 385.  Al meter o sacar la bandeja
 *         llama a AVIS (1 / 0), que cambia el _STA de SDC2 y avisa a Windows para que lo anada o lo quite.
 * Va en la UEFI compilada con microsd = si (por defecto).
 */
DefinitionBlock ("T500Sd.aml", "SSDT", 2, "SAMSNG", "T500SD", 1)
{
    External (\_SB.PSUB, StrObj)

    Scope (\_SB)
    {
        Name (SDON, 0)

        Device (SDC2)
        {
            Name (_HID, "QCOM24BF")
            Name (_CID, "ACPIQCOM24BF")
            Name (_UID, 1)
            Name (_CCA, 0)

            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x04784000, 0x00002000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 382 }
            })

            Method (_STA, 0, NotSerialized)
            {
                If (SDON) { Return (0x0F) }
                Return (0x00)
            }

            Method (_DIS, 0, NotSerialized) {}
            Method (_SUB, 0, NotSerialized) { Return (\_SB.PSUB) }

            Device (SDCD)
            {
                Name (_ADR, 8)
                /* 22-dic: fijo.  PRESENT_STATE nunca dice "tarjeta dentro" (el aviso va por el GPIO 88, que aqui no
                 * se usa), asi que Windows no la veria como extraible. */
                Name (_RMV, 0)
            }
        }

        Device (TSDC)
        {
            Name (_HID, "SMTA0006")
            Name (_UID, 0)
            Name (_DDN, "Ranura microSD del SM-T500")
            Name (_CRS, ResourceTemplate ()
            {
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, ) { 385 }
            })
            Method (_STA, 0, NotSerialized) { Return (0x0F) }

            Method (AVIS, 1, Serialized)
            {
                Store (Arg0, SDON)
                Notify (\_SB.SDC2, 1)       // Device Check: Windows vuelve a mirar el _STA
            }
        }
    }
}
