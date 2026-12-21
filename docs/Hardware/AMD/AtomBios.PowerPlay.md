# AMD ATOM BIOS: PowerPlay table structures (ATOM_PPLIB)

Generated from `drivers/gpu/drm/amd/include/pptable.h` (Linux 7.4-rc7). All structures are byte-packed (no padding) and little-endian.
Offsets are in bytes from the start of the structure; a bit-field row gives the byte offset of the storage unit it lives in and its bit
range within that unit (counting from bit 0 of the little-endian unit). Nested named structures are listed by type name and described
under their own heading; anonymous nested unions and structures are expanded in place with dotted field names. Rows at the same offset
inside a union are alternatives. See [AtomBios.md](AtomBios.md) for what the tables mean and how they are used.

This is the PowerPlay data table (master data table entry `PowerPlayInfo`) format used by the legacy atombios images (R600 through
Polaris). How to walk it is described in [AtomBios.md](AtomBios.md), section 15.4. Later chips use per-SMU PPTable formats, see
[FirmwarePspSmu.md](FirmwarePspSmu.md).

## Structures

#### ATOM_PPLIB_THERMALCONTROLLER

struct, 8 bytes; also named `_ATOM_PPLIB_THERMALCONTROLLER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucType | UCHAR |
| 0x01 | 1 | ucI2cLine | UCHAR |
| 0x02 | 1 | ucI2cAddress | UCHAR |
| 0x03 | 1 | ucFanParameters | UCHAR |
| 0x04 | 1 | ucFanMinRPM | UCHAR |
| 0x05 | 1 | ucFanMaxRPM | UCHAR |
| 0x06 | 1 | ucReserved | UCHAR |
| 0x07 | 1 | ucFlags | UCHAR |

#### ATOM_PPLIB_STATE

struct, 1 bytes; also named `_ATOM_PPLIB_STATE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNonClockStateIndex | UCHAR |
| 0x01 | 0 | ucClockStateIndices | UCHAR[] |

#### ATOM_PPLIB_FANTABLE

struct, 14 bytes; also named `_ATOM_PPLIB_FANTABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucFanTableFormat | UCHAR |
| 0x01 | 1 | ucTHyst | UCHAR |
| 0x02 | 2 | usTMin | USHORT |
| 0x04 | 2 | usTMed | USHORT |
| 0x06 | 2 | usTHigh | USHORT |
| 0x08 | 2 | usPWMMin | USHORT |
| 0x0A | 2 | usPWMMed | USHORT |
| 0x0C | 2 | usPWMHigh | USHORT |

#### ATOM_PPLIB_FANTABLE2

struct, 16 bytes; also named `_ATOM_PPLIB_FANTABLE2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 14 | basicTable | ATOM_PPLIB_FANTABLE |
| 0x0E | 2 | usTMax | USHORT |

#### ATOM_PPLIB_FANTABLE3

struct, 21 bytes; also named `_ATOM_PPLIB_FANTABLE3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 16 | basicTable2 | ATOM_PPLIB_FANTABLE2 |
| 0x10 | 1 | ucFanControlMode | UCHAR |
| 0x11 | 2 | usFanPWMMax | USHORT |
| 0x13 | 2 | usFanOutputSensitivity | USHORT |

#### ATOM_PPLIB_FANTABLE4

struct, 23 bytes; also named `_ATOM_PPLIB_FANTABLE4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 21 | basicTable3 | ATOM_PPLIB_FANTABLE3 |
| 0x15 | 2 | usFanRPMMax | USHORT |

#### ATOM_PPLIB_FANTABLE5

struct, 31 bytes; also named `_ATOM_PPLIB_FANTABLE5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 23 | basicTable4 | ATOM_PPLIB_FANTABLE4 |
| 0x17 | 2 | usFanCurrentLow | USHORT |
| 0x19 | 2 | usFanCurrentHigh | USHORT |
| 0x1B | 2 | usFanRPMLow | USHORT |
| 0x1D | 2 | usFanRPMHigh | USHORT |

#### ATOM_PPLIB_EXTENDEDHEADER

struct, 26 bytes; also named `_ATOM_PPLIB_EXTENDEDHEADER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSize | USHORT |
| 0x02 | 4 | ulMaxEngineClock | ULONG |
| 0x06 | 4 | ulMaxMemoryClock | ULONG |
| 0x0A | 2 | usVCETableOffset | USHORT |
| 0x0C | 2 | usUVDTableOffset | USHORT |
| 0x0E | 2 | usSAMUTableOffset | USHORT |
| 0x10 | 2 | usPPMTableOffset | USHORT |
| 0x12 | 2 | usACPTableOffset | USHORT |
| 0x14 | 2 | usPowerTuneTableOffset | USHORT |
| 0x16 | 2 | usSclkVddgfxTableOffset | USHORT |
| 0x18 | 2 | usVQBudgetingTableOffset | USHORT |

#### ATOM_PPLIB_POWERPLAYTABLE

