# AMD ATOM BIOS: command table parameter structures (legacy atombios)

Generated from `drivers/gpu/drm/amd/include/atombios.h` (Linux 7.4-rc7). All structures are byte-packed (no padding) and little-endian.
Offsets are in bytes from the start of the structure; a bit-field row gives the byte offset of the storage unit it lives in and its bit
range within that unit (counting from bit 0 of the little-endian unit). Nested named structures are listed by type name and described
under their own heading; anonymous nested unions and structures are expanded in place with dotted field names. Rows at the same offset
inside a union are alternatives. See [AtomBios.md](AtomBios.md) for what the tables mean and how they are used.

This file holds the first half of the header: the ROM header, the master command table and the parameter-space (PS) structures passed
to each command table. The data tables are in [AtomBios.DataTables.md](AtomBios.DataTables.md).

## Structures

#### ATOM_COMMON_TABLE_HEADER

struct, 4 bytes; also named `_ATOM_COMMON_TABLE_HEADER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usStructureSize | USHORT |
| 0x02 | 1 | ucTableFormatRevision | UCHAR |
| 0x03 | 1 | ucTableContentRevision | UCHAR |

#### ATOM_ROM_HEADER

struct, 36 bytes; also named `_ATOM_ROM_HEADER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | uaFirmWareSignature | UCHAR[4] |
| 0x08 | 2 | usBiosRuntimeSegmentAddress | USHORT |
| 0x0A | 2 | usProtectedModeInfoOffset | USHORT |
| 0x0C | 2 | usConfigFilenameOffset | USHORT |
| 0x0E | 2 | usCRC_BlockOffset | USHORT |
| 0x10 | 2 | usBIOS_BootupMessageOffset | USHORT |
| 0x12 | 2 | usInt10Offset | USHORT |
| 0x14 | 2 | usPciBusDevInitCode | USHORT |
| 0x16 | 2 | usIoBaseAddress | USHORT |
| 0x18 | 2 | usSubsystemVendorID | USHORT |
| 0x1A | 2 | usSubsystemID | USHORT |
| 0x1C | 2 | usPCI_InfoOffset | USHORT |
| 0x1E | 2 | usMasterCommandTableOffset | USHORT |
| 0x20 | 2 | usMasterDataTableOffset | USHORT |
| 0x22 | 1 | ucExtendedFunctionCode | UCHAR |
| 0x23 | 1 | ucReserved | UCHAR |

#### ATOM_ROM_HEADER_V2_1

struct, 40 bytes; also named `_ATOM_ROM_HEADER_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | uaFirmWareSignature | UCHAR[4] |
| 0x08 | 2 | usBiosRuntimeSegmentAddress | USHORT |
| 0x0A | 2 | usProtectedModeInfoOffset | USHORT |
| 0x0C | 2 | usConfigFilenameOffset | USHORT |
| 0x0E | 2 | usCRC_BlockOffset | USHORT |
| 0x10 | 2 | usBIOS_BootupMessageOffset | USHORT |
| 0x12 | 2 | usInt10Offset | USHORT |
| 0x14 | 2 | usPciBusDevInitCode | USHORT |
| 0x16 | 2 | usIoBaseAddress | USHORT |
| 0x18 | 2 | usSubsystemVendorID | USHORT |
| 0x1A | 2 | usSubsystemID | USHORT |
| 0x1C | 2 | usPCI_InfoOffset | USHORT |
| 0x1E | 2 | usMasterCommandTableOffset | USHORT |
| 0x20 | 2 | usMasterDataTableOffset | USHORT |
| 0x22 | 1 | ucExtendedFunctionCode | UCHAR |
| 0x23 | 1 | ucReserved | UCHAR |
| 0x24 | 4 | ulPSPDirTableOffset | ULONG |

#### ATOM_MASTER_LIST_OF_COMMAND_TABLES

struct, 162 bytes; also named `_ATOM_MASTER_LIST_OF_COMMAND_TABLES`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | ASIC_Init | USHORT |
| 0x02 | 2 | GetDisplaySurfaceSize | USHORT |
| 0x04 | 2 | ASIC_RegistersInit | USHORT |
| 0x06 | 2 | VRAM_BlockVenderDetection | USHORT |
| 0x08 | 2 | DIGxEncoderControl | USHORT |
| 0x0A | 2 | MemoryControllerInit | USHORT |
| 0x0C | 2 | EnableCRTCMemReq | USHORT |
| 0x0E | 2 | MemoryParamAdjust | USHORT |
| 0x10 | 2 | DVOEncoderControl | USHORT |
| 0x12 | 2 | GPIOPinControl | USHORT |
| 0x14 | 2 | SetEngineClock | USHORT |
| 0x16 | 2 | SetMemoryClock | USHORT |
| 0x18 | 2 | SetPixelClock | USHORT |
| 0x1A | 2 | EnableDispPowerGating | USHORT |
| 0x1C | 2 | ResetMemoryDLL | USHORT |
| 0x1E | 2 | ResetMemoryDevice | USHORT |
| 0x20 | 2 | MemoryPLLInit | USHORT |
| 0x22 | 2 | AdjustDisplayPll | USHORT |
| 0x24 | 2 | AdjustMemoryController | USHORT |
| 0x26 | 2 | EnableASIC_StaticPwrMgt | USHORT |
| 0x28 | 2 | SetUniphyInstance | USHORT |
| 0x2A | 2 | DAC_LoadDetection | USHORT |
| 0x2C | 2 | LVTMAEncoderControl | USHORT |
| 0x2E | 2 | HW_Misc_Operation | USHORT |
| 0x30 | 2 | DAC1EncoderControl | USHORT |
| 0x32 | 2 | DAC2EncoderControl | USHORT |
| 0x34 | 2 | DVOOutputControl | USHORT |
| 0x36 | 2 | CV1OutputControl | USHORT |
| 0x38 | 2 | GetConditionalGoldenSetting | USHORT |
| 0x3A | 2 | SMC_Init | USHORT |
| 0x3C | 2 | PatchMCSetting | USHORT |
| 0x3E | 2 | MC_SEQ_Control | USHORT |
| 0x40 | 2 | Gfx_Harvesting | USHORT |
| 0x42 | 2 | EnableScaler | USHORT |
| 0x44 | 2 | BlankCRTC | USHORT |
| 0x46 | 2 | EnableCRTC | USHORT |
| 0x48 | 2 | GetPixelClock | USHORT |
| 0x4A | 2 | EnableVGA_Render | USHORT |
| 0x4C | 2 | GetSCLKOverMCLKRatio | USHORT |
| 0x4E | 2 | SetCRTC_Timing | USHORT |
| 0x50 | 2 | SetCRTC_OverScan | USHORT |
| 0x52 | 2 | GetSMUClockInfo | USHORT |
| 0x54 | 2 | SelectCRTC_Source | USHORT |
| 0x56 | 2 | EnableGraphSurfaces | USHORT |
| 0x58 | 2 | UpdateCRTC_DoubleBufferRegisters | USHORT |
| 0x5A | 2 | LUT_AutoFill | USHORT |
| 0x5C | 2 | SetDCEClock | USHORT |
| 0x5E | 2 | GetMemoryClock | USHORT |
| 0x60 | 2 | GetEngineClock | USHORT |
| 0x62 | 2 | SetCRTC_UsingDTDTiming | USHORT |
| 0x64 | 2 | ExternalEncoderControl | USHORT |
| 0x66 | 2 | LVTMAOutputControl | USHORT |
| 0x68 | 2 | VRAM_BlockDetectionByStrap | USHORT |
| 0x6A | 2 | MemoryCleanUp | USHORT |
| 0x6C | 2 | ProcessI2cChannelTransaction | USHORT |
| 0x6E | 2 | WriteOneByteToHWAssistedI2C | USHORT |
| 0x70 | 2 | ReadHWAssistedI2CStatus | USHORT |
| 0x72 | 2 | SpeedFanControl | USHORT |
| 0x74 | 2 | PowerConnectorDetection | USHORT |
| 0x76 | 2 | MC_Synchronization | USHORT |
| 0x78 | 2 | ComputeMemoryEnginePLL | USHORT |
| 0x7A | 2 | Gfx_Init | USHORT |
| 0x7C | 2 | VRAM_GetCurrentInfoBlock | USHORT |
| 0x7E | 2 | DynamicMemorySettings | USHORT |
| 0x80 | 2 | MemoryTraining | USHORT |
| 0x82 | 2 | EnableSpreadSpectrumOnPPLL | USHORT |
| 0x84 | 2 | TMDSAOutputControl | USHORT |
| 0x86 | 2 | SetVoltage | USHORT |
| 0x88 | 2 | DAC1OutputControl | USHORT |
| 0x8A | 2 | ReadEfuseValue | USHORT |
| 0x8C | 2 | ComputeMemoryClockParam | USHORT |
| 0x8E | 2 | ClockSource | USHORT |
| 0x90 | 2 | MemoryDeviceInit | USHORT |
| 0x92 | 2 | GetDispObjectInfo | USHORT |
| 0x94 | 2 | DIG1EncoderControl | USHORT |
| 0x96 | 2 | DIG2EncoderControl | USHORT |
| 0x98 | 2 | DIG1TransmitterControl | USHORT |
| 0x9A | 2 | DIG2TransmitterControl | USHORT |
| 0x9C | 2 | ProcessAuxChannelTransaction | USHORT |
| 0x9E | 2 | DPEncoderService | USHORT |
| 0xA0 | 2 | GetVoltageInfo | USHORT |

#### ATOM_MASTER_COMMAND_TABLE

struct, 166 bytes; also named `_ATOM_MASTER_COMMAND_TABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 162 | ListOfCommandTables | ATOM_MASTER_LIST_OF_COMMAND_TABLES |

