// T-1231-09 合盖→开盖无画面 修复：_LID 的 Darwin 分支恒返回 1（开盖）
// 依据：ACPI 规范 PNP0C0D _LID（0=合盖/1=开盖）+ 2026-12-31 09:33:51–09:36:06 PST 本机日志
// 改动范围：仅本 AML，config.plist 0 行改动（现役 config 已有 Rename _LID to XLID 的 Patch）
DefinitionBlock ("", "SSDT", 2, "H10M", "LID", 0x00000000)
{
    External (\_SB_.PC00.LPCB.H_EC.LID0, DeviceObj)
    External (\_SB_.PC00.LPCB.H_EC.LID0.XLID, MethodObj)

    Scope (\_SB_.PC00.LPCB.H_EC.LID0)
    {
        Method (_LID, 0, NotSerialized)
        {
            If (_OSI ("Darwin"))
            {
                Return (One)
            }
            Return (XLID)
        }
    }
}
