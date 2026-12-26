// SPDX-License-Identifier: BSD-2-Clause-Patent
DefinitionBlock ("", "SSDT", 2, "Y7TEST", "TB322TPB", 1)
{
    Scope (\_SB) {
        Device (TP00) {
            Name (_HID, "YLEN7001")
            Name (_UID, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x0F130000, 0x1000)
                Memory32Fixed (ReadWrite, 0x0F131000, 0x1000)
                Memory32Fixed (ReadWrite, 0x0F132000, 0x1000)
                Memory32Fixed (ReadWrite, 0x0F133000, 0x1000)
                Memory32Fixed (ReadWrite, 0x0F1A2000, 0x1000)
            })
        }
        Device (BL00) {
            Name (_HID, "YLEN7002")
            Name (_UID, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x0F108000, 0x1000)
                Memory32Fixed (ReadWrite, 0x0F109000, 0x1000)
            })
        }
        Device (WF00) {
            Name (_HID, "YLEN7003")
            Name (_UID, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x00100000, 0x00080000)
                Memory32Fixed (ReadWrite, 0x01C00000, 0x00003000)
                Memory32Fixed (ReadWrite, 0x01C06000, 0x00002000)
                Memory32Fixed (ReadWrite, 0x0C400000, 0x00050000)
                Memory32Fixed (ReadWrite, 0x0F110000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x0F112000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x0F166000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x0F167000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x0F168000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x0F204000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x15000000, 0x00100000)
                Memory32Fixed (ReadWrite, 0x16520000, 0x00010000)
                Memory32Fixed (ReadWrite, 0x40000000, 0x00002000)
                Memory32Fixed (ReadWrite, 0x40100000, 0x00100000)
                Memory32Fixed (ReadWrite, 0x40300000, 0x00200000)
            })
        }
    }
}
