DefinitionBlock ("", "SSDT", 2, "T500", "TZ", 1)
{
    Scope (\_SB)
    {
        Device (CPU0) { Name (_HID, "ACPI0007") Name (_UID, 0) }
        Device (CPU1) { Name (_HID, "ACPI0007") Name (_UID, 1) }
        Device (CPU2) { Name (_HID, "ACPI0007") Name (_UID, 2) }
        Device (CPU3) { Name (_HID, "ACPI0007") Name (_UID, 3) }
        Device (CPU4) { Name (_HID, "ACPI0007") Name (_UID, 4) }
        Device (CPU5) { Name (_HID, "ACPI0007") Name (_UID, 5) }
        Device (CPU6) { Name (_HID, "ACPI0007") Name (_UID, 6) }
        Device (CPU7) { Name (_HID, "ACPI0007") Name (_UID, 7) }
        ThermalZone (TZ0)
        {
            OperationRegion (TSR, SystemMemory, 0x044110B8, 0x14)
            Field (TSR, DWordAcc, NoLock, Preserve) { T6, 12, Offset (0x10), TA, 12 }
            // TSENS 0x04411000: sensor n en +0xA0+4n, bits 11:0 = décimas de °C.  6 = Gold, 10 = Silver.
            Method (_TMP)
            {
                Local0 = T6
                If (TA > Local0) { Local0 = TA }
                Return (Local0 + 2732)
            }

        }
    }
}
