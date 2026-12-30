/*
 * SSDT-ALS-CPLM.dsl
 *
 * Hi10 Max real ambient light sensor (primary candidate): Capella CPLM3218
 * at ACPI I2C3 (\_SB.PC00.I2C3), 7-bit address 0x10.
 *
 * For a TEST EFI USB only. Does not modify the internal EFI, DSDT or NVRAM.
 *
 * Notes:
 * - The DSDT's original \_SB.PC00.I2C3.ALS0 is hard-disabled (_STA returns 0),
 *   so it never gets an IORegistry/I2C nub. This SSDT adds a new, separate
 *   child device ALSC with _STA returning 0x0F under Darwin.
 * - No _CID ("PNP0C50" is intentionally omitted) so VoodooI2CHID does not
 *   claim the device; VoodooI2C creates a VoodooI2CDeviceNub.
 * - No GpioInt/GpioIo and no _INI SHPO() call: the driver polls at 1 Hz, so
 *   the interrupt pin (GNUM(0x0908000E)) is not needed and is left alone.
 *   See the report for the residual question of whether SHPO() also gates
 *   power on this pin.
 * - CPM0/CPM1 forward the calibration packages that already exist on the
 *   disabled original ALS0 device, so the driver can evaluate them on ALSC.
 *   If the forward fails, the driver falls back to Linux cm32181 defaults.
 */
DefinitionBlock ("", "SSDT", 2, "ZPSS", "ALSC", 0x00000000)
{
    External (_SB_.PC00.I2C3, DeviceObj)
    External (_SB_.PC00.I2C3.ALS0.CPM0, UnknownObj)
    External (_SB_.PC00.I2C3.ALS0.CPM1, UnknownObj)

    Scope (\_SB.PC00.I2C3)
    {
        Device (ALSC)
        {
            Name (_HID, "CPLM3218")
            Name (_UID, One)
            Name (_DDN, "CPLM3218 Ambient Light Sensor")

            Method (_STA, 0, NotSerialized)
            {
                If (_OSI ("Darwin"))
                {
                    Return (0x0F)
                }
                Else
                {
                    Return (Zero)
                }
            }

            Name (_CRS, ResourceTemplate ()
            {
                I2cSerialBusV2 (0x0010, ControllerInitiated, 0x00061A80,
                    AddressingMode7Bit, "\\_SB.PC00.I2C3",
                    0x00, ResourceConsumer, , Exclusive,
                    )
            })

            Method (CPM0, 0, NotSerialized)
            {
                Return (\_SB.PC00.I2C3.ALS0.CPM0)
            }

            Method (CPM1, 0, NotSerialized)
            {
                Return (\_SB.PC00.I2C3.ALS0.CPM1)
            }
        }
    }
}