struct, 37 bytes; also named `_ATOM_PPLIB_POWERPLAYTABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucDataRevision | UCHAR |
| 0x05 | 1 | ucNumStates | UCHAR |
| 0x06 | 1 | ucStateEntrySize | UCHAR |
| 0x07 | 1 | ucClockInfoSize | UCHAR |
| 0x08 | 1 | ucNonClockSize | UCHAR |
| 0x09 | 2 | usStateArrayOffset | USHORT |
| 0x0B | 2 | usClockInfoArrayOffset | USHORT |
| 0x0D | 2 | usNonClockInfoArrayOffset | USHORT |
| 0x0F | 2 | usBackbiasTime | USHORT |
| 0x11 | 2 | usVoltageTime | USHORT |
| 0x13 | 2 | usTableSize | USHORT |
| 0x15 | 4 | ulPlatformCaps | ULONG |
| 0x19 | 8 | sThermalController | ATOM_PPLIB_THERMALCONTROLLER |
| 0x21 | 2 | usBootClockInfoOffset | USHORT |
| 0x23 | 2 | usBootNonClockInfoOffset | USHORT |

#### ATOM_PPLIB_POWERPLAYTABLE2

struct, 40 bytes; also named `LPATOM_PPLIB_POWERPLAYTABLE2`, `_ATOM_PPLIB_POWERPLAYTABLE2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 37 | basicTable | ATOM_PPLIB_POWERPLAYTABLE |
| 0x25 | 1 | ucNumCustomThermalPolicy | UCHAR |
| 0x26 | 2 | usCustomThermalPolicyArrayOffset | USHORT |

#### ATOM_PPLIB_POWERPLAYTABLE3

struct, 46 bytes; also named `LPATOM_PPLIB_POWERPLAYTABLE3`, `_ATOM_PPLIB_POWERPLAYTABLE3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 40 | basicTable2 | ATOM_PPLIB_POWERPLAYTABLE2 |
| 0x28 | 2 | usFormatID | USHORT |
| 0x2A | 2 | usFanTableOffset | USHORT |
| 0x2C | 2 | usExtendendedHeaderOffset | USHORT |

#### ATOM_PPLIB_POWERPLAYTABLE4

struct, 66 bytes; also named `LPATOM_PPLIB_POWERPLAYTABLE4`, `_ATOM_PPLIB_POWERPLAYTABLE4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 46 | basicTable3 | ATOM_PPLIB_POWERPLAYTABLE3 |
| 0x2E | 4 | ulGoldenPPID | ULONG |
| 0x32 | 4 | ulGoldenRevision | ULONG |
| 0x36 | 2 | usVddcDependencyOnSCLKOffset | USHORT |
| 0x38 | 2 | usVddciDependencyOnMCLKOffset | USHORT |
| 0x3A | 2 | usVddcDependencyOnMCLKOffset | USHORT |
| 0x3C | 2 | usMaxClockVoltageOnDCOffset | USHORT |
| 0x3E | 2 | usVddcPhaseShedLimitsTableOffset | USHORT |
| 0x40 | 2 | usMvddDependencyOnMCLKOffset | USHORT |

#### ATOM_PPLIB_POWERPLAYTABLE5

struct, 88 bytes; also named `LPATOM_PPLIB_POWERPLAYTABLE5`, `_ATOM_PPLIB_POWERPLAYTABLE5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 66 | basicTable4 | ATOM_PPLIB_POWERPLAYTABLE4 |
| 0x42 | 4 | ulTDPLimit | ULONG |
| 0x46 | 4 | ulNearTDPLimit | ULONG |
| 0x4A | 4 | ulSQRampingThreshold | ULONG |
| 0x4E | 2 | usCACLeakageTableOffset | USHORT |
| 0x50 | 4 | ulCACLeakage | ULONG |
| 0x54 | 2 | usTDPODLimit | USHORT |
| 0x56 | 2 | usLoadLineSlope | USHORT |

#### ATOM_PPLIB_THERMAL_STATE

struct, 3 bytes; also named `LPATOM_PPLIB_THERMAL_STATE`, `_ATOM_PPLIB_THERMAL_STATE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucMinTemperature | UCHAR |
| 0x01 | 1 | ucMaxTemperature | UCHAR |
| 0x02 | 1 | ucThermalAction | UCHAR |

#### ATOM_PPLIB_NONCLOCK_INFO

struct, 24 bytes; also named `_ATOM_PPLIB_NONCLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usClassification | USHORT |
| 0x02 | 1 | ucMinTemperature | UCHAR |
| 0x03 | 1 | ucMaxTemperature | UCHAR |
| 0x04 | 4 | ulCapsAndSettings | ULONG |
| 0x08 | 1 | ucRequiredPower | UCHAR |
| 0x09 | 2 | usClassification2 | USHORT |
| 0x0B | 4 | ulVCLK | ULONG |
| 0x0F | 4 | ulDCLK | ULONG |
| 0x13 | 5 | ucUnused | UCHAR[5] |

#### ATOM_PPLIB_R600_CLOCK_INFO

struct, 16 bytes; also named `_ATOM_PPLIB_R600_CLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEngineClockLow | USHORT |
| 0x02 | 1 | ucEngineClockHigh | UCHAR |
| 0x03 | 2 | usMemoryClockLow | USHORT |
| 0x05 | 1 | ucMemoryClockHigh | UCHAR |
| 0x06 | 2 | usVDDC | USHORT |
| 0x08 | 2 | usUnused1 | USHORT |
| 0x0A | 2 | usUnused2 | USHORT |
| 0x0C | 4 | ulFlags | ULONG |

