# Hi10 Max real ALS: ACPI test SSDTs

These SSDTs are **test-EFI-USB-only** artifacts for the Hi10 Max real ambient
light sensor work. They are not meant to be placed in the internal EFI without
the explicit approval and verification steps in the report.

- `SSDT-ALS-CPLM.dsl`: adds `\_SB.PC00.I2C3.ALSC` (`_HID="CPLM3218"`,
  I2C address 0x10, `_STA=0x0F` under Darwin). Primary candidate; CPM0/CPM1
  forward the DSDT ALS0 calibration packages.
- `SSDT-ALS-STK.dsl`: adds `\_SB.PC00.I2C2.ALSS` (`_HID="STK3311"`,
  I2C address 0x48, `_STA=0x0F` under Darwin). Fallback candidate only;
  I2C2 is shared with the touchscreen at 0x41.

Compile with Intel ACPICA `iasl`:

```sh
iasl -p SSDT-ALS-CPLM acpi/SSDT-ALS-CPLM.dsl
iasl -p SSDT-ALS-STK acpi/SSDT-ALS-STK.dsl
```

Load **only one** of the two SSDTs in a test `config.plist` (CPLM first). The
modified `SMCLightSensor.kext` from this branch supports both backends and
will pick the nub whose ACPI device name is `ALSC` (0x10) first, then `ALSS`
(0x48); if neither responds it falls back to the existing ACPI0008 `_ALI`
value so the machine keeps its previous 300 lux behavior.