#### ATOM_TABLE_ATTRIBUTE

struct, 2 bytes; also named `_ATOM_TABLE_ATTRIBUTE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 7:0 | WS_SizeInBytes | USHORT |
| 0x00 | bits 14:8 | PS_SizeInBytes | USHORT |
| 0x00 | bit 15 | UpdatedByUtility | USHORT |

#### ATOM_COMMON_ROM_COMMAND_TABLE_HEADER

struct, 6 bytes; also named `_ATOM_COMMON_ROM_COMMAND_TABLE_HEADER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | CommonHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | TableAttribute | ATOM_TABLE_ATTRIBUTE |

#### ATOM_ADJUST_MEMORY_CLOCK_FREQ

struct, 4 bytes; also named `_ATOM_ADJUST_MEMORY_CLOCK_FREQ`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | ulClockFreq | ULONG |
| 0x00 | bits 30:24 | ulMemoryModuleNumber | ULONG |
| 0x00 | bit 31 | ulPointerReturnFlag | ULONG |

#### COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS

struct, 8 bytes; also named `_COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | ULONG |
| 0x04 | 1 | ucAction | UCHAR |
| 0x05 | 1 | ucReserved | UCHAR |
| 0x06 | 1 | ucFbDiv | UCHAR |
| 0x07 | 1 | ucPostDiv | UCHAR |

#### COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V2

struct, 8 bytes; also named `_COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | ULONG |
| 0x04 | 1 | ucAction | UCHAR |
| 0x05 | 2 | usFbDiv | USHORT |
| 0x07 | 1 | ucPostDiv | UCHAR |

#### ATOM_COMPUTE_CLOCK_FREQ

struct, 4 bytes; also named `_ATOM_COMPUTE_CLOCK_FREQ`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | ulClockFreq | ULONG |
| 0x00 | bits 31:24 | ulComputeClockFlag | ULONG |

#### ATOM_S_MPLL_FB_DIVIDER

struct, 4 bytes; also named `_ATOM_S_MPLL_FB_DIVIDER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usFbDivFrac | USHORT |
| 0x02 | 2 | usFbDiv | USHORT |

#### COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V3

struct, 8 bytes; also named `_COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | (anonymous) | union |
| 0x00 | 4 | ulClock | ATOM_COMPUTE_CLOCK_FREQ |
| 0x00 | 4 | ulClockParams | ULONG |
| 0x00 | 4 | ulFbDiv | ATOM_S_MPLL_FB_DIVIDER |
| 0x04 | 1 | ucRefDiv | UCHAR |
| 0x05 | 1 | ucPostDiv | UCHAR |
| 0x06 | 1 | ucCntlFlag | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |

#### COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4

struct, 4 bytes; also named `_COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | ulClock | ULONG |
| 0x00 | bits 31:24 | ucPostDiv | ULONG |

#### COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V5

struct, 8 bytes; also named `_COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | (anonymous) | union |
| 0x00 | 4 | ulClock | ATOM_COMPUTE_CLOCK_FREQ |
| 0x00 | 4 | ulClockParams | ULONG |
| 0x00 | 4 | ulFbDiv | ATOM_S_MPLL_FB_DIVIDER |
| 0x04 | 1 | ucRefDiv | UCHAR |
| 0x05 | 1 | ucPostDiv | UCHAR |
| 0x06 | 1 | (anonymous) | union |
| 0x06 | 1 | ucCntlFlag | UCHAR |
| 0x06 | 1 | ucInputFlag | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |

#### COMPUTE_GPU_CLOCK_INPUT_PARAMETERS_V1_6

struct, 12 bytes; also named `_COMPUTE_GPU_CLOCK_INPUT_PARAMETERS_V1_6`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | ATOM_COMPUTE_CLOCK_FREQ |
| 0x04 | 8 | ulReserved | ULONG[2] |

#### COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_6

struct, 12 bytes; also named `_COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_6`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4 |
| 0x04 | 4 | ulFbDiv | ATOM_S_MPLL_FB_DIVIDER |
| 0x08 | 1 | ucPllRefDiv | UCHAR |
| 0x09 | 1 | ucPllPostDiv | UCHAR |
| 0x0A | 1 | ucPllCntlFlag | UCHAR |
| 0x0B | 1 | ucReserved | UCHAR |

#### COMPUTE_GPU_CLOCK_INPUT_PARAMETERS_V1_7

struct, 24 bytes; also named `_COMPUTE_GPU_CLOCK_INPUT_PARAMETERS_V1_7`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | ATOM_COMPUTE_CLOCK_FREQ |
| 0x04 | 20 | ulReserved | ULONG[5] |

#### COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_7

struct, 24 bytes; also named `_COMPUTE_GPU_CLOCK_OUTPUT_PARAMETERS_V1_7`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4 |
| 0x04 | 2 | usSclk_fcw_frac | USHORT |
| 0x06 | 2 | usSclk_fcw_int | USHORT |
| 0x08 | 1 | ucSclkPostDiv | UCHAR |
| 0x09 | 1 | ucSclkVcoMode | UCHAR |
| 0x0A | 1 | ucSclkPllRange | UCHAR |
| 0x0B | 1 | ucSscEnable | UCHAR |
| 0x0C | 2 | usSsc_fcw1_frac | USHORT |
| 0x0E | 2 | usSsc_fcw1_int | USHORT |
| 0x10 | 2 | usReserved | USHORT |
| 0x12 | 2 | usPcc_fcw_int | USHORT |
| 0x14 | 2 | usSsc_fcw_slew_frac | USHORT |
| 0x16 | 2 | usPcc_fcw_slew_frac | USHORT |

#### COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_1

struct, 8 bytes; also named `_COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | (anonymous) | union |
| 0x00 | 4 | ulClock | ULONG |
| 0x00 | 4 | ulFbDiv | ATOM_S_MPLL_FB_DIVIDER |
| 0x04 | 1 | ucDllSpeed | UCHAR |
| 0x05 | 1 | ucPostDiv | UCHAR |
| 0x06 | 1 | (anonymous) | union |
| 0x06 | 1 | ucInputFlag | UCHAR |
| 0x06 | 1 | ucPllCntlFlag | UCHAR |
| 0x07 | 1 | ucBWCntl | UCHAR |

#### COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_2

struct, 8 bytes; also named `_COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4 |
| 0x04 | 4 | ulReserved | ULONG |

#### COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_3

struct, 8 bytes; also named `_COMPUTE_MEMORY_CLOCK_PARAM_PARAMETERS_V2_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_V4 |
| 0x04 | 2 | usMclk_fcw_frac | USHORT |
| 0x06 | 2 | usMclk_fcw_int | USHORT |

#### DYNAMICE_MEMORY_SETTINGS_PARAMETER

struct, 12 bytes; also named `_DYNAMICE_MEMORY_SETTINGS_PARAMETER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | ATOM_COMPUTE_CLOCK_FREQ |
| 0x04 | 8 | ulReserved | ULONG[2] |

#### DYNAMICE_ENGINE_SETTINGS_PARAMETER