#### ATOM_PPLIB_RS780_CLOCK_INFO

struct, 20 bytes; also named `_ATOM_PPLIB_RS780_CLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usLowEngineClockLow | USHORT |
| 0x02 | 1 | ucLowEngineClockHigh | UCHAR |
| 0x03 | 2 | usHighEngineClockLow | USHORT |
| 0x05 | 1 | ucHighEngineClockHigh | UCHAR |
| 0x06 | 2 | usMemoryClockLow | USHORT |
| 0x08 | 1 | ucMemoryClockHigh | UCHAR |
| 0x09 | 1 | ucPadding | UCHAR |
| 0x0A | 2 | usVDDC | USHORT |
| 0x0C | 1 | ucMaxHTLinkWidth | UCHAR |
| 0x0D | 1 | ucMinHTLinkWidth | UCHAR |
| 0x0E | 2 | usHTLinkFreq | USHORT |
| 0x10 | 4 | ulFlags | ULONG |

#### ATOM_PPLIB_EVERGREEN_CLOCK_INFO

struct, 16 bytes; also named `_ATOM_PPLIB_EVERGREEN_CLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEngineClockLow | USHORT |
| 0x02 | 1 | ucEngineClockHigh | UCHAR |
| 0x03 | 2 | usMemoryClockLow | USHORT |
| 0x05 | 1 | ucMemoryClockHigh | UCHAR |
| 0x06 | 2 | usVDDC | USHORT |
| 0x08 | 2 | usVDDCI | USHORT |
| 0x0A | 2 | usUnused | USHORT |
| 0x0C | 4 | ulFlags | ULONG |

#### ATOM_PPLIB_SI_CLOCK_INFO

struct, 16 bytes; also named `_ATOM_PPLIB_SI_CLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEngineClockLow | USHORT |
| 0x02 | 1 | ucEngineClockHigh | UCHAR |
| 0x03 | 2 | usMemoryClockLow | USHORT |
| 0x05 | 1 | ucMemoryClockHigh | UCHAR |
| 0x06 | 2 | usVDDC | USHORT |
| 0x08 | 2 | usVDDCI | USHORT |
| 0x0A | 1 | ucPCIEGen | UCHAR |
| 0x0B | 1 | ucUnused1 | UCHAR |
| 0x0C | 4 | ulFlags | ULONG |

#### ATOM_PPLIB_CI_CLOCK_INFO

struct, 9 bytes; also named `_ATOM_PPLIB_CI_CLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEngineClockLow | USHORT |
| 0x02 | 1 | ucEngineClockHigh | UCHAR |
| 0x03 | 2 | usMemoryClockLow | USHORT |
| 0x05 | 1 | ucMemoryClockHigh | UCHAR |
| 0x06 | 1 | ucPCIEGen | UCHAR |
| 0x07 | 2 | usPCIELane | USHORT |

#### ATOM_PPLIB_SUMO_CLOCK_INFO

struct, 16 bytes; also named `_ATOM_PPLIB_SUMO_CLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEngineClockLow | USHORT |
| 0x02 | 1 | ucEngineClockHigh | UCHAR |
| 0x03 | 1 | vddcIndex | UCHAR |
| 0x04 | 2 | tdpLimit | USHORT |
| 0x06 | 2 | rsv1 | USHORT |
| 0x08 | 8 | rsv2 | ULONG[2] |

#### ATOM_PPLIB_KV_CLOCK_INFO

struct, 16 bytes; also named `_ATOM_PPLIB_KV_CLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEngineClockLow | USHORT |
| 0x02 | 1 | ucEngineClockHigh | UCHAR |
| 0x03 | 1 | vddcIndex | UCHAR |
| 0x04 | 2 | tdpLimit | USHORT |
| 0x06 | 2 | rsv1 | USHORT |
| 0x08 | 8 | rsv2 | ULONG[2] |

#### ATOM_PPLIB_CZ_CLOCK_INFO

struct, 4 bytes; also named `_ATOM_PPLIB_CZ_CLOCK_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | index | UCHAR |
| 0x01 | 3 | rsv | UCHAR[3] |

#### ATOM_PPLIB_STATE_V2

struct, 2 bytes; also named `_ATOM_PPLIB_STATE_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumDPMLevels | UCHAR |
| 0x01 | 1 | nonClockInfoIndex | UCHAR |
| 0x02 | 0 | clockInfoIndex | UCHAR[] |

#### StateArray

struct, 1 bytes; also named `_StateArray`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 0 | states | ATOM_PPLIB_STATE_V2[] |

#### ClockInfoArray

