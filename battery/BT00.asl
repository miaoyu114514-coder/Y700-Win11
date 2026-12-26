Device (BT00) {
            Name (_HID, "YLEN7004")
            Name (_UID, One)
            Name (_STA, 0x0F)
            Name (_CRS, ResourceTemplate () {
                Memory32Fixed (ReadWrite, 0x81D00000, 0x00200000)
                Memory32Fixed (ReadWrite, 0x00406000, 0x00001000)
                Memory32Fixed (ReadWrite, 0x01F43000, 0x00001000)
            })
        }