struct, 12 bytes; also named `_DYNAMICE_ENGINE_SETTINGS_PARAMETER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | ATOM_COMPUTE_CLOCK_FREQ |
| 0x04 | 4 | ulMemoryClock | ULONG |
| 0x08 | 4 | ulReserved | ULONG |

#### DYNAMICE_MC_DPM_SETTINGS_PARAMETER

struct, 12 bytes; also named `_DYNAMICE_MC_DPM_SETTINGS_PARAMETER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClock | ATOM_COMPUTE_CLOCK_FREQ |
| 0x04 | 1 | ucMclkDPMState | UCHAR |
| 0x05 | 3 | ucReserved | UCHAR[3] |
| 0x08 | 4 | ulReserved | ULONG |

#### DYNAMICE_MEMORY_SETTINGS_PARAMETER_V2_1

union, 12 bytes; also named `_DYNAMICE_MEMORY_SETTINGS_PARAMETER_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 12 | asMCReg | DYNAMICE_MEMORY_SETTINGS_PARAMETER |
| 0x00 | 12 | asMCArbReg | DYNAMICE_ENGINE_SETTINGS_PARAMETER |
| 0x00 | 12 | asDPMMCReg | DYNAMICE_MC_DPM_SETTINGS_PARAMETER |

#### SET_ENGINE_CLOCK_PARAMETERS

struct, 4 bytes; also named `_SET_ENGINE_CLOCK_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetEngineClock | ULONG |

#### SET_ENGINE_CLOCK_PS_ALLOCATION

struct, 12 bytes; also named `_SET_ENGINE_CLOCK_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetEngineClock | ULONG |
| 0x04 | 8 | sReserved | COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_PS_ALLOCATION |

#### SET_ENGINE_CLOCK_PS_ALLOCATION_V1_2

struct, 28 bytes; also named `_SET_ENGINE_CLOCK_PS_ALLOCATION_V1_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetEngineClock | ULONG |
| 0x04 | 24 | sReserved | COMPUTE_GPU_CLOCK_INPUT_PARAMETERS_V1_7 |

#### SET_MEMORY_CLOCK_PARAMETERS

struct, 4 bytes; also named `_SET_MEMORY_CLOCK_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetMemoryClock | ULONG |

#### SET_MEMORY_CLOCK_PS_ALLOCATION

struct, 12 bytes; also named `_SET_MEMORY_CLOCK_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetMemoryClock | ULONG |
| 0x04 | 8 | sReserved | COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_PS_ALLOCATION |

#### ASIC_INIT_PARAMETERS

struct, 8 bytes; also named `_ASIC_INIT_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulDefaultEngineClock | ULONG |
| 0x04 | 4 | ulDefaultMemoryClock | ULONG |

#### ASIC_INIT_PS_ALLOCATION

struct, 20 bytes; also named `_ASIC_INIT_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sASICInitClocks | ASIC_INIT_PARAMETERS |
| 0x08 | 12 | sReserved | SET_ENGINE_CLOCK_PS_ALLOCATION |

#### ASIC_INIT_CLOCK_PARAMETERS

struct, 4 bytes; also named `_ASIC_INIT_CLOCK_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | ulClkFreqIn10Khz | ULONG |
| 0x00 | bits 31:24 | ucClkFlag | ULONG |

#### ASIC_INIT_PARAMETERS_V1_2

struct, 8 bytes; also named `_ASIC_INIT_PARAMETERS_V1_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asSclkClock | ASIC_INIT_CLOCK_PARAMETERS |
| 0x04 | 4 | asMemClock | ASIC_INIT_CLOCK_PARAMETERS |

#### ASIC_INIT_PS_ALLOCATION_V1_2

struct, 40 bytes; also named `_ASIC_INIT_PS_ALLOCATION_V1_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sASICInitClocks | ASIC_INIT_PARAMETERS_V1_2 |
| 0x08 | 32 | ulReserved | ULONG[8] |

#### DYNAMIC_CLOCK_GATING_PARAMETERS

struct, 4 bytes; also named `_DYNAMIC_CLOCK_GATING_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucEnable | UCHAR |
| 0x01 | 3 | ucPadding | UCHAR[3] |

#### ENABLE_DISP_POWER_GATING_PARAMETERS_V2_1

struct, 4 bytes; also named `_ENABLE_DISP_POWER_GATING_PARAMETERS_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucDispPipeId | UCHAR |
| 0x01 | 1 | ucEnable | UCHAR |
| 0x02 | 2 | ucPadding | UCHAR[2] |

#### ENABLE_DISP_POWER_GATING_PS_ALLOCATION

struct, 20 bytes; also named `_ENABLE_DISP_POWER_GATING_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucDispPipeId | UCHAR |
| 0x01 | 1 | ucEnable | UCHAR |
| 0x02 | 2 | ucPadding | UCHAR[2] |
| 0x04 | 16 | ulReserved | ULONG[4] |

#### ENABLE_ASIC_STATIC_PWR_MGT_PARAMETERS

struct, 4 bytes; also named `_ENABLE_ASIC_STATIC_PWR_MGT_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucEnable | UCHAR |
| 0x01 | 3 | ucPadding | UCHAR[3] |

#### DAC_LOAD_DETECTION_PARAMETERS

struct, 4 bytes; also named `_DAC_LOAD_DETECTION_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usDeviceID | USHORT |
| 0x02 | 1 | ucDacType | UCHAR |
| 0x03 | 1 | ucMisc | UCHAR |

#### DAC_LOAD_DETECTION_PS_ALLOCATION

struct, 12 bytes; also named `_DAC_LOAD_DETECTION_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sDacload | DAC_LOAD_DETECTION_PARAMETERS |
| 0x04 | 8 | Reserved | ULONG[2] |

#### DAC_ENCODER_CONTROL_PARAMETERS

struct, 4 bytes; also named `_DAC_ENCODER_CONTROL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucDacStandard | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |

#### DIG_ENCODER_CONTROL_PARAMETERS

struct, 8 bytes; also named `_DIG_ENCODER_CONTROL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucConfig | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucEncoderMode | UCHAR |
| 0x05 | 1 | ucLaneNum | UCHAR |
| 0x06 | 2 | ucReserved | UCHAR[2] |

#### ATOM_DIG_ENCODER_CONFIG_V2

struct, 1 bytes; also named `_ATOM_DIG_ENCODER_CONFIG_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bit 0 | ucDPLinkRate | UCHAR |
| 0x00 | bit 1 | ucReserved | UCHAR |
| 0x00 | bit 2 | ucLinkSel | UCHAR |
| 0x00 | bits 4:3 | ucTransmitterSel | UCHAR |
| 0x00 | bits 6:5 | ucReserved1 | UCHAR |

#### DIG_ENCODER_CONTROL_PARAMETERS_V2

struct, 8 bytes; also named `_DIG_ENCODER_CONTROL_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | acConfig | ATOM_DIG_ENCODER_CONFIG_V2 |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucEncoderMode | UCHAR |
| 0x05 | 1 | ucLaneNum | UCHAR |
| 0x06 | 1 | ucStatus | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |

#### ATOM_DIG_ENCODER_CONFIG_V3

struct, 1 bytes; also named `_ATOM_DIG_ENCODER_CONFIG_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bit 0 | ucDPLinkRate | UCHAR |
| 0x00 | bits 3:1 | ucReserved | UCHAR |
| 0x00 | bits 6:4 | ucDigSel | UCHAR |
| 0x00 | bit 7 | ucReserved1 | UCHAR |

#### DIG_ENCODER_CONTROL_PARAMETERS_V3

struct, 8 bytes; also named `_DIG_ENCODER_CONTROL_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | acConfig | ATOM_DIG_ENCODER_CONFIG_V3 |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | (anonymous) | union |
| 0x04 | 1 | ucEncoderMode | UCHAR |
| 0x04 | 1 | ucPanelMode | UCHAR |
| 0x05 | 1 | ucLaneNum | UCHAR |
| 0x06 | 1 | ucBitPerColor | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |

#### ATOM_DIG_ENCODER_CONFIG_V4

struct, 1 bytes; also named `_ATOM_DIG_ENCODER_CONFIG_V4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 1:0 | ucDPLinkRate | UCHAR |
| 0x00 | bits 3:2 | ucReserved | UCHAR |
| 0x00 | bits 6:4 | ucDigSel | UCHAR |
| 0x00 | bit 7 | ucReserved1 | UCHAR |