struct, 2 bytes; also named `_ClockInfoArray`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 1 | ucEntrySize | UCHAR |
| 0x02 | 0 | clockInfo | UCHAR[] |

#### NonClockInfoArray

struct, 50 bytes; also named `_NonClockInfoArray`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 1 | ucEntrySize | UCHAR |
| 0x02 | 0 | nonClockInfo | ATOM_PPLIB_NONCLOCK_INFO[] |
| 0x02 | 24 | ( | ATOM_PPLIB_NONCLOCK_INFO |
| 0x1A | 24 | ) | ATOM_PPLIB_NONCLOCK_INFO |

#### ATOM_PPLIB_Clock_Voltage_Dependency_Record

struct, 5 bytes; also named `_ATOM_PPLIB_Clock_Voltage_Dependency_Record`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usClockLow | USHORT |
| 0x02 | 1 | ucClockHigh | UCHAR |
| 0x03 | 2 | usVoltage | USHORT |

#### ATOM_PPLIB_Clock_Voltage_Dependency_Table

struct, 11 bytes; also named `_ATOM_PPLIB_Clock_Voltage_Dependency_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_Clock_Voltage_Dependency_Record[] |
| 0x01 | 5 | ( | ATOM_PPLIB_Clock_Voltage_Dependency_Record |
| 0x06 | 5 | ) | ATOM_PPLIB_Clock_Voltage_Dependency_Record |

#### ATOM_PPLIB_Clock_Voltage_Limit_Record

struct, 10 bytes; also named `_ATOM_PPLIB_Clock_Voltage_Limit_Record`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSclkLow | USHORT |
| 0x02 | 1 | ucSclkHigh | UCHAR |
| 0x03 | 2 | usMclkLow | USHORT |
| 0x05 | 1 | ucMclkHigh | UCHAR |
| 0x06 | 2 | usVddc | USHORT |
| 0x08 | 2 | usVddci | USHORT |

#### ATOM_PPLIB_Clock_Voltage_Limit_Table

struct, 21 bytes; also named `_ATOM_PPLIB_Clock_Voltage_Limit_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_Clock_Voltage_Limit_Record[] |
| 0x01 | 10 | ( | ATOM_PPLIB_Clock_Voltage_Limit_Record |
| 0x0B | 10 | ) | ATOM_PPLIB_Clock_Voltage_Limit_Record |

#### _ATOM_PPLIB_CAC_Leakage_Record

union, 6 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 6 | (anonymous) | struct |
| 0x00 | 2 | usVddc | USHORT |
| 0x02 | 4 | ulLeakageValue | ULONG |
| 0x00 | 6 | (anonymous) | struct |
| 0x00 | 2 | usVddc1 | USHORT |
| 0x02 | 2 | usVddc2 | USHORT |
| 0x04 | 2 | usVddc3 | USHORT |

#### ATOM_PPLIB_CAC_Leakage_Table

struct, 13 bytes; also named `_ATOM_PPLIB_CAC_Leakage_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_CAC_Leakage_Record[] |
| 0x01 | 6 | ( | ATOM_PPLIB_CAC_Leakage_Record |
| 0x07 | 6 | ) | ATOM_PPLIB_CAC_Leakage_Record |

#### ATOM_PPLIB_PhaseSheddingLimits_Record

struct, 8 bytes; also named `_ATOM_PPLIB_PhaseSheddingLimits_Record`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltage | USHORT |
| 0x02 | 2 | usSclkLow | USHORT |
| 0x04 | 1 | ucSclkHigh | UCHAR |
| 0x05 | 2 | usMclkLow | USHORT |
| 0x07 | 1 | ucMclkHigh | UCHAR |

#### ATOM_PPLIB_PhaseSheddingLimits_Table

struct, 17 bytes; also named `_ATOM_PPLIB_PhaseSheddingLimits_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_PhaseSheddingLimits_Record[] |
| 0x01 | 8 | ( | ATOM_PPLIB_PhaseSheddingLimits_Record |
| 0x09 | 8 | ) | ATOM_PPLIB_PhaseSheddingLimits_Record |

#### VCEClockInfo

struct, 6 bytes; also named `_VCEClockInfo`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEVClkLow | USHORT |
| 0x02 | 1 | ucEVClkHigh | UCHAR |
| 0x03 | 2 | usECClkLow | USHORT |
| 0x05 | 1 | ucECClkHigh | UCHAR |

#### VCEClockInfoArray

struct, 13 bytes; also named `_VCEClockInfoArray`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 0 | entries | VCEClockInfo[] |
| 0x01 | 6 | ( | VCEClockInfo |
| 0x07 | 6 | ) | VCEClockInfo |

#### ATOM_PPLIB_VCE_Clock_Voltage_Limit_Record

struct, 3 bytes; also named `_ATOM_PPLIB_VCE_Clock_Voltage_Limit_Record`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltage | USHORT |
| 0x02 | 1 | ucVCEClockInfoIndex | UCHAR |

#### ATOM_PPLIB_VCE_Clock_Voltage_Limit_Table

