/*
 * SSDT-HP14S-THRM.dsl — Optional HP 14s-dq5xxx (8A1F, BIOS F.22) Thermal Profile Setter
 *
 * Exposes \_SB.WMID.STPM(Arg0) for HP14SSMC.kext opt-in thermal profile control:
 *   0 = Performance (EC0.HPCM = 0x04, ODV0 = 1)
 *   1 = Balanced    (EC0.HPCM = 0x01, ODV0 = 2)  [BIOS default]
 *   2 = Cool        (EC0.HPCM = 0x02, ODV0 = 3)
 *   3 = Quiet       (EC0.HPCM = 0x08, ODV0 = 4)
 *
 * Values match stock \_SB.WMID.STPS (dsdt.dsl:89204-89247).
 * Optional: HP14SSMC.kext provides FNum/F0Ac/F0Mn/F0Mx/F0ID/TA0P and read-only
 * GTPS profile telemetry even without installing this SSDT.
 */
DefinitionBlock ("", "SSDT", 2, "HP14S", "THRM", 0x00001000)
{
    External (\ODV0, IntObj)
    External (\_SB_.IETM, DeviceObj)
    External (\_SB_.PC00.LPCB.EC0_.ECOK, IntObj)
    External (\_SB_.PC00.LPCB.EC0_.HPCM, FieldUnitObj)
    External (\_SB_.WMID, DeviceObj)
    External (\_SB_.WMID.WTPS, IntObj)

    Scope (\_SB.WMID)
    {
        Method (STPM, 1, Serialized)
        {
            If ((Arg0 > 0x03))
            {
                Return (One)
            }

            If ((\_SB.PC00.LPCB.EC0.ECOK != One))
            {
                Return (0x02)
            }

            \_SB.WMID.WTPS = Arg0
            Switch (ToInteger (Arg0))
            {
                Case (Zero)
                {
                    \_SB.PC00.LPCB.EC0.HPCM = 0x04
                }
                Case (One)
                {
                    \_SB.PC00.LPCB.EC0.HPCM = One
                }
                Case (0x02)
                {
                    \_SB.PC00.LPCB.EC0.HPCM = 0x02
                }
                Case (0x03)
                {
                    \_SB.PC00.LPCB.EC0.HPCM = 0x08
                }
            }

            \ODV0 = (Arg0 + One)
            Notify (\_SB.IETM, 0x88) // Device-Specific
            Return (Zero)
        }
    }
}