#### DIG_ENCODER_CONTROL_PARAMETERS_V4

struct, 8 bytes; also named `_DIG_ENCODER_CONTROL_PARAMETERS_V4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | (anonymous) | union |
| 0x02 | 1 | acConfig | ATOM_DIG_ENCODER_CONFIG_V4 |
| 0x02 | 1 | ucConfig | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | (anonymous) | union |
| 0x04 | 1 | ucEncoderMode | UCHAR |
| 0x04 | 1 | ucPanelMode | UCHAR |
| 0x05 | 1 | ucLaneNum | UCHAR |
| 0x06 | 1 | ucBitPerColor | UCHAR |
| 0x07 | 1 | ucHPD_ID | UCHAR |

#### ENCODER_STREAM_SETUP_PARAMETERS_V5

struct, 12 bytes; also named `_ENCODER_STREAM_SETUP_PARAMETERS_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucDigId | UCHAR |
| 0x01 | 1 | ucAction | UCHAR |
| 0x02 | 1 | ucDigMode | UCHAR |
| 0x03 | 1 | ucLaneNum | UCHAR |
| 0x04 | 4 | ulPixelClock | ULONG |
| 0x08 | 1 | ucBitPerColor | UCHAR |
| 0x09 | 1 | ucLinkRateIn270Mhz | UCHAR |
| 0x0A | 2 | ucReserved | UCHAR[2] |

#### ENCODER_LINK_SETUP_PARAMETERS_V5

struct, 12 bytes; also named `_ENCODER_LINK_SETUP_PARAMETERS_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucDigId | UCHAR |
| 0x01 | 1 | ucAction | UCHAR |
| 0x02 | 1 | ucDigMode | UCHAR |
| 0x03 | 1 | ucLaneNum | UCHAR |
| 0x04 | 4 | ulSymClock | ULONG |
| 0x08 | 1 | ucHPDSel | UCHAR |
| 0x09 | 1 | ucDigEncoderSel | UCHAR |
| 0x0A | 2 | ucReserved | UCHAR[2] |

#### DP_PANEL_MODE_SETUP_PARAMETERS_V5

struct, 12 bytes; also named `_DP_PANEL_MODE_SETUP_PARAMETERS_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucDigId | UCHAR |
| 0x01 | 1 | ucAction | UCHAR |
| 0x02 | 1 | ucPanelMode | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |
| 0x04 | 8 | ulReserved | ULONG[2] |

#### ENCODER_GENERIC_CMD_PARAMETERS_V5

struct, 12 bytes; also named `_ENCODER_GENERIC_CMD_PARAMETERS_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucDigId | UCHAR |
| 0x01 | 1 | ucAction | UCHAR |
| 0x02 | 2 | ucReserved | UCHAR[2] |
| 0x04 | 8 | ulReserved | ULONG[2] |

#### DIG_ENCODER_CONTROL_PARAMETERS_V5

union, 12 bytes; also named `_DIG_ENCODER_CONTROL_PARAMETERS_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 12 | asCmdParam | ENCODER_GENERIC_CMD_PARAMETERS_V5 |
| 0x00 | 12 | asStreamParam | ENCODER_STREAM_SETUP_PARAMETERS_V5 |
| 0x00 | 12 | asLinkParam | ENCODER_LINK_SETUP_PARAMETERS_V5 |
| 0x00 | 12 | asDPPanelModeParam | DP_PANEL_MODE_SETUP_PARAMETERS_V5 |

#### ATOM_DP_VS_MODE

struct, 2 bytes; also named `_ATOM_DP_VS_MODE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucLaneSel | UCHAR |
| 0x01 | 1 | ucLaneSet | UCHAR |

#### DIG_TRANSMITTER_CONTROL_PARAMETERS

struct, 8 bytes; also named `_DIG_TRANSMITTER_CONTROL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | (anonymous) | union |
| 0x00 | 2 | usPixelClock | USHORT |
| 0x00 | 2 | usInitInfo | USHORT |
| 0x00 | 2 | asMode | ATOM_DP_VS_MODE |
| 0x02 | 1 | ucConfig | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 4 | ucReserved | UCHAR[4] |

#### ATOM_DIG_TRANSMITTER_CONFIG_V2

struct, 1 bytes; also named `_ATOM_DIG_TRANSMITTER_CONFIG_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bit 0 | fDualLinkConnector | UCHAR |
| 0x00 | bit 1 | fCoherentMode | UCHAR |
| 0x00 | bit 2 | ucLinkSel | UCHAR |
| 0x00 | bit 3 | ucEncoderSel | UCHAR |
| 0x00 | bit 4 | fDPConnector | UCHAR |
| 0x00 | bit 5 | ucReserved | UCHAR |
| 0x00 | bits 7:6 | ucTransmitterSel | UCHAR |

#### DIG_TRANSMITTER_CONTROL_PARAMETERS_V2

struct, 8 bytes; also named `_DIG_TRANSMITTER_CONTROL_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | (anonymous) | union |
| 0x00 | 2 | usPixelClock | USHORT |
| 0x00 | 2 | usInitInfo | USHORT |
| 0x00 | 2 | asMode | ATOM_DP_VS_MODE |
| 0x02 | 1 | acConfig | ATOM_DIG_TRANSMITTER_CONFIG_V2 |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 4 | ucReserved | UCHAR[4] |

#### ATOM_DIG_TRANSMITTER_CONFIG_V3

struct, 1 bytes; also named `_ATOM_DIG_TRANSMITTER_CONFIG_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bit 0 | fDualLinkConnector | UCHAR |
| 0x00 | bit 1 | fCoherentMode | UCHAR |
| 0x00 | bit 2 | ucLinkSel | UCHAR |
| 0x00 | bit 3 | ucEncoderSel | UCHAR |
| 0x00 | bits 5:4 | ucRefClkSource | UCHAR |
| 0x00 | bits 7:6 | ucTransmitterSel | UCHAR |

#### DIG_TRANSMITTER_CONTROL_PARAMETERS_V3

struct, 8 bytes; also named `_DIG_TRANSMITTER_CONTROL_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | (anonymous) | union |
| 0x00 | 2 | usPixelClock | USHORT |
| 0x00 | 2 | usInitInfo | USHORT |
| 0x00 | 2 | asMode | ATOM_DP_VS_MODE |
| 0x02 | 1 | acConfig | ATOM_DIG_TRANSMITTER_CONFIG_V3 |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucLaneNum | UCHAR |
| 0x05 | 3 | ucReserved | UCHAR[3] |

#### ATOM_DP_VS_MODE_V4

struct, 2 bytes; also named `_ATOM_DP_VS_MODE_V4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucLaneSel | UCHAR |
| 0x01 | 1 | (anonymous) | union |
| 0x01 | 1 | ucLaneSet | UCHAR |
| 0x01 | 1 | (anonymous) | struct |
| 0x01 | bits 2:0 | ucVOLTAGE_SWING | UCHAR |
| 0x01 | bits 5:3 | ucPRE_EMPHASIS | UCHAR |
| 0x01 | bits 7:6 | ucPOST_CURSOR2 | UCHAR |

#### ATOM_DIG_TRANSMITTER_CONFIG_V4

struct, 1 bytes; also named `_ATOM_DIG_TRANSMITTER_CONFIG_V4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bit 0 | fDualLinkConnector | UCHAR |
| 0x00 | bit 1 | fCoherentMode | UCHAR |
| 0x00 | bit 2 | ucLinkSel | UCHAR |
| 0x00 | bit 3 | ucEncoderSel | UCHAR |
| 0x00 | bits 5:4 | ucRefClkSource | UCHAR |
| 0x00 | bits 7:6 | ucTransmitterSel | UCHAR |

#### DIG_TRANSMITTER_CONTROL_PARAMETERS_V4

struct, 8 bytes; also named `_DIG_TRANSMITTER_CONTROL_PARAMETERS_V4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | (anonymous) | union |
| 0x00 | 2 | usPixelClock | USHORT |
| 0x00 | 2 | usInitInfo | USHORT |
| 0x00 | 2 | asMode | ATOM_DP_VS_MODE_V4 |
| 0x02 | 1 | (anonymous) | union |
| 0x02 | 1 | acConfig | ATOM_DIG_TRANSMITTER_CONFIG_V4 |
| 0x02 | 1 | ucConfig | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucLaneNum | UCHAR |
| 0x05 | 3 | ucReserved | UCHAR[3] |

#### ATOM_DIG_TRANSMITTER_CONFIG_V5

struct, 1 bytes; also named `_ATOM_DIG_TRANSMITTER_CONFIG_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bit 0 | ucReserved | UCHAR |
| 0x00 | bit 1 | ucCoherentMode | UCHAR |
| 0x00 | bits 3:2 | ucPhyClkSrcId | UCHAR |
| 0x00 | bits 6:4 | ucHPDSel | UCHAR |
| 0x00 | bit 7 | ucReservd1 | UCHAR |

#### DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_5

struct, 12 bytes; also named `_DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSymClock | USHORT |
| 0x02 | 1 | ucPhyId | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucLaneNum | UCHAR |
| 0x05 | 1 | ucConnObjId | UCHAR |
| 0x06 | 1 | ucDigMode | UCHAR |
| 0x07 | 1 | (anonymous) | union |
| 0x07 | 1 | asConfig | ATOM_DIG_TRANSMITTER_CONFIG_V5 |
| 0x07 | 1 | ucConfig | UCHAR |
| 0x08 | 1 | ucDigEncoderSel | UCHAR |
| 0x09 | 1 | ucDPLaneSet | UCHAR |
| 0x0A | 1 | ucReserved | UCHAR |
| 0x0B | 1 | ucReserved1 | UCHAR |

#### DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6

struct, 16 bytes; also named `_DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_6`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucPhyId | UCHAR |
| 0x01 | 1 | ucAction | UCHAR |
| 0x02 | 1 | (anonymous) | union |
| 0x02 | 1 | ucDigMode | UCHAR |
| 0x02 | 1 | ucDPLaneSet | UCHAR |
| 0x03 | 1 | ucLaneNum | UCHAR |
| 0x04 | 4 | ulSymClock | ULONG |
| 0x08 | 1 | ucHPDSel | UCHAR |
| 0x09 | 1 | ucDigEncoderSel | UCHAR |
| 0x0A | 1 | ucConnObjId | UCHAR |
| 0x0B | 1 | ucReserved | UCHAR |
| 0x0C | 4 | ulReserved | ULONG |

#### EXTERNAL_ENCODER_CONTROL_PARAMETERS_V3

struct, 8 bytes; also named `_EXTERNAL_ENCODER_CONTROL_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | (anonymous) | union |
| 0x00 | 2 | usPixelClock | USHORT |
| 0x00 | 2 | usConnectorId | USHORT |
| 0x02 | 1 | ucConfig | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucEncoderMode | UCHAR |
| 0x05 | 1 | ucLaneNum | UCHAR |
| 0x06 | 1 | ucBitPerColor | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |

#### EXTERNAL_ENCODER_CONTROL_PS_ALLOCATION_V3

struct, 16 bytes; also named `_EXTERNAL_ENCODER_CONTROL_PS_ALLOCATION_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sExtEncoder | EXTERNAL_ENCODER_CONTROL_PARAMETERS_V3 |
| 0x08 | 8 | ulReserved | ULONG[2] |

#### DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS

struct, 4 bytes; also named `_DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucAction | UCHAR |
| 0x01 | 3 | aucPadding | UCHAR[3] |

#### LVTMA_OUTPUT_CONTROL_PARAMETERS_V2

struct, 4 bytes; also named `_LVTMA_OUTPUT_CONTROL_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucAction | UCHAR |
| 0x01 | 1 | ucBriLevel | UCHAR |
| 0x02 | 2 | usPwmFreq | USHORT |

#### BLANK_CRTC_PARAMETERS

struct, 8 bytes; also named `_BLANK_CRTC_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucCRTC | UCHAR |
| 0x01 | 1 | ucBlanking | UCHAR |
| 0x02 | 2 | usBlackColorRCr | USHORT |
| 0x04 | 2 | usBlackColorGY | USHORT |
| 0x06 | 2 | usBlackColorBCb | USHORT |

#### ENABLE_CRTC_PARAMETERS

struct, 4 bytes; also named `_ENABLE_CRTC_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucCRTC | UCHAR |
| 0x01 | 1 | ucEnable | UCHAR |
| 0x02 | 2 | ucPadding | UCHAR[2] |

#### SET_CRTC_OVERSCAN_PARAMETERS

struct, 12 bytes; also named `_SET_CRTC_OVERSCAN_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usOverscanRight | USHORT |
| 0x02 | 2 | usOverscanLeft | USHORT |
| 0x04 | 2 | usOverscanBottom | USHORT |
| 0x06 | 2 | usOverscanTop | USHORT |
| 0x08 | 1 | ucCRTC | UCHAR |
| 0x09 | 3 | ucPadding | UCHAR[3] |

#### SET_CRTC_REPLICATION_PARAMETERS

struct, 4 bytes; also named `_SET_CRTC_REPLICATION_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucH_Replication | UCHAR |
| 0x01 | 1 | ucV_Replication | UCHAR |
| 0x02 | 1 | usCRTC | UCHAR |
| 0x03 | 1 | ucPadding | UCHAR |

#### SELECT_CRTC_SOURCE_PARAMETERS

struct, 4 bytes; also named `_SELECT_CRTC_SOURCE_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucCRTC | UCHAR |
| 0x01 | 1 | ucDevice | UCHAR |
| 0x02 | 2 | ucPadding | UCHAR[2] |

#### SELECT_CRTC_SOURCE_PARAMETERS_V2

struct, 4 bytes; also named `_SELECT_CRTC_SOURCE_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucCRTC | UCHAR |
| 0x01 | 1 | ucEncoderID | UCHAR |
| 0x02 | 1 | ucEncodeMode | UCHAR |
| 0x03 | 1 | ucPadding | UCHAR |

#### SELECT_CRTC_SOURCE_PARAMETERS_V3

struct, 4 bytes; also named `_SELECT_CRTC_SOURCE_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucCRTC | UCHAR |
| 0x01 | 1 | ucEncoderID | UCHAR |
| 0x02 | 1 | ucEncodeMode | UCHAR |
| 0x03 | 1 | ucDstBpc | UCHAR |

#### PIXEL_CLOCK_PARAMETERS

struct, 12 bytes; also named `_PIXEL_CLOCK_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 2 | usRefDiv | USHORT |
| 0x04 | 2 | usFbDiv | USHORT |
| 0x06 | 1 | ucPostDiv | UCHAR |
| 0x07 | 1 | ucFracFbDiv | UCHAR |
| 0x08 | 1 | ucPpll | UCHAR |
| 0x09 | 1 | ucRefDivSrc | UCHAR |
| 0x0A | 1 | ucCRTC | UCHAR |
| 0x0B | 1 | ucPadding | UCHAR |

#### PIXEL_CLOCK_PARAMETERS_V2

struct, 12 bytes; also named `_PIXEL_CLOCK_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 2 | usRefDiv | USHORT |
| 0x04 | 2 | usFbDiv | USHORT |
| 0x06 | 1 | ucPostDiv | UCHAR |
| 0x07 | 1 | ucFracFbDiv | UCHAR |
| 0x08 | 1 | ucPpll | UCHAR |
| 0x09 | 1 | ucRefDivSrc | UCHAR |
| 0x0A | 1 | ucCRTC | UCHAR |
| 0x0B | 1 | ucMiscInfo | UCHAR |

#### PIXEL_CLOCK_PARAMETERS_V3

struct, 12 bytes; also named `_PIXEL_CLOCK_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 2 | usRefDiv | USHORT |
| 0x04 | 2 | usFbDiv | USHORT |
| 0x06 | 1 | ucPostDiv | UCHAR |
| 0x07 | 1 | ucFracFbDiv | UCHAR |
| 0x08 | 1 | ucPpll | UCHAR |
| 0x09 | 1 | ucTransmitterId | UCHAR |
| 0x0A | 1 | (anonymous) | union |
| 0x0A | 1 | ucEncoderMode | UCHAR |
| 0x0A | 1 | ucDVOConfig | UCHAR |
| 0x0B | 1 | ucMiscInfo | UCHAR |

#### PIXEL_CLOCK_PARAMETERS_V5

struct, 16 bytes; also named `_PIXEL_CLOCK_PARAMETERS_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucCRTC | UCHAR |
| 0x01 | 1 | (anonymous) | union |
| 0x01 | 1 | ucReserved | UCHAR |
| 0x01 | 1 | ucFracFbDiv | UCHAR |
| 0x02 | 2 | usPixelClock | USHORT |
| 0x04 | 2 | usFbDiv | USHORT |
| 0x06 | 1 | ucPostDiv | UCHAR |
| 0x07 | 1 | ucRefDiv | UCHAR |
| 0x08 | 1 | ucPpll | UCHAR |
| 0x09 | 1 | ucTransmitterID | UCHAR |
| 0x0A | 1 | ucEncoderMode | UCHAR |
| 0x0B | 1 | ucMiscInfo | UCHAR |
| 0x0C | 4 | ulFbDivDecFrac | ULONG |