struct, 7 bytes; also named `_ATOM_PPLIB_VCE_Clock_Voltage_Limit_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | numEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_VCE_Clock_Voltage_Limit_Record[] |
| 0x01 | 3 | ( | ATOM_PPLIB_VCE_Clock_Voltage_Limit_Record |
| 0x04 | 3 | ) | ATOM_PPLIB_VCE_Clock_Voltage_Limit_Record |

#### ATOM_PPLIB_VCE_State_Record

struct, 2 bytes; also named `_ATOM_PPLIB_VCE_State_Record`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVCEClockInfoIndex | UCHAR |
| 0x01 | 1 | ucClockInfoIndex | UCHAR |

#### ATOM_PPLIB_VCE_State_Table

struct, 5 bytes; also named `_ATOM_PPLIB_VCE_State_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | numEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_VCE_State_Record[] |
| 0x01 | 2 | ( | ATOM_PPLIB_VCE_State_Record |
| 0x03 | 2 | ) | ATOM_PPLIB_VCE_State_Record |

#### ATOM_PPLIB_VCE_Table

struct, 1 bytes; also named `_ATOM_PPLIB_VCE_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | revid | UCHAR |

#### UVDClockInfo

struct, 6 bytes; also named `_UVDClockInfo`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVClkLow | USHORT |
| 0x02 | 1 | ucVClkHigh | UCHAR |
| 0x03 | 2 | usDClkLow | USHORT |
| 0x05 | 1 | ucDClkHigh | UCHAR |

#### UVDClockInfoArray

struct, 13 bytes; also named `_UVDClockInfoArray`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumEntries | UCHAR |
| 0x01 | 0 | entries | UVDClockInfo[] |
| 0x01 | 6 | ( | UVDClockInfo |
| 0x07 | 6 | ) | UVDClockInfo |

#### ATOM_PPLIB_UVD_Clock_Voltage_Limit_Record

struct, 3 bytes; also named `_ATOM_PPLIB_UVD_Clock_Voltage_Limit_Record`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltage | USHORT |
| 0x02 | 1 | ucUVDClockInfoIndex | UCHAR |

#### ATOM_PPLIB_UVD_Clock_Voltage_Limit_Table

struct, 7 bytes; also named `_ATOM_PPLIB_UVD_Clock_Voltage_Limit_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | numEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_UVD_Clock_Voltage_Limit_Record[] |
| 0x01 | 3 | ( | ATOM_PPLIB_UVD_Clock_Voltage_Limit_Record |
| 0x04 | 3 | ) | ATOM_PPLIB_UVD_Clock_Voltage_Limit_Record |

#### ATOM_PPLIB_UVD_Table

struct, 1 bytes; also named `_ATOM_PPLIB_UVD_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | revid | UCHAR |

#### ATOM_PPLIB_SAMClk_Voltage_Limit_Record

struct, 5 bytes; also named `_ATOM_PPLIB_SAMClk_Voltage_Limit_Record`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltage | USHORT |
| 0x02 | 2 | usSAMClockLow | USHORT |
| 0x04 | 1 | ucSAMClockHigh | UCHAR |

#### ATOM_PPLIB_SAMClk_Voltage_Limit_Table

struct, 11 bytes; also named `_ATOM_PPLIB_SAMClk_Voltage_Limit_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | numEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_SAMClk_Voltage_Limit_Record[] |
| 0x01 | 5 | ( | ATOM_PPLIB_SAMClk_Voltage_Limit_Record |
| 0x06 | 5 | ) | ATOM_PPLIB_SAMClk_Voltage_Limit_Record |

#### ATOM_PPLIB_SAMU_Table

struct, 12 bytes; also named `_ATOM_PPLIB_SAMU_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | revid | UCHAR |
| 0x01 | 11 | limits | ATOM_PPLIB_SAMClk_Voltage_Limit_Table |

#### ATOM_PPLIB_ACPClk_Voltage_Limit_Record

struct, 5 bytes; also named `_ATOM_PPLIB_ACPClk_Voltage_Limit_Record`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltage | USHORT |
| 0x02 | 2 | usACPClockLow | USHORT |
| 0x04 | 1 | ucACPClockHigh | UCHAR |

#### ATOM_PPLIB_ACPClk_Voltage_Limit_Table

struct, 11 bytes; also named `_ATOM_PPLIB_ACPClk_Voltage_Limit_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | numEntries | UCHAR |
| 0x01 | 0 | entries | ATOM_PPLIB_ACPClk_Voltage_Limit_Record[] |
| 0x01 | 5 | ( | ATOM_PPLIB_ACPClk_Voltage_Limit_Record |
| 0x06 | 5 | ) | ATOM_PPLIB_ACPClk_Voltage_Limit_Record |

#### ATOM_PPLIB_ACP_Table

