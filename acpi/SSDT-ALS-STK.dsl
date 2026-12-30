/*
 * SSDT-ALS-STK.dsl
 *
 * Hi10 Max real ambient light sensor (fallback candidate): Sensortek STK3311
 * at ACPI I2C2 (\_SB.PC00.I2C2), 7-bit address 0x48.
 *
 * For a TEST EFI USB only, and only after the CPLM3218 path has failed.
 * WARNING: I2C2 is shared with the touchscreen TPL5 (0x41). Use this fallback
 * only if the owner accepts the shared-bus risk; the driver only talks to
 * 0x48 and never to 0x41.
 *
 * Notes:
 * - Adds a new device ALSS because the DSDT's original SPBC is hard-disabled
 *   (_STA returns 0).
 * - No _CID ("PNP0C50" omitted) and no GpioInt/GpioIo: polling driver.
 * - No calibration packages exist in the DSDT for SPBC; Linux stk3310 scale
 *   and integration-time tables are used.
 */
DefinitionBlock ("", "SSDT", 2, "ZPSS", "ALSS", 0x00000000)
{
    External (_SB_.PC00.I2C2, DeviceObj)

    Scope (\_SB.PC00.I2C2)
    {
        Device (ALSS)
        {
            Name (_HID, "STK3311")
            Name (_UID, One)
            Name (_DDN, "STK3311 Ambient Light Sensor")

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
                I2cSerialBusV2 (0x0048, ControllerInitiated, 0x00061A80,
                    AddressingMode7Bit, "\\_SB.PC00.I2C2",
                    0x00, ResourceConsumer, , Exclusive,
                    )
            })
        }
    }
}