#### CRTC_PIXEL_CLOCK_FREQ

struct, 4 bytes; also named `_CRTC_PIXEL_CLOCK_FREQ`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | ulPixelClock | ULONG |
| 0x00 | bits 31:24 | ucCRTC | ULONG |

#### PIXEL_CLOCK_PARAMETERS_V6

struct, 16 bytes; also named `_PIXEL_CLOCK_PARAMETERS_V6`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | (anonymous) | union |
| 0x00 | 4 | ulCrtcPclkFreq | CRTC_PIXEL_CLOCK_FREQ |
| 0x00 | 4 | ulDispEngClkFreq | ULONG |
| 0x04 | 2 | usFbDiv | USHORT |
| 0x06 | 1 | ucPostDiv | UCHAR |
| 0x07 | 1 | ucRefDiv | UCHAR |
| 0x08 | 1 | ucPpll | UCHAR |
| 0x09 | 1 | ucTransmitterID | UCHAR |
| 0x0A | 1 | ucEncoderMode | UCHAR |
| 0x0B | 1 | ucMiscInfo | UCHAR |
| 0x0C | 4 | ulFbDivDecFrac | ULONG |

#### GET_DISP_PLL_STATUS_INPUT_PARAMETERS_V2

struct, 12 bytes; also named `_GET_DISP_PLL_STATUS_INPUT_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 12 | sDispClkInput | PIXEL_CLOCK_PARAMETERS_V3 |

#### GET_DISP_PLL_STATUS_OUTPUT_PARAMETERS_V2

struct, 4 bytes; also named `_GET_DISP_PLL_STATUS_OUTPUT_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucStatus | UCHAR |
| 0x01 | 1 | ucRefDivSrc | UCHAR |
| 0x02 | 2 | ucReserved | UCHAR[2] |

#### GET_DISP_PLL_STATUS_INPUT_PARAMETERS_V3

struct, 16 bytes; also named `_GET_DISP_PLL_STATUS_INPUT_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 16 | sDispClkInput | PIXEL_CLOCK_PARAMETERS_V5 |

#### PIXEL_CLOCK_PARAMETERS_V7

struct, 16 bytes; also named `_PIXEL_CLOCK_PARAMETERS_V7`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulPixelClock | ULONG |
| 0x04 | 1 | ucPpll | UCHAR |
| 0x05 | 1 | ucTransmitterID | UCHAR |
| 0x06 | 1 | ucEncoderMode | UCHAR |
| 0x07 | 1 | ucMiscInfo | UCHAR |
| 0x08 | 1 | ucCRTC | UCHAR |
| 0x09 | 1 | ucDeepColorRatio | UCHAR |
| 0x0A | 2 | ucReserved | UCHAR[2] |
| 0x0C | 4 | ulReserved | ULONG |

#### SET_DCE_CLOCK_PARAMETERS_V1_1

struct, 8 bytes; also named `_SET_DCE_CLOCK_PARAMETERS_V1_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulDISPClkFreq | ULONG |
| 0x04 | 1 | ucFlag | UCHAR |
| 0x05 | 1 | ucCrtc | UCHAR |
| 0x06 | 1 | ucPpllId | UCHAR |
| 0x07 | 1 | ucDeepColorRatio | UCHAR |

#### SET_DCE_CLOCK_PS_ALLOCATION_V1_1

struct, 16 bytes; also named `_SET_DCE_CLOCK_PS_ALLOCATION_V1_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | asParam | SET_DCE_CLOCK_PARAMETERS_V1_1 |
| 0x08 | 8 | ulReserved | ULONG[2] |

#### SET_DCE_CLOCK_PARAMETERS_V2_1

struct, 8 bytes; also named `_SET_DCE_CLOCK_PARAMETERS_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulDCEClkFreq | ULONG |
| 0x04 | 1 | ucDCEClkType | UCHAR |
| 0x05 | 1 | ucDCEClkSrc | UCHAR |
| 0x06 | 1 | ucDCEClkFlag | UCHAR |
| 0x07 | 1 | ucCRTC | UCHAR |

#### SET_DCE_CLOCK_PS_ALLOCATION_V2_1

struct, 16 bytes; also named `_SET_DCE_CLOCK_PS_ALLOCATION_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | asParam | SET_DCE_CLOCK_PARAMETERS_V2_1 |
| 0x08 | 8 | ulReserved | ULONG[2] |

#### ADJUST_DISPLAY_PLL_PARAMETERS

struct, 8 bytes; also named `_ADJUST_DISPLAY_PLL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucTransmitterID | UCHAR |
| 0x03 | 1 | ucEncodeMode | UCHAR |
| 0x04 | 1 | (anonymous) | union |
| 0x04 | 1 | ucDVOConfig | UCHAR |
| 0x04 | 1 | ucConfig | UCHAR |
| 0x05 | 3 | ucReserved | UCHAR[3] |

#### ADJUST_DISPLAY_PLL_INPUT_PARAMETERS_V3

struct, 8 bytes; also named `_ADJUST_DISPLAY_PLL_INPUT_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucTransmitterID | UCHAR |
| 0x03 | 1 | ucEncodeMode | UCHAR |
| 0x04 | 1 | ucDispPllConfig | UCHAR |
| 0x05 | 1 | ucExtTransmitterID | UCHAR |
| 0x06 | 2 | ucReserved | UCHAR[2] |

#### ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3

struct, 8 bytes; also named `_ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulDispPllFreq | ULONG |
| 0x04 | 1 | ucRefDiv | UCHAR |
| 0x05 | 1 | ucPostDiv | UCHAR |
| 0x06 | 2 | ucReserved | UCHAR[2] |

#### ADJUST_DISPLAY_PLL_PS_ALLOCATION_V3

struct, 8 bytes; also named `_ADJUST_DISPLAY_PLL_PS_ALLOCATION_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | (anonymous) | union |
| 0x00 | 8 | sInput | ADJUST_DISPLAY_PLL_INPUT_PARAMETERS_V3 |
| 0x00 | 8 | sOutput | ADJUST_DISPLAY_PLL_OUTPUT_PARAMETERS_V3 |

#### ENABLE_YUV_PARAMETERS

struct, 4 bytes; also named `_ENABLE_YUV_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucEnable | UCHAR |
| 0x01 | 1 | ucCRTC | UCHAR |
| 0x02 | 2 | ucPadding | UCHAR[2] |

#### GET_MEMORY_CLOCK_PARAMETERS

struct, 4 bytes; also named `_GET_MEMORY_CLOCK_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulReturnMemoryClock | ULONG |

#### GET_ENGINE_CLOCK_PARAMETERS

struct, 4 bytes; also named `_GET_ENGINE_CLOCK_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulReturnEngineClock | ULONG |

#### READ_EDID_FROM_HW_I2C_DATA_PARAMETERS

struct, 8 bytes; also named `_READ_EDID_FROM_HW_I2C_DATA_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPrescale | USHORT |
| 0x02 | 2 | usVRAMAddress | USHORT |
| 0x04 | 2 | usStatus | USHORT |
| 0x06 | 1 | ucSlaveAddr | UCHAR |
| 0x07 | 1 | ucLineNumber | UCHAR |

#### WRITE_ONE_BYTE_HW_I2C_DATA_PARAMETERS

struct, 8 bytes; also named `_WRITE_ONE_BYTE_HW_I2C_DATA_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPrescale | USHORT |
| 0x02 | 2 | usByteOffset | USHORT |
| 0x04 | 1 | ucData | UCHAR |
| 0x05 | 1 | ucStatus | UCHAR |
| 0x06 | 1 | ucSlaveAddr | UCHAR |
| 0x07 | 1 | ucLineNumber | UCHAR |

#### SET_UP_HW_I2C_DATA_PARAMETERS