struct, 12 bytes; also named `_ATOM_PPLIB_ACP_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | revid | UCHAR |
| 0x01 | 11 | limits | ATOM_PPLIB_ACPClk_Voltage_Limit_Table |

#### ATOM_PowerTune_Table

struct, 14 bytes; also named `_ATOM_PowerTune_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usTDP | USHORT |
| 0x02 | 2 | usConfigurableTDP | USHORT |
| 0x04 | 2 | usTDC | USHORT |
| 0x06 | 2 | usBatteryPowerLimit | USHORT |
| 0x08 | 2 | usSmallPowerLimit | USHORT |
| 0x0A | 2 | usLowCACLeakage | USHORT |
| 0x0C | 2 | usHighCACLeakage | USHORT |

#### ATOM_PPLIB_POWERTUNE_Table

struct, 15 bytes; also named `_ATOM_PPLIB_POWERTUNE_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | revid | UCHAR |
| 0x01 | 14 | power_tune_table | ATOM_PowerTune_Table |

#### ATOM_PPLIB_POWERTUNE_Table_V1

struct, 31 bytes; also named `_ATOM_PPLIB_POWERTUNE_Table_V1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | revid | UCHAR |
| 0x01 | 14 | power_tune_table | ATOM_PowerTune_Table |
| 0x0F | 2 | usMaximumPowerDeliveryLimit | USHORT |
| 0x11 | 2 | usTjMax | USHORT |
| 0x13 | 12 | usReserve | USHORT[6] |

#### ATOM_PPLIB_PPM_Table

struct, 36 bytes; also named `_ATOM_PPLIB_PPM_Table`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRevId | UCHAR |
| 0x01 | 1 | ucPpmDesign | UCHAR |
| 0x02 | 2 | usCpuCoreNumber | USHORT |
| 0x04 | 4 | ulPlatformTDP | ULONG |
| 0x08 | 4 | ulSmallACPlatformTDP | ULONG |
| 0x0C | 4 | ulPlatformTDC | ULONG |
| 0x10 | 4 | ulSmallACPlatformTDC | ULONG |
| 0x14 | 4 | ulApuTDP | ULONG |
| 0x18 | 4 | ulDGpuTDP | ULONG |
| 0x1C | 4 | ulDGpuUlvPower | ULONG |
| 0x20 | 4 | ulTjmax | ULONG |

#### ATOM_PPLIB_VQ_Budgeting_Record

struct, 25 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulDeviceID | ULONG |
| 0x04 | 4 | ulSustainableSOCPowerLimitLow | ULONG |
| 0x08 | 4 | ulSustainableSOCPowerLimitHigh | ULONG |
| 0x0C | 4 | ulDClk | ULONG |
| 0x10 | 4 | ulEClk | ULONG |
| 0x14 | 4 | ulDispSclk | ULONG |
| 0x18 | 1 | ucDispConfig | UCHAR |

#### ATOM_PPLIB_VQ_Budgeting_Table

struct, 52 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | revid | UCHAR |
| 0x01 | 1 | numEntries | UCHAR |
| 0x02 | 0 | entries | ATOM_PPLIB_VQ_Budgeting_Record[] |
| 0x02 | 25 | ( | ATOM_PPLIB_VQ_Budgeting_Record |
| 0x1B | 25 | ) | ATOM_PPLIB_VQ_Budgeting_Record |

## Constants

