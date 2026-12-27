/* This is the PMIC arbiter's existing shared parent IRQ, not a power-key-only IRQ.
 * The ACPI PM01 device must stay unbound. PON status is checked in the ISR. */
DefinitionBlock ("", "SSDT", 2, "Y7LAB", "PONIRQ", 1)
{
    External (\_SB.SPMI, DeviceObj)
    External (\_SB.PMIC, DeviceObj)
    Scope (\_SB)
    {
        Device (YPON)
        {
            Name (_HID, "Y7WK0002")
            Name (_UID, Zero)
            Name (_CCA, Zero)
            Name (_S0W, 3)
            Name (_DEP, Package () { \_SB.SPMI, \_SB.PMIC })
            Name (_CRS, ResourceTemplate ()
            {
                Interrupt (ResourceConsumer, Level, ActiveHigh, SharedAndWake) {0x030A}
            })
        }
    }
}
