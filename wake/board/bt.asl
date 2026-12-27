/* Y700 Gen 4 AuxiliaryOS, passive wake on the GENI RX FIFO IRQ.
 * No claim to TLMM, PDC, RPMh or any PMIC GPIO. Not for a board running qcuart. */
DefinitionBlock ("", "SSDT", 2, "Y7LAB", "UART14", 1)
{
    Scope (\_SB)
    {
        Device (YB14)
        {
            Name (_HID, "Y7WK0001")
            Name (_UID, Zero)
            Name (_CCA, Zero)
            Name (_S0W, 3)
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x00898000, 0x00004000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, ExclusiveAndWake) {0x01ED}
            })
        }
    }
}