| Name | Definition | Value |
|------|------------|-------|
| ATOM_PP_FANPARAMETERS_TACHOMETER_PULSES_PER_REVOLUTION_MASK | 0x0f | 0xF |
| ATOM_PP_FANPARAMETERS_NOFAN | 0x80 |  |
| ATOM_PP_THERMALCONTROLLER_NONE | 0 |  |
| ATOM_PP_THERMALCONTROLLER_LM63 | 1 |  |
| ATOM_PP_THERMALCONTROLLER_ADM1032 | 2 |  |
| ATOM_PP_THERMALCONTROLLER_ADM1030 | 3 |  |
| ATOM_PP_THERMALCONTROLLER_MUA6649 | 4 |  |
| ATOM_PP_THERMALCONTROLLER_LM64 | 5 |  |
| ATOM_PP_THERMALCONTROLLER_F75375 | 6 |  |
| ATOM_PP_THERMALCONTROLLER_RV6xx | 7 |  |
| ATOM_PP_THERMALCONTROLLER_RV770 | 8 |  |
| ATOM_PP_THERMALCONTROLLER_ADT7473 | 9 |  |
| ATOM_PP_THERMALCONTROLLER_KONG | 10 |  |
| ATOM_PP_THERMALCONTROLLER_EXTERNAL_GPIO | 11 |  |
| ATOM_PP_THERMALCONTROLLER_EVERGREEN | 12 |  |
| ATOM_PP_THERMALCONTROLLER_EMC2103 | 13 |  |
| ATOM_PP_THERMALCONTROLLER_SUMO | 14 |  |
| ATOM_PP_THERMALCONTROLLER_NISLANDS | 15 |  |
| ATOM_PP_THERMALCONTROLLER_SISLANDS | 16 |  |
| ATOM_PP_THERMALCONTROLLER_LM96163 | 17 |  |
| ATOM_PP_THERMALCONTROLLER_CISLANDS | 18 |  |
| ATOM_PP_THERMALCONTROLLER_KAVERI | 19 |  |
| ATOM_PP_THERMALCONTROLLER_ICELAND | 20 |  |
| ATOM_PP_THERMALCONTROLLER_TONGA | 21 |  |
| ATOM_PP_THERMALCONTROLLER_FIJI | 22 |  |
| ATOM_PP_THERMALCONTROLLER_POLARIS10 | 23 |  |
| ATOM_PP_THERMALCONTROLLER_VEGA10 | 24 |  |
| ATOM_PP_THERMALCONTROLLER_ADT7473_WITH_INTERNAL | 0x89 |  |
| ATOM_PP_THERMALCONTROLLER_EMC2103_WITH_INTERNAL | 0x8D |  |
| ATOM_PP_PLATFORM_CAP_BACKBIAS | 1 |  |
| ATOM_PP_PLATFORM_CAP_POWERPLAY | 2 |  |
| ATOM_PP_PLATFORM_CAP_SBIOSPOWERSOURCE | 4 |  |
| ATOM_PP_PLATFORM_CAP_ASPM_L0s | 8 |  |
| ATOM_PP_PLATFORM_CAP_ASPM_L1 | 16 |  |
| ATOM_PP_PLATFORM_CAP_HARDWAREDC | 32 |  |
| ATOM_PP_PLATFORM_CAP_GEMINIPRIMARY | 64 |  |
| ATOM_PP_PLATFORM_CAP_STEPVDDC | 128 |  |
| ATOM_PP_PLATFORM_CAP_VOLTAGECONTROL | 256 |  |
| ATOM_PP_PLATFORM_CAP_SIDEPORTCONTROL | 512 |  |
| ATOM_PP_PLATFORM_CAP_TURNOFFPLL_ASPML1 | 1024 |  |
| ATOM_PP_PLATFORM_CAP_HTLINKCONTROL | 2048 |  |
| ATOM_PP_PLATFORM_CAP_MVDDCONTROL | 4096 |  |
| ATOM_PP_PLATFORM_CAP_GOTO_BOOT_ON_ALERT | 0x2000 |  |
| ATOM_PP_PLATFORM_CAP_DONT_WAIT_FOR_VBLANK_ON_ALERT | 0x4000 |  |
| ATOM_PP_PLATFORM_CAP_VDDCI_CONTROL | 0x8000 |  |
| ATOM_PP_PLATFORM_CAP_REGULATOR_HOT | 0x00010000 | 0x10000 |
| ATOM_PP_PLATFORM_CAP_BACO | 0x00020000 | 0x20000 |
| ATOM_PP_PLATFORM_CAP_NEW_CAC_VOLTAGE | 0x00040000 | 0x40000 |
| ATOM_PP_PLATFORM_CAP_REVERT_GPIO5_POLARITY | 0x00080000 | 0x80000 |
| ATOM_PP_PLATFORM_CAP_OUTPUT_THERMAL2GPIO17 | 0x00100000 | 0x100000 |
| ATOM_PP_PLATFORM_CAP_VRHOT_GPIO_CONFIGURABLE | 0x00200000 | 0x200000 |
| ATOM_PP_PLATFORM_CAP_TEMP_INVERSION | 0x00400000 | 0x400000 |
| ATOM_PP_PLATFORM_CAP_EVV | 0x00800000 | 0x800000 |
| ATOM_PP_PLATFORM_COMBINE_PCC_WITH_THERMAL_SIGNAL | 0x01000000 | 0x1000000 |
| ATOM_PP_PLATFORM_LOAD_POST_PRODUCTION_FIRMWARE | 0x02000000 | 0x2000000 |
| ATOM_PP_PLATFORM_CAP_DISABLE_USING_ACTUAL_TEMPERATURE_FOR_POWER_CALC | 0x04000000 | 0x4000000 |
| ATOM_PP_PLATFORM_CAP_VRHOT_POLARITY_HIGH | 0x08000000 | 0x8000000 |
| ATOM_PPLIB_CLASSIFICATION_UI_MASK | 0x0007 | 0x7 |
| ATOM_PPLIB_CLASSIFICATION_UI_SHIFT | 0 |  |
| ATOM_PPLIB_CLASSIFICATION_UI_NONE | 0 |  |
| ATOM_PPLIB_CLASSIFICATION_UI_BATTERY | 1 |  |
| ATOM_PPLIB_CLASSIFICATION_UI_BALANCED | 3 |  |
| ATOM_PPLIB_CLASSIFICATION_UI_PERFORMANCE | 5 |  |
| ATOM_PPLIB_CLASSIFICATION_BOOT | 0x0008 | 0x8 |
| ATOM_PPLIB_CLASSIFICATION_THERMAL | 0x0010 | 0x10 |
| ATOM_PPLIB_CLASSIFICATION_LIMITEDPOWERSOURCE | 0x0020 | 0x20 |
| ATOM_PPLIB_CLASSIFICATION_REST | 0x0040 | 0x40 |
| ATOM_PPLIB_CLASSIFICATION_FORCED | 0x0080 | 0x80 |
| ATOM_PPLIB_CLASSIFICATION_3DPERFORMANCE | 0x0100 | 0x100 |
| ATOM_PPLIB_CLASSIFICATION_OVERDRIVETEMPLATE | 0x0200 | 0x200 |
| ATOM_PPLIB_CLASSIFICATION_UVDSTATE | 0x0400 | 0x400 |
| ATOM_PPLIB_CLASSIFICATION_3DLOW | 0x0800 | 0x800 |
| ATOM_PPLIB_CLASSIFICATION_ACPI | 0x1000 |  |
| ATOM_PPLIB_CLASSIFICATION_HD2STATE | 0x2000 |  |
| ATOM_PPLIB_CLASSIFICATION_HDSTATE | 0x4000 |  |
| ATOM_PPLIB_CLASSIFICATION_SDSTATE | 0x8000 |  |
| ATOM_PPLIB_CLASSIFICATION2_LIMITEDPOWERSOURCE_2 | 0x0001 | 0x1 |
| ATOM_PPLIB_CLASSIFICATION2_ULV | 0x0002 | 0x2 |
| ATOM_PPLIB_CLASSIFICATION2_MVC | 0x0004 | 0x4 |
| ATOM_PPLIB_SINGLE_DISPLAY_ONLY | 0x00000001 | 0x1 |
| ATOM_PPLIB_SUPPORTS_VIDEO_PLAYBACK | 0x00000002 | 0x2 |
| ATOM_PPLIB_PCIE_LINK_SPEED_MASK | 0x00000004 | 0x4 |
| ATOM_PPLIB_PCIE_LINK_SPEED_SHIFT | 2 |  |
| ATOM_PPLIB_PCIE_LINK_WIDTH_MASK | 0x000000F8 | 0xF8 |
| ATOM_PPLIB_PCIE_LINK_WIDTH_SHIFT | 3 |  |
| ATOM_PPLIB_LIMITED_REFRESHRATE_VALUE_MASK | 0x00000F00 | 0xF00 |
| ATOM_PPLIB_LIMITED_REFRESHRATE_VALUE_SHIFT | 8 |  |
| ATOM_PPLIB_LIMITED_REFRESHRATE_UNLIMITED | 0 |  |
| ATOM_PPLIB_LIMITED_REFRESHRATE_50HZ | 1 |  |
| ATOM_PPLIB_SOFTWARE_DISABLE_LOADBALANCING | 0x00001000 | 0x1000 |
| ATOM_PPLIB_SOFTWARE_ENABLE_SLEEP_FOR_TIMESTAMPS | 0x00002000 | 0x2000 |
| ATOM_PPLIB_DISALLOW_ON_DC | 0x00004000 | 0x4000 |
| ATOM_PPLIB_ENABLE_VARIBRIGHT | 0x00008000 | 0x8000 |
| ATOM_PPLIB_SWSTATE_MEMORY_DLL_OFF | 0x000010000 | 0x10000 |
| ATOM_PPLIB_M3ARB_MASK | 0x00060000 | 0x60000 |
| ATOM_PPLIB_M3ARB_SHIFT | 17 |  |
| ATOM_PPLIB_ENABLE_DRR | 0x00080000 | 0x80000 |
| ATOM_PPLIB_NONCLOCKINFO_VER1 | 12 |  |
| ATOM_PPLIB_NONCLOCKINFO_VER2 | 24 |  |
| ATOM_PPLIB_R600_FLAGS_PCIEGEN2 | 1 |  |
| ATOM_PPLIB_R600_FLAGS_UVDSAFE | 2 |  |
| ATOM_PPLIB_R600_FLAGS_BACKBIASENABLE | 4 |  |
| ATOM_PPLIB_R600_FLAGS_MEMORY_ODT_OFF | 8 |  |
| ATOM_PPLIB_R600_FLAGS_MEMORY_DLL_OFF | 16 |  |
| ATOM_PPLIB_R600_FLAGS_LOWPOWER | 32 |  |
| ATOM_PPLIB_RS780_VOLTAGE_NONE | 0 |  |
| ATOM_PPLIB_RS780_VOLTAGE_LOW | 1 |  |
| ATOM_PPLIB_RS780_VOLTAGE_HIGH | 2 |  |
| ATOM_PPLIB_RS780_VOLTAGE_VARIABLE | 3 |  |
| ATOM_PPLIB_RS780_SPMCLK_NONE | 0 |  |
| ATOM_PPLIB_RS780_SPMCLK_LOW | 1 |  |
| ATOM_PPLIB_RS780_SPMCLK_HIGH | 2 |  |
| ATOM_PPLIB_RS780_HTLINKFREQ_NONE | 0 |  |
| ATOM_PPLIB_RS780_HTLINKFREQ_LOW | 1 |  |
| ATOM_PPLIB_RS780_HTLINKFREQ_HIGH | 2 |  |
| ATOM_PPM_A_A | 1 |  |
| ATOM_PPM_A_I | 2 |  |
| VQ_DisplayConfig_NoneAWD | 1 |  |
| VQ_DisplayConfig_AWD | 2 |  |