struct, 4 bytes; also named `_SET_UP_HW_I2C_DATA_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPrescale | USHORT |
| 0x02 | 1 | ucSlaveAddr | UCHAR |
| 0x03 | 1 | ucLineNumber | UCHAR |

#### POWER_CONNECTOR_DETECTION_PARAMETERS

struct, 4 bytes; also named `_POWER_CONNECTOR_DETECTION_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucPowerConnectorStatus | UCHAR |
| 0x01 | 1 | ucPwrBehaviorId | UCHAR |
| 0x02 | 2 | usPwrBudget | USHORT |

#### POWER_CONNECTOR_DETECTION_PS_ALLOCATION

struct, 12 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucPowerConnectorStatus | UCHAR |
| 0x01 | 1 | ucReserved | UCHAR |
| 0x02 | 2 | usPwrBudget | USHORT |
| 0x04 | 8 | sReserved | WRITE_ONE_BYTE_HW_I2C_DATA_PS_ALLOCATION |

#### ENABLE_LVDS_SS_PARAMETERS

struct, 8 bytes; also named `_ENABLE_LVDS_SS_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSpreadSpectrumPercentage | USHORT |
| 0x02 | 1 | ucSpreadSpectrumType | UCHAR |
| 0x03 | 1 | ucSpreadSpectrumStepSize_Delay | UCHAR |
| 0x04 | 1 | ucEnable | UCHAR |
| 0x05 | 3 | ucPadding | UCHAR[3] |

#### ENABLE_LVDS_SS_PARAMETERS_V2

struct, 8 bytes; also named `_ENABLE_LVDS_SS_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSpreadSpectrumPercentage | USHORT |
| 0x02 | 1 | ucSpreadSpectrumType | UCHAR |
| 0x03 | 1 | ucSpreadSpectrumStep | UCHAR |
| 0x04 | 1 | ucEnable | UCHAR |
| 0x05 | 1 | ucSpreadSpectrumDelay | UCHAR |
| 0x06 | 1 | ucSpreadSpectrumRange | UCHAR |
| 0x07 | 1 | ucPadding | UCHAR |

#### ENABLE_SPREAD_SPECTRUM_ON_PPLL

struct, 8 bytes; also named `_ENABLE_SPREAD_SPECTRUM_ON_PPLL`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSpreadSpectrumPercentage | USHORT |
| 0x02 | 1 | ucSpreadSpectrumType | UCHAR |
| 0x03 | 1 | ucSpreadSpectrumStep | UCHAR |
| 0x04 | 1 | ucEnable | UCHAR |
| 0x05 | 1 | ucSpreadSpectrumDelay | UCHAR |
| 0x06 | 1 | ucSpreadSpectrumRange | UCHAR |
| 0x07 | 1 | ucPpll | UCHAR |

#### ENABLE_SPREAD_SPECTRUM_ON_PPLL_V2

struct, 8 bytes; also named `_ENABLE_SPREAD_SPECTRUM_ON_PPLL_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSpreadSpectrumPercentage | USHORT |
| 0x02 | 1 | ucSpreadSpectrumType | UCHAR |
| 0x03 | 1 | ucEnable | UCHAR |
| 0x04 | 2 | usSpreadSpectrumAmount | USHORT |
| 0x06 | 2 | usSpreadSpectrumStep | USHORT |

#### ENABLE_SPREAD_SPECTRUM_ON_PPLL_V3

struct, 8 bytes; also named `_ENABLE_SPREAD_SPECTRUM_ON_PPLL_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSpreadSpectrumAmountFrac | USHORT |
| 0x02 | 1 | ucSpreadSpectrumType | UCHAR |
| 0x03 | 1 | ucEnable | UCHAR |
| 0x04 | 2 | usSpreadSpectrumAmount | USHORT |
| 0x06 | 2 | usSpreadSpectrumStep | USHORT |

#### SET_PIXEL_CLOCK_PS_ALLOCATION

struct, 20 bytes; also named `_SET_PIXEL_CLOCK_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 12 | sPCLKInput | PIXEL_CLOCK_PARAMETERS |
| 0x0C | 8 | sReserved | ENABLE_SPREAD_SPECTRUM_ON_PPLL |

#### MEMORY_TRAINING_PARAMETERS

struct, 4 bytes; also named `_MEMORY_TRAINING_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetMemoryClock | ULONG |

#### MEMORY_TRAINING_PARAMETERS_V1_2

struct, 4 bytes; also named `_MEMORY_TRAINING_PARAMETERS_V1_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usMemTrainingMode | USHORT |
| 0x02 | 2 | usReserved | USHORT |

#### LVDS_ENCODER_CONTROL_PARAMETERS

struct, 4 bytes; also named `_LVDS_ENCODER_CONTROL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucMisc | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |

#### LVDS_ENCODER_CONTROL_PARAMETERS_V2

struct, 8 bytes; also named `_LVDS_ENCODER_CONTROL_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucMisc | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucTruncate | UCHAR |
| 0x05 | 1 | ucSpatial | UCHAR |
| 0x06 | 1 | ucTemporal | UCHAR |
| 0x07 | 1 | ucFRC | UCHAR |

#### ENABLE_EXTERNAL_TMDS_ENCODER_PARAMETERS

struct, 4 bytes; also named `_ENABLE_EXTERNAL_TMDS_ENCODER_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucEnable | UCHAR |
| 0x01 | 1 | ucMisc | UCHAR |
| 0x02 | 2 | ucPadding | UCHAR[2] |

#### ENABLE_EXTERNAL_TMDS_ENCODER_PS_ALLOCATION

struct, 12 bytes; also named `_ENABLE_EXTERNAL_TMDS_ENCODER_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sXTmdsEncoder | ENABLE_EXTERNAL_TMDS_ENCODER_PARAMETERS |
| 0x04 | 8 | sReserved | WRITE_ONE_BYTE_HW_I2C_DATA_PS_ALLOCATION |

#### ENABLE_EXTERNAL_TMDS_ENCODER_PS_ALLOCATION_V2

struct, 16 bytes; also named `_ENABLE_EXTERNAL_TMDS_ENCODER_PS_ALLOCATION_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sXTmdsEncoder | ENABLE_EXTERNAL_TMDS_ENCODER_PARAMETERS_V2 |
| 0x08 | 8 | sReserved | WRITE_ONE_BYTE_HW_I2C_DATA_PS_ALLOCATION |

#### EXTERNAL_ENCODER_CONTROL_PS_ALLOCATION

struct, 16 bytes; also named `_EXTERNAL_ENCODER_CONTROL_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sDigEncoder | DIG_ENCODER_CONTROL_PARAMETERS |
| 0x08 | 8 | sReserved | WRITE_ONE_BYTE_HW_I2C_DATA_PS_ALLOCATION |

#### DVO_ENCODER_CONTROL_PARAMETERS_V3

struct, 8 bytes; also named `_DVO_ENCODER_CONTROL_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucDVOConfig | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 4 | ucReseved | UCHAR[4] |

#### DVO_ENCODER_CONTROL_PARAMETERS_V1_4

struct, 8 bytes; also named `_DVO_ENCODER_CONTROL_PARAMETERS_V1_4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucDVOConfig | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucBitPerColor | UCHAR |
| 0x05 | 3 | ucReseved | UCHAR[3] |

#### SET_VOLTAGE_PARAMETERS

struct, 4 bytes; also named `_SET_VOLTAGE_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucVoltageMode | UCHAR |
| 0x02 | 1 | ucVoltageIndex | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |

#### SET_VOLTAGE_PARAMETERS_V2

struct, 4 bytes; also named `_SET_VOLTAGE_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucVoltageMode | UCHAR |
| 0x02 | 2 | usVoltageLevel | USHORT |

#### SET_VOLTAGE_PARAMETERS_V1_3

struct, 4 bytes; also named `_SET_VOLTAGE_PARAMETERS_V1_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucVoltageMode | UCHAR |
| 0x02 | 2 | usVoltageLevel | USHORT |

#### SET_VOLTAGE_PS_ALLOCATION

struct, 12 bytes; also named `_SET_VOLTAGE_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sASICSetVoltage | SET_VOLTAGE_PARAMETERS |
| 0x04 | 8 | sReserved | WRITE_ONE_BYTE_HW_I2C_DATA_PS_ALLOCATION |

#### GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_1

struct, 8 bytes; also named `_GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucVoltageMode | UCHAR |
| 0x02 | 2 | usVoltageLevel | USHORT |
| 0x04 | 4 | ulReserved | ULONG |

#### GET_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_1

