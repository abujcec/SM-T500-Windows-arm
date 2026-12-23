DefinitionBlock ("SSDT.aml", "SSDT", 2, "SAMSNG", "GTA4LWIF", 4)
{
    External (\_SB.UFS0, DeviceObj)
    External (\_SB.SDC1, DeviceObj)
    External (\_SB.URS0, DeviceObj)
    External (\_SB.CPU0, DeviceObj)
    External (\_SB.CPU1, DeviceObj)
    External (\_SB.CPU2, DeviceObj)
    External (\_SB.CPU3, DeviceObj)
    External (\_SB.CPU4, DeviceObj)
    External (\_SB.CPU5, DeviceObj)
    External (\_SB.CPU6, DeviceObj)
    External (\_SB.CPU7, DeviceObj)

    Scope (\_SB)
    {
        Name (PSUB, "IDP06115")
    }

    Scope (\_SB.URS0)
    {
        Method (_STA, 0, NotSerialized) { Return (0x0F) }
    }

    // El SM-T500 usa eMMC (SDC1), no UFS
    Scope (\_SB.UFS0)
    {
        Method (_STA, 0, NotSerialized) { Return (0x00) }
    }

    Scope (\_SB.SDC1)
    {
        Method (_STA, 0, NotSerialized) { Return (0x0F) }
    }

    // Estados de reposo de los núcleos (_LPI, entrada FFH = PSCI CPU_SUSPEND), sacados de
    // qcom,lpm-levels del DTB de Android (bengal):
    //   cpu "wfi" : psci-cpu-mode 1 -> se usa WFI directo (FFH 0xFFFFFFFF)
    //   cpu "pc"  : psci-cpu-mode 3, is-reset -> power_state 0x40000003
    //               (bit 30 = power-down, nivel de afinidad 0), entrada 290 us, salida 376 us,
    //               residencia mínima 1182 us; se pierde el contexto del núcleo.
    Scope (\_SB)
    {
        Name (LPIC, Package () {
            0,                                  // Revision
            0,                                  // LevelID (núcleo)
            2,                                  // Count
            Package () {                        // 0: WFI
                1, 1, 1, 0, 0, 0,
                ResourceTemplate () { Register (FFixedHW, 0x20, 0, 0xFFFFFFFF, 3) },
                ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) },
                ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) },
                "WFI"
            },
            Package () {                        // 1: apagado del núcleo
                1182, 666, 1, 1, 0, 0,
                ResourceTemplate () { Register (FFixedHW, 0x20, 0, 0x40000003, 3) },
                ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) },
                ResourceTemplate () { Register (SystemMemory, 0, 0, 0, 0) },
                "CorePC"
            }
        })
    }
    Scope (\_SB.CPU0) { Method (_LPI, 0, NotSerialized) { Return (\_SB.LPIC) } }
    Scope (\_SB.CPU1) { Method (_LPI, 0, NotSerialized) { Return (\_SB.LPIC) } }
    Scope (\_SB.CPU2) { Method (_LPI, 0, NotSerialized) { Return (\_SB.LPIC) } }
    Scope (\_SB.CPU3) { Method (_LPI, 0, NotSerialized) { Return (\_SB.LPIC) } }
    Scope (\_SB.CPU4) { Method (_LPI, 0, NotSerialized) { Return (\_SB.LPIC) } }
    Scope (\_SB.CPU5) { Method (_LPI, 0, NotSerialized) { Return (\_SB.LPIC) } }
    Scope (\_SB.CPU6) { Method (_LPI, 0, NotSerialized) { Return (\_SB.LPIC) } }
    Scope (\_SB.CPU7) { Method (_LPI, 0, NotSerialized) { Return (\_SB.LPIC) } }
}