struct, 8 bytes; also named `_GET_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulVotlageGpioState | ULONG |
| 0x04 | 4 | ulVoltageGPioMask | ULONG |

#### GET_LEAKAGE_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_1

struct, 8 bytes; also named `_GET_LEAKAGE_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltageLevel | USHORT |
| 0x02 | 2 | usVoltageId | USHORT |
| 0x04 | 4 | ulReseved | ULONG |

#### GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_2

struct, 8 bytes; also named `_GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucVoltageMode | UCHAR |
| 0x02 | 2 | usVoltageLevel | USHORT |
| 0x04 | 4 | ulSCLKFreq | ULONG |

#### GET_EVV_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_2

struct, 8 bytes; also named `_GET_EVV_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltageLevel | USHORT |
| 0x02 | 2 | usVoltageId | USHORT |
| 0x04 | 2 | usTDP_Current | USHORT |
| 0x06 | 2 | usTDP_Power | USHORT |

#### GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_3

struct, 20 bytes; also named `_GET_VOLTAGE_INFO_INPUT_PARAMETER_V1_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucVoltageMode | UCHAR |
| 0x02 | 2 | usVoltageLevel | USHORT |
| 0x04 | 4 | ulSCLKFreq | ULONG |
| 0x08 | 12 | ulReserved | ULONG[3] |

#### GET_EVV_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_3

struct, 20 bytes; also named `_GET_EVV_VOLTAGE_INFO_OUTPUT_PARAMETER_V1_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulVoltageLevel | ULONG |
| 0x04 | 16 | ulReserved | ULONG[4] |

#### GET_SMU_CLOCK_INFO_INPUT_PARAMETER_V2_1

struct, 4 bytes; also named `_GET_SMU_CLOCK_INFO_INPUT_PARAMETER_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | ulDfsPllOutputFreq | ULONG |
| 0x00 | bits 31:24 | ucDfsDivider | ULONG |

#### GET_SMU_CLOCK_INFO_OUTPUT_PARAMETER_V2_1

struct, 4 bytes; also named `_GET_SMU_CLOCK_INFO_OUTPUT_PARAMETER_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulDfsOutputFreq | ULONG |

#### TV_ENCODER_CONTROL_PARAMETERS

struct, 4 bytes; also named `_TV_ENCODER_CONTROL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 1 | ucTvStandard | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |

#### TV_ENCODER_CONTROL_PS_ALLOCATION

struct, 12 bytes; also named `_TV_ENCODER_CONTROL_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sTVEncoder | TV_ENCODER_CONTROL_PARAMETERS |
| 0x04 | 8 | sReserved | WRITE_ONE_BYTE_HW_I2C_DATA_PS_ALLOCATION |

### Type aliases defined as macros

These names are used for parameter-space allocations and older table names; each is the same layout as the type it names.

| Name | Same layout as |
|------|----------------|
| COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS_PS_ALLOCATION | COMPUTE_MEMORY_ENGINE_PLL_PARAMETERS |
| DYNAMIC_CLOCK_GATING_PS_ALLOCATION | DYNAMIC_CLOCK_GATING_PARAMETERS |
| ENABLE_ASIC_STATIC_PWR_MGT_PS_ALLOCATION | ENABLE_ASIC_STATIC_PWR_MGT_PARAMETERS |
| DAC_ENCODER_CONTROL_PS_ALLOCATION | DAC_ENCODER_CONTROL_PARAMETERS |
| DIG_ENCODER_CONTROL_PS_ALLOCATION | DIG_ENCODER_CONTROL_PARAMETERS |
| EXTERNAL_ENCODER_CONTROL_PARAMETER | DIG_ENCODER_CONTROL_PARAMETERS |
| DIG_TRANSMITTER_CONTROL_PS_ALLOCATION | DIG_TRANSMITTER_CONTROL_PARAMETERS |
| DIG_TRANSMITTER_CONTROL_PS_ALLOCATION_V1_5 | DIG_TRANSMITTER_CONTROL_PARAMETERS_V1_5 |
| DISPLAY_DEVICE_OUTPUT_CONTROL_PS_ALLOCATION | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| CRT1_OUTPUT_CONTROL_PARAMETERS | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| CRT2_OUTPUT_CONTROL_PARAMETERS | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| CV1_OUTPUT_CONTROL_PARAMETERS | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| TV1_OUTPUT_CONTROL_PARAMETERS | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| DFP1_OUTPUT_CONTROL_PARAMETERS | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| DFP2_OUTPUT_CONTROL_PARAMETERS | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| LCD1_OUTPUT_CONTROL_PARAMETERS | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| DVO_OUTPUT_CONTROL_PARAMETERS | DISPLAY_DEVICE_OUTPUT_CONTROL_PARAMETERS |
| DVO_OUTPUT_CONTROL_PARAMETERS_V3 | DIG_TRANSMITTER_CONTROL_PARAMETERS |
| BLANK_CRTC_PS_ALLOCATION | BLANK_CRTC_PARAMETERS |
| ENABLE_CRTC_PS_ALLOCATION | ENABLE_CRTC_PARAMETERS |
| SET_CRTC_OVERSCAN_PS_ALLOCATION | SET_CRTC_OVERSCAN_PARAMETERS |
| SET_CRTC_REPLICATION_PS_ALLOCATION | SET_CRTC_REPLICATION_PARAMETERS |
| SELECT_CRTC_SOURCE_PS_ALLOCATION | SELECT_CRTC_SOURCE_PARAMETERS |
| PIXEL_CLOCK_PARAMETERS_LAST | PIXEL_CLOCK_PARAMETERS_V2 |
| ADJUST_DISPLAY_PLL_PS_ALLOCATION | ADJUST_DISPLAY_PLL_PARAMETERS |
| ENABLE_YUV_PS_ALLOCATION | ENABLE_YUV_PARAMETERS |
| GET_MEMORY_CLOCK_PS_ALLOCATION | GET_MEMORY_CLOCK_PARAMETERS |
| GET_ENGINE_CLOCK_PS_ALLOCATION | GET_ENGINE_CLOCK_PARAMETERS |
| READ_EDID_FROM_HW_I2C_DATA_PS_ALLOCATION | READ_EDID_FROM_HW_I2C_DATA_PARAMETERS |
| WRITE_ONE_BYTE_HW_I2C_DATA_PS_ALLOCATION | WRITE_ONE_BYTE_HW_I2C_DATA_PARAMETERS |
| SPEED_FAN_CONTROL_PS_ALLOCATION | WRITE_ONE_BYTE_HW_I2C_DATA_PARAMETERS |
| ENABLE_SPREAD_SPECTRUM_ON_PPLL_PS_ALLOCATION | ENABLE_SPREAD_SPECTRUM_ON_PPLL |
| ENABLE_VGA_RENDER_PS_ALLOCATION | SET_PIXEL_CLOCK_PS_ALLOCATION |
| MEMORY_TRAINING_PS_ALLOCATION | MEMORY_TRAINING_PARAMETERS |
| LVDS_ENCODER_CONTROL_PS_ALLOCATION | LVDS_ENCODER_CONTROL_PARAMETERS |
| TMDS1_ENCODER_CONTROL_PARAMETERS | LVDS_ENCODER_CONTROL_PARAMETERS |
| LVDS_ENCODER_CONTROL_PS_ALLOCATION_V2 | LVDS_ENCODER_CONTROL_PARAMETERS_V2 |
| TMDS1_ENCODER_CONTROL_PARAMETERS_V2 | LVDS_ENCODER_CONTROL_PARAMETERS_V2 |
| LVDS_ENCODER_CONTROL_PARAMETERS_V3 | LVDS_ENCODER_CONTROL_PARAMETERS_V2 |
| ENABLE_EXTERNAL_TMDS_ENCODER_PARAMETERS_V2 | LVDS_ENCODER_CONTROL_PARAMETERS_V2 |
| DVO_ENCODER_CONTROL_PS_ALLOCATION_V3 | DVO_ENCODER_CONTROL_PARAMETERS_V3 |
| DVO_ENCODER_CONTROL_PS_ALLOCATION_V1_4 | DVO_ENCODER_CONTROL_PARAMETERS_V1_4 |
| DVO_ENCODER_CONTROL_PARAMETERS_LAST | DVO_ENCODER_CONTROL_PARAMETERS |
| DVO_ENCODER_CONTROL_PS_ALLOCATION_LAST | DVO_ENCODER_CONTROL_PS_ALLOCATION |
