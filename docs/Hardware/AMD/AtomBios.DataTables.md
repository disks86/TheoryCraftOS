# AMD ATOM BIOS: data table structures (legacy atombios)

Generated from `drivers/gpu/drm/amd/include/atombios.h` (Linux 7.4-rc7). All structures are byte-packed (no padding) and little-endian.
Offsets are in bytes from the start of the structure; a bit-field row gives the byte offset of the storage unit it lives in and its bit
range within that unit (counting from bit 0 of the little-endian unit). Nested named structures are listed by type name and described
under their own heading; anonymous nested unions and structures are expanded in place with dotted field names. Rows at the same offset
inside a union are alternatives. See [AtomBios.md](AtomBios.md) for what the tables mean and how they are used.

This file holds the data-table half of the header (master data table, firmware info, object tables, LCD, GPIO/I2C, voltage, VRAM,
integrated system info, spread spectrum, power source and the VESA timing structures). Command table parameters are in
[AtomBios.CommandParams.md](AtomBios.CommandParams.md).

## Structures

#### ATOM_MASTER_LIST_OF_DATA_TABLES

struct, 70 bytes; also named `_ATOM_MASTER_LIST_OF_DATA_TABLES`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | UtilityPipeLine | USHORT |
| 0x02 | 2 | MultimediaCapabilityInfo | USHORT |
| 0x04 | 2 | MultimediaConfigInfo | USHORT |
| 0x06 | 2 | StandardVESA_Timing | USHORT |
| 0x08 | 2 | FirmwareInfo | USHORT |
| 0x0A | 2 | PaletteData | USHORT |
| 0x0C | 2 | LCD_Info | USHORT |
| 0x0E | 2 | DIGTransmitterInfo | USHORT |
| 0x10 | 2 | SMU_Info | USHORT |
| 0x12 | 2 | SupportedDevicesInfo | USHORT |
| 0x14 | 2 | GPIO_I2C_Info | USHORT |
| 0x16 | 2 | VRAM_UsageByFirmware | USHORT |
| 0x18 | 2 | GPIO_Pin_LUT | USHORT |
| 0x1A | 2 | VESA_ToInternalModeLUT | USHORT |
| 0x1C | 2 | GFX_Info | USHORT |
| 0x1E | 2 | PowerPlayInfo | USHORT |
| 0x20 | 2 | GPUVirtualizationInfo | USHORT |
| 0x22 | 2 | SaveRestoreInfo | USHORT |
| 0x24 | 2 | PPLL_SS_Info | USHORT |
| 0x26 | 2 | OemInfo | USHORT |
| 0x28 | 2 | XTMDS_Info | USHORT |
| 0x2A | 2 | MclkSS_Info | USHORT |
| 0x2C | 2 | Object_Header | USHORT |
| 0x2E | 2 | IndirectIOAccess | USHORT |
| 0x30 | 2 | MC_InitParameter | USHORT |
| 0x32 | 2 | ASIC_VDDC_Info | USHORT |
| 0x34 | 2 | ASIC_InternalSS_Info | USHORT |
| 0x36 | 2 | TV_VideoMode | USHORT |
| 0x38 | 2 | VRAM_Info | USHORT |
| 0x3A | 2 | MemoryTrainingInfo | USHORT |
| 0x3C | 2 | IntegratedSystemInfo | USHORT |
| 0x3E | 2 | ASIC_ProfilingInfo | USHORT |
| 0x40 | 2 | VoltageObjectInfo | USHORT |
| 0x42 | 2 | PowerSourceInfo | USHORT |
| 0x44 | 2 | ServiceInfo | USHORT |

#### ATOM_MASTER_DATA_TABLE

struct, 74 bytes; also named `_ATOM_MASTER_DATA_TABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 70 | ListOfDataTables | ATOM_MASTER_LIST_OF_DATA_TABLES |

#### ATOM_MULTIMEDIA_CAPABILITY_INFO

struct, 12 bytes; also named `_ATOM_MULTIMEDIA_CAPABILITY_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulSignature | ULONG |
| 0x08 | 1 | ucI2C_Type | UCHAR |
| 0x09 | 1 | ucTV_OutInfo | UCHAR |
| 0x0A | 1 | ucVideoPortInfo | UCHAR |
| 0x0B | 1 | ucHostPortInfo | UCHAR |

#### ATOM_MULTIMEDIA_CONFIG_INFO

struct, 20 bytes; also named `_ATOM_MULTIMEDIA_CONFIG_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulSignature | ULONG |
| 0x08 | 1 | ucTunerInfo | UCHAR |
| 0x09 | 1 | ucAudioChipInfo | UCHAR |
| 0x0A | 1 | ucProductID | UCHAR |
| 0x0B | 1 | ucMiscInfo1 | UCHAR |
| 0x0C | 1 | ucMiscInfo2 | UCHAR |
| 0x0D | 1 | ucMiscInfo3 | UCHAR |
| 0x0E | 1 | ucMiscInfo4 | UCHAR |
| 0x0F | 1 | ucVideoInput0Info | UCHAR |
| 0x10 | 1 | ucVideoInput1Info | UCHAR |
| 0x11 | 1 | ucVideoInput2Info | UCHAR |
| 0x12 | 1 | ucVideoInput3Info | UCHAR |
| 0x13 | 1 | ucVideoInput4Info | UCHAR |

#### ATOM_FIRMWARE_CAPABILITY

struct, 2 bytes; also named `_ATOM_FIRMWARE_CAPABILITY`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bit 0 | FirmwarePosted | USHORT |
| 0x00 | bit 1 | DualCRTC_Support | USHORT |
| 0x00 | bit 2 | ExtendedDesktopSupport | USHORT |
| 0x00 | bit 3 | MemoryClockSS_Support | USHORT |
| 0x00 | bit 4 | EngineClockSS_Support | USHORT |
| 0x00 | bit 5 | GPUControlsBL | USHORT |
| 0x00 | bit 6 | WMI_SUPPORT | USHORT |
| 0x00 | bit 7 | PPMode_Assigned | USHORT |
| 0x00 | bit 8 | HyperMemory_Support | USHORT |
| 0x00 | bits 12:9 | HyperMemory_Size | USHORT |
| 0x00 | bit 13 | PostWithoutModeSet | USHORT |
| 0x00 | bit 14 | SCL2Redefined | USHORT |
| 0x00 | bit 15 | Reserved | USHORT |

#### ATOM_FIRMWARE_CAPABILITY_ACCESS

union, 2 bytes; also named `_ATOM_FIRMWARE_CAPABILITY_ACCESS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sbfAccess | ATOM_FIRMWARE_CAPABILITY |
| 0x00 | 2 | susAccess | USHORT |

#### ATOM_FIRMWARE_INFO

struct, 89 bytes; also named `_ATOM_FIRMWARE_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulFirmwareRevision | ULONG |
| 0x08 | 4 | ulDefaultEngineClock | ULONG |
| 0x0C | 4 | ulDefaultMemoryClock | ULONG |
| 0x10 | 4 | ulDriverTargetEngineClock | ULONG |
| 0x14 | 4 | ulDriverTargetMemoryClock | ULONG |
| 0x18 | 4 | ulMaxEngineClockPLL_Output | ULONG |
| 0x1C | 4 | ulMaxMemoryClockPLL_Output | ULONG |
| 0x20 | 4 | ulMaxPixelClockPLL_Output | ULONG |
| 0x24 | 4 | ulASICMaxEngineClock | ULONG |
| 0x28 | 4 | ulASICMaxMemoryClock | ULONG |
| 0x2C | 1 | ucASICMaxTemperature | UCHAR |
| 0x2D | 3 | ucPadding | UCHAR[3] |
| 0x30 | 12 | aulReservedForBIOS | ULONG[3] |
| 0x3C | 2 | usMinEngineClockPLL_Input | USHORT |
| 0x3E | 2 | usMaxEngineClockPLL_Input | USHORT |
| 0x40 | 2 | usMinEngineClockPLL_Output | USHORT |
| 0x42 | 2 | usMinMemoryClockPLL_Input | USHORT |
| 0x44 | 2 | usMaxMemoryClockPLL_Input | USHORT |
| 0x46 | 2 | usMinMemoryClockPLL_Output | USHORT |
| 0x48 | 2 | usMaxPixelClock | USHORT |
| 0x4A | 2 | usMinPixelClockPLL_Input | USHORT |
| 0x4C | 2 | usMaxPixelClockPLL_Input | USHORT |
| 0x4E | 2 | usMinPixelClockPLL_Output | USHORT |
| 0x50 | 2 | usFirmwareCapability | ATOM_FIRMWARE_CAPABILITY_ACCESS |
| 0x52 | 2 | usReferenceClock | USHORT |
| 0x54 | 2 | usPM_RTS_Location | USHORT |
| 0x56 | 1 | ucPM_RTS_StreamSize | UCHAR |
| 0x57 | 1 | ucDesign_ID | UCHAR |
| 0x58 | 1 | ucMemoryModule_ID | UCHAR |

#### ATOM_FIRMWARE_INFO_V1_2

struct, 89 bytes; also named `_ATOM_FIRMWARE_INFO_V1_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulFirmwareRevision | ULONG |
| 0x08 | 4 | ulDefaultEngineClock | ULONG |
| 0x0C | 4 | ulDefaultMemoryClock | ULONG |
| 0x10 | 4 | ulDriverTargetEngineClock | ULONG |
| 0x14 | 4 | ulDriverTargetMemoryClock | ULONG |
| 0x18 | 4 | ulMaxEngineClockPLL_Output | ULONG |
| 0x1C | 4 | ulMaxMemoryClockPLL_Output | ULONG |
| 0x20 | 4 | ulMaxPixelClockPLL_Output | ULONG |
| 0x24 | 4 | ulASICMaxEngineClock | ULONG |
| 0x28 | 4 | ulASICMaxMemoryClock | ULONG |
| 0x2C | 1 | ucASICMaxTemperature | UCHAR |
| 0x2D | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x2E | 2 | ucPadding | UCHAR[2] |
| 0x30 | 8 | aulReservedForBIOS | ULONG[2] |
| 0x38 | 4 | ulMinPixelClockPLL_Output | ULONG |
| 0x3C | 2 | usMinEngineClockPLL_Input | USHORT |
| 0x3E | 2 | usMaxEngineClockPLL_Input | USHORT |
| 0x40 | 2 | usMinEngineClockPLL_Output | USHORT |
| 0x42 | 2 | usMinMemoryClockPLL_Input | USHORT |
| 0x44 | 2 | usMaxMemoryClockPLL_Input | USHORT |
| 0x46 | 2 | usMinMemoryClockPLL_Output | USHORT |
| 0x48 | 2 | usMaxPixelClock | USHORT |
| 0x4A | 2 | usMinPixelClockPLL_Input | USHORT |
| 0x4C | 2 | usMaxPixelClockPLL_Input | USHORT |
| 0x4E | 2 | usMinPixelClockPLL_Output | USHORT |
| 0x50 | 2 | usFirmwareCapability | ATOM_FIRMWARE_CAPABILITY_ACCESS |
| 0x52 | 2 | usReferenceClock | USHORT |
| 0x54 | 2 | usPM_RTS_Location | USHORT |
| 0x56 | 1 | ucPM_RTS_StreamSize | UCHAR |
| 0x57 | 1 | ucDesign_ID | UCHAR |
| 0x58 | 1 | ucMemoryModule_ID | UCHAR |

#### ATOM_FIRMWARE_INFO_V1_3

struct, 89 bytes; also named `_ATOM_FIRMWARE_INFO_V1_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulFirmwareRevision | ULONG |
| 0x08 | 4 | ulDefaultEngineClock | ULONG |
| 0x0C | 4 | ulDefaultMemoryClock | ULONG |
| 0x10 | 4 | ulDriverTargetEngineClock | ULONG |
| 0x14 | 4 | ulDriverTargetMemoryClock | ULONG |
| 0x18 | 4 | ulMaxEngineClockPLL_Output | ULONG |
| 0x1C | 4 | ulMaxMemoryClockPLL_Output | ULONG |
| 0x20 | 4 | ulMaxPixelClockPLL_Output | ULONG |
| 0x24 | 4 | ulASICMaxEngineClock | ULONG |
| 0x28 | 4 | ulASICMaxMemoryClock | ULONG |
| 0x2C | 1 | ucASICMaxTemperature | UCHAR |
| 0x2D | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x2E | 2 | ucPadding | UCHAR[2] |
| 0x30 | 4 | aulReservedForBIOS | ULONG |
| 0x34 | 4 | ul3DAccelerationEngineClock | ULONG |
| 0x38 | 4 | ulMinPixelClockPLL_Output | ULONG |
| 0x3C | 2 | usMinEngineClockPLL_Input | USHORT |
| 0x3E | 2 | usMaxEngineClockPLL_Input | USHORT |
| 0x40 | 2 | usMinEngineClockPLL_Output | USHORT |
| 0x42 | 2 | usMinMemoryClockPLL_Input | USHORT |
| 0x44 | 2 | usMaxMemoryClockPLL_Input | USHORT |
| 0x46 | 2 | usMinMemoryClockPLL_Output | USHORT |
| 0x48 | 2 | usMaxPixelClock | USHORT |
| 0x4A | 2 | usMinPixelClockPLL_Input | USHORT |
| 0x4C | 2 | usMaxPixelClockPLL_Input | USHORT |
| 0x4E | 2 | usMinPixelClockPLL_Output | USHORT |
| 0x50 | 2 | usFirmwareCapability | ATOM_FIRMWARE_CAPABILITY_ACCESS |
| 0x52 | 2 | usReferenceClock | USHORT |
| 0x54 | 2 | usPM_RTS_Location | USHORT |
| 0x56 | 1 | ucPM_RTS_StreamSize | UCHAR |
| 0x57 | 1 | ucDesign_ID | UCHAR |
| 0x58 | 1 | ucMemoryModule_ID | UCHAR |

#### ATOM_FIRMWARE_INFO_V1_4

struct, 89 bytes; also named `_ATOM_FIRMWARE_INFO_V1_4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulFirmwareRevision | ULONG |
| 0x08 | 4 | ulDefaultEngineClock | ULONG |
| 0x0C | 4 | ulDefaultMemoryClock | ULONG |
| 0x10 | 4 | ulDriverTargetEngineClock | ULONG |
| 0x14 | 4 | ulDriverTargetMemoryClock | ULONG |
| 0x18 | 4 | ulMaxEngineClockPLL_Output | ULONG |
| 0x1C | 4 | ulMaxMemoryClockPLL_Output | ULONG |
| 0x20 | 4 | ulMaxPixelClockPLL_Output | ULONG |
| 0x24 | 4 | ulASICMaxEngineClock | ULONG |
| 0x28 | 4 | ulASICMaxMemoryClock | ULONG |
| 0x2C | 1 | ucASICMaxTemperature | UCHAR |
| 0x2D | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x2E | 2 | usBootUpVDDCVoltage | USHORT |
| 0x30 | 2 | usLcdMinPixelClockPLL_Output | USHORT |
| 0x32 | 2 | usLcdMaxPixelClockPLL_Output | USHORT |
| 0x34 | 4 | ul3DAccelerationEngineClock | ULONG |
| 0x38 | 4 | ulMinPixelClockPLL_Output | ULONG |
| 0x3C | 2 | usMinEngineClockPLL_Input | USHORT |
| 0x3E | 2 | usMaxEngineClockPLL_Input | USHORT |
| 0x40 | 2 | usMinEngineClockPLL_Output | USHORT |
| 0x42 | 2 | usMinMemoryClockPLL_Input | USHORT |
| 0x44 | 2 | usMaxMemoryClockPLL_Input | USHORT |
| 0x46 | 2 | usMinMemoryClockPLL_Output | USHORT |
| 0x48 | 2 | usMaxPixelClock | USHORT |
| 0x4A | 2 | usMinPixelClockPLL_Input | USHORT |
| 0x4C | 2 | usMaxPixelClockPLL_Input | USHORT |
| 0x4E | 2 | usMinPixelClockPLL_Output | USHORT |
| 0x50 | 2 | usFirmwareCapability | ATOM_FIRMWARE_CAPABILITY_ACCESS |
| 0x52 | 2 | usReferenceClock | USHORT |
| 0x54 | 2 | usPM_RTS_Location | USHORT |
| 0x56 | 1 | ucPM_RTS_StreamSize | UCHAR |
| 0x57 | 1 | ucDesign_ID | UCHAR |
| 0x58 | 1 | ucMemoryModule_ID | UCHAR |

#### ATOM_FIRMWARE_INFO_V2_1

struct, 92 bytes; also named `_ATOM_FIRMWARE_INFO_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulFirmwareRevision | ULONG |
| 0x08 | 4 | ulDefaultEngineClock | ULONG |
| 0x0C | 4 | ulDefaultMemoryClock | ULONG |
| 0x10 | 4 | ulReserved1 | ULONG |
| 0x14 | 4 | ulReserved2 | ULONG |
| 0x18 | 4 | ulMaxEngineClockPLL_Output | ULONG |
| 0x1C | 4 | ulMaxMemoryClockPLL_Output | ULONG |
| 0x20 | 4 | ulMaxPixelClockPLL_Output | ULONG |
| 0x24 | 4 | ulBinaryAlteredInfo | ULONG |
| 0x28 | 4 | ulDefaultDispEngineClkFreq | ULONG |
| 0x2C | 1 | ucReserved1 | UCHAR |
| 0x2D | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x2E | 2 | usBootUpVDDCVoltage | USHORT |
| 0x30 | 2 | usLcdMinPixelClockPLL_Output | USHORT |
| 0x32 | 2 | usLcdMaxPixelClockPLL_Output | USHORT |
| 0x34 | 4 | ulReserved4 | ULONG |
| 0x38 | 4 | ulMinPixelClockPLL_Output | ULONG |
| 0x3C | 2 | usMinEngineClockPLL_Input | USHORT |
| 0x3E | 2 | usMaxEngineClockPLL_Input | USHORT |
| 0x40 | 2 | usMinEngineClockPLL_Output | USHORT |
| 0x42 | 2 | usMinMemoryClockPLL_Input | USHORT |
| 0x44 | 2 | usMaxMemoryClockPLL_Input | USHORT |
| 0x46 | 2 | usMinMemoryClockPLL_Output | USHORT |
| 0x48 | 2 | usMaxPixelClock | USHORT |
| 0x4A | 2 | usMinPixelClockPLL_Input | USHORT |
| 0x4C | 2 | usMaxPixelClockPLL_Input | USHORT |
| 0x4E | 2 | usMinPixelClockPLL_Output | USHORT |
| 0x50 | 2 | usFirmwareCapability | ATOM_FIRMWARE_CAPABILITY_ACCESS |
| 0x52 | 2 | usCoreReferenceClock | USHORT |
| 0x54 | 2 | usMemoryReferenceClock | USHORT |
| 0x56 | 2 | usUniphyDPModeExtClkFreq | USHORT |
| 0x58 | 1 | ucMemoryModule_ID | UCHAR |
| 0x59 | 3 | ucReserved4 | UCHAR[3] |

#### PRODUCT_BRANDING

struct, 1 bytes; also named `_PRODUCT_BRANDING`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 1:0 | ucEMBEDDED_CAP | UCHAR |
| 0x00 | bits 3:2 | ucReserved | UCHAR |
| 0x00 | bits 7:4 | ucBRANDING_ID | UCHAR |

#### ATOM_FIRMWARE_INFO_V2_2

struct, 108 bytes; also named `_ATOM_FIRMWARE_INFO_V2_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulFirmwareRevision | ULONG |
| 0x08 | 4 | ulDefaultEngineClock | ULONG |
| 0x0C | 4 | ulDefaultMemoryClock | ULONG |
| 0x10 | 4 | ulSPLL_OutputFreq | ULONG |
| 0x14 | 4 | ulGPUPLL_OutputFreq | ULONG |
| 0x18 | 4 | ulReserved1 | ULONG |
| 0x1C | 4 | ulReserved2 | ULONG |
| 0x20 | 4 | ulMaxPixelClockPLL_Output | ULONG |
| 0x24 | 4 | ulBinaryAlteredInfo | ULONG |
| 0x28 | 4 | ulDefaultDispEngineClkFreq | ULONG |
| 0x2C | 1 | ucReserved3 | UCHAR |
| 0x2D | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x2E | 2 | usBootUpVDDCVoltage | USHORT |
| 0x30 | 2 | usLcdMinPixelClockPLL_Output | USHORT |
| 0x32 | 2 | usLcdMaxPixelClockPLL_Output | USHORT |
| 0x34 | 4 | ulReserved4 | ULONG |
| 0x38 | 4 | ulMinPixelClockPLL_Output | ULONG |
| 0x3C | 1 | ucRemoteDisplayConfig | UCHAR |
| 0x3D | 3 | ucReserved5 | UCHAR[3] |
| 0x40 | 4 | ulReserved6 | ULONG |
| 0x44 | 4 | ulReserved7 | ULONG |
| 0x48 | 2 | usReserved11 | USHORT |
| 0x4A | 2 | usMinPixelClockPLL_Input | USHORT |
| 0x4C | 2 | usMaxPixelClockPLL_Input | USHORT |
| 0x4E | 2 | usBootUpVDDCIVoltage | USHORT |
| 0x50 | 2 | usFirmwareCapability | ATOM_FIRMWARE_CAPABILITY_ACCESS |
| 0x52 | 2 | usCoreReferenceClock | USHORT |
| 0x54 | 2 | usMemoryReferenceClock | USHORT |
| 0x56 | 2 | usUniphyDPModeExtClkFreq | USHORT |
| 0x58 | 1 | ucMemoryModule_ID | UCHAR |
| 0x59 | 1 | ucCoolingSolution_ID | UCHAR |
| 0x5A | 1 | ucProductBranding | PRODUCT_BRANDING |
| 0x5B | 1 | ucReserved9 | UCHAR |
| 0x5C | 2 | usBootUpMVDDCVoltage | USHORT |
| 0x5E | 2 | usBootUpVDDGFXVoltage | USHORT |
| 0x60 | 12 | ulReserved10 | ULONG[3] |

#### ATOM_INTEGRATED_SYSTEM_INFO

struct, 56 bytes; also named `_ATOM_INTEGRATED_SYSTEM_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulBootUpEngineClock | ULONG |
| 0x08 | 4 | ulBootUpMemoryClock | ULONG |
| 0x0C | 4 | ulMaxSystemMemoryClock | ULONG |
| 0x10 | 4 | ulMinSystemMemoryClock | ULONG |
| 0x14 | 1 | ucNumberOfCyclesInPeriodHi | UCHAR |
| 0x15 | 1 | ucLCDTimingSel | UCHAR |
| 0x16 | 2 | usReserved1 | USHORT |
| 0x18 | 2 | usInterNBVoltageLow | USHORT |
| 0x1A | 2 | usInterNBVoltageHigh | USHORT |
| 0x1C | 8 | ulReserved | ULONG[2] |
| 0x24 | 2 | usFSBClock | USHORT |
| 0x26 | 2 | usCapabilityFlag | USHORT |
| 0x28 | 2 | usPCIENBCfgReg7 | USHORT |
| 0x2A | 2 | usK8MemoryClock | USHORT |
| 0x2C | 2 | usK8SyncStartDelay | USHORT |
| 0x2E | 2 | usK8DataReturnTime | USHORT |
| 0x30 | 1 | ucMaxNBVoltage | UCHAR |
| 0x31 | 1 | ucMinNBVoltage | UCHAR |
| 0x32 | 1 | ucMemoryType | UCHAR |
| 0x33 | 1 | ucNumberOfCyclesInPeriod | UCHAR |
| 0x34 | 1 | ucStartingPWM_HighTime | UCHAR |
| 0x35 | 1 | ucHTLinkWidth | UCHAR |
| 0x36 | 1 | ucMaxNBVoltageHigh | UCHAR |
| 0x37 | 1 | ucMinNBVoltageHigh | UCHAR |

#### ATOM_INTEGRATED_SYSTEM_INFO_V2

struct, 512 bytes; also named `_ATOM_INTEGRATED_SYSTEM_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulBootUpEngineClock | ULONG |
| 0x08 | 8 | ulReserved1 | ULONG[2] |
| 0x10 | 4 | ulBootUpUMAClock | ULONG |
| 0x14 | 4 | ulBootUpSidePortClock | ULONG |
| 0x18 | 4 | ulMinSidePortClock | ULONG |
| 0x1C | 24 | ulReserved2 | ULONG[6] |
| 0x34 | 4 | ulSystemConfig | ULONG |
| 0x38 | 4 | ulBootUpReqDisplayVector | ULONG |
| 0x3C | 4 | ulOtherDisplayMisc | ULONG |
| 0x40 | 4 | ulDDISlot1Config | ULONG |
| 0x44 | 4 | ulDDISlot2Config | ULONG |
| 0x48 | 1 | ucMemoryType | UCHAR |
| 0x49 | 1 | ucUMAChannelNumber | UCHAR |
| 0x4A | 1 | ucDockingPinBit | UCHAR |
| 0x4B | 1 | ucDockingPinPolarity | UCHAR |
| 0x4C | 4 | ulDockingPinCFGInfo | ULONG |
| 0x50 | 4 | ulCPUCapInfo | ULONG |
| 0x54 | 2 | usNumberOfCyclesInPeriod | USHORT |
| 0x56 | 2 | usMaxNBVoltage | USHORT |
| 0x58 | 2 | usMinNBVoltage | USHORT |
| 0x5A | 2 | usBootUpNBVoltage | USHORT |
| 0x5C | 4 | ulHTLinkFreq | ULONG |
| 0x60 | 2 | usMinHTLinkWidth | USHORT |
| 0x62 | 2 | usMaxHTLinkWidth | USHORT |
| 0x64 | 2 | usUMASyncStartDelay | USHORT |
| 0x66 | 2 | usUMADataReturnTime | USHORT |
| 0x68 | 2 | usLinkStatusZeroTime | USHORT |
| 0x6A | 2 | usDACEfuse | USHORT |
| 0x6C | 4 | ulHighVoltageHTLinkFreq | ULONG |
| 0x70 | 4 | ulLowVoltageHTLinkFreq | ULONG |
| 0x74 | 2 | usMaxUpStreamHTLinkWidth | USHORT |
| 0x76 | 2 | usMaxDownStreamHTLinkWidth | USHORT |
| 0x78 | 2 | usMinUpStreamHTLinkWidth | USHORT |
| 0x7A | 2 | usMinDownStreamHTLinkWidth | USHORT |
| 0x7C | 2 | usFirmwareVersion | USHORT |
| 0x7E | 2 | usFullT0Time | USHORT |
| 0x80 | 384 | ulReserved3 | ULONG[96] |

#### ATOM_INTEGRATED_SYSTEM_INFO_V5

struct, 524 bytes; also named `_ATOM_INTEGRATED_SYSTEM_INFO_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulBootUpEngineClock | ULONG |
| 0x08 | 4 | ulDentistVCOFreq | ULONG |
| 0x0C | 4 | ulLClockFreq | ULONG |
| 0x10 | 4 | ulBootUpUMAClock | ULONG |
| 0x14 | 32 | ulReserved1 | ULONG[8] |
| 0x34 | 4 | ulBootUpReqDisplayVector | ULONG |
| 0x38 | 4 | ulOtherDisplayMisc | ULONG |
| 0x3C | 16 | ulReserved2 | ULONG[4] |
| 0x4C | 4 | ulSystemConfig | ULONG |
| 0x50 | 4 | ulCPUCapInfo | ULONG |
| 0x54 | 2 | usMaxNBVoltage | USHORT |
| 0x56 | 2 | usMinNBVoltage | USHORT |
| 0x58 | 2 | usBootUpNBVoltage | USHORT |
| 0x5A | 1 | ucHtcTmpLmt | UCHAR |
| 0x5B | 1 | ucTjOffset | UCHAR |
| 0x5C | 16 | ulReserved3 | ULONG[4] |
| 0x6C | 4 | ulDDISlot1Config | ULONG |
| 0x70 | 4 | ulDDISlot2Config | ULONG |
| 0x74 | 4 | ulDDISlot3Config | ULONG |
| 0x78 | 4 | ulDDISlot4Config | ULONG |
| 0x7C | 16 | ulReserved4 | ULONG[4] |
| 0x8C | 1 | ucMemoryType | UCHAR |
| 0x8D | 1 | ucUMAChannelNumber | UCHAR |
| 0x8E | 2 | usReserved | USHORT |
| 0x90 | 16 | ulReserved5 | ULONG[4] |
| 0xA0 | 40 | ulCSR_M3_ARB_CNTL_DEFAULT | ULONG[10] |
| 0xC8 | 40 | ulCSR_M3_ARB_CNTL_UVD | ULONG[10] |
| 0xF0 | 40 | ulCSR_M3_ARB_CNTL_FS3D | ULONG[10] |
| 0x118 | 244 | ulReserved6 | ULONG[61] |

#### ATOM_GPU_VIRTUALIZATION_INFO_V2_1

struct, 48 bytes; also named `_ATOM_GPU_VIRTUALIZATION_INFO_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulMCUcodeRomStartAddr | ULONG |
| 0x08 | 4 | ulMCUcodeLength | ULONG |
| 0x0C | 4 | ulSMCUcodeRomStartAddr | ULONG |
| 0x10 | 4 | ulSMCUcodeLength | ULONG |
| 0x14 | 4 | ulRLCVUcodeRomStartAddr | ULONG |
| 0x18 | 4 | ulRLCVUcodeLength | ULONG |
| 0x1C | 4 | ulTOCUcodeStartAddr | ULONG |
| 0x20 | 4 | ulTOCUcodeLength | ULONG |
| 0x24 | 4 | ulSMCPatchTableStartAddr | ULONG |
| 0x28 | 4 | ulSmcPatchTableLength | ULONG |
| 0x2C | 4 | ulSystemFlag | ULONG |

#### ATOM_I2C_ID_CONFIG

struct, 1 bytes; also named `_ATOM_I2C_ID_CONFIG`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 3:0 | bfI2C_LineMux | UCHAR |
| 0x00 | bits 6:4 | bfHW_EngineID | UCHAR |
| 0x00 | bit 7 | bfHW_Capable | UCHAR |

#### ATOM_I2C_ID_CONFIG_ACCESS

union, 1 bytes; also named `_ATOM_I2C_ID_CONFIG_ACCESS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | sbfAccess | ATOM_I2C_ID_CONFIG |
| 0x00 | 1 | ucAccess | UCHAR |

#### ATOM_GPIO_I2C_ASSIGMENT

struct, 27 bytes; also named `_ATOM_GPIO_I2C_ASSIGMENT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usClkMaskRegisterIndex | USHORT |
| 0x02 | 2 | usClkEnRegisterIndex | USHORT |
| 0x04 | 2 | usClkY_RegisterIndex | USHORT |
| 0x06 | 2 | usClkA_RegisterIndex | USHORT |
| 0x08 | 2 | usDataMaskRegisterIndex | USHORT |
| 0x0A | 2 | usDataEnRegisterIndex | USHORT |
| 0x0C | 2 | usDataY_RegisterIndex | USHORT |
| 0x0E | 2 | usDataA_RegisterIndex | USHORT |
| 0x10 | 1 | sucI2cId | ATOM_I2C_ID_CONFIG_ACCESS |
| 0x11 | 1 | ucClkMaskShift | UCHAR |
| 0x12 | 1 | ucClkEnShift | UCHAR |
| 0x13 | 1 | ucClkY_Shift | UCHAR |
| 0x14 | 1 | ucClkA_Shift | UCHAR |
| 0x15 | 1 | ucDataMaskShift | UCHAR |
| 0x16 | 1 | ucDataEnShift | UCHAR |
| 0x17 | 1 | ucDataY_Shift | UCHAR |
| 0x18 | 1 | ucDataA_Shift | UCHAR |
| 0x19 | 1 | ucReserved1 | UCHAR |
| 0x1A | 1 | ucReserved2 | UCHAR |

#### ATOM_GPIO_I2C_INFO

struct, 436 bytes; also named `_ATOM_GPIO_I2C_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 432 | asGPIO_Info | ATOM_GPIO_I2C_ASSIGMENT[ATOM_MAX_SUPPORTED_DEVICE = 16] |

#### ATOM_MODE_MISC_INFO

struct, 2 bytes; also named `_ATOM_MODE_MISC_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bit 0 | HorizontalCutOff | USHORT |
| 0x00 | bit 1 | HSyncPolarity | USHORT |
| 0x00 | bit 2 | VSyncPolarity | USHORT |
| 0x00 | bit 3 | VerticalCutOff | USHORT |
| 0x00 | bit 4 | H_ReplicationBy2 | USHORT |
| 0x00 | bit 5 | V_ReplicationBy2 | USHORT |
| 0x00 | bit 6 | CompositeSync | USHORT |
| 0x00 | bit 7 | Interlace | USHORT |
| 0x00 | bit 8 | DoubleClock | USHORT |
| 0x00 | bit 9 | RGB888 | USHORT |
| 0x00 | bits 15:10 | Reserved | USHORT |

#### ATOM_MODE_MISC_INFO_ACCESS

union, 2 bytes; also named `_ATOM_MODE_MISC_INFO_ACCESS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sbfAccess | ATOM_MODE_MISC_INFO |
| 0x00 | 2 | usAccess | USHORT |

#### SET_CRTC_USING_DTD_TIMING_PARAMETERS

struct, 24 bytes; also named `_SET_CRTC_USING_DTD_TIMING_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usH_Size | USHORT |
| 0x02 | 2 | usH_Blanking_Time | USHORT |
| 0x04 | 2 | usV_Size | USHORT |
| 0x06 | 2 | usV_Blanking_Time | USHORT |
| 0x08 | 2 | usH_SyncOffset | USHORT |
| 0x0A | 2 | usH_SyncWidth | USHORT |
| 0x0C | 2 | usV_SyncOffset | USHORT |
| 0x0E | 2 | usV_SyncWidth | USHORT |
| 0x10 | 2 | susModeMiscInfo | ATOM_MODE_MISC_INFO_ACCESS |
| 0x12 | 1 | ucH_Border | UCHAR |
| 0x13 | 1 | ucV_Border | UCHAR |
| 0x14 | 1 | ucCRTC | UCHAR |
| 0x15 | 3 | ucPadding | UCHAR[3] |

#### SET_CRTC_TIMING_PARAMETERS

struct, 24 bytes; also named `_SET_CRTC_TIMING_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usH_Total | USHORT |
| 0x02 | 2 | usH_Disp | USHORT |
| 0x04 | 2 | usH_SyncStart | USHORT |
| 0x06 | 2 | usH_SyncWidth | USHORT |
| 0x08 | 2 | usV_Total | USHORT |
| 0x0A | 2 | usV_Disp | USHORT |
| 0x0C | 2 | usV_SyncStart | USHORT |
| 0x0E | 2 | usV_SyncWidth | USHORT |
| 0x10 | 2 | susModeMiscInfo | ATOM_MODE_MISC_INFO_ACCESS |
| 0x12 | 1 | ucCRTC | UCHAR |
| 0x13 | 1 | ucOverscanRight | UCHAR |
| 0x14 | 1 | ucOverscanLeft | UCHAR |
| 0x15 | 1 | ucOverscanBottom | UCHAR |
| 0x16 | 1 | ucOverscanTop | UCHAR |
| 0x17 | 1 | ucReserved | UCHAR |

#### ATOM_MODE_TIMING

struct, 32 bytes; also named `_ATOM_MODE_TIMING`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usCRTC_H_Total | USHORT |
| 0x02 | 2 | usCRTC_H_Disp | USHORT |
| 0x04 | 2 | usCRTC_H_SyncStart | USHORT |
| 0x06 | 2 | usCRTC_H_SyncWidth | USHORT |
| 0x08 | 2 | usCRTC_V_Total | USHORT |
| 0x0A | 2 | usCRTC_V_Disp | USHORT |
| 0x0C | 2 | usCRTC_V_SyncStart | USHORT |
| 0x0E | 2 | usCRTC_V_SyncWidth | USHORT |
| 0x10 | 2 | usPixelClock | USHORT |
| 0x12 | 2 | susModeMiscInfo | ATOM_MODE_MISC_INFO_ACCESS |
| 0x14 | 2 | usCRTC_OverscanRight | USHORT |
| 0x16 | 2 | usCRTC_OverscanLeft | USHORT |
| 0x18 | 2 | usCRTC_OverscanBottom | USHORT |
| 0x1A | 2 | usCRTC_OverscanTop | USHORT |
| 0x1C | 2 | usReserve | USHORT |
| 0x1E | 1 | ucInternalModeNumber | UCHAR |
| 0x1F | 1 | ucRefreshRate | UCHAR |

#### ATOM_DTD_FORMAT

struct, 28 bytes; also named `_ATOM_DTD_FORMAT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixClk | USHORT |
| 0x02 | 2 | usHActive | USHORT |
| 0x04 | 2 | usHBlanking_Time | USHORT |
| 0x06 | 2 | usVActive | USHORT |
| 0x08 | 2 | usVBlanking_Time | USHORT |
| 0x0A | 2 | usHSyncOffset | USHORT |
| 0x0C | 2 | usHSyncWidth | USHORT |
| 0x0E | 2 | usVSyncOffset | USHORT |
| 0x10 | 2 | usVSyncWidth | USHORT |
| 0x12 | 2 | usImageHSize | USHORT |
| 0x14 | 2 | usImageVSize | USHORT |
| 0x16 | 1 | ucHBorder | UCHAR |
| 0x17 | 1 | ucVBorder | UCHAR |
| 0x18 | 2 | susModeMiscInfo | ATOM_MODE_MISC_INFO_ACCESS |
| 0x1A | 1 | ucInternalModeNumber | UCHAR |
| 0x1B | 1 | ucRefreshRate | UCHAR |

#### ATOM_LVDS_INFO

struct, 44 bytes; also named `_ATOM_LVDS_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 28 | sLCDTiming | ATOM_DTD_FORMAT |
| 0x20 | 2 | usModePatchTableOffset | USHORT |
| 0x22 | 2 | usSupportedRefreshRate | USHORT |
| 0x24 | 2 | usOffDelayInMs | USHORT |
| 0x26 | 1 | ucPowerSequenceDigOntoDEin10Ms | UCHAR |
| 0x27 | 1 | ucPowerSequenceDEtoBLOnin10Ms | UCHAR |
| 0x28 | 1 | ucLVDS_Misc | UCHAR |
| 0x29 | 1 | ucPanelDefaultRefreshRate | UCHAR |
| 0x2A | 1 | ucPanelIdentification | UCHAR |
| 0x2B | 1 | ucSS_Id | UCHAR |

#### ATOM_LVDS_INFO_V12

struct, 52 bytes; also named `_ATOM_LVDS_INFO_V12`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 28 | sLCDTiming | ATOM_DTD_FORMAT |
| 0x20 | 2 | usExtInfoTableOffset | USHORT |
| 0x22 | 2 | usSupportedRefreshRate | USHORT |
| 0x24 | 2 | usOffDelayInMs | USHORT |
| 0x26 | 1 | ucPowerSequenceDigOntoDEin10Ms | UCHAR |
| 0x27 | 1 | ucPowerSequenceDEtoBLOnin10Ms | UCHAR |
| 0x28 | 1 | ucLVDS_Misc | UCHAR |
| 0x29 | 1 | ucPanelDefaultRefreshRate | UCHAR |
| 0x2A | 1 | ucPanelIdentification | UCHAR |
| 0x2B | 1 | ucSS_Id | UCHAR |
| 0x2C | 2 | usLCDVenderID | USHORT |
| 0x2E | 2 | usLCDProductID | USHORT |
| 0x30 | 1 | ucLCDPanel_SpecialHandlingCap | UCHAR |
| 0x31 | 1 | ucPanelInfoSize | UCHAR |
| 0x32 | 2 | ucReserved | UCHAR[2] |

#### ATOM_LCD_REFRESH_RATE_SUPPORT

struct, 2 bytes; also named `_ATOM_LCD_REFRESH_RATE_SUPPORT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucSupportedRefreshRate | UCHAR |
| 0x01 | 1 | ucMinRefreshRateForDRR | UCHAR |

#### ATOM_LCD_INFO_V13

struct, 76 bytes; also named `_ATOM_LCD_INFO_V13`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 28 | sLCDTiming | ATOM_DTD_FORMAT |
| 0x20 | 2 | usExtInfoTableOffset | USHORT |
| 0x22 | 2 | (anonymous) | union |
| 0x22 | 2 | usSupportedRefreshRate | USHORT |
| 0x22 | 2 | sRefreshRateSupport | ATOM_LCD_REFRESH_RATE_SUPPORT |
| 0x24 | 4 | ulReserved0 | ULONG |
| 0x28 | 1 | ucLCD_Misc | UCHAR |
| 0x29 | 1 | ucPanelDefaultRefreshRate | UCHAR |
| 0x2A | 1 | ucPanelIdentification | UCHAR |
| 0x2B | 1 | ucSS_Id | UCHAR |
| 0x2C | 2 | usLCDVenderID | USHORT |
| 0x2E | 2 | usLCDProductID | USHORT |
| 0x30 | 1 | ucLCDPanel_SpecialHandlingCap | UCHAR |
| 0x31 | 1 | ucPanelInfoSize | UCHAR |
| 0x32 | 2 | usBacklightPWM | USHORT |
| 0x34 | 1 | ucPowerSequenceDIGONtoDE_in4Ms | UCHAR |
| 0x35 | 1 | ucPowerSequenceDEtoVARY_BL_in4Ms | UCHAR |
| 0x36 | 1 | ucPowerSequenceVARY_BLtoDE_in4Ms | UCHAR |
| 0x37 | 1 | ucPowerSequenceDEtoDIGON_in4Ms | UCHAR |
| 0x38 | 1 | ucOffDelay_in4Ms | UCHAR |
| 0x39 | 1 | ucPowerSequenceVARY_BLtoBLON_in4Ms | UCHAR |
| 0x3A | 1 | ucPowerSequenceBLONtoVARY_BL_in4Ms | UCHAR |
| 0x3B | 1 | ucReserved1 | UCHAR |
| 0x3C | 1 | ucDPCD_eDP_CONFIGURATION_CAP | UCHAR |
| 0x3D | 1 | ucDPCD_MAX_LINK_RATE | UCHAR |
| 0x3E | 1 | ucDPCD_MAX_LANE_COUNT | UCHAR |
| 0x3F | 1 | ucDPCD_MAX_DOWNSPREAD | UCHAR |
| 0x40 | 2 | usMaxPclkFreqInSingleLink | USHORT |
| 0x42 | 1 | uceDPToLVDSRxId | UCHAR |
| 0x43 | 1 | ucLcdReservd | UCHAR |
| 0x44 | 8 | ulReserved | ULONG[2] |

#### ATOM_PATCH_RECORD_MODE

struct, 5 bytes; also named `_ATOM_PATCH_RECORD_MODE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRecordType | UCHAR |
| 0x01 | 2 | usHDisp | USHORT |
| 0x03 | 2 | usVDisp | USHORT |

#### ATOM_LCD_RTS_RECORD

struct, 2 bytes; also named `_ATOM_LCD_RTS_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRecordType | UCHAR |
| 0x01 | 1 | ucRTSValue | UCHAR |

#### ATOM_LCD_MODE_CONTROL_CAP

struct, 3 bytes; also named `_ATOM_LCD_MODE_CONTROL_CAP`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRecordType | UCHAR |
| 0x01 | 2 | usLCDCap | USHORT |

#### ATOM_FAKE_EDID_PATCH_RECORD

struct, 2 bytes; also named `_ATOM_FAKE_EDID_PATCH_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRecordType | UCHAR |
| 0x01 | 1 | ucFakeEDIDLength | UCHAR |
| 0x02 | 0 | ucFakeEDIDString | UCHAR[] |

#### ATOM_PANEL_RESOLUTION_PATCH_RECORD

struct, 5 bytes; also named `_ATOM_PANEL_RESOLUTION_PATCH_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRecordType | UCHAR |
| 0x01 | 2 | usHSize | USHORT |
| 0x03 | 2 | usVSize | USHORT |

#### ATOM_SPREAD_SPECTRUM_ASSIGNMENT

struct, 8 bytes; also named `_ATOM_SPREAD_SPECTRUM_ASSIGNMENT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSpreadSpectrumPercentage | USHORT |
| 0x02 | 1 | ucSpreadSpectrumType | UCHAR |
| 0x03 | 1 | ucSS_Step | UCHAR |
| 0x04 | 1 | ucSS_Delay | UCHAR |
| 0x05 | 1 | ucSS_Id | UCHAR |
| 0x06 | 1 | ucRecommendedRef_Div | UCHAR |
| 0x07 | 1 | ucSS_Range | UCHAR |

#### ATOM_SPREAD_SPECTRUM_INFO

struct, 132 bytes; also named `_ATOM_SPREAD_SPECTRUM_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 128 | asSS_Info | ATOM_SPREAD_SPECTRUM_ASSIGNMENT[ATOM_MAX_SS_ENTRY = 16] |

#### ATOM_ANALOG_TV_INFO

struct, 64 bytes; also named `_ATOM_ANALOG_TV_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucTV_SuppportedStandard | UCHAR |
| 0x05 | 1 | ucTV_BootUpDefaultStandard | UCHAR |
| 0x06 | 1 | ucExt_TV_ASIC_ID | UCHAR |
| 0x07 | 1 | ucExt_TV_ASIC_SlaveAddr | UCHAR |
| 0x08 | 56 | aModeTimings | ATOM_DTD_FORMAT[MAX_SUPPORTED_TV_TIMING = 2] |

Note (not generated): this layout is the amdgpu header's, which nothing in amdgpu reads. The table's only reader is radeon. Its own
`radeon/atombios.h`, and AMD's header in xf86-video-ati 6.14.6, declare the content revision 1 timings as two 32-byte
`ATOM_MODE_TIMING` entries instead (the DTD array is commented out there), so the structure is 72 bytes. Content revision 2
(`ATOM_ANALOG_TV_INFO_V1_2`, in the radeon and xf86-video-ati headers, not in amdgpu's) has three 28-byte `ATOM_DTD_FORMAT` entries at 0x08. Use the radeon layouts; see
section 12.14 of [AtomBios.md](AtomBios.md).

#### ATOM_DPCD_INFO

struct, 4 bytes; also named `_ATOM_DPCD_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRevisionNumber | UCHAR |
| 0x01 | 1 | ucMaxLinkRate | UCHAR |
| 0x02 | 1 | ucMaxLane | UCHAR |
| 0x03 | 1 | ucMaxDownSpread | UCHAR |

#### ATOM_FIRMWARE_VRAM_RESERVE_INFO

struct, 8 bytes; also named `_ATOM_FIRMWARE_VRAM_RESERVE_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulStartAddrUsedByFirmware | ULONG |
| 0x04 | 2 | usFirmwareUseInKb | USHORT |
| 0x06 | 2 | usReserved | USHORT |

#### ATOM_VRAM_USAGE_BY_FIRMWARE

struct, 12 bytes; also named `_ATOM_VRAM_USAGE_BY_FIRMWARE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 8 | asFirmwareVramReserveInfo | ATOM_FIRMWARE_VRAM_RESERVE_INFO[ATOM_MAX_FIRMWARE_VRAM_USAGE_INFO = 1] |

#### ATOM_FIRMWARE_VRAM_RESERVE_INFO_V1_5

struct, 8 bytes; also named `_ATOM_FIRMWARE_VRAM_RESERVE_INFO_V1_5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulStartAddrUsedByFirmware | ULONG |
| 0x04 | 2 | usFirmwareUseInKb | USHORT |
| 0x06 | 2 | usFBUsedByDrvInKb | USHORT |

#### ATOM_VRAM_USAGE_BY_FIRMWARE_V1_5

struct, 12 bytes; also named `_ATOM_VRAM_USAGE_BY_FIRMWARE_V1_5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 8 | asFirmwareVramReserveInfo | ATOM_FIRMWARE_VRAM_RESERVE_INFO_V1_5[ATOM_MAX_FIRMWARE_VRAM_USAGE_INFO = 1] |

#### ATOM_GPIO_PIN_ASSIGNMENT

struct, 4 bytes; also named `_ATOM_GPIO_PIN_ASSIGNMENT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usGpioPin_AIndex | USHORT |
| 0x02 | 1 | ucGpioPinBitShift | UCHAR |
| 0x03 | 1 | ucGPIO_ID | UCHAR |

#### ATOM_GPIO_PIN_LUT

struct, 4 bytes; also named `_ATOM_GPIO_PIN_LUT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 0 | asGPIO_Pin | ATOM_GPIO_PIN_ASSIGNMENT[] |

#### ATOM_GPIO_INFO

struct, 4 bytes; also named `_ATOM_GPIO_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usAOffset | USHORT |
| 0x02 | 1 | ucSettings | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |

#### ATOM_COMPONENT_VIDEO_INFO

struct, 212 bytes; also named `_ATOM_COMPONENT_VIDEO_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usMask_PinRegisterIndex | USHORT |
| 0x06 | 2 | usEN_PinRegisterIndex | USHORT |
| 0x08 | 2 | usY_PinRegisterIndex | USHORT |
| 0x0A | 2 | usA_PinRegisterIndex | USHORT |
| 0x0C | 1 | ucBitShift | UCHAR |
| 0x0D | 1 | ucPinActiveState | UCHAR |
| 0x0E | 28 | sReserved | ATOM_DTD_FORMAT |
| 0x2A | 1 | ucMiscInfo | UCHAR |
| 0x2B | 1 | uc480i | UCHAR |
| 0x2C | 1 | uc480p | UCHAR |
| 0x2D | 1 | uc720p | UCHAR |
| 0x2E | 1 | uc1080i | UCHAR |
| 0x2F | 1 | ucLetterBoxMode | UCHAR |
| 0x30 | 3 | ucReserved | UCHAR[3] |
| 0x33 | 1 | ucNumOfWbGpioBlocks | UCHAR |
| 0x34 | 20 | aWbGpioStateBlock | ATOM_GPIO_INFO[MAX_SUPPORTED_CV_STANDARDS = 5] |
| 0x48 | 140 | aModeTimings | ATOM_DTD_FORMAT[MAX_SUPPORTED_CV_STANDARDS = 5] |

#### ATOM_COMPONENT_VIDEO_INFO_V21

struct, 172 bytes; also named `_ATOM_COMPONENT_VIDEO_INFO_V21`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucMiscInfo | UCHAR |
| 0x05 | 1 | uc480i | UCHAR |
| 0x06 | 1 | uc480p | UCHAR |
| 0x07 | 1 | uc720p | UCHAR |
| 0x08 | 1 | uc1080i | UCHAR |
| 0x09 | 1 | ucReserved | UCHAR |
| 0x0A | 1 | ucLetterBoxMode | UCHAR |
| 0x0B | 1 | ucNumOfWbGpioBlocks | UCHAR |
| 0x0C | 20 | aWbGpioStateBlock | ATOM_GPIO_INFO[MAX_SUPPORTED_CV_STANDARDS = 5] |
| 0x20 | 140 | aModeTimings | ATOM_DTD_FORMAT[MAX_SUPPORTED_CV_STANDARDS = 5] |

#### ATOM_OBJECT_HEADER

struct, 16 bytes; also named `_ATOM_OBJECT_HEADER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usDeviceSupport | USHORT |
| 0x06 | 2 | usConnectorObjectTableOffset | USHORT |
| 0x08 | 2 | usRouterObjectTableOffset | USHORT |
| 0x0A | 2 | usEncoderObjectTableOffset | USHORT |
| 0x0C | 2 | usProtectionObjectTableOffset | USHORT |
| 0x0E | 2 | usDisplayPathTableOffset | USHORT |

#### ATOM_OBJECT_HEADER_V3

struct, 18 bytes; also named `_ATOM_OBJECT_HEADER_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usDeviceSupport | USHORT |
| 0x06 | 2 | usConnectorObjectTableOffset | USHORT |
| 0x08 | 2 | usRouterObjectTableOffset | USHORT |
| 0x0A | 2 | usEncoderObjectTableOffset | USHORT |
| 0x0C | 2 | usProtectionObjectTableOffset | USHORT |
| 0x0E | 2 | usDisplayPathTableOffset | USHORT |
| 0x10 | 2 | usMiscObjectTableOffset | USHORT |

#### ATOM_DISPLAY_OBJECT_PATH

struct, 8 bytes; also named `_ATOM_DISPLAY_OBJECT_PATH`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usDeviceTag | USHORT |
| 0x02 | 2 | usSize | USHORT |
| 0x04 | 2 | usConnObjectId | USHORT |
| 0x06 | 2 | usGPUObjectId | USHORT |
| 0x08 | 0 | usGraphicObjIds | USHORT[] |

#### ATOM_DISPLAY_EXTERNAL_OBJECT_PATH

struct, 12 bytes; also named `_ATOM_DISPLAY_EXTERNAL_OBJECT_PATH`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usDeviceTag | USHORT |
| 0x02 | 2 | usSize | USHORT |
| 0x04 | 2 | usConnObjectId | USHORT |
| 0x06 | 2 | usGPUObjectId | USHORT |
| 0x08 | 4 | usGraphicObjIds | USHORT[2] |

#### ATOM_DISPLAY_OBJECT_PATH_TABLE

struct, 4 bytes; also named `_ATOM_DISPLAY_OBJECT_PATH_TABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumOfDispPath | UCHAR |
| 0x01 | 1 | ucVersion | UCHAR |
| 0x02 | 2 | ucPadding | UCHAR[2] |
| 0x04 | 0 | asDispPath | ATOM_DISPLAY_OBJECT_PATH[] |

#### ATOM_OBJECT

struct, 8 bytes; also named `_ATOM_OBJECT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usObjectID | USHORT |
| 0x02 | 2 | usSrcDstTableOffset | USHORT |
| 0x04 | 2 | usRecordOffset | USHORT |
| 0x06 | 2 | usReserved | USHORT |

#### ATOM_OBJECT_TABLE

struct, 4 bytes; also named `_ATOM_OBJECT_TABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumberOfObjects | UCHAR |
| 0x01 | 3 | ucPadding | UCHAR[3] |
| 0x04 | 0 | asObjects | ATOM_OBJECT[] |

#### ATOM_SRC_DST_TABLE_FOR_ONE_OBJECT

struct, 6 bytes; also named `_ATOM_SRC_DST_TABLE_FOR_ONE_OBJECT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumberOfSrc | UCHAR |
| 0x01 | 2 | usSrcObjectID | USHORT[1] |
| 0x03 | 1 | ucNumberOfDst | UCHAR |
| 0x04 | 2 | usDstObjectID | USHORT[1] |

#### ATOM_DP_CONN_CHANNEL_MAPPING

struct, 1 bytes; also named `_ATOM_DP_CONN_CHANNEL_MAPPING`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 1:0 | ucDP_Lane0_Source | UCHAR |
| 0x00 | bits 3:2 | ucDP_Lane1_Source | UCHAR |
| 0x00 | bits 5:4 | ucDP_Lane2_Source | UCHAR |
| 0x00 | bits 7:6 | ucDP_Lane3_Source | UCHAR |

#### ATOM_DVI_CONN_CHANNEL_MAPPING

struct, 1 bytes; also named `_ATOM_DVI_CONN_CHANNEL_MAPPING`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 1:0 | ucDVI_DATA2_Source | UCHAR |
| 0x00 | bits 3:2 | ucDVI_DATA1_Source | UCHAR |
| 0x00 | bits 5:4 | ucDVI_DATA0_Source | UCHAR |
| 0x00 | bits 7:6 | ucDVI_CLK_Source | UCHAR |

#### EXT_DISPLAY_PATH

struct, 16 bytes; also named `_EXT_DISPLAY_PATH`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usDeviceTag | USHORT |
| 0x02 | 2 | usDeviceACPIEnum | USHORT |
| 0x04 | 2 | usDeviceConnector | USHORT |
| 0x06 | 1 | ucExtAUXDDCLutIndex | UCHAR |
| 0x07 | 1 | ucExtHPDPINLutIndex | UCHAR |
| 0x08 | 2 | usExtEncoderObjId | USHORT |
| 0x0A | 1 | (anonymous) | union |
| 0x0A | 1 | ucChannelMapping | UCHAR |
| 0x0A | 1 | asDPMapping | ATOM_DP_CONN_CHANNEL_MAPPING |
| 0x0A | 1 | asDVIMapping | ATOM_DVI_CONN_CHANNEL_MAPPING |
| 0x0B | 1 | ucChPNInvert | UCHAR |
| 0x0C | 2 | usCaps | USHORT |
| 0x0E | 2 | usReserved | USHORT |

#### ATOM_EXTERNAL_DISPLAY_CONNECTION_INFO

struct, 140 bytes; also named `_ATOM_EXTERNAL_DISPLAY_CONNECTION_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 16 | ucGuid | UCHAR[NUMBER_OF_UCHAR_FOR_GUID = 16] |
| 0x14 | 112 | sPath | EXT_DISPLAY_PATH[MAX_NUMBER_OF_EXT_DISPLAY_PATH = 7] |
| 0x84 | 1 | ucChecksum | UCHAR |
| 0x85 | 1 | uc3DStereoPinId | UCHAR |
| 0x86 | 1 | ucRemoteDisplayConfig | UCHAR |
| 0x87 | 1 | uceDPToLVDSRxId | UCHAR |
| 0x88 | 1 | ucFixDPVoltageSwing | UCHAR |
| 0x89 | 3 | Reserved | UCHAR[3] |

#### ATOM_COMMON_RECORD_HEADER

struct, 2 bytes; also named `_ATOM_COMMON_RECORD_HEADER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRecordType | UCHAR |
| 0x01 | 1 | ucRecordSize | UCHAR |

#### ATOM_I2C_RECORD

struct, 4 bytes; also named `_ATOM_I2C_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | sucI2cId | ATOM_I2C_ID_CONFIG |
| 0x03 | 1 | ucI2CAddr | UCHAR |

#### ATOM_HPD_INT_RECORD

struct, 4 bytes; also named `_ATOM_HPD_INT_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucHPDIntGPIOID | UCHAR |
| 0x03 | 1 | ucPlugged_PinState | UCHAR |

#### ATOM_OUTPUT_PROTECTION_RECORD

struct, 4 bytes; also named `_ATOM_OUTPUT_PROTECTION_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucProtectionFlag | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |

#### ATOM_CONNECTOR_DEVICE_TAG

struct, 8 bytes; also named `_ATOM_CONNECTOR_DEVICE_TAG`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulACPIDeviceEnum | ULONG |
| 0x04 | 2 | usDeviceID | USHORT |
| 0x06 | 2 | usPadding | USHORT |

#### ATOM_CONNECTOR_DEVICE_TAG_RECORD

struct, 4 bytes; also named `_ATOM_CONNECTOR_DEVICE_TAG_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucNumberOfDevice | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |
| 0x04 | 0 | asDeviceTag | ATOM_CONNECTOR_DEVICE_TAG[] |

#### ATOM_CONNECTOR_DVI_EXT_INPUT_RECORD

struct, 6 bytes; also named `_ATOM_CONNECTOR_DVI_EXT_INPUT_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucConfigGPIOID | UCHAR |
| 0x03 | 1 | ucConfigGPIOState | UCHAR |
| 0x04 | 1 | ucFlowinGPIPID | UCHAR |
| 0x05 | 1 | ucExtInGPIPID | UCHAR |

#### ATOM_ENCODER_FPGA_CONTROL_RECORD

struct, 12 bytes; also named `_ATOM_ENCODER_FPGA_CONTROL_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucCTL1GPIO_ID | UCHAR |
| 0x03 | 1 | ucCTL1GPIOState | UCHAR |
| 0x04 | 1 | ucCTL2GPIO_ID | UCHAR |
| 0x05 | 1 | ucCTL2GPIOState | UCHAR |
| 0x06 | 1 | ucCTL3GPIO_ID | UCHAR |
| 0x07 | 1 | ucCTL3GPIOState | UCHAR |
| 0x08 | 1 | ucCTLFPGA_IN_ID | UCHAR |
| 0x09 | 3 | ucPadding | UCHAR[3] |

#### ATOM_CONNECTOR_CVTV_SHARE_DIN_RECORD

struct, 4 bytes; also named `_ATOM_CONNECTOR_CVTV_SHARE_DIN_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucGPIOID | UCHAR |
| 0x03 | 1 | ucTVActiveState | UCHAR |

#### ATOM_JTAG_RECORD

struct, 12 bytes; also named `_ATOM_JTAG_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucTMSGPIO_ID | UCHAR |
| 0x03 | 1 | ucTMSGPIOState | UCHAR |
| 0x04 | 1 | ucTCKGPIO_ID | UCHAR |
| 0x05 | 1 | ucTCKGPIOState | UCHAR |
| 0x06 | 1 | ucTDOGPIO_ID | UCHAR |
| 0x07 | 1 | ucTDOGPIOState | UCHAR |
| 0x08 | 1 | ucTDIGPIO_ID | UCHAR |
| 0x09 | 1 | ucTDIGPIOState | UCHAR |
| 0x0A | 2 | ucPadding | UCHAR[2] |

#### ATOM_GPIO_PIN_CONTROL_PAIR

struct, 2 bytes; also named `_ATOM_GPIO_PIN_CONTROL_PAIR`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucGPIOID | UCHAR |
| 0x01 | 1 | ucGPIO_PinState | UCHAR |

#### ATOM_OBJECT_GPIO_CNTL_RECORD

struct, 4 bytes; also named `_ATOM_OBJECT_GPIO_CNTL_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucFlags | UCHAR |
| 0x03 | 1 | ucNumberOfPins | UCHAR |
| 0x04 | 0 | asGpio | ATOM_GPIO_PIN_CONTROL_PAIR[] |

#### ATOM_ENCODER_DVO_CF_RECORD

struct, 8 bytes; also named `_ATOM_ENCODER_DVO_CF_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 4 | ulStrengthControl | ULONG |
| 0x06 | 2 | ucPadding | UCHAR[2] |

#### ATOM_ENCODER_CAP_RECORD

struct, 4 bytes; also named `_ATOM_ENCODER_CAP_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 2 | (anonymous) | union |
| 0x02 | 2 | usEncoderCap | USHORT |
| 0x02 | 2 | (anonymous) | struct |
| 0x02 | bit 0 | usHBR2Cap | USHORT |
| 0x02 | bit 1 | usHBR2En | USHORT |
| 0x02 | bits 15:2 | usReserved | USHORT |

#### ATOM_ENCODER_CAP_RECORD_V2

struct, 4 bytes; also named `_ATOM_ENCODER_CAP_RECORD_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 2 | (anonymous) | union |
| 0x02 | 2 | usEncoderCap | USHORT |
| 0x02 | 2 | (anonymous) | struct |
| 0x02 | bit 0 | usMSTEn | USHORT |
| 0x02 | bit 1 | usHBR2En | USHORT |
| 0x02 | bit 2 | usHDMI6GEn | USHORT |
| 0x02 | bit 3 | usHBR3En | USHORT |
| 0x02 | bits 15:4 | usReserved | USHORT |

#### ATOM_CONNECTOR_CF_RECORD

struct, 8 bytes; also named `_ATOM_CONNECTOR_CF_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 2 | usMaxPixClk | USHORT |
| 0x04 | 1 | ucFlowCntlGpioId | UCHAR |
| 0x05 | 1 | ucSwapCntlGpioId | UCHAR |
| 0x06 | 1 | ucConnectedDvoBundle | UCHAR |
| 0x07 | 1 | ucPadding | UCHAR |

#### ATOM_CONNECTOR_HARDCODE_DTD_RECORD

struct, 30 bytes; also named `_ATOM_CONNECTOR_HARDCODE_DTD_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 28 | asTiming | ATOM_DTD_FORMAT |

#### ATOM_CONNECTOR_PCIE_SUBCONNECTOR_RECORD

struct, 4 bytes; also named `_ATOM_CONNECTOR_PCIE_SUBCONNECTOR_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucSubConnectorType | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |

#### ATOM_ROUTER_DDC_PATH_SELECT_RECORD

struct, 6 bytes; also named `_ATOM_ROUTER_DDC_PATH_SELECT_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucMuxType | UCHAR |
| 0x03 | 1 | ucMuxControlPin | UCHAR |
| 0x04 | 2 | ucMuxState | UCHAR[2] |

#### ATOM_ROUTER_DATA_CLOCK_PATH_SELECT_RECORD

struct, 6 bytes; also named `_ATOM_ROUTER_DATA_CLOCK_PATH_SELECT_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucMuxType | UCHAR |
| 0x03 | 1 | ucMuxControlPin | UCHAR |
| 0x04 | 2 | ucMuxState | UCHAR[2] |

#### ATOM_CONNECTOR_HPDPIN_LUT_RECORD

struct, 10 bytes; also named `_ATOM_CONNECTOR_HPDPIN_LUT_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 8 | ucHPDPINMap | UCHAR[MAX_NUMBER_OF_EXT_HPDPIN_LUT_ENTRIES = 8] |

#### ATOM_CONNECTOR_AUXDDC_LUT_RECORD

struct, 10 bytes; also named `_ATOM_CONNECTOR_AUXDDC_LUT_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 8 | ucAUXDDCMap | ATOM_I2C_ID_CONFIG[MAX_NUMBER_OF_EXT_AUXDDC_LUT_ENTRIES = 8] |

#### ATOM_OBJECT_LINK_RECORD

struct, 4 bytes; also named `_ATOM_OBJECT_LINK_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 2 | usObjectID | USHORT |

#### ATOM_CONNECTOR_REMOTE_CAP_RECORD

struct, 4 bytes; also named `_ATOM_CONNECTOR_REMOTE_CAP_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 2 | usReserved | USHORT |

#### ATOM_CONNECTOR_FORCED_TMDS_CAP_RECORD

struct, 4 bytes; also named `_ATOM_CONNECTOR_FORCED_TMDS_CAP_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucMaxTmdsClkRateIn2_5Mhz | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |

#### ATOM_CONNECTOR_LAYOUT_INFO

struct, 4 bytes; also named `_ATOM_CONNECTOR_LAYOUT_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usConnectorObjectId | USHORT |
| 0x02 | 1 | ucConnectorType | UCHAR |
| 0x03 | 1 | ucPosition | UCHAR |

#### ATOM_BRACKET_LAYOUT_RECORD

struct, 6 bytes; also named `_ATOM_BRACKET_LAYOUT_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sheader | ATOM_COMMON_RECORD_HEADER |
| 0x02 | 1 | ucLength | UCHAR |
| 0x03 | 1 | ucWidth | UCHAR |
| 0x04 | 1 | ucConnNum | UCHAR |
| 0x05 | 1 | ucReserved | UCHAR |
| 0x06 | 0 | asConnInfo | ATOM_CONNECTOR_LAYOUT_INFO[] |

#### ATOM_VOLTAGE_INFO_HEADER

struct, 11 bytes; also named `_ATOM_VOLTAGE_INFO_HEADER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVDDCBaseLevel | USHORT |
| 0x02 | 2 | usReserved | USHORT |
| 0x04 | 1 | ucNumOfVoltageEntries | UCHAR |
| 0x05 | 1 | ucBytesPerVoltageEntry | UCHAR |
| 0x06 | 1 | ucVoltageStep | UCHAR |
| 0x07 | 1 | ucDefaultVoltageEntry | UCHAR |
| 0x08 | 1 | ucVoltageControlI2cLine | UCHAR |
| 0x09 | 1 | ucVoltageControlAddress | UCHAR |
| 0x0A | 1 | ucVoltageControlOffset | UCHAR |

#### ATOM_VOLTAGE_INFO

struct, 79 bytes; also named `_ATOM_VOLTAGE_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 11 | viHeader | ATOM_VOLTAGE_INFO_HEADER |
| 0x0F | 64 | ucVoltageEntries | UCHAR[64] |

#### ATOM_VOLTAGE_FORMULA

struct, 40 bytes; also named `_ATOM_VOLTAGE_FORMULA`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltageBaseLevel | USHORT |
| 0x02 | 2 | usVoltageStep | USHORT |
| 0x04 | 1 | ucNumOfVoltageEntries | UCHAR |
| 0x05 | 1 | ucFlag | UCHAR |
| 0x06 | 1 | ucBaseVID | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |
| 0x08 | 32 | ucVIDAdjustEntries | UCHAR[32] |

#### VOLTAGE_LUT_ENTRY

struct, 4 bytes; also named `_VOLTAGE_LUT_ENTRY`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltageCode | USHORT |
| 0x02 | 2 | usVoltageValue | USHORT |

#### ATOM_VOLTAGE_FORMULA_V2

struct, 132 bytes; also named `_ATOM_VOLTAGE_FORMULA_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNumOfVoltageEntries | UCHAR |
| 0x01 | 3 | ucReserved | UCHAR[3] |
| 0x04 | 128 | asVIDAdjustEntries | VOLTAGE_LUT_ENTRY[32] |

#### ATOM_VOLTAGE_CONTROL

struct, 16 bytes; also named `_ATOM_VOLTAGE_CONTROL`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageControlId | UCHAR |
| 0x01 | 1 | ucVoltageControlI2cLine | UCHAR |
| 0x02 | 1 | ucVoltageControlAddress | UCHAR |
| 0x03 | 1 | ucVoltageControlOffset | UCHAR |
| 0x04 | 2 | usGpioPin_AIndex | USHORT |
| 0x06 | 9 | ucGpioPinBitShift | UCHAR[9] |
| 0x0F | 1 | ucReserved | UCHAR |

#### ATOM_VOLTAGE_OBJECT

struct, 58 bytes; also named `_ATOM_VOLTAGE_OBJECT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucSize | UCHAR |
| 0x02 | 16 | asControl | ATOM_VOLTAGE_CONTROL |
| 0x12 | 40 | asFormula | ATOM_VOLTAGE_FORMULA |

#### ATOM_VOLTAGE_OBJECT_V2

struct, 150 bytes; also named `_ATOM_VOLTAGE_OBJECT_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucSize | UCHAR |
| 0x02 | 16 | asControl | ATOM_VOLTAGE_CONTROL |
| 0x12 | 132 | asFormula | ATOM_VOLTAGE_FORMULA_V2 |

#### ATOM_VOLTAGE_OBJECT_INFO

struct, 178 bytes; also named `_ATOM_VOLTAGE_OBJECT_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 174 | asVoltageObj | ATOM_VOLTAGE_OBJECT[3] |

#### ATOM_VOLTAGE_OBJECT_INFO_V2

struct, 454 bytes; also named `_ATOM_VOLTAGE_OBJECT_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 450 | asVoltageObj | ATOM_VOLTAGE_OBJECT_V2[3] |

#### ATOM_LEAKID_VOLTAGE

struct, 4 bytes; also named `_ATOM_LEAKID_VOLTAGE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucLeakageId | UCHAR |
| 0x01 | 1 | ucReserved | UCHAR |
| 0x02 | 2 | usVoltage | USHORT |

#### ATOM_VOLTAGE_OBJECT_HEADER_V3

struct, 4 bytes; also named `_ATOM_VOLTAGE_OBJECT_HEADER_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVoltageType | UCHAR |
| 0x01 | 1 | ucVoltageMode | UCHAR |
| 0x02 | 2 | usSize | USHORT |

#### VOLTAGE_LUT_ENTRY_V2

struct, 6 bytes; also named `_VOLTAGE_LUT_ENTRY_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulVoltageId | ULONG |
| 0x04 | 2 | usVoltageValue | USHORT |

#### LEAKAGE_VOLTAGE_LUT_ENTRY_V2

struct, 6 bytes; also named `_LEAKAGE_VOLTAGE_LUT_ENTRY_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltageLevel | USHORT |
| 0x02 | 2 | usVoltageId | USHORT |
| 0x04 | 2 | usLeakageId | USHORT |

#### ATOM_I2C_VOLTAGE_OBJECT_V3

struct, 12 bytes; also named `_ATOM_I2C_VOLTAGE_OBJECT_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_VOLTAGE_OBJECT_HEADER_V3 |
| 0x04 | 1 | ucVoltageRegulatorId | UCHAR |
| 0x05 | 1 | ucVoltageControlI2cLine | UCHAR |
| 0x06 | 1 | ucVoltageControlAddress | UCHAR |
| 0x07 | 1 | ucVoltageControlOffset | UCHAR |
| 0x08 | 1 | ucVoltageControlFlag | UCHAR |
| 0x09 | 3 | ulReserved | UCHAR[3] |
| 0x0C | 0 | asVolI2cLut | VOLTAGE_LUT_ENTRY[] |

#### ATOM_GPIO_VOLTAGE_OBJECT_V3

struct, 12 bytes; also named `_ATOM_GPIO_VOLTAGE_OBJECT_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_VOLTAGE_OBJECT_HEADER_V3 |
| 0x04 | 1 | ucVoltageGpioCntlId | UCHAR |
| 0x05 | 1 | ucGpioEntryNum | UCHAR |
| 0x06 | 1 | ucPhaseDelay | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |
| 0x08 | 4 | ulGpioMaskVal | ULONG |
| 0x0C | 0 | asVolGpioLut | VOLTAGE_LUT_ENTRY_V2[] |

#### ATOM_LEAKAGE_VOLTAGE_OBJECT_V3

struct, 12 bytes; also named `_ATOM_LEAKAGE_VOLTAGE_OBJECT_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_VOLTAGE_OBJECT_HEADER_V3 |
| 0x04 | 1 | ucLeakageCntlId | UCHAR |
| 0x05 | 1 | ucLeakageEntryNum | UCHAR |
| 0x06 | 2 | ucReserved | UCHAR[2] |
| 0x08 | 4 | ulMaxVoltageLevel | ULONG |
| 0x0C | 0 | asLeakageIdLut | LEAKAGE_VOLTAGE_LUT_ENTRY_V2[] |

#### ATOM_SVID2_VOLTAGE_OBJECT_V3

struct, 12 bytes; also named `_ATOM_SVID2_VOLTAGE_OBJECT_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_VOLTAGE_OBJECT_HEADER_V3 |
| 0x04 | 2 | usLoadLine_PSI | USHORT |
| 0x06 | 1 | ucSVDGpioId | UCHAR |
| 0x07 | 1 | ucSVCGpioId | UCHAR |
| 0x08 | 4 | ulReserved | ULONG |

#### ATOM_MERGED_VOLTAGE_OBJECT_V3

struct, 8 bytes; also named `_ATOM_MERGED_VOLTAGE_OBJECT_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_VOLTAGE_OBJECT_HEADER_V3 |
| 0x04 | 1 | ucMergedVType | UCHAR |
| 0x05 | 3 | ucReserved | UCHAR[3] |

#### ATOM_EVV_DPM_INFO

struct, 8 bytes; also named `_ATOM_EVV_DPM_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulDPMSclk | ULONG |
| 0x04 | 2 | usVAdjOffset | USHORT |
| 0x06 | 1 | ucDPMTblVIndex | UCHAR |
| 0x07 | 1 | ucDPMState | UCHAR |

#### ATOM_EVV_VOLTAGE_OBJECT_V3

struct, 68 bytes; also named `_ATOM_EVV_VOLTAGE_OBJECT_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_VOLTAGE_OBJECT_HEADER_V3 |
| 0x04 | 64 | asEvvDpmList | ATOM_EVV_DPM_INFO[8] |

#### ATOM_VOLTAGE_OBJECT_V3

union, 68 bytes; also named `_ATOM_VOLTAGE_OBJECT_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 12 | asGpioVoltageObj | ATOM_GPIO_VOLTAGE_OBJECT_V3 |
| 0x00 | 12 | asI2cVoltageObj | ATOM_I2C_VOLTAGE_OBJECT_V3 |
| 0x00 | 12 | asLeakageObj | ATOM_LEAKAGE_VOLTAGE_OBJECT_V3 |
| 0x00 | 12 | asSVID2Obj | ATOM_SVID2_VOLTAGE_OBJECT_V3 |
| 0x00 | 68 | asEvvObj | ATOM_EVV_VOLTAGE_OBJECT_V3 |

#### ATOM_VOLTAGE_OBJECT_INFO_V3_1

struct, 208 bytes; also named `_ATOM_VOLTAGE_OBJECT_INFO_V3_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 204 | asVoltageObj | ATOM_VOLTAGE_OBJECT_V3[3] |

#### ATOM_ASIC_PROFILE_VOLTAGE

struct, 30 bytes; also named `_ATOM_ASIC_PROFILE_VOLTAGE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucProfileId | UCHAR |
| 0x01 | 1 | ucReserved | UCHAR |
| 0x02 | 2 | usSize | USHORT |
| 0x04 | 2 | usEfuseSpareStartAddr | USHORT |
| 0x06 | 16 | usFuseIndex | USHORT[8] |
| 0x16 | 8 | asLeakVol | ATOM_LEAKID_VOLTAGE[2] |

#### ATOM_ASIC_PROFILING_INFO

struct, 34 bytes; also named `_ATOM_ASIC_PROFILING_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 30 | asVoltage | ATOM_ASIC_PROFILE_VOLTAGE |

#### ATOM_ASIC_PROFILING_INFO_V2_1

struct, 17 bytes; also named `_ATOM_ASIC_PROFILING_INFO_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucLeakageBinNum | UCHAR |
| 0x05 | 2 | usLeakageBinArrayOffset | USHORT |
| 0x07 | 1 | ucElbVDDC_Num | UCHAR |
| 0x08 | 2 | usElbVDDC_IdArrayOffset | USHORT |
| 0x0A | 2 | usElbVDDC_LevelArrayOffset | USHORT |
| 0x0C | 1 | ucElbVDDCI_Num | UCHAR |
| 0x0D | 2 | usElbVDDCI_IdArrayOffset | USHORT |
| 0x0F | 2 | usElbVDDCI_LevelArrayOffset | USHORT |

#### EFUSE_LOGISTIC_FUNC_PARAM

struct, 12 bytes; also named `_EFUSE_LOGISTIC_FUNC_PARAM`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEfuseIndex | USHORT |
| 0x02 | 1 | ucEfuseBitLSB | UCHAR |
| 0x03 | 1 | ucEfuseLength | UCHAR |
| 0x04 | 4 | ulEfuseEncodeRange | ULONG |
| 0x08 | 4 | ulEfuseEncodeAverage | ULONG |

#### EFUSE_LINEAR_FUNC_PARAM

struct, 12 bytes; also named `_EFUSE_LINEAR_FUNC_PARAM`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEfuseIndex | USHORT |
| 0x02 | 1 | ucEfuseBitLSB | UCHAR |
| 0x03 | 1 | ucEfuseLength | UCHAR |
| 0x04 | 4 | ulEfuseEncodeRange | ULONG |
| 0x08 | 4 | ulEfuseMin | ULONG |

#### ATOM_ASIC_PROFILING_INFO_V3_1

struct, 148 bytes; also named `_ATOM_ASIC_PROFILING_INFO_V3_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulEvvDerateTdp | ULONG |
| 0x08 | 4 | ulEvvDerateTdc | ULONG |
| 0x0C | 4 | ulBoardCoreTemp | ULONG |
| 0x10 | 4 | ulMaxVddc | ULONG |
| 0x14 | 4 | ulMinVddc | ULONG |
| 0x18 | 4 | ulLoadLineSlop | ULONG |
| 0x1C | 4 | ulLeakageTemp | ULONG |
| 0x20 | 4 | ulLeakageVoltage | ULONG |
| 0x24 | 12 | sCACm | EFUSE_LINEAR_FUNC_PARAM |
| 0x30 | 12 | sCACb | EFUSE_LINEAR_FUNC_PARAM |
| 0x3C | 12 | sKt_b | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x48 | 12 | sKv_m | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x54 | 12 | sKv_b | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x60 | 2 | usLkgEuseIndex | USHORT |
| 0x62 | 1 | ucLkgEfuseBitLSB | UCHAR |
| 0x63 | 1 | ucLkgEfuseLength | UCHAR |
| 0x64 | 4 | ulLkgEncodeLn_MaxDivMin | ULONG |
| 0x68 | 4 | ulLkgEncodeMax | ULONG |
| 0x6C | 4 | ulLkgEncodeMin | ULONG |
| 0x70 | 4 | ulEfuseLogisticAlpha | ULONG |
| 0x74 | 2 | usPowerDpm0 | USHORT |
| 0x76 | 2 | usCurrentDpm0 | USHORT |
| 0x78 | 2 | usPowerDpm1 | USHORT |
| 0x7A | 2 | usCurrentDpm1 | USHORT |
| 0x7C | 2 | usPowerDpm2 | USHORT |
| 0x7E | 2 | usCurrentDpm2 | USHORT |
| 0x80 | 2 | usPowerDpm3 | USHORT |
| 0x82 | 2 | usCurrentDpm3 | USHORT |
| 0x84 | 2 | usPowerDpm4 | USHORT |
| 0x86 | 2 | usCurrentDpm4 | USHORT |
| 0x88 | 2 | usPowerDpm5 | USHORT |
| 0x8A | 2 | usCurrentDpm5 | USHORT |
| 0x8C | 2 | usPowerDpm6 | USHORT |
| 0x8E | 2 | usCurrentDpm6 | USHORT |
| 0x90 | 2 | usPowerDpm7 | USHORT |
| 0x92 | 2 | usCurrentDpm7 | USHORT |

#### ATOM_ASIC_PROFILING_INFO_V3_2

struct, 160 bytes; also named `_ATOM_ASIC_PROFILING_INFO_V3_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulEvvLkgFactor | ULONG |
| 0x08 | 4 | ulBoardCoreTemp | ULONG |
| 0x0C | 4 | ulMaxVddc | ULONG |
| 0x10 | 4 | ulMinVddc | ULONG |
| 0x14 | 4 | ulLoadLineSlop | ULONG |
| 0x18 | 4 | ulLeakageTemp | ULONG |
| 0x1C | 4 | ulLeakageVoltage | ULONG |
| 0x20 | 12 | sCACm | EFUSE_LINEAR_FUNC_PARAM |
| 0x2C | 12 | sCACb | EFUSE_LINEAR_FUNC_PARAM |
| 0x38 | 12 | sKt_b | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x44 | 12 | sKv_m | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x50 | 12 | sKv_b | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x5C | 2 | usLkgEuseIndex | USHORT |
| 0x5E | 1 | ucLkgEfuseBitLSB | UCHAR |
| 0x5F | 1 | ucLkgEfuseLength | UCHAR |
| 0x60 | 4 | ulLkgEncodeLn_MaxDivMin | ULONG |
| 0x64 | 4 | ulLkgEncodeMax | ULONG |
| 0x68 | 4 | ulLkgEncodeMin | ULONG |
| 0x6C | 4 | ulEfuseLogisticAlpha | ULONG |
| 0x70 | 2 | usPowerDpm0 | USHORT |
| 0x72 | 2 | usPowerDpm1 | USHORT |
| 0x74 | 2 | usPowerDpm2 | USHORT |
| 0x76 | 2 | usPowerDpm3 | USHORT |
| 0x78 | 2 | usPowerDpm4 | USHORT |
| 0x7A | 2 | usPowerDpm5 | USHORT |
| 0x7C | 2 | usPowerDpm6 | USHORT |
| 0x7E | 2 | usPowerDpm7 | USHORT |
| 0x80 | 4 | ulTdpDerateDPM0 | ULONG |
| 0x84 | 4 | ulTdpDerateDPM1 | ULONG |
| 0x88 | 4 | ulTdpDerateDPM2 | ULONG |
| 0x8C | 4 | ulTdpDerateDPM3 | ULONG |
| 0x90 | 4 | ulTdpDerateDPM4 | ULONG |
| 0x94 | 4 | ulTdpDerateDPM5 | ULONG |
| 0x98 | 4 | ulTdpDerateDPM6 | ULONG |
| 0x9C | 4 | ulTdpDerateDPM7 | ULONG |

#### ATOM_ASIC_PROFILING_INFO_V3_3

struct, 224 bytes; also named `_ATOM_ASIC_PROFILING_INFO_V3_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulEvvLkgFactor | ULONG |
| 0x08 | 4 | ulBoardCoreTemp | ULONG |
| 0x0C | 4 | ulMaxVddc | ULONG |
| 0x10 | 4 | ulMinVddc | ULONG |
| 0x14 | 4 | ulLoadLineSlop | ULONG |
| 0x18 | 4 | ulLeakageTemp | ULONG |
| 0x1C | 4 | ulLeakageVoltage | ULONG |
| 0x20 | 12 | sCACm | EFUSE_LINEAR_FUNC_PARAM |
| 0x2C | 12 | sCACb | EFUSE_LINEAR_FUNC_PARAM |
| 0x38 | 12 | sKt_b | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x44 | 12 | sKv_m | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x50 | 12 | sKv_b | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x5C | 2 | usLkgEuseIndex | USHORT |
| 0x5E | 1 | ucLkgEfuseBitLSB | UCHAR |
| 0x5F | 1 | ucLkgEfuseLength | UCHAR |
| 0x60 | 4 | ulLkgEncodeLn_MaxDivMin | ULONG |
| 0x64 | 4 | ulLkgEncodeMax | ULONG |
| 0x68 | 4 | ulLkgEncodeMin | ULONG |
| 0x6C | 4 | ulEfuseLogisticAlpha | ULONG |
| 0x70 | 2 | (anonymous) | union |
| 0x70 | 2 | usPowerDpm0 | USHORT |
| 0x70 | 2 | usParamNegFlag | USHORT |
| 0x72 | 2 | usPowerDpm1 | USHORT |
| 0x74 | 2 | usPowerDpm2 | USHORT |
| 0x76 | 2 | usPowerDpm3 | USHORT |
| 0x78 | 2 | usPowerDpm4 | USHORT |
| 0x7A | 2 | usPowerDpm5 | USHORT |
| 0x7C | 2 | usPowerDpm6 | USHORT |
| 0x7E | 2 | usPowerDpm7 | USHORT |
| 0x80 | 4 | ulTdpDerateDPM0 | ULONG |
| 0x84 | 4 | ulTdpDerateDPM1 | ULONG |
| 0x88 | 4 | ulTdpDerateDPM2 | ULONG |
| 0x8C | 4 | ulTdpDerateDPM3 | ULONG |
| 0x90 | 4 | ulTdpDerateDPM4 | ULONG |
| 0x94 | 4 | ulTdpDerateDPM5 | ULONG |
| 0x98 | 4 | ulTdpDerateDPM6 | ULONG |
| 0x9C | 4 | ulTdpDerateDPM7 | ULONG |
| 0xA0 | 12 | sRoFuse | EFUSE_LINEAR_FUNC_PARAM |
| 0xAC | 4 | ulRoAlpha | ULONG |
| 0xB0 | 4 | ulRoBeta | ULONG |
| 0xB4 | 4 | ulRoGamma | ULONG |
| 0xB8 | 4 | ulRoEpsilon | ULONG |
| 0xBC | 4 | ulATermRo | ULONG |
| 0xC0 | 4 | ulBTermRo | ULONG |
| 0xC4 | 4 | ulCTermRo | ULONG |
| 0xC8 | 4 | ulSclkMargin | ULONG |
| 0xCC | 4 | ulFmaxPercent | ULONG |
| 0xD0 | 4 | ulCRPercent | ULONG |
| 0xD4 | 4 | ulSFmaxPercent | ULONG |
| 0xD8 | 4 | ulSCRPercent | ULONG |
| 0xDC | 4 | ulSDCMargine | ULONG |

#### ATOM_ASIC_PROFILING_INFO_V3_4

struct, 292 bytes; also named `_ATOM_ASIC_PROFILING_INFO_V3_4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulEvvLkgFactor | ULONG |
| 0x08 | 4 | ulBoardCoreTemp | ULONG |
| 0x0C | 4 | ulMaxVddc | ULONG |
| 0x10 | 4 | ulMinVddc | ULONG |
| 0x14 | 4 | ulLoadLineSlop | ULONG |
| 0x18 | 4 | ulLeakageTemp | ULONG |
| 0x1C | 4 | ulLeakageVoltage | ULONG |
| 0x20 | 12 | sCACm | EFUSE_LINEAR_FUNC_PARAM |
| 0x2C | 12 | sCACb | EFUSE_LINEAR_FUNC_PARAM |
| 0x38 | 12 | sKt_b | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x44 | 12 | sKv_m | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x50 | 12 | sKv_b | EFUSE_LOGISTIC_FUNC_PARAM |
| 0x5C | 2 | usLkgEuseIndex | USHORT |
| 0x5E | 1 | ucLkgEfuseBitLSB | UCHAR |
| 0x5F | 1 | ucLkgEfuseLength | UCHAR |
| 0x60 | 4 | ulLkgEncodeLn_MaxDivMin | ULONG |
| 0x64 | 4 | ulLkgEncodeMax | ULONG |
| 0x68 | 4 | ulLkgEncodeMin | ULONG |
| 0x6C | 4 | ulEfuseLogisticAlpha | ULONG |
| 0x70 | 2 | usPowerDpm0 | USHORT |
| 0x72 | 2 | usPowerDpm1 | USHORT |
| 0x74 | 2 | usPowerDpm2 | USHORT |
| 0x76 | 2 | usPowerDpm3 | USHORT |
| 0x78 | 2 | usPowerDpm4 | USHORT |
| 0x7A | 2 | usPowerDpm5 | USHORT |
| 0x7C | 2 | usPowerDpm6 | USHORT |
| 0x7E | 2 | usPowerDpm7 | USHORT |
| 0x80 | 4 | ulTdpDerateDPM0 | ULONG |
| 0x84 | 4 | ulTdpDerateDPM1 | ULONG |
| 0x88 | 4 | ulTdpDerateDPM2 | ULONG |
| 0x8C | 4 | ulTdpDerateDPM3 | ULONG |
| 0x90 | 4 | ulTdpDerateDPM4 | ULONG |
| 0x94 | 4 | ulTdpDerateDPM5 | ULONG |
| 0x98 | 4 | ulTdpDerateDPM6 | ULONG |
| 0x9C | 4 | ulTdpDerateDPM7 | ULONG |
| 0xA0 | 12 | sRoFuse | EFUSE_LINEAR_FUNC_PARAM |
| 0xAC | 4 | ulEvvDefaultVddc | ULONG |
| 0xB0 | 4 | ulEvvNoCalcVddc | ULONG |
| 0xB4 | 2 | usParamNegFlag | USHORT |
| 0xB6 | 2 | usSpeed_Model | USHORT |
| 0xB8 | 4 | ulSM_A0 | ULONG |
| 0xBC | 4 | ulSM_A1 | ULONG |
| 0xC0 | 4 | ulSM_A2 | ULONG |
| 0xC4 | 4 | ulSM_A3 | ULONG |
| 0xC8 | 4 | ulSM_A4 | ULONG |
| 0xCC | 4 | ulSM_A5 | ULONG |
| 0xD0 | 4 | ulSM_A6 | ULONG |
| 0xD4 | 4 | ulSM_A7 | ULONG |
| 0xD8 | 1 | ucSM_A0_sign | UCHAR |
| 0xD9 | 1 | ucSM_A1_sign | UCHAR |
| 0xDA | 1 | ucSM_A2_sign | UCHAR |
| 0xDB | 1 | ucSM_A3_sign | UCHAR |
| 0xDC | 1 | ucSM_A4_sign | UCHAR |
| 0xDD | 1 | ucSM_A5_sign | UCHAR |
| 0xDE | 1 | ucSM_A6_sign | UCHAR |
| 0xDF | 1 | ucSM_A7_sign | UCHAR |
| 0xE0 | 4 | ulMargin_RO_a | ULONG |
| 0xE4 | 4 | ulMargin_RO_b | ULONG |
| 0xE8 | 4 | ulMargin_RO_c | ULONG |
| 0xEC | 4 | ulMargin_fixed | ULONG |
| 0xF0 | 4 | ulMargin_Fmax_mean | ULONG |
| 0xF4 | 4 | ulMargin_plat_mean | ULONG |
| 0xF8 | 4 | ulMargin_Fmax_sigma | ULONG |
| 0xFC | 4 | ulMargin_plat_sigma | ULONG |
| 0x100 | 4 | ulMargin_DC_sigma | ULONG |
| 0x104 | 32 | ulReserved | ULONG[8] |

#### ATOM_ASIC_PROFILING_INFO_V3_5

struct, 176 bytes; also named `_ATOM_ASIC_PROFILING_INFO_V3_5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulMaxVddc | ULONG |
| 0x08 | 4 | ulMinVddc | ULONG |
| 0x0C | 2 | usLkgEuseIndex | USHORT |
| 0x0E | 1 | ucLkgEfuseBitLSB | UCHAR |
| 0x0F | 1 | ucLkgEfuseLength | UCHAR |
| 0x10 | 4 | ulLkgEncodeLn_MaxDivMin | ULONG |
| 0x14 | 4 | ulLkgEncodeMax | ULONG |
| 0x18 | 4 | ulLkgEncodeMin | ULONG |
| 0x1C | 12 | sRoFuse | EFUSE_LINEAR_FUNC_PARAM |
| 0x28 | 4 | ulEvvDefaultVddc | ULONG |
| 0x2C | 4 | ulEvvNoCalcVddc | ULONG |
| 0x30 | 4 | ulSpeed_Model | ULONG |
| 0x34 | 4 | ulSM_A0 | ULONG |
| 0x38 | 4 | ulSM_A1 | ULONG |
| 0x3C | 4 | ulSM_A2 | ULONG |
| 0x40 | 4 | ulSM_A3 | ULONG |
| 0x44 | 4 | ulSM_A4 | ULONG |
| 0x48 | 4 | ulSM_A5 | ULONG |
| 0x4C | 4 | ulSM_A6 | ULONG |
| 0x50 | 4 | ulSM_A7 | ULONG |
| 0x54 | 1 | ucSM_A0_sign | UCHAR |
| 0x55 | 1 | ucSM_A1_sign | UCHAR |
| 0x56 | 1 | ucSM_A2_sign | UCHAR |
| 0x57 | 1 | ucSM_A3_sign | UCHAR |
| 0x58 | 1 | ucSM_A4_sign | UCHAR |
| 0x59 | 1 | ucSM_A5_sign | UCHAR |
| 0x5A | 1 | ucSM_A6_sign | UCHAR |
| 0x5B | 1 | ucSM_A7_sign | UCHAR |
| 0x5C | 4 | ulMargin_RO_a | ULONG |
| 0x60 | 4 | ulMargin_RO_b | ULONG |
| 0x64 | 4 | ulMargin_RO_c | ULONG |
| 0x68 | 4 | ulMargin_fixed | ULONG |
| 0x6C | 4 | ulMargin_Fmax_mean | ULONG |
| 0x70 | 4 | ulMargin_plat_mean | ULONG |
| 0x74 | 4 | ulMargin_Fmax_sigma | ULONG |
| 0x78 | 4 | ulMargin_plat_sigma | ULONG |
| 0x7C | 4 | ulMargin_DC_sigma | ULONG |
| 0x80 | 48 | ulReserved | ULONG[12] |

#### ATOM_ASIC_PROFILING_INFO_V3_6

struct, 268 bytes; also named `_ATOM_ASIC_PROFILING_INFO_V3_6`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulMaxVddc | ULONG |
| 0x08 | 4 | ulMinVddc | ULONG |
| 0x0C | 2 | usLkgEuseIndex | USHORT |
| 0x0E | 1 | ucLkgEfuseBitLSB | UCHAR |
| 0x0F | 1 | ucLkgEfuseLength | UCHAR |
| 0x10 | 4 | ulLkgEncodeLn_MaxDivMin | ULONG |
| 0x14 | 4 | ulLkgEncodeMax | ULONG |
| 0x18 | 4 | ulLkgEncodeMin | ULONG |
| 0x1C | 12 | sRoFuse | EFUSE_LINEAR_FUNC_PARAM |
| 0x28 | 4 | ulEvvDefaultVddc | ULONG |
| 0x2C | 4 | ulEvvNoCalcVddc | ULONG |
| 0x30 | 4 | ulSpeed_Model | ULONG |
| 0x34 | 4 | ulSM_A0 | ULONG |
| 0x38 | 4 | ulSM_A1 | ULONG |
| 0x3C | 4 | ulSM_A2 | ULONG |
| 0x40 | 4 | ulSM_A3 | ULONG |
| 0x44 | 4 | ulSM_A4 | ULONG |
| 0x48 | 4 | ulSM_A5 | ULONG |
| 0x4C | 4 | ulSM_A6 | ULONG |
| 0x50 | 4 | ulSM_A7 | ULONG |
| 0x54 | 1 | ucSM_A0_sign | UCHAR |
| 0x55 | 1 | ucSM_A1_sign | UCHAR |
| 0x56 | 1 | ucSM_A2_sign | UCHAR |
| 0x57 | 1 | ucSM_A3_sign | UCHAR |
| 0x58 | 1 | ucSM_A4_sign | UCHAR |
| 0x59 | 1 | ucSM_A5_sign | UCHAR |
| 0x5A | 1 | ucSM_A6_sign | UCHAR |
| 0x5B | 1 | ucSM_A7_sign | UCHAR |
| 0x5C | 4 | ulMargin_RO_a | ULONG |
| 0x60 | 4 | ulMargin_RO_b | ULONG |
| 0x64 | 4 | ulMargin_RO_c | ULONG |
| 0x68 | 4 | ulMargin_fixed | ULONG |
| 0x6C | 4 | ulMargin_Fmax_mean | ULONG |
| 0x70 | 4 | ulMargin_plat_mean | ULONG |
| 0x74 | 4 | ulMargin_Fmax_sigma | ULONG |
| 0x78 | 4 | ulMargin_plat_sigma | ULONG |
| 0x7C | 4 | ulMargin_DC_sigma | ULONG |
| 0x80 | 4 | ulLoadLineSlop | ULONG |
| 0x84 | 32 | ulaTDClimitPerDPM | ULONG[8] |
| 0xA4 | 32 | ulaNoCalcVddcPerDPM | ULONG[8] |
| 0xC4 | 4 | ulAVFS_meanNsigma_Acontant0 | ULONG |
| 0xC8 | 4 | ulAVFS_meanNsigma_Acontant1 | ULONG |
| 0xCC | 4 | ulAVFS_meanNsigma_Acontant2 | ULONG |
| 0xD0 | 2 | usAVFS_meanNsigma_DC_tol_sigma | USHORT |
| 0xD2 | 2 | usAVFS_meanNsigma_Platform_mean | USHORT |
| 0xD4 | 2 | usAVFS_meanNsigma_Platform_sigma | USHORT |
| 0xD6 | 4 | ulGB_VDROOP_TABLE_CKSOFF_a0 | ULONG |
| 0xDA | 4 | ulGB_VDROOP_TABLE_CKSOFF_a1 | ULONG |
| 0xDE | 4 | ulGB_VDROOP_TABLE_CKSOFF_a2 | ULONG |
| 0xE2 | 4 | ulGB_VDROOP_TABLE_CKSON_a0 | ULONG |
| 0xE6 | 4 | ulGB_VDROOP_TABLE_CKSON_a1 | ULONG |
| 0xEA | 4 | ulGB_VDROOP_TABLE_CKSON_a2 | ULONG |
| 0xEE | 4 | ulAVFSGB_FUSE_TABLE_CKSOFF_m1 | ULONG |
| 0xF2 | 2 | usAVFSGB_FUSE_TABLE_CKSOFF_m2 | USHORT |
| 0xF4 | 4 | ulAVFSGB_FUSE_TABLE_CKSOFF_b | ULONG |
| 0xF8 | 4 | ulAVFSGB_FUSE_TABLE_CKSON_m1 | ULONG |
| 0xFC | 2 | usAVFSGB_FUSE_TABLE_CKSON_m2 | USHORT |
| 0xFE | 4 | ulAVFSGB_FUSE_TABLE_CKSON_b | ULONG |
| 0x102 | 2 | usMaxVoltage_0_25mv | USHORT |
| 0x104 | 1 | ucEnableGB_VDROOP_TABLE_CKSOFF | UCHAR |
| 0x105 | 1 | ucEnableGB_VDROOP_TABLE_CKSON | UCHAR |
| 0x106 | 1 | ucEnableGB_FUSE_TABLE_CKSOFF | UCHAR |
| 0x107 | 1 | ucEnableGB_FUSE_TABLE_CKSON | UCHAR |
| 0x108 | 2 | usPSM_Age_ComFactor | USHORT |
| 0x10A | 1 | ucEnableApplyAVFS_CKS_OFF_Voltage | UCHAR |
| 0x10B | 1 | ucReserved | UCHAR |

#### ATOM_SCLK_FCW_RANGE_ENTRY_V1

struct, 12 bytes; also named `_ATOM_SCLK_FCW_RANGE_ENTRY_V1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulMaxSclkFreq | ULONG |
| 0x04 | 1 | ucVco_setting | UCHAR |
| 0x05 | 1 | ucPostdiv | UCHAR |
| 0x06 | 2 | ucFcw_pcc | USHORT |
| 0x08 | 2 | ucFcw_trans_upper | USHORT |
| 0x0A | 2 | ucRcw_trans_lower | USHORT |

#### ATOM_SMU_INFO_V2_1

struct, 104 bytes; also named `_ATOM_SMU_INFO_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucSclkEntryNum | UCHAR |
| 0x05 | 1 | ucSMUVer | UCHAR |
| 0x06 | 1 | ucSharePowerSource | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |
| 0x08 | 96 | asSclkFcwRangeEntry | ATOM_SCLK_FCW_RANGE_ENTRY_V1[8] |

#### ATOM_GFX_INFO_V2_1

struct, 12 bytes; also named `_ATOM_GFX_INFO_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | GfxIpMinVer | UCHAR |
| 0x05 | 1 | GfxIpMajVer | UCHAR |
| 0x06 | 1 | max_shader_engines | UCHAR |
| 0x07 | 1 | max_tile_pipes | UCHAR |
| 0x08 | 1 | max_cu_per_sh | UCHAR |
| 0x09 | 1 | max_sh_per_se | UCHAR |
| 0x0A | 1 | max_backends_per_se | UCHAR |
| 0x0B | 1 | max_texture_channel_caches | UCHAR |

#### ATOM_GFX_INFO_V2_3

struct, 24 bytes; also named `_ATOM_GFX_INFO_V2_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | GfxIpMinVer | UCHAR |
| 0x05 | 1 | GfxIpMajVer | UCHAR |
| 0x06 | 1 | max_shader_engines | UCHAR |
| 0x07 | 1 | max_tile_pipes | UCHAR |
| 0x08 | 1 | max_cu_per_sh | UCHAR |
| 0x09 | 1 | max_sh_per_se | UCHAR |
| 0x0A | 1 | max_backends_per_se | UCHAR |
| 0x0B | 1 | max_texture_channel_caches | UCHAR |
| 0x0C | 2 | usHiLoLeakageThreshold | USHORT |
| 0x0E | 2 | usEdcDidtLoDpm7TableOffset | USHORT |
| 0x10 | 2 | usEdcDidtHiDpm7TableOffset | USHORT |
| 0x12 | 6 | usReserverd | USHORT[3] |

#### ATOM_POWER_SOURCE_OBJECT

struct, 12 bytes; also named `_ATOM_POWER_SOURCE_OBJECT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucPwrSrcId | UCHAR |
| 0x01 | 1 | ucPwrSensorType | UCHAR |
| 0x02 | 1 | ucPwrSensId | UCHAR |
| 0x03 | 1 | ucPwrSensSlaveAddr | UCHAR |
| 0x04 | 1 | ucPwrSensRegIndex | UCHAR |
| 0x05 | 1 | ucPwrSensRegBitMask | UCHAR |
| 0x06 | 1 | ucPwrSensActiveState | UCHAR |
| 0x07 | 3 | ucReserve | UCHAR[3] |
| 0x0A | 2 | usSensPwr | USHORT |

#### ATOM_POWER_SOURCE_INFO

struct, 32 bytes; also named `_ATOM_POWER_SOURCE_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 16 | asPwrbehave | UCHAR[16] |
| 0x14 | 12 | asPwrObj | ATOM_POWER_SOURCE_OBJECT[1] |

#### ATOM_CLK_VOLT_CAPABILITY

struct, 8 bytes; also named `_ATOM_CLK_VOLT_CAPABILITY`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulVoltageIndex | ULONG |
| 0x04 | 4 | ulMaximumSupportedCLK | ULONG |

#### ATOM_CLK_VOLT_CAPABILITY_V2

struct, 6 bytes; also named `_ATOM_CLK_VOLT_CAPABILITY_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVoltageLevel | USHORT |
| 0x02 | 4 | ulMaximumSupportedCLK | ULONG |

#### ATOM_AVAILABLE_SCLK_LIST

struct, 8 bytes; also named `_ATOM_AVAILABLE_SCLK_LIST`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulSupportedSCLK | ULONG |
| 0x04 | 2 | usVoltageIndex | USHORT |
| 0x06 | 2 | usVoltageID | USHORT |

#### ATOM_INTEGRATED_SYSTEM_INFO_V6

struct, 512 bytes; also named `_ATOM_INTEGRATED_SYSTEM_INFO_V6`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulBootUpEngineClock | ULONG |
| 0x08 | 4 | ulDentistVCOFreq | ULONG |
| 0x0C | 4 | ulBootUpUMAClock | ULONG |
| 0x10 | 32 | sDISPCLK_Voltage | ATOM_CLK_VOLT_CAPABILITY[4] |
| 0x30 | 4 | ulBootUpReqDisplayVector | ULONG |
| 0x34 | 4 | ulOtherDisplayMisc | ULONG |
| 0x38 | 4 | ulGPUCapInfo | ULONG |
| 0x3C | 4 | ulSB_MMIO_Base_Addr | ULONG |
| 0x40 | 2 | usRequestedPWMFreqInHz | USHORT |
| 0x42 | 1 | ucHtcTmpLmt | UCHAR |
| 0x43 | 1 | ucHtcHystLmt | UCHAR |
| 0x44 | 4 | ulMinEngineClock | ULONG |
| 0x48 | 4 | ulSystemConfig | ULONG |
| 0x4C | 4 | ulCPUCapInfo | ULONG |
| 0x50 | 2 | usNBP0Voltage | USHORT |
| 0x52 | 2 | usNBP1Voltage | USHORT |
| 0x54 | 2 | usBootUpNBVoltage | USHORT |
| 0x56 | 2 | usExtDispConnInfoOffset | USHORT |
| 0x58 | 2 | usPanelRefreshRateRange | USHORT |
| 0x5A | 1 | ucMemoryType | UCHAR |
| 0x5B | 1 | ucUMAChannelNumber | UCHAR |
| 0x5C | 40 | ulCSR_M3_ARB_CNTL_DEFAULT | ULONG[10] |
| 0x84 | 40 | ulCSR_M3_ARB_CNTL_UVD | ULONG[10] |
| 0xAC | 40 | ulCSR_M3_ARB_CNTL_FS3D | ULONG[10] |
| 0xD4 | 40 | sAvail_SCLK | ATOM_AVAILABLE_SCLK_LIST[5] |
| 0xFC | 4 | ulGMCRestoreResetTime | ULONG |
| 0x100 | 4 | ulMinimumNClk | ULONG |
| 0x104 | 4 | ulIdleNClk | ULONG |
| 0x108 | 4 | ulDDR_DLL_PowerUpTime | ULONG |
| 0x10C | 4 | ulDDR_PLL_PowerUpTime | ULONG |
| 0x110 | 2 | usPCIEClkSSPercentage | USHORT |
| 0x112 | 2 | usPCIEClkSSType | USHORT |
| 0x114 | 2 | usLvdsSSPercentage | USHORT |
| 0x116 | 2 | usLvdsSSpreadRateIn10Hz | USHORT |
| 0x118 | 2 | usHDMISSPercentage | USHORT |
| 0x11A | 2 | usHDMISSpreadRateIn10Hz | USHORT |
| 0x11C | 2 | usDVISSPercentage | USHORT |
| 0x11E | 2 | usDVISSpreadRateIn10Hz | USHORT |
| 0x120 | 4 | SclkDpmBoostMargin | ULONG |
| 0x124 | 4 | SclkDpmThrottleMargin | ULONG |
| 0x128 | 2 | SclkDpmTdpLimitPG | USHORT |
| 0x12A | 2 | SclkDpmTdpLimitBoost | USHORT |
| 0x12C | 4 | ulBoostEngineCLock | ULONG |
| 0x130 | 1 | ulBoostVid_2bit | UCHAR |
| 0x131 | 1 | EnableBoost | UCHAR |
| 0x132 | 2 | GnbTdpLimit | USHORT |
| 0x134 | 2 | usMaxLVDSPclkFreqInSingleLink | USHORT |
| 0x136 | 1 | ucLvdsMisc | UCHAR |
| 0x137 | 1 | ucLVDSReserved | UCHAR |
| 0x138 | 60 | ulReserved3 | ULONG[15] |
| 0x174 | 140 | sExtDispConnInfo | ATOM_EXTERNAL_DISPLAY_CONNECTION_INFO |

#### ATOM_FUSION_SYSTEM_INFO_V1

struct, 1024 bytes; also named `_ATOM_FUSION_SYSTEM_INFO_V1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 512 | sIntegratedSysInfo | ATOM_INTEGRATED_SYSTEM_INFO_V6 |
| 0x200 | 512 | ulPowerplayTable | ULONG[128] |

#### ATOM_TDP_CONFIG_BITS

struct, 4 bytes; also named `_ATOM_TDP_CONFIG_BITS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 1:0 | uCTDP_Enable | ULONG |
| 0x00 | bits 15:2 | uCTDP_Value | ULONG |
| 0x00 | bits 29:16 | uTDP_Value | ULONG |
| 0x00 | bits 31:30 | uReserved | ULONG |

#### ATOM_TDP_CONFIG

union, 4 bytes; also named `_ATOM_TDP_CONFIG`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | TDP_config | ATOM_TDP_CONFIG_BITS |
| 0x00 | 4 | TDP_config_all | ULONG |

#### ATOM_INTEGRATED_SYSTEM_INFO_V1_7

struct, 512 bytes; also named `_ATOM_INTEGRATED_SYSTEM_INFO_V1_7`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulBootUpEngineClock | ULONG |
| 0x08 | 4 | ulDentistVCOFreq | ULONG |
| 0x0C | 4 | ulBootUpUMAClock | ULONG |
| 0x10 | 32 | sDISPCLK_Voltage | ATOM_CLK_VOLT_CAPABILITY[4] |
| 0x30 | 4 | ulBootUpReqDisplayVector | ULONG |
| 0x34 | 4 | ulOtherDisplayMisc | ULONG |
| 0x38 | 4 | ulGPUCapInfo | ULONG |
| 0x3C | 4 | ulSB_MMIO_Base_Addr | ULONG |
| 0x40 | 2 | usRequestedPWMFreqInHz | USHORT |
| 0x42 | 1 | ucHtcTmpLmt | UCHAR |
| 0x43 | 1 | ucHtcHystLmt | UCHAR |
| 0x44 | 4 | ulMinEngineClock | ULONG |
| 0x48 | 4 | ulSystemConfig | ULONG |
| 0x4C | 4 | ulCPUCapInfo | ULONG |
| 0x50 | 2 | usNBP0Voltage | USHORT |
| 0x52 | 2 | usNBP1Voltage | USHORT |
| 0x54 | 2 | usBootUpNBVoltage | USHORT |
| 0x56 | 2 | usExtDispConnInfoOffset | USHORT |
| 0x58 | 2 | usPanelRefreshRateRange | USHORT |
| 0x5A | 1 | ucMemoryType | UCHAR |
| 0x5B | 1 | ucUMAChannelNumber | UCHAR |
| 0x5C | 40 | strVBIOSMsg | UCHAR[40] |
| 0x84 | 4 | asTdpConfig | ATOM_TDP_CONFIG |
| 0x88 | 76 | ulReserved | ULONG[19] |
| 0xD4 | 40 | sAvail_SCLK | ATOM_AVAILABLE_SCLK_LIST[5] |
| 0xFC | 4 | ulGMCRestoreResetTime | ULONG |
| 0x100 | 4 | ulMinimumNClk | ULONG |
| 0x104 | 4 | ulIdleNClk | ULONG |
| 0x108 | 4 | ulDDR_DLL_PowerUpTime | ULONG |
| 0x10C | 4 | ulDDR_PLL_PowerUpTime | ULONG |
| 0x110 | 2 | usPCIEClkSSPercentage | USHORT |
| 0x112 | 2 | usPCIEClkSSType | USHORT |
| 0x114 | 2 | usLvdsSSPercentage | USHORT |
| 0x116 | 2 | usLvdsSSpreadRateIn10Hz | USHORT |
| 0x118 | 2 | usHDMISSPercentage | USHORT |
| 0x11A | 2 | usHDMISSpreadRateIn10Hz | USHORT |
| 0x11C | 2 | usDVISSPercentage | USHORT |
| 0x11E | 2 | usDVISSpreadRateIn10Hz | USHORT |
| 0x120 | 4 | SclkDpmBoostMargin | ULONG |
| 0x124 | 4 | SclkDpmThrottleMargin | ULONG |
| 0x128 | 2 | SclkDpmTdpLimitPG | USHORT |
| 0x12A | 2 | SclkDpmTdpLimitBoost | USHORT |
| 0x12C | 4 | ulBoostEngineCLock | ULONG |
| 0x130 | 1 | ulBoostVid_2bit | UCHAR |
| 0x131 | 1 | EnableBoost | UCHAR |
| 0x132 | 2 | GnbTdpLimit | USHORT |
| 0x134 | 2 | usMaxLVDSPclkFreqInSingleLink | USHORT |
| 0x136 | 1 | ucLvdsMisc | UCHAR |
| 0x137 | 1 | ucTravisLVDSVolAdjust | UCHAR |
| 0x138 | 1 | ucLVDSPwrOnSeqDIGONtoDE_in4Ms | UCHAR |
| 0x139 | 1 | ucLVDSPwrOnSeqDEtoVARY_BL_in4Ms | UCHAR |
| 0x13A | 1 | ucLVDSPwrOffSeqVARY_BLtoDE_in4Ms | UCHAR |
| 0x13B | 1 | ucLVDSPwrOffSeqDEtoDIGON_in4Ms | UCHAR |
| 0x13C | 1 | ucLVDSOffToOnDelay_in4Ms | UCHAR |
| 0x13D | 1 | ucLVDSPwrOnSeqVARY_BLtoBLON_in4Ms | UCHAR |
| 0x13E | 1 | ucLVDSPwrOffSeqBLONtoVARY_BL_in4Ms | UCHAR |
| 0x13F | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x140 | 4 | ulLCDBitDepthControlVal | ULONG |
| 0x144 | 16 | ulNbpStateMemclkFreq | ULONG[4] |
| 0x154 | 2 | usNBP2Voltage | USHORT |
| 0x156 | 2 | usNBP3Voltage | USHORT |
| 0x158 | 16 | ulNbpStateNClkFreq | ULONG[4] |
| 0x168 | 1 | ucNBDPMEnable | UCHAR |
| 0x169 | 3 | ucReserved | UCHAR[3] |
| 0x16C | 1 | ucDPMState0VclkFid | UCHAR |
| 0x16D | 1 | ucDPMState0DclkFid | UCHAR |
| 0x16E | 1 | ucDPMState1VclkFid | UCHAR |
| 0x16F | 1 | ucDPMState1DclkFid | UCHAR |
| 0x170 | 1 | ucDPMState2VclkFid | UCHAR |
| 0x171 | 1 | ucDPMState2DclkFid | UCHAR |
| 0x172 | 1 | ucDPMState3VclkFid | UCHAR |
| 0x173 | 1 | ucDPMState3DclkFid | UCHAR |
| 0x174 | 140 | sExtDispConnInfo | ATOM_EXTERNAL_DISPLAY_CONNECTION_INFO |

#### ATOM_INTEGRATED_SYSTEM_INFO_V1_8

struct, 512 bytes; also named `_ATOM_INTEGRATED_SYSTEM_INFO_V1_8`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulBootUpEngineClock | ULONG |
| 0x08 | 4 | ulDentistVCOFreq | ULONG |
| 0x0C | 4 | ulBootUpUMAClock | ULONG |
| 0x10 | 32 | sDISPCLK_Voltage | ATOM_CLK_VOLT_CAPABILITY[4] |
| 0x30 | 4 | ulBootUpReqDisplayVector | ULONG |
| 0x34 | 4 | ulVBIOSMisc | ULONG |
| 0x38 | 4 | ulGPUCapInfo | ULONG |
| 0x3C | 4 | ulDISP_CLK2Freq | ULONG |
| 0x40 | 2 | usRequestedPWMFreqInHz | USHORT |
| 0x42 | 1 | ucHtcTmpLmt | UCHAR |
| 0x43 | 1 | ucHtcHystLmt | UCHAR |
| 0x44 | 4 | ulReserved2 | ULONG |
| 0x48 | 4 | ulSystemConfig | ULONG |
| 0x4C | 4 | ulCPUCapInfo | ULONG |
| 0x50 | 4 | ulReserved3 | ULONG |
| 0x54 | 2 | usGPUReservedSysMemSize | USHORT |
| 0x56 | 2 | usExtDispConnInfoOffset | USHORT |
| 0x58 | 2 | usPanelRefreshRateRange | USHORT |
| 0x5A | 1 | ucMemoryType | UCHAR |
| 0x5B | 1 | ucUMAChannelNumber | UCHAR |
| 0x5C | 40 | strVBIOSMsg | UCHAR[40] |
| 0x84 | 4 | asTdpConfig | ATOM_TDP_CONFIG |
| 0x88 | 76 | ulReserved | ULONG[19] |
| 0xD4 | 40 | sAvail_SCLK | ATOM_AVAILABLE_SCLK_LIST[5] |
| 0xFC | 4 | ulGMCRestoreResetTime | ULONG |
| 0x100 | 4 | ulReserved4 | ULONG |
| 0x104 | 4 | ulIdleNClk | ULONG |
| 0x108 | 4 | ulDDR_DLL_PowerUpTime | ULONG |
| 0x10C | 4 | ulDDR_PLL_PowerUpTime | ULONG |
| 0x110 | 2 | usPCIEClkSSPercentage | USHORT |
| 0x112 | 2 | usPCIEClkSSType | USHORT |
| 0x114 | 2 | usLvdsSSPercentage | USHORT |
| 0x116 | 2 | usLvdsSSpreadRateIn10Hz | USHORT |
| 0x118 | 2 | usHDMISSPercentage | USHORT |
| 0x11A | 2 | usHDMISSpreadRateIn10Hz | USHORT |
| 0x11C | 2 | usDVISSPercentage | USHORT |
| 0x11E | 2 | usDVISSpreadRateIn10Hz | USHORT |
| 0x120 | 4 | ulGPUReservedSysMemBaseAddrLo | ULONG |
| 0x124 | 4 | ulGPUReservedSysMemBaseAddrHi | ULONG |
| 0x128 | 8 | s5thDISPCLK_Voltage | ATOM_CLK_VOLT_CAPABILITY |
| 0x130 | 4 | ulReserved5 | ULONG |
| 0x134 | 2 | usMaxLVDSPclkFreqInSingleLink | USHORT |
| 0x136 | 1 | ucLvdsMisc | UCHAR |
| 0x137 | 1 | ucTravisLVDSVolAdjust | UCHAR |
| 0x138 | 1 | ucLVDSPwrOnSeqDIGONtoDE_in4Ms | UCHAR |
| 0x139 | 1 | ucLVDSPwrOnSeqDEtoVARY_BL_in4Ms | UCHAR |
| 0x13A | 1 | ucLVDSPwrOffSeqVARY_BLtoDE_in4Ms | UCHAR |
| 0x13B | 1 | ucLVDSPwrOffSeqDEtoDIGON_in4Ms | UCHAR |
| 0x13C | 1 | ucLVDSOffToOnDelay_in4Ms | UCHAR |
| 0x13D | 1 | ucLVDSPwrOnSeqVARY_BLtoBLON_in4Ms | UCHAR |
| 0x13E | 1 | ucLVDSPwrOffSeqBLONtoVARY_BL_in4Ms | UCHAR |
| 0x13F | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x140 | 4 | ulLCDBitDepthControlVal | ULONG |
| 0x144 | 16 | ulNbpStateMemclkFreq | ULONG[4] |
| 0x154 | 4 | ulPSPVersion | ULONG |
| 0x158 | 16 | ulNbpStateNClkFreq | ULONG[4] |
| 0x168 | 8 | usNBPStateVoltage | USHORT[4] |
| 0x170 | 2 | usBootUpNBVoltage | USHORT |
| 0x172 | 2 | usReserved2 | USHORT |
| 0x174 | 140 | sExtDispConnInfo | ATOM_EXTERNAL_DISPLAY_CONNECTION_INFO |

#### ATOM_I2C_REG_INFO

struct, 2 bytes; also named `_ATOM_I2C_REG_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucI2cRegIndex | UCHAR |
| 0x01 | 1 | ucI2cRegVal | UCHAR |

#### ATOM_INTEGRATED_SYSTEM_INFO_V1_9

struct, 512 bytes; also named `_ATOM_INTEGRATED_SYSTEM_INFO_V1_9`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulBootUpEngineClock | ULONG |
| 0x08 | 4 | ulDentistVCOFreq | ULONG |
| 0x0C | 4 | ulBootUpUMAClock | ULONG |
| 0x10 | 32 | sDISPCLK_Voltage | ATOM_CLK_VOLT_CAPABILITY[4] |
| 0x30 | 4 | ulBootUpReqDisplayVector | ULONG |
| 0x34 | 4 | ulVBIOSMisc | ULONG |
| 0x38 | 4 | ulGPUCapInfo | ULONG |
| 0x3C | 4 | ulDISP_CLK2Freq | ULONG |
| 0x40 | 2 | usRequestedPWMFreqInHz | USHORT |
| 0x42 | 1 | ucHtcTmpLmt | UCHAR |
| 0x43 | 1 | ucHtcHystLmt | UCHAR |
| 0x44 | 4 | ulReserved2 | ULONG |
| 0x48 | 4 | ulSystemConfig | ULONG |
| 0x4C | 4 | ulCPUCapInfo | ULONG |
| 0x50 | 4 | ulReserved3 | ULONG |
| 0x54 | 2 | usGPUReservedSysMemSize | USHORT |
| 0x56 | 2 | usExtDispConnInfoOffset | USHORT |
| 0x58 | 2 | usPanelRefreshRateRange | USHORT |
| 0x5A | 1 | ucMemoryType | UCHAR |
| 0x5B | 1 | ucUMAChannelNumber | UCHAR |
| 0x5C | 40 | strVBIOSMsg | UCHAR[40] |
| 0x84 | 4 | asTdpConfig | ATOM_TDP_CONFIG |
| 0x88 | 1 | ucExtHDMIReDrvSlvAddr | UCHAR |
| 0x89 | 1 | ucExtHDMIReDrvRegNum | UCHAR |
| 0x8A | 18 | asExtHDMIRegSetting | ATOM_I2C_REG_INFO[9] |
| 0x9C | 8 | ulReserved | ULONG[2] |
| 0xA4 | 48 | sDispClkVoltageMapping | ATOM_CLK_VOLT_CAPABILITY_V2[8] |
| 0xD4 | 40 | sAvail_SCLK | ATOM_AVAILABLE_SCLK_LIST[5] |
| 0xFC | 4 | ulGMCRestoreResetTime | ULONG |
| 0x100 | 4 | ulReserved4 | ULONG |
| 0x104 | 4 | ulIdleNClk | ULONG |
| 0x108 | 4 | ulDDR_DLL_PowerUpTime | ULONG |
| 0x10C | 4 | ulDDR_PLL_PowerUpTime | ULONG |
| 0x110 | 2 | usPCIEClkSSPercentage | USHORT |
| 0x112 | 2 | usPCIEClkSSType | USHORT |
| 0x114 | 2 | usLvdsSSPercentage | USHORT |
| 0x116 | 2 | usLvdsSSpreadRateIn10Hz | USHORT |
| 0x118 | 2 | usHDMISSPercentage | USHORT |
| 0x11A | 2 | usHDMISSpreadRateIn10Hz | USHORT |
| 0x11C | 2 | usDVISSPercentage | USHORT |
| 0x11E | 2 | usDVISSpreadRateIn10Hz | USHORT |
| 0x120 | 4 | ulGPUReservedSysMemBaseAddrLo | ULONG |
| 0x124 | 4 | ulGPUReservedSysMemBaseAddrHi | ULONG |
| 0x128 | 12 | ulReserved5 | ULONG[3] |
| 0x134 | 2 | usMaxLVDSPclkFreqInSingleLink | USHORT |
| 0x136 | 1 | ucLvdsMisc | UCHAR |
| 0x137 | 1 | ucTravisLVDSVolAdjust | UCHAR |
| 0x138 | 1 | ucLVDSPwrOnSeqDIGONtoDE_in4Ms | UCHAR |
| 0x139 | 1 | ucLVDSPwrOnSeqDEtoVARY_BL_in4Ms | UCHAR |
| 0x13A | 1 | ucLVDSPwrOffSeqVARY_BLtoDE_in4Ms | UCHAR |
| 0x13B | 1 | ucLVDSPwrOffSeqDEtoDIGON_in4Ms | UCHAR |
| 0x13C | 1 | ucLVDSOffToOnDelay_in4Ms | UCHAR |
| 0x13D | 1 | ucLVDSPwrOnSeqVARY_BLtoBLON_in4Ms | UCHAR |
| 0x13E | 1 | ucLVDSPwrOffSeqBLONtoVARY_BL_in4Ms | UCHAR |
| 0x13F | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x140 | 4 | ulLCDBitDepthControlVal | ULONG |
| 0x144 | 16 | ulNbpStateMemclkFreq | ULONG[4] |
| 0x154 | 4 | ulPSPVersion | ULONG |
| 0x158 | 16 | ulNbpStateNClkFreq | ULONG[4] |
| 0x168 | 8 | usNBPStateVoltage | USHORT[4] |
| 0x170 | 2 | usBootUpNBVoltage | USHORT |
| 0x172 | 1 | ucEDPv1_4VSMode | UCHAR |
| 0x173 | 1 | ucReserved2 | UCHAR |
| 0x174 | 140 | sExtDispConnInfo | ATOM_EXTERNAL_DISPLAY_CONNECTION_INFO |

#### DPHY_TIMING_PARA

struct, 5 bytes; also named `_DPHY_TIMING_PARA`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucProfileID | UCHAR |
| 0x01 | 4 | ucPara | ULONG |

#### DPHY_ELEC_PARA

struct, 6 bytes; also named `_DPHY_ELEC_PARA`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 6 | usPara | USHORT[3] |

#### CAMERA_MODULE_INFO

struct, 39 bytes; also named `_CAMERA_MODULE_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucID | UCHAR |
| 0x01 | 8 | strModuleName | UCHAR[8] |
| 0x09 | 30 | asTimingPara | DPHY_TIMING_PARA[6] |

#### FLASHLIGHT_INFO

struct, 9 bytes; also named `_FLASHLIGHT_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucID | UCHAR |
| 0x01 | 8 | strName | UCHAR[8] |

#### CAMERA_DATA

struct, 140 bytes; also named `_CAMERA_DATA`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulVersionCode | ULONG |
| 0x04 | 117 | asCameraInfo | CAMERA_MODULE_INFO[3] |
| 0x79 | 9 | asFlashInfo | FLASHLIGHT_INFO |
| 0x82 | 6 | asDphyElecPara | DPHY_ELEC_PARA |
| 0x88 | 4 | ulCrcVal | ULONG |

#### ATOM_INTEGRATED_SYSTEM_INFO_V1_10

struct, 768 bytes; also named `_ATOM_INTEGRATED_SYSTEM_INFO_V1_10`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulBootUpEngineClock | ULONG |
| 0x08 | 4 | ulDentistVCOFreq | ULONG |
| 0x0C | 4 | ulBootUpUMAClock | ULONG |
| 0x10 | 32 | ulReserved0 | ULONG[8] |
| 0x30 | 4 | ulBootUpReqDisplayVector | ULONG |
| 0x34 | 4 | ulVBIOSMisc | ULONG |
| 0x38 | 4 | ulGPUCapInfo | ULONG |
| 0x3C | 4 | ulReserved1 | ULONG |
| 0x40 | 2 | usRequestedPWMFreqInHz | USHORT |
| 0x42 | 1 | ucHtcTmpLmt | UCHAR |
| 0x43 | 1 | ucHtcHystLmt | UCHAR |
| 0x44 | 4 | ulReserved2 | ULONG |
| 0x48 | 4 | ulSystemConfig | ULONG |
| 0x4C | 4 | ulCPUCapInfo | ULONG |
| 0x50 | 4 | ulReserved3 | ULONG |
| 0x54 | 2 | usGPUReservedSysMemSize | USHORT |
| 0x56 | 2 | usExtDispConnInfoOffset | USHORT |
| 0x58 | 2 | usPanelRefreshRateRange | USHORT |
| 0x5A | 1 | ucMemoryType | UCHAR |
| 0x5B | 1 | ucUMAChannelNumber | UCHAR |
| 0x5C | 40 | ulMsgReserved | ULONG[10] |
| 0x84 | 4 | asTdpConfig | ATOM_TDP_CONFIG |
| 0x88 | 28 | ulReserved | ULONG[7] |
| 0xA4 | 48 | sDispClkVoltageMapping | ATOM_CLK_VOLT_CAPABILITY_V2[8] |
| 0xD4 | 40 | ulReserved6 | ULONG[10] |
| 0xFC | 4 | ulGMCRestoreResetTime | ULONG |
| 0x100 | 4 | ulReserved4 | ULONG |
| 0x104 | 4 | ulIdleNClk | ULONG |
| 0x108 | 4 | ulDDR_DLL_PowerUpTime | ULONG |
| 0x10C | 4 | ulDDR_PLL_PowerUpTime | ULONG |
| 0x110 | 2 | usPCIEClkSSPercentage | USHORT |
| 0x112 | 2 | usPCIEClkSSType | USHORT |
| 0x114 | 2 | usLvdsSSPercentage | USHORT |
| 0x116 | 2 | usLvdsSSpreadRateIn10Hz | USHORT |
| 0x118 | 2 | usHDMISSPercentage | USHORT |
| 0x11A | 2 | usHDMISSpreadRateIn10Hz | USHORT |
| 0x11C | 2 | usDVISSPercentage | USHORT |
| 0x11E | 2 | usDVISSpreadRateIn10Hz | USHORT |
| 0x120 | 4 | ulGPUReservedSysMemBaseAddrLo | ULONG |
| 0x124 | 4 | ulGPUReservedSysMemBaseAddrHi | ULONG |
| 0x128 | 12 | ulReserved5 | ULONG[3] |
| 0x134 | 2 | usMaxLVDSPclkFreqInSingleLink | USHORT |
| 0x136 | 1 | ucLvdsMisc | UCHAR |
| 0x137 | 1 | ucTravisLVDSVolAdjust | UCHAR |
| 0x138 | 1 | ucLVDSPwrOnSeqDIGONtoDE_in4Ms | UCHAR |
| 0x139 | 1 | ucLVDSPwrOnSeqDEtoVARY_BL_in4Ms | UCHAR |
| 0x13A | 1 | ucLVDSPwrOffSeqVARY_BLtoDE_in4Ms | UCHAR |
| 0x13B | 1 | ucLVDSPwrOffSeqDEtoDIGON_in4Ms | UCHAR |
| 0x13C | 1 | ucLVDSOffToOnDelay_in4Ms | UCHAR |
| 0x13D | 1 | ucLVDSPwrOnSeqVARY_BLtoBLON_in4Ms | UCHAR |
| 0x13E | 1 | ucLVDSPwrOffSeqBLONtoVARY_BL_in4Ms | UCHAR |
| 0x13F | 1 | ucMinAllowedBL_Level | UCHAR |
| 0x140 | 4 | ulLCDBitDepthControlVal | ULONG |
| 0x144 | 8 | ulNbpStateMemclkFreq | ULONG[2] |
| 0x14C | 8 | ulReserved7 | ULONG[2] |
| 0x154 | 4 | ulPSPVersion | ULONG |
| 0x158 | 16 | ulNbpStateNClkFreq | ULONG[4] |
| 0x168 | 8 | usNBPStateVoltage | USHORT[4] |
| 0x170 | 2 | usBootUpNBVoltage | USHORT |
| 0x172 | 1 | ucEDPv1_4VSMode | UCHAR |
| 0x173 | 1 | ucReserved2 | UCHAR |
| 0x174 | 140 | sExtDispConnInfo | ATOM_EXTERNAL_DISPLAY_CONNECTION_INFO |
| 0x200 | 140 | asCameraInfo | CAMERA_DATA |
| 0x28C | 116 | ulReserved8 | ULONG[29] |

#### ATOM_FUSION_SYSTEM_INFO_V2

struct, 1024 bytes; also named `_ATOM_FUSION_SYSTEM_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 512 | sIntegratedSysInfo | ATOM_INTEGRATED_SYSTEM_INFO_V1_8 |
| 0x200 | 512 | ulPowerplayTable | ULONG[128] |

#### ATOM_FUSION_SYSTEM_INFO_V3

struct, 1536 bytes; also named `_ATOM_FUSION_SYSTEM_INFO_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 768 | sIntegratedSysInfo | ATOM_INTEGRATED_SYSTEM_INFO_V1_10 |
| 0x300 | 768 | ulPowerplayTable | ULONG[192] |

#### ATOM_I2C_DATA_RECORD

struct, 1 bytes; also named `_ATOM_I2C_DATA_RECORD`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucNunberOfBytes | UCHAR |
| 0x01 | 0 | ucI2CData | UCHAR[] |

#### ATOM_I2C_DEVICE_SETUP_INFO

struct, 4 bytes; also named `_ATOM_I2C_DEVICE_SETUP_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | sucI2cId | ATOM_I2C_ID_CONFIG_ACCESS |
| 0x01 | 1 | ucSSChipID | UCHAR |
| 0x02 | 1 | ucSSChipSlaveAddr | UCHAR |
| 0x03 | 1 | ucNumOfI2CDataRecords | UCHAR |
| 0x04 | 0 | asI2CData | ATOM_I2C_DATA_RECORD[] |

#### ATOM_ASIC_MVDD_INFO

struct, 4 bytes; also named `_ATOM_ASIC_MVDD_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 0 | asI2CSetup | ATOM_I2C_DEVICE_SETUP_INFO[] |

#### ATOM_ASIC_SS_ASSIGNMENT

struct, 12 bytes; also named `_ATOM_ASIC_SS_ASSIGNMENT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetClockRange | ULONG |
| 0x04 | 2 | usSpreadSpectrumPercentage | USHORT |
| 0x06 | 2 | usSpreadRateInKhz | USHORT |
| 0x08 | 1 | ucClockIndication | UCHAR |
| 0x09 | 1 | ucSpreadSpectrumMode | UCHAR |
| 0x0A | 2 | ucReserved | UCHAR[2] |

#### ATOM_ASIC_SS_ASSIGNMENT_V2

struct, 12 bytes; also named `_ATOM_ASIC_SS_ASSIGNMENT_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetClockRange | ULONG |
| 0x04 | 2 | usSpreadSpectrumPercentage | USHORT |
| 0x06 | 2 | usSpreadRateIn10Hz | USHORT |
| 0x08 | 1 | ucClockIndication | UCHAR |
| 0x09 | 1 | ucSpreadSpectrumMode | UCHAR |
| 0x0A | 2 | ucReserved | UCHAR[2] |

#### ATOM_ASIC_INTERNAL_SS_INFO

struct, 52 bytes; also named `_ATOM_ASIC_INTERNAL_SS_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 48 | asSpreadSpectrum | ATOM_ASIC_SS_ASSIGNMENT[4] |

#### ATOM_ASIC_INTERNAL_SS_INFO_V2

struct, 4 bytes; also named `_ATOM_ASIC_INTERNAL_SS_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 0 | asSpreadSpectrum | ATOM_ASIC_SS_ASSIGNMENT_V2[] |

#### ATOM_ASIC_SS_ASSIGNMENT_V3

struct, 12 bytes; also named `_ATOM_ASIC_SS_ASSIGNMENT_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetClockRange | ULONG |
| 0x04 | 2 | usSpreadSpectrumPercentage | USHORT |
| 0x06 | 2 | usSpreadRateIn10Hz | USHORT |
| 0x08 | 1 | ucClockIndication | UCHAR |
| 0x09 | 1 | ucSpreadSpectrumMode | UCHAR |
| 0x0A | 2 | ucReserved | UCHAR[2] |

#### ATOM_ASIC_INTERNAL_SS_INFO_V3

struct, 4 bytes; also named `_ATOM_ASIC_INTERNAL_SS_INFO_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 0 | asSpreadSpectrum | ATOM_ASIC_SS_ASSIGNMENT_V3[] |

#### MEMORY_PLLINIT_PARAMETERS

struct, 8 bytes; also named `_MEMORY_PLLINIT_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulTargetMemoryClock | ULONG |
| 0x04 | 1 | ucAction | UCHAR |
| 0x05 | 1 | ucFbDiv_Hi | UCHAR |
| 0x06 | 1 | ucFbDiv | UCHAR |
| 0x07 | 1 | ucPostDiv | UCHAR |

#### GPIO_PIN_CONTROL_PARAMETERS

struct, 4 bytes; also named `_GPIO_PIN_CONTROL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucGPIO_ID | UCHAR |
| 0x01 | 1 | ucGPIOBitShift | UCHAR |
| 0x02 | 1 | ucGPIOBitVal | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |

#### ENABLE_SCALER_PARAMETERS

struct, 4 bytes; also named `_ENABLE_SCALER_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucScaler | UCHAR |
| 0x01 | 1 | ucEnable | UCHAR |
| 0x02 | 1 | ucTVStandard | UCHAR |
| 0x03 | 1 | ucPadding | UCHAR[1] |

#### ENABLE_HARDWARE_ICON_CURSOR_PARAMETERS

struct, 8 bytes; also named `_ENABLE_HARDWARE_ICON_CURSOR_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | usHWIconHorzVertPosn | ULONG |
| 0x04 | 1 | ucHWIconVertOffset | UCHAR |
| 0x05 | 1 | ucHWIconHorzOffset | UCHAR |
| 0x06 | 1 | ucSelection | UCHAR |
| 0x07 | 1 | ucEnable | UCHAR |

#### ENABLE_HARDWARE_ICON_CURSOR_PS_ALLOCATION

struct, 12 bytes; also named `_ENABLE_HARDWARE_ICON_CURSOR_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sEnableIcon | ENABLE_HARDWARE_ICON_CURSOR_PARAMETERS |
| 0x08 | 4 | sReserved | ENABLE_CRTC_PARAMETERS |

#### ENABLE_GRAPH_SURFACE_PARAMETERS

struct, 8 bytes; also named `_ENABLE_GRAPH_SURFACE_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usHight | USHORT |
| 0x02 | 2 | usWidth | USHORT |
| 0x04 | 1 | ucSurface | UCHAR |
| 0x05 | 3 | ucPadding | UCHAR[3] |

#### ENABLE_GRAPH_SURFACE_PARAMETERS_V1_2

struct, 8 bytes; also named `_ENABLE_GRAPH_SURFACE_PARAMETERS_V1_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usHight | USHORT |
| 0x02 | 2 | usWidth | USHORT |
| 0x04 | 1 | ucSurface | UCHAR |
| 0x05 | 1 | ucEnable | UCHAR |
| 0x06 | 2 | ucPadding | UCHAR[2] |

#### ENABLE_GRAPH_SURFACE_PARAMETERS_V1_3

struct, 8 bytes; also named `_ENABLE_GRAPH_SURFACE_PARAMETERS_V1_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usHight | USHORT |
| 0x02 | 2 | usWidth | USHORT |
| 0x04 | 1 | ucSurface | UCHAR |
| 0x05 | 1 | ucEnable | UCHAR |
| 0x06 | 2 | usDeviceId | USHORT |

#### ENABLE_GRAPH_SURFACE_PARAMETERS_V1_4

struct, 12 bytes; also named `_ENABLE_GRAPH_SURFACE_PARAMETERS_V1_4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usHight | USHORT |
| 0x02 | 2 | usWidth | USHORT |
| 0x04 | 2 | usGraphPitch | USHORT |
| 0x06 | 1 | ucColorDepth | UCHAR |
| 0x07 | 1 | ucPixelFormat | UCHAR |
| 0x08 | 1 | ucSurface | UCHAR |
| 0x09 | 1 | ucEnable | UCHAR |
| 0x0A | 1 | ucModeType | UCHAR |
| 0x0B | 1 | ucReserved | UCHAR |

#### ENABLE_GRAPH_SURFACE_PS_ALLOCATION

struct, 12 bytes; also named `_ENABLE_GRAPH_SURFACE_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sSetSurface | ENABLE_GRAPH_SURFACE_PARAMETERS |
| 0x08 | 4 | sReserved | ENABLE_YUV_PS_ALLOCATION |

#### MEMORY_CLEAN_UP_PARAMETERS

struct, 4 bytes; also named `_MEMORY_CLEAN_UP_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usMemoryStart | USHORT |
| 0x02 | 2 | usMemorySize | USHORT |

#### GET_DISPLAY_SURFACE_SIZE_PARAMETERS

struct, 4 bytes; also named `_GET_DISPLAY_SURFACE_SIZE_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usX_Size | USHORT |
| 0x02 | 2 | usY_Size | USHORT |

#### GET_DISPLAY_SURFACE_SIZE_PARAMETERS_V2

struct, 8 bytes; also named `_GET_DISPLAY_SURFACE_SIZE_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | (anonymous) | union |
| 0x00 | 2 | usX_Size | USHORT |
| 0x00 | 2 | usSurface | USHORT |
| 0x02 | 2 | usY_Size | USHORT |
| 0x04 | 2 | usDispXStart | USHORT |
| 0x06 | 2 | usDispYStart | USHORT |

#### PALETTE_DATA_CONTROL_PARAMETERS_V3

struct, 8 bytes; also named `_PALETTE_DATA_CONTROL_PARAMETERS_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucLutId | UCHAR |
| 0x01 | 1 | ucAction | UCHAR |
| 0x02 | 2 | usLutStartIndex | USHORT |
| 0x04 | 2 | usLutLength | USHORT |
| 0x06 | 2 | usLutOffsetInVram | USHORT |

#### INTERRUPT_SERVICE_PARAMETER_V2

struct, 4 bytes; also named `_INTERRUPT_SERVICE_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucInterruptId | UCHAR |
| 0x01 | 1 | ucServiceId | UCHAR |
| 0x02 | 1 | ucStatus | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |

#### EFUSE_INPUT_PARAMETER

struct, 4 bytes; also named `_EFUSE_INPUT_PARAMETER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEfuseIndex | USHORT |
| 0x02 | 1 | ucBitShift | UCHAR |
| 0x03 | 1 | ucBitLength | UCHAR |

#### READ_EFUSE_VALUE_PARAMETER

union, 4 bytes; also named `_READ_EFUSE_VALUE_PARAMETER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sEfuse | EFUSE_INPUT_PARAMETER |
| 0x00 | 4 | ulEfuseValue | ULONG |

#### INDIRECT_IO_ACCESS

struct, 260 bytes; also named `_INDIRECT_IO_ACCESS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 256 | IOAccessSequence | UCHAR[256] |

#### ATOM_OEM_INFO

struct, 5 bytes; also named `_ATOM_OEM_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | sucI2cId | ATOM_I2C_ID_CONFIG_ACCESS |

#### ATOM_TV_MODE

struct, 2 bytes; also named `_ATOM_TV_MODE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucVMode_Num | UCHAR |
| 0x01 | 1 | ucTV_Mode_Num | UCHAR |

#### ATOM_BIOS_INT_TVSTD_MODE

struct, 14 bytes; also named `_ATOM_BIOS_INT_TVSTD_MODE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usTV_Mode_LUT_Offset | USHORT |
| 0x06 | 2 | usTV_FIFO_Offset | USHORT |
| 0x08 | 2 | usNTSC_Tbl_Offset | USHORT |
| 0x0A | 2 | usPAL_Tbl_Offset | USHORT |
| 0x0C | 2 | usCV_Tbl_Offset | USHORT |

#### ATOM_TV_MODE_SCALER_PTR

struct, 5 bytes; also named `_ATOM_TV_MODE_SCALER_PTR`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | ucFilter0_Offset | USHORT |
| 0x02 | 2 | usFilter1_Offset | USHORT |
| 0x04 | 1 | ucTV_Mode_Num | UCHAR |

#### ATOM_STANDARD_VESA_TIMING

struct, 452 bytes; also named `_ATOM_STANDARD_VESA_TIMING`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 448 | aModeTimings | ATOM_DTD_FORMAT[16] |

#### ATOM_STD_FORMAT

struct, 8 bytes; also named `_ATOM_STD_FORMAT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usSTD_HDisp | USHORT |
| 0x02 | 2 | usSTD_VDisp | USHORT |
| 0x04 | 2 | usSTD_RefreshRate | USHORT |
| 0x06 | 2 | usReserved | USHORT |

#### ATOM_VESA_TO_EXTENDED_MODE

struct, 4 bytes; also named `_ATOM_VESA_TO_EXTENDED_MODE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usVESA_ModeNumber | USHORT |
| 0x02 | 2 | usExtendedModeNumber | USHORT |

#### ATOM_VESA_TO_INTENAL_MODE_LUT

struct, 308 bytes; also named `_ATOM_VESA_TO_INTENAL_MODE_LUT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 304 | asVESA_ToExtendedModeInfo | ATOM_VESA_TO_EXTENDED_MODE[76] |

#### ATOM_MEMORY_VENDOR_BLOCK

struct, 8 bytes; also named `_ATOM_MEMORY_VENDOR_BLOCK`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucMemoryType | UCHAR |
| 0x01 | 1 | ucMemoryVendor | UCHAR |
| 0x02 | 1 | ucAdjMCId | UCHAR |
| 0x03 | 1 | ucDynClkId | UCHAR |
| 0x04 | 4 | ulDllResetClkRange | ULONG |

#### ATOM_MEMORY_SETTING_ID_CONFIG

struct, 4 bytes; also named `_ATOM_MEMORY_SETTING_ID_CONFIG`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 23:0 | ulMemClockRange | ULONG |
| 0x00 | bits 31:24 | ucMemBlkId | ULONG |

#### ATOM_MEMORY_SETTING_ID_CONFIG_ACCESS

union, 4 bytes; also named `_ATOM_MEMORY_SETTING_ID_CONFIG_ACCESS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | slAccess | ATOM_MEMORY_SETTING_ID_CONFIG |
| 0x00 | 4 | ulAccess | ULONG |

#### ATOM_MEMORY_SETTING_DATA_BLOCK

struct, 8 bytes; also named `_ATOM_MEMORY_SETTING_DATA_BLOCK`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulMemoryID | ATOM_MEMORY_SETTING_ID_CONFIG_ACCESS |
| 0x04 | 4 | aulMemData | ULONG[1] |

#### ATOM_INIT_REG_INDEX_FORMAT

struct, 3 bytes; also named `_ATOM_INIT_REG_INDEX_FORMAT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usRegIndex | USHORT |
| 0x02 | 1 | ucPreRegDataLength | UCHAR |

#### ATOM_INIT_REG_BLOCK

struct, 15 bytes; also named `_ATOM_INIT_REG_BLOCK`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usRegIndexTblSize | USHORT |
| 0x02 | 2 | usRegDataBlkSize | USHORT |
| 0x04 | 3 | asRegIndexBuf | ATOM_INIT_REG_INDEX_FORMAT[1] |
| 0x07 | 8 | asRegDataBuf | ATOM_MEMORY_SETTING_DATA_BLOCK[1] |

#### ATOM_MC_INIT_PARAM_TABLE

struct, 170 bytes; also named `_ATOM_MC_INIT_PARAM_TABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usAdjustARB_SEQDataOffset | USHORT |
| 0x06 | 2 | usMCInitMemTypeTblOffset | USHORT |
| 0x08 | 2 | usMCInitCommonTblOffset | USHORT |
| 0x0A | 2 | usMCInitPowerDownTblOffset | USHORT |
| 0x0C | 128 | ulARB_SEQDataBuf | ULONG[32] |
| 0x8C | 15 | asMCInitMemType | ATOM_INIT_REG_BLOCK |
| 0x9B | 15 | asMCInitCommon | ATOM_INIT_REG_BLOCK |

#### ATOM_REG_INIT_SETTING

struct, 6 bytes; also named `_ATOM_REG_INIT_SETTING`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usRegIndex | USHORT |
| 0x02 | 4 | ulRegValue | ULONG |

#### ATOM_MC_INIT_PARAM_TABLE_V2_1

struct, 20 bytes; also named `_ATOM_MC_INIT_PARAM_TABLE_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulMCUcodeVersion | ULONG |
| 0x08 | 4 | ulMCUcodeRomStartAddr | ULONG |
| 0x0C | 4 | ulMCUcodeLength | ULONG |
| 0x10 | 2 | usMcRegInitTableOffset | USHORT |
| 0x12 | 2 | usReserved | USHORT |

#### MCuCodeHeader

struct, 16 bytes; also named `_MCuCodeHeader`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulSignature | ULONG |
| 0x04 | 1 | ucRevision | UCHAR |
| 0x05 | 1 | ucChecksum | UCHAR |
| 0x06 | 1 | ucReserved1 | UCHAR |
| 0x07 | 1 | ucReserved2 | UCHAR |
| 0x08 | 2 | usParametersLength | USHORT |
| 0x0A | 2 | usUCodeLength | USHORT |
| 0x0C | 2 | usReserved1 | USHORT |
| 0x0E | 2 | usReserved2 | USHORT |

#### ATOM_VRAM_MODULE_V1

struct, 24 bytes; also named `_ATOM_VRAM_MODULE_V1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulReserved | ULONG |
| 0x04 | 2 | usEMRSValue | USHORT |
| 0x06 | 2 | usMRSValue | USHORT |
| 0x08 | 2 | usReserved | USHORT |
| 0x0A | 1 | ucExtMemoryID | UCHAR |
| 0x0B | 1 | ucMemoryType | UCHAR |
| 0x0C | 1 | ucMemoryVenderID | UCHAR |
| 0x0D | 1 | ucMemoryDeviceCfg | UCHAR |
| 0x0E | 1 | ucRow | UCHAR |
| 0x0F | 1 | ucColumn | UCHAR |
| 0x10 | 1 | ucBank | UCHAR |
| 0x11 | 1 | ucRank | UCHAR |
| 0x12 | 1 | ucChannelNum | UCHAR |
| 0x13 | 1 | ucChannelConfig | UCHAR |
| 0x14 | 1 | ucDefaultMVDDQ_ID | UCHAR |
| 0x15 | 1 | ucDefaultMVDDC_ID | UCHAR |
| 0x16 | 2 | ucReserved | UCHAR[2] |

#### ATOM_VRAM_MODULE_V2

struct, 42 bytes; also named `_ATOM_VRAM_MODULE_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulReserved | ULONG |
| 0x04 | 4 | ulFlags | ULONG |
| 0x08 | 4 | ulEngineClock | ULONG |
| 0x0C | 4 | ulMemoryClock | ULONG |
| 0x10 | 2 | usEMRS2Value | USHORT |
| 0x12 | 2 | usEMRS3Value | USHORT |
| 0x14 | 2 | usEMRSValue | USHORT |
| 0x16 | 2 | usMRSValue | USHORT |
| 0x18 | 2 | usReserved | USHORT |
| 0x1A | 1 | ucExtMemoryID | UCHAR |
| 0x1B | 1 | ucMemoryType | UCHAR |
| 0x1C | 1 | ucMemoryVenderID | UCHAR |
| 0x1D | 1 | ucMemoryDeviceCfg | UCHAR |
| 0x1E | 1 | ucRow | UCHAR |
| 0x1F | 1 | ucColumn | UCHAR |
| 0x20 | 1 | ucBank | UCHAR |
| 0x21 | 1 | ucRank | UCHAR |
| 0x22 | 1 | ucChannelNum | UCHAR |
| 0x23 | 1 | ucChannelConfig | UCHAR |
| 0x24 | 1 | ucDefaultMVDDQ_ID | UCHAR |
| 0x25 | 1 | ucDefaultMVDDC_ID | UCHAR |
| 0x26 | 1 | ucRefreshRateFactor | UCHAR |
| 0x27 | 3 | ucReserved | UCHAR[3] |

#### ATOM_MEMORY_TIMING_FORMAT

struct, 24 bytes; also named `_ATOM_MEMORY_TIMING_FORMAT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClkRange | ULONG |
| 0x04 | 2 | (anonymous) | union |
| 0x04 | 2 | usMRS | USHORT |
| 0x04 | 2 | usDDR3_MR0 | USHORT |
| 0x06 | 2 | (anonymous) | union |
| 0x06 | 2 | usEMRS | USHORT |
| 0x06 | 2 | usDDR3_MR1 | USHORT |
| 0x08 | 1 | ucCL | UCHAR |
| 0x09 | 1 | ucWL | UCHAR |
| 0x0A | 1 | uctRAS | UCHAR |
| 0x0B | 1 | uctRC | UCHAR |
| 0x0C | 1 | uctRFC | UCHAR |
| 0x0D | 1 | uctRCDR | UCHAR |
| 0x0E | 1 | uctRCDW | UCHAR |
| 0x0F | 1 | uctRP | UCHAR |
| 0x10 | 1 | uctRRD | UCHAR |
| 0x11 | 1 | uctWR | UCHAR |
| 0x12 | 1 | uctWTR | UCHAR |
| 0x13 | 1 | uctPDIX | UCHAR |
| 0x14 | 1 | uctFAW | UCHAR |
| 0x15 | 1 | uctAOND | UCHAR |
| 0x16 | 2 | (anonymous) | union |
| 0x16 | 2 | (anonymous) | struct |
| 0x16 | 1 | ucflag | UCHAR |
| 0x17 | 1 | ucReserved | UCHAR |
| 0x16 | 2 | usDDR3_MR2 | USHORT |

#### ATOM_MEMORY_TIMING_FORMAT_V1

struct, 33 bytes; also named `_ATOM_MEMORY_TIMING_FORMAT_V1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClkRange | ULONG |
| 0x04 | 2 | usMRS | USHORT |
| 0x06 | 2 | usEMRS | USHORT |
| 0x08 | 1 | ucCL | UCHAR |
| 0x09 | 1 | ucWL | UCHAR |
| 0x0A | 1 | uctRAS | UCHAR |
| 0x0B | 1 | uctRC | UCHAR |
| 0x0C | 1 | uctRFC | UCHAR |
| 0x0D | 1 | uctRCDR | UCHAR |
| 0x0E | 1 | uctRCDW | UCHAR |
| 0x0F | 1 | uctRP | UCHAR |
| 0x10 | 1 | uctRRD | UCHAR |
| 0x11 | 1 | uctWR | UCHAR |
| 0x12 | 1 | uctWTR | UCHAR |
| 0x13 | 1 | uctPDIX | UCHAR |
| 0x14 | 1 | uctFAW | UCHAR |
| 0x15 | 1 | uctAOND | UCHAR |
| 0x16 | 1 | ucflag | UCHAR |
| 0x17 | 1 | uctCCDL | UCHAR |
| 0x18 | 1 | uctCRCRL | UCHAR |
| 0x19 | 1 | uctCRCWL | UCHAR |
| 0x1A | 1 | uctCKE | UCHAR |
| 0x1B | 1 | uctCKRSE | UCHAR |
| 0x1C | 1 | uctCKRSX | UCHAR |
| 0x1D | 1 | uctFAW32 | UCHAR |
| 0x1E | 1 | ucMR5lo | UCHAR |
| 0x1F | 1 | ucMR5hi | UCHAR |
| 0x20 | 1 | ucTerminator | UCHAR |

#### ATOM_MEMORY_TIMING_FORMAT_V2

struct, 36 bytes; also named `_ATOM_MEMORY_TIMING_FORMAT_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulClkRange | ULONG |
| 0x04 | 2 | usMRS | USHORT |
| 0x06 | 2 | usEMRS | USHORT |
| 0x08 | 1 | ucCL | UCHAR |
| 0x09 | 1 | ucWL | UCHAR |
| 0x0A | 1 | uctRAS | UCHAR |
| 0x0B | 1 | uctRC | UCHAR |
| 0x0C | 1 | uctRFC | UCHAR |
| 0x0D | 1 | uctRCDR | UCHAR |
| 0x0E | 1 | uctRCDW | UCHAR |
| 0x0F | 1 | uctRP | UCHAR |
| 0x10 | 1 | uctRRD | UCHAR |
| 0x11 | 1 | uctWR | UCHAR |
| 0x12 | 1 | uctWTR | UCHAR |
| 0x13 | 1 | uctPDIX | UCHAR |
| 0x14 | 1 | uctFAW | UCHAR |
| 0x15 | 1 | uctAOND | UCHAR |
| 0x16 | 1 | ucflag | UCHAR |
| 0x17 | 1 | uctCCDL | UCHAR |
| 0x18 | 1 | uctCRCRL | UCHAR |
| 0x19 | 1 | uctCRCWL | UCHAR |
| 0x1A | 1 | uctCKE | UCHAR |
| 0x1B | 1 | uctCKRSE | UCHAR |
| 0x1C | 1 | uctCKRSX | UCHAR |
| 0x1D | 1 | uctFAW32 | UCHAR |
| 0x1E | 1 | ucMR4lo | UCHAR |
| 0x1F | 1 | ucMR4hi | UCHAR |
| 0x20 | 1 | ucMR5lo | UCHAR |
| 0x21 | 1 | ucMR5hi | UCHAR |
| 0x22 | 1 | ucTerminator | UCHAR |
| 0x23 | 1 | ucReserved | UCHAR |

#### ATOM_MEMORY_FORMAT

struct, 140 bytes; also named `_ATOM_MEMORY_FORMAT`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulDllDisClock | ULONG |
| 0x04 | 2 | (anonymous) | union |
| 0x04 | 2 | usEMRS2Value | USHORT |
| 0x04 | 2 | usDDR3_Reserved | USHORT |
| 0x06 | 2 | (anonymous) | union |
| 0x06 | 2 | usEMRS3Value | USHORT |
| 0x06 | 2 | usDDR3_MR3 | USHORT |
| 0x08 | 1 | ucMemoryType | UCHAR |
| 0x09 | 1 | ucMemoryVenderID | UCHAR |
| 0x0A | 1 | ucRow | UCHAR |
| 0x0B | 1 | ucColumn | UCHAR |
| 0x0C | 1 | ucBank | UCHAR |
| 0x0D | 1 | ucRank | UCHAR |
| 0x0E | 1 | ucBurstSize | UCHAR |
| 0x0F | 1 | ucDllDisBit | UCHAR |
| 0x10 | 1 | ucRefreshRateFactor | UCHAR |
| 0x11 | 1 | ucDensity | UCHAR |
| 0x12 | 1 | ucPreamble | UCHAR |
| 0x13 | 1 | ucMemAttrib | UCHAR |
| 0x14 | 120 | asMemTiming | ATOM_MEMORY_TIMING_FORMAT[5] |

#### ATOM_VRAM_MODULE_V3

struct, 156 bytes; also named `_ATOM_VRAM_MODULE_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulChannelMapCfg | ULONG |
| 0x04 | 2 | usSize | USHORT |
| 0x06 | 2 | usDefaultMVDDQ | USHORT |
| 0x08 | 2 | usDefaultMVDDC | USHORT |
| 0x0A | 1 | ucExtMemoryID | UCHAR |
| 0x0B | 1 | ucChannelNum | UCHAR |
| 0x0C | 1 | ucChannelSize | UCHAR |
| 0x0D | 1 | ucVREFI | UCHAR |
| 0x0E | 1 | ucNPL_RT | UCHAR |
| 0x0F | 1 | ucFlag | UCHAR |
| 0x10 | 140 | asMemory | ATOM_MEMORY_FORMAT |

#### ATOM_VRAM_MODULE_V4

struct, 152 bytes; also named `_ATOM_VRAM_MODULE_V4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulChannelMapCfg | ULONG |
| 0x04 | 2 | usModuleSize | USHORT |
| 0x06 | 2 | usPrivateReserved | USHORT |
| 0x08 | 2 | usReserved | USHORT |
| 0x0A | 1 | ucExtMemoryID | UCHAR |
| 0x0B | 1 | ucMemoryType | UCHAR |
| 0x0C | 1 | ucChannelNum | UCHAR |
| 0x0D | 1 | ucChannelWidth | UCHAR |
| 0x0E | 1 | ucDensity | UCHAR |
| 0x0F | 1 | ucFlag | UCHAR |
| 0x10 | 1 | ucMisc | UCHAR |
| 0x11 | 1 | ucVREFI | UCHAR |
| 0x12 | 1 | ucNPL_RT | UCHAR |
| 0x13 | 1 | ucPreamble | UCHAR |
| 0x14 | 1 | ucMemorySize | UCHAR |
| 0x15 | 3 | ucReserved | UCHAR[3] |
| 0x18 | 2 | (anonymous) | union |
| 0x18 | 2 | usEMRS2Value | USHORT |
| 0x18 | 2 | usDDR3_Reserved | USHORT |
| 0x1A | 2 | (anonymous) | union |
| 0x1A | 2 | usEMRS3Value | USHORT |
| 0x1A | 2 | usDDR3_MR3 | USHORT |
| 0x1C | 1 | ucMemoryVenderID | UCHAR |
| 0x1D | 1 | ucRefreshRateFactor | UCHAR |
| 0x1E | 2 | ucReserved2 | UCHAR[2] |
| 0x20 | 120 | asMemTiming | ATOM_MEMORY_TIMING_FORMAT[5] |

#### ATOM_VRAM_MODULE_V5

struct, 197 bytes; also named `_ATOM_VRAM_MODULE_V5`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulChannelMapCfg | ULONG |
| 0x04 | 2 | usModuleSize | USHORT |
| 0x06 | 2 | usPrivateReserved | USHORT |
| 0x08 | 2 | usReserved | USHORT |
| 0x0A | 1 | ucExtMemoryID | UCHAR |
| 0x0B | 1 | ucMemoryType | UCHAR |
| 0x0C | 1 | ucChannelNum | UCHAR |
| 0x0D | 1 | ucChannelWidth | UCHAR |
| 0x0E | 1 | ucDensity | UCHAR |
| 0x0F | 1 | ucFlag | UCHAR |
| 0x10 | 1 | ucMisc | UCHAR |
| 0x11 | 1 | ucVREFI | UCHAR |
| 0x12 | 1 | ucNPL_RT | UCHAR |
| 0x13 | 1 | ucPreamble | UCHAR |
| 0x14 | 1 | ucMemorySize | UCHAR |
| 0x15 | 3 | ucReserved | UCHAR[3] |
| 0x18 | 2 | usEMRS2Value | USHORT |
| 0x1A | 2 | usEMRS3Value | USHORT |
| 0x1C | 1 | ucMemoryVenderID | UCHAR |
| 0x1D | 1 | ucRefreshRateFactor | UCHAR |
| 0x1E | 1 | ucFIFODepth | UCHAR |
| 0x1F | 1 | ucCDR_Bandwidth | UCHAR |
| 0x20 | 165 | asMemTiming | ATOM_MEMORY_TIMING_FORMAT_V1[5] |

#### ATOM_VRAM_MODULE_V6

struct, 212 bytes; also named `_ATOM_VRAM_MODULE_V6`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulChannelMapCfg | ULONG |
| 0x04 | 2 | usModuleSize | USHORT |
| 0x06 | 2 | usPrivateReserved | USHORT |
| 0x08 | 2 | usReserved | USHORT |
| 0x0A | 1 | ucExtMemoryID | UCHAR |
| 0x0B | 1 | ucMemoryType | UCHAR |
| 0x0C | 1 | ucChannelNum | UCHAR |
| 0x0D | 1 | ucChannelWidth | UCHAR |
| 0x0E | 1 | ucDensity | UCHAR |
| 0x0F | 1 | ucFlag | UCHAR |
| 0x10 | 1 | ucMisc | UCHAR |
| 0x11 | 1 | ucVREFI | UCHAR |
| 0x12 | 1 | ucNPL_RT | UCHAR |
| 0x13 | 1 | ucPreamble | UCHAR |
| 0x14 | 1 | ucMemorySize | UCHAR |
| 0x15 | 3 | ucReserved | UCHAR[3] |
| 0x18 | 2 | usEMRS2Value | USHORT |
| 0x1A | 2 | usEMRS3Value | USHORT |
| 0x1C | 1 | ucMemoryVenderID | UCHAR |
| 0x1D | 1 | ucRefreshRateFactor | UCHAR |
| 0x1E | 1 | ucFIFODepth | UCHAR |
| 0x1F | 1 | ucCDR_Bandwidth | UCHAR |
| 0x20 | 180 | asMemTiming | ATOM_MEMORY_TIMING_FORMAT_V2[5] |

#### ATOM_VRAM_MODULE_V7

struct, 52 bytes; also named `_ATOM_VRAM_MODULE_V7`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulChannelMapCfg | ULONG |
| 0x04 | 2 | usModuleSize | USHORT |
| 0x06 | 2 | usPrivateReserved | USHORT |
| 0x08 | 2 | usEnableChannels | USHORT |
| 0x0A | 1 | ucExtMemoryID | UCHAR |
| 0x0B | 1 | ucMemoryType | UCHAR |
| 0x0C | 1 | ucChannelNum | UCHAR |
| 0x0D | 1 | ucChannelWidth | UCHAR |
| 0x0E | 1 | ucDensity | UCHAR |
| 0x0F | 1 | ucReserve | UCHAR |
| 0x10 | 1 | ucMisc | UCHAR |
| 0x11 | 1 | ucVREFI | UCHAR |
| 0x12 | 1 | ucNPL_RT | UCHAR |
| 0x13 | 1 | ucPreamble | UCHAR |
| 0x14 | 1 | ucMemorySize | UCHAR |
| 0x15 | 2 | usSEQSettingOffset | USHORT |
| 0x17 | 1 | ucReserved | UCHAR |
| 0x18 | 2 | usEMRS2Value | USHORT |
| 0x1A | 2 | usEMRS3Value | USHORT |
| 0x1C | 1 | ucMemoryVenderID | UCHAR |
| 0x1D | 1 | ucRefreshRateFactor | UCHAR |
| 0x1E | 1 | ucFIFODepth | UCHAR |
| 0x1F | 1 | ucCDR_Bandwidth | UCHAR |
| 0x20 | 20 | strMemPNString | char[20] |

#### ATOM_VRAM_MODULE_V8

struct, 64 bytes; also named `_ATOM_VRAM_MODULE_V8`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulChannelMapCfg | ULONG |
| 0x04 | 2 | usModuleSize | USHORT |
| 0x06 | 2 | usMcRamCfg | USHORT |
| 0x08 | 2 | usEnableChannels | USHORT |
| 0x0A | 1 | ucExtMemoryID | UCHAR |
| 0x0B | 1 | ucMemoryType | UCHAR |
| 0x0C | 1 | ucChannelNum | UCHAR |
| 0x0D | 1 | ucChannelWidth | UCHAR |
| 0x0E | 1 | ucDensity | UCHAR |
| 0x0F | 1 | ucBankCol | UCHAR |
| 0x10 | 1 | ucMisc | UCHAR |
| 0x11 | 1 | ucVREFI | UCHAR |
| 0x12 | 2 | usReserved | USHORT |
| 0x14 | 2 | usMemorySize | USHORT |
| 0x16 | 1 | ucMcTunningSetId | UCHAR |
| 0x17 | 1 | ucRowNum | UCHAR |
| 0x18 | 2 | usEMRS2Value | USHORT |
| 0x1A | 2 | usEMRS3Value | USHORT |
| 0x1C | 1 | ucMemoryVenderID | UCHAR |
| 0x1D | 1 | ucRefreshRateFactor | UCHAR |
| 0x1E | 1 | ucFIFODepth | UCHAR |
| 0x1F | 1 | ucCDR_Bandwidth | UCHAR |
| 0x20 | 4 | ulChannelMapCfg1 | ULONG |
| 0x24 | 4 | ulBankMapCfg | ULONG |
| 0x28 | 4 | ulReserved | ULONG |
| 0x2C | 20 | strMemPNString | char[20] |

#### ATOM_VRAM_INFO_V2

struct, 2501 bytes; also named `_ATOM_VRAM_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucNumOfVRAMModule | UCHAR |
| 0x05 | 2496 | aVramInfo | ATOM_VRAM_MODULE[ATOM_MAX_NUMBER_OF_VRAM_MODULE = 16] |

#### ATOM_VRAM_INFO_V3

struct, 2531 bytes; also named `_ATOM_VRAM_INFO_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usMemAdjustTblOffset | USHORT |
| 0x06 | 2 | usMemClkPatchTblOffset | USHORT |
| 0x08 | 2 | usRerseved | USHORT |
| 0x0A | 9 | aVID_PinsShift | UCHAR[9] |
| 0x13 | 1 | ucNumOfVRAMModule | UCHAR |
| 0x14 | 2496 | aVramInfo | ATOM_VRAM_MODULE[ATOM_MAX_NUMBER_OF_VRAM_MODULE = 16] |
| 0x9D4 | 15 | asMemPatch | ATOM_INIT_REG_BLOCK |

#### ATOM_VRAM_INFO_V4

struct, 2467 bytes; also named `_ATOM_VRAM_INFO_V4`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usMemAdjustTblOffset | USHORT |
| 0x06 | 2 | usMemClkPatchTblOffset | USHORT |
| 0x08 | 2 | usRerseved | USHORT |
| 0x0A | 1 | ucMemDQ7_0ByteRemap | UCHAR |
| 0x0B | 4 | ulMemDQ7_0BitRemap | ULONG |
| 0x0F | 4 | ucReservde | UCHAR[4] |
| 0x13 | 1 | ucNumOfVRAMModule | UCHAR |
| 0x14 | 2432 | aVramInfo | ATOM_VRAM_MODULE_V4[ATOM_MAX_NUMBER_OF_VRAM_MODULE = 16] |
| 0x994 | 15 | asMemPatch | ATOM_INIT_REG_BLOCK |

#### ATOM_VRAM_INFO_HEADER_V2_1

struct, 852 bytes; also named `_ATOM_VRAM_INFO_HEADER_V2_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usMemAdjustTblOffset | USHORT |
| 0x06 | 2 | usMemClkPatchTblOffset | USHORT |
| 0x08 | 2 | usPerBytePresetOffset | USHORT |
| 0x0A | 6 | usReserved | USHORT[3] |
| 0x10 | 1 | ucNumOfVRAMModule | UCHAR |
| 0x11 | 1 | ucMemoryClkPatchTblVer | UCHAR |
| 0x12 | 1 | ucVramModuleVer | UCHAR |
| 0x13 | 1 | ucReserved | UCHAR |
| 0x14 | 832 | aVramInfo | ATOM_VRAM_MODULE_V7[ATOM_MAX_NUMBER_OF_VRAM_MODULE = 16] |

#### ATOM_VRAM_INFO_HEADER_V2_2

struct, 1044 bytes; also named `_ATOM_VRAM_INFO_HEADER_V2_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usMemAdjustTblOffset | USHORT |
| 0x06 | 2 | usMemClkPatchTblOffset | USHORT |
| 0x08 | 2 | usMcAdjustPerTileTblOffset | USHORT |
| 0x0A | 2 | usMcPhyInitTableOffset | USHORT |
| 0x0C | 2 | usDramDataRemapTblOffset | USHORT |
| 0x0E | 2 | usReserved1 | USHORT |
| 0x10 | 1 | ucNumOfVRAMModule | UCHAR |
| 0x11 | 1 | ucMemoryClkPatchTblVer | UCHAR |
| 0x12 | 1 | ucVramModuleVer | UCHAR |
| 0x13 | 1 | ucMcPhyTileNum | UCHAR |
| 0x14 | 1024 | aVramInfo | ATOM_VRAM_MODULE_V8[ATOM_MAX_NUMBER_OF_VRAM_MODULE = 16] |

#### ATOM_DRAM_DATA_REMAP

struct, 34 bytes; also named `_ATOM_DRAM_DATA_REMAP`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucByteRemapCh0 | UCHAR |
| 0x01 | 1 | ucByteRemapCh1 | UCHAR |
| 0x02 | 4 | ulByte0BitRemapCh0 | ULONG |
| 0x06 | 4 | ulByte1BitRemapCh0 | ULONG |
| 0x0A | 4 | ulByte2BitRemapCh0 | ULONG |
| 0x0E | 4 | ulByte3BitRemapCh0 | ULONG |
| 0x12 | 4 | ulByte0BitRemapCh1 | ULONG |
| 0x16 | 4 | ulByte1BitRemapCh1 | ULONG |
| 0x1A | 4 | ulByte2BitRemapCh1 | ULONG |
| 0x1E | 4 | ulByte3BitRemapCh1 | ULONG |

#### ATOM_VRAM_GPIO_DETECTION_INFO

struct, 13 bytes; also named `_ATOM_VRAM_GPIO_DETECTION_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 9 | aVID_PinsShift | UCHAR[9] |

#### ATOM_MEMORY_TRAINING_INFO

struct, 23 bytes; also named `_ATOM_MEMORY_TRAINING_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucTrainingLoop | UCHAR |
| 0x05 | 3 | ucReserved | UCHAR[3] |
| 0x08 | 15 | asMemTrainingSetting | ATOM_INIT_REG_BLOCK |

#### ATOM_MEMORY_TRAINING_INFO_V3_1

struct, 16 bytes; also named `_ATOM_MEMORY_TRAINING_INFO_V3_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 4 | ulMCUcodeVersion | ULONG |
| 0x08 | 2 | usMCIOInitLen | USHORT |
| 0x0A | 2 | usMCUcodeLen | USHORT |
| 0x0C | 2 | usMCIORegInitOffset | USHORT |
| 0x0E | 2 | usMCUcodeOffset | USHORT |

#### SW_I2C_CNTL_DATA_PARAMETERS

struct, 4 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucControl | UCHAR |
| 0x01 | 1 | ucData | UCHAR |
| 0x02 | 1 | ucSatus | UCHAR |
| 0x03 | 1 | ucTemp | UCHAR |

#### SW_I2C_IO_DATA_PARAMETERS

struct, 4 bytes; also named `_SW_I2C_IO_DATA_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | GPIO_Info | USHORT |
| 0x02 | 1 | ucAct | UCHAR |
| 0x03 | 1 | ucData | UCHAR |

#### PTR_32_BIT_STRUCTURE

struct, 4 bytes; also named `_PTR_32_BIT_STRUCTURE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | Offset16 | USHORT |
| 0x02 | 2 | Segment16 | USHORT |

#### PTR_32_BIT_UNION

union, 4 bytes; also named `_PTR_32_BIT_UNION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | SegmentOffset | PTR_32_BIT_STRUCTURE |
| 0x00 | 4 | Ptr32_Bit | ULONG |

#### VBE_1_2_INFO_BLOCK_UPDATABLE

struct, 20 bytes; also named `_VBE_1_2_INFO_BLOCK_UPDATABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | VbeSignature | UCHAR[4] |
| 0x04 | 2 | VbeVersion | USHORT |
| 0x06 | 4 | OemStringPtr | PTR_32_BIT_UNION |
| 0x0A | 4 | Capabilities | UCHAR[4] |
| 0x0E | 4 | VideoModePtr | PTR_32_BIT_UNION |
| 0x12 | 2 | TotalMemory | USHORT |

#### VBE_2_0_INFO_BLOCK_UPDATABLE

struct, 34 bytes; also named `_VBE_2_0_INFO_BLOCK_UPDATABLE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 20 | CommonBlock | VBE_1_2_INFO_BLOCK_UPDATABLE |
| 0x14 | 2 | OemSoftRev | USHORT |
| 0x16 | 4 | OemVendorNamePtr | PTR_32_BIT_UNION |
| 0x1A | 4 | OemProductNamePtr | PTR_32_BIT_UNION |
| 0x1E | 4 | OemProductRevPtr | PTR_32_BIT_UNION |

#### VBE_VERSION_UNION

union, 34 bytes; also named `_VBE_VERSION_UNION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 34 | VBE_2_0_InfoBlock | VBE_2_0_INFO_BLOCK_UPDATABLE |
| 0x00 | 20 | VBE_1_2_InfoBlock | VBE_1_2_INFO_BLOCK_UPDATABLE |

#### VBE_INFO_BLOCK

struct, 512 bytes; also named `_VBE_INFO_BLOCK`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 34 | UpdatableVBE_Info | VBE_VERSION_UNION |
| 0x22 | 222 | Reserved | UCHAR[222] |
| 0x100 | 256 | OemData | UCHAR[256] |

#### VBE_FP_INFO

struct, 32 bytes; also named `_VBE_FP_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | HSize | USHORT |
| 0x02 | 2 | VSize | USHORT |
| 0x04 | 2 | FPType | USHORT |
| 0x06 | 1 | RedBPP | UCHAR |
| 0x07 | 1 | GreenBPP | UCHAR |
| 0x08 | 1 | BlueBPP | UCHAR |
| 0x09 | 1 | ReservedBPP | UCHAR |
| 0x0A | 4 | RsvdOffScrnMemSize | ULONG |
| 0x0E | 4 | RsvdOffScrnMEmPtr | ULONG |
| 0x12 | 14 | Reserved | UCHAR[14] |

#### VESA_MODE_INFO_BLOCK

struct, 67 bytes; also named `_VESA_MODE_INFO_BLOCK`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | ModeAttributes | USHORT |
| 0x02 | 1 | WinAAttributes | UCHAR |
| 0x03 | 1 | WinBAttributes | UCHAR |
| 0x04 | 2 | WinGranularity | USHORT |
| 0x06 | 2 | WinSize | USHORT |
| 0x08 | 2 | WinASegment | USHORT |
| 0x0A | 2 | WinBSegment | USHORT |
| 0x0C | 4 | WinFuncPtr | ULONG |
| 0x10 | 2 | BytesPerScanLine | USHORT |
| 0x12 | 2 | XResolution | USHORT |
| 0x14 | 2 | YResolution | USHORT |
| 0x16 | 1 | XCharSize | UCHAR |
| 0x17 | 1 | YCharSize | UCHAR |
| 0x18 | 1 | NumberOfPlanes | UCHAR |
| 0x19 | 1 | BitsPerPixel | UCHAR |
| 0x1A | 1 | NumberOfBanks | UCHAR |
| 0x1B | 1 | MemoryModel | UCHAR |
| 0x1C | 1 | BankSize | UCHAR |
| 0x1D | 1 | NumberOfImagePages | UCHAR |
| 0x1E | 1 | ReservedForPageFunction | UCHAR |
| 0x1F | 1 | RedMaskSize | UCHAR |
| 0x20 | 1 | RedFieldPosition | UCHAR |
| 0x21 | 1 | GreenMaskSize | UCHAR |
| 0x22 | 1 | GreenFieldPosition | UCHAR |
| 0x23 | 1 | BlueMaskSize | UCHAR |
| 0x24 | 1 | BlueFieldPosition | UCHAR |
| 0x25 | 1 | RsvdMaskSize | UCHAR |
| 0x26 | 1 | RsvdFieldPosition | UCHAR |
| 0x27 | 1 | DirectColorModeInfo | UCHAR |
| 0x28 | 4 | PhysBasePtr | ULONG |
| 0x2C | 4 | Reserved_1 | ULONG |
| 0x30 | 2 | Reserved_2 | USHORT |
| 0x32 | 2 | LinBytesPerScanLine | USHORT |
| 0x34 | 1 | BnkNumberOfImagePages | UCHAR |
| 0x35 | 1 | LinNumberOfImagPages | UCHAR |
| 0x36 | 1 | LinRedMaskSize | UCHAR |
| 0x37 | 1 | LinRedFieldPosition | UCHAR |
| 0x38 | 1 | LinGreenMaskSize | UCHAR |
| 0x39 | 1 | LinGreenFieldPosition | UCHAR |
| 0x3A | 1 | LinBlueMaskSize | UCHAR |
| 0x3B | 1 | LinBlueFieldPosition | UCHAR |
| 0x3C | 1 | LinRsvdMaskSize | UCHAR |
| 0x3D | 1 | LinRsvdFieldPosition | UCHAR |
| 0x3E | 4 | MaxPixelClock | ULONG |
| 0x42 | 1 | Reserved | UCHAR |

#### ASIC_TRANSMITTER_INFO

struct, 10 bytes; also named `_ASIC_TRANSMITTER_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usTransmitterObjId | USHORT |
| 0x02 | 2 | usSupportDevice | USHORT |
| 0x04 | 1 | ucTransmitterCmdTblId | UCHAR |
| 0x05 | 1 | ucConfig | UCHAR |
| 0x06 | 1 | ucEncoderID | UCHAR |
| 0x07 | 1 | ucOptionEncoderID | UCHAR |
| 0x08 | 1 | uc2ndEncoderID | UCHAR |
| 0x09 | 1 | ucReserved | UCHAR |

#### ASIC_ENCODER_INFO

struct, 4 bytes; also named `_ASIC_ENCODER_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucEncoderID | UCHAR |
| 0x01 | 1 | ucEncoderConfig | UCHAR |
| 0x02 | 2 | usEncoderCmdTblId | USHORT |

#### ATOM_DISP_OUT_INFO

struct, 22 bytes; also named `_ATOM_DISP_OUT_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | ptrTransmitterInfo | USHORT |
| 0x06 | 2 | ptrEncoderInfo | USHORT |
| 0x08 | 10 | asTransmitterInfo | ASIC_TRANSMITTER_INFO[1] |
| 0x12 | 4 | asEncoderInfo | ASIC_ENCODER_INFO[1] |

#### ATOM_DISP_OUT_INFO_V2

struct, 24 bytes; also named `_ATOM_DISP_OUT_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | ptrTransmitterInfo | USHORT |
| 0x06 | 2 | ptrEncoderInfo | USHORT |
| 0x08 | 2 | ptrMainCallParserFar | USHORT |
| 0x0A | 10 | asTransmitterInfo | ASIC_TRANSMITTER_INFO[1] |
| 0x14 | 4 | asEncoderInfo | ASIC_ENCODER_INFO[1] |

#### ATOM_DISP_CLOCK_ID

struct, 2 bytes; also named `_ATOM_DISP_CLOCK_ID`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucPpllId | UCHAR |
| 0x01 | 1 | ucPpllAttribute | UCHAR |

#### ASIC_TRANSMITTER_INFO_V2

struct, 10 bytes; also named `_ASIC_TRANSMITTER_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usTransmitterObjId | USHORT |
| 0x02 | 2 | usDispClkIdOffset | USHORT |
| 0x04 | 1 | ucTransmitterCmdTblId | UCHAR |
| 0x05 | 1 | ucConfig | UCHAR |
| 0x06 | 1 | ucEncoderID | UCHAR |
| 0x07 | 1 | ucOptionEncoderID | UCHAR |
| 0x08 | 1 | uc2ndEncoderID | UCHAR |
| 0x09 | 1 | ucReserved | UCHAR |

#### ATOM_DISP_OUT_INFO_V3

struct, 30 bytes; also named `_ATOM_DISP_OUT_INFO_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | ptrTransmitterInfo | USHORT |
| 0x06 | 2 | ptrEncoderInfo | USHORT |
| 0x08 | 2 | ptrMainCallParserFar | USHORT |
| 0x0A | 2 | usReserved | USHORT |
| 0x0C | 1 | ucDCERevision | UCHAR |
| 0x0D | 1 | ucMaxDispEngineNum | UCHAR |
| 0x0E | 1 | ucMaxActiveDispEngineNum | UCHAR |
| 0x0F | 1 | ucMaxPPLLNum | UCHAR |
| 0x10 | 1 | ucCoreRefClkSource | UCHAR |
| 0x11 | 1 | ucDispCaps | UCHAR |
| 0x12 | 2 | ucReserved | UCHAR[2] |
| 0x14 | 10 | asTransmitterInfo | ASIC_TRANSMITTER_INFO_V2[1] |

#### ATOM_DISPLAY_DEVICE_PRIORITY_INFO

struct, 36 bytes; also named `_ATOM_DISPLAY_DEVICE_PRIORITY_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 32 | asDevicePriority | USHORT[16] |

#### PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS

struct, 8 bytes; also named `_PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | lpAuxRequest | USHORT |
| 0x02 | 2 | lpDataOut | USHORT |
| 0x04 | 1 | ucChannelID | UCHAR |
| 0x05 | 1 | (anonymous) | union |
| 0x05 | 1 | ucReplyStatus | UCHAR |
| 0x05 | 1 | ucDelay | UCHAR |
| 0x06 | 1 | ucDataOutLen | UCHAR |
| 0x07 | 1 | ucReserved | UCHAR |

#### PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS_V2

struct, 8 bytes; also named `_PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | lpAuxRequest | USHORT |
| 0x02 | 2 | lpDataOut | USHORT |
| 0x04 | 1 | ucChannelID | UCHAR |
| 0x05 | 1 | (anonymous) | union |
| 0x05 | 1 | ucReplyStatus | UCHAR |
| 0x05 | 1 | ucDelay | UCHAR |
| 0x06 | 1 | ucDataOutLen | UCHAR |
| 0x07 | 1 | ucHPD_ID | UCHAR |

#### DP_ENCODER_SERVICE_PARAMETERS

struct, 8 bytes; also named `_DP_ENCODER_SERVICE_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | ucLinkClock | USHORT |
| 0x02 | 1 | (anonymous) | union |
| 0x02 | 1 | ucConfig | UCHAR |
| 0x02 | 1 | ucI2cId | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucStatus | UCHAR |
| 0x05 | 1 | ucLaneNum | UCHAR |
| 0x06 | 2 | ucReserved | UCHAR[2] |

#### DP_ENCODER_SERVICE_PARAMETERS_V2

struct, 8 bytes; also named `_DP_ENCODER_SERVICE_PARAMETERS_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usExtEncoderObjId | USHORT |
| 0x02 | 1 | ucAuxId | UCHAR |
| 0x03 | 1 | ucAction | UCHAR |
| 0x04 | 1 | ucSinkType | UCHAR |
| 0x05 | 1 | ucHPDId | UCHAR |
| 0x06 | 2 | ucReserved | UCHAR[2] |

#### DP_ENCODER_SERVICE_PS_ALLOCATION_V2

struct, 16 bytes; also named `_DP_ENCODER_SERVICE_PS_ALLOCATION_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | asDPServiceParam | DP_ENCODER_SERVICE_PARAMETERS_V2 |
| 0x08 | 8 | asAuxParam | PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS_V2 |

#### PROCESS_I2C_CHANNEL_TRANSACTION_PARAMETERS

struct, 8 bytes; also named `_PROCESS_I2C_CHANNEL_TRANSACTION_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucI2CSpeed | UCHAR |
| 0x01 | 1 | (anonymous) | union |
| 0x01 | 1 | ucRegIndex | UCHAR |
| 0x01 | 1 | ucStatus | UCHAR |
| 0x02 | 2 | lpI2CDataOut | USHORT |
| 0x04 | 1 | ucFlag | UCHAR |
| 0x05 | 1 | ucTransBytes | UCHAR |
| 0x06 | 1 | ucSlaveAddr | UCHAR |
| 0x07 | 1 | ucLineNumber | UCHAR |

#### ATOM_HW_MISC_OPERATION_INPUT_PARAMETER_V1_1

struct, 8 bytes; also named `_ATOM_HW_MISC_OPERATION_INPUT_PARAMETER_V1_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucCmd | UCHAR |
| 0x01 | 3 | ucReserved | UCHAR[3] |
| 0x04 | 4 | ulReserved | ULONG |

#### ATOM_HW_MISC_OPERATION_OUTPUT_PARAMETER_V1_1

struct, 8 bytes; also named `_ATOM_HW_MISC_OPERATION_OUTPUT_PARAMETER_V1_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucReturnCode | UCHAR |
| 0x01 | 3 | ucReserved | UCHAR[3] |
| 0x04 | 4 | ulReserved | ULONG |

#### ATOM_HW_MISC_OPERATION_PS_ALLOCATION

struct, 16 bytes; also named `_ATOM_HW_MISC_OPERATION_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sInput_Output | ATOM_HW_MISC_OPERATION_INPUT_PARAMETER_V1_1 |
| 0x08 | 8 | sReserved | PROCESS_I2C_CHANNEL_TRANSACTION_PARAMETERS |

#### SET_HWBLOCK_INSTANCE_PARAMETER_V2

struct, 4 bytes; also named `_SET_HWBLOCK_INSTANCE_PARAMETER_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucHWBlkInst | UCHAR |
| 0x01 | 3 | ucReserved | UCHAR[3] |

#### DIG_TRANSMITTER_INFO_HEADER_V3_1

struct, 14 bytes; also named `_DIG_TRANSMITTER_INFO_HEADER_V3_1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usDPVsPreEmphSettingOffset | USHORT |
| 0x06 | 2 | usPhyAnalogRegListOffset | USHORT |
| 0x08 | 2 | usPhyAnalogSettingOffset | USHORT |
| 0x0A | 2 | usPhyPllRegListOffset | USHORT |
| 0x0C | 2 | usPhyPllSettingOffset | USHORT |

#### DIG_TRANSMITTER_INFO_HEADER_V3_2

struct, 18 bytes; also named `_DIG_TRANSMITTER_INFO_HEADER_V3_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usDPVsPreEmphSettingOffset | USHORT |
| 0x06 | 2 | usPhyAnalogRegListOffset | USHORT |
| 0x08 | 2 | usPhyAnalogSettingOffset | USHORT |
| 0x0A | 2 | usPhyPllRegListOffset | USHORT |
| 0x0C | 2 | usPhyPllSettingOffset | USHORT |
| 0x0E | 2 | usDPSSRegListOffset | USHORT |
| 0x10 | 2 | usDPSSSettingOffset | USHORT |

#### DIG_TRANSMITTER_INFO_HEADER_V3_3

struct, 30 bytes; also named `_DIG_TRANSMITTER_INFO_HEADER_V3_3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usDPVsPreEmphSettingOffset | USHORT |
| 0x06 | 2 | usPhyAnalogRegListOffset | USHORT |
| 0x08 | 2 | usPhyAnalogSettingOffset | USHORT |
| 0x0A | 2 | usPhyPllRegListOffset | USHORT |
| 0x0C | 2 | usPhyPllSettingOffset | USHORT |
| 0x0E | 2 | usDPSSRegListOffset | USHORT |
| 0x10 | 2 | usDPSSSettingOffset | USHORT |
| 0x12 | 2 | usEDPVsLegacyModeOffset | USHORT |
| 0x14 | 2 | useDPVsLowVdiffModeOffset | USHORT |
| 0x16 | 2 | useDPVsHighVdiffModeOffset | USHORT |
| 0x18 | 2 | useDPVsStretchModeOffset | USHORT |
| 0x1A | 2 | useDPVsSingleVdiffModeOffset | USHORT |
| 0x1C | 2 | useDPVsVariablePremModeOffset | USHORT |

#### CLOCK_CONDITION_REGESTER_INFO

struct, 4 bytes; also named `_CLOCK_CONDITION_REGESTER_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usRegisterIndex | USHORT |
| 0x02 | 1 | ucStartBit | UCHAR |
| 0x03 | 1 | ucEndBit | UCHAR |

#### CLOCK_CONDITION_SETTING_ENTRY

struct, 8 bytes; also named `_CLOCK_CONDITION_SETTING_ENTRY`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usMaxClockFreq | USHORT |
| 0x02 | 1 | ucEncodeMode | UCHAR |
| 0x03 | 1 | ucPhySel | UCHAR |
| 0x04 | 4 | ulAnalogSetting | ULONG[1] |

#### CLOCK_CONDITION_SETTING_INFO

struct, 10 bytes; also named `_CLOCK_CONDITION_SETTING_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usEntrySize | USHORT |
| 0x02 | 8 | asClkCondSettingEntry | CLOCK_CONDITION_SETTING_ENTRY[1] |

#### PHY_CONDITION_REG_VAL

struct, 8 bytes; also named `_PHY_CONDITION_REG_VAL`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulCondition | ULONG |
| 0x04 | 4 | ulRegVal | ULONG |

#### PHY_CONDITION_REG_VAL_V2

struct, 9 bytes; also named `_PHY_CONDITION_REG_VAL_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulCondition | ULONG |
| 0x04 | 1 | ucCondition2 | UCHAR |
| 0x05 | 4 | ulRegVal | ULONG |

#### PHY_CONDITION_REG_INFO

struct, 12 bytes; also named `_PHY_CONDITION_REG_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usRegIndex | USHORT |
| 0x02 | 2 | usSize | USHORT |
| 0x04 | 8 | asRegVal | PHY_CONDITION_REG_VAL[1] |

#### PHY_CONDITION_REG_INFO_V2

struct, 13 bytes; also named `_PHY_CONDITION_REG_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usRegIndex | USHORT |
| 0x02 | 2 | usSize | USHORT |
| 0x04 | 9 | asRegVal | PHY_CONDITION_REG_VAL_V2[1] |

#### PHY_ANALOG_SETTING_INFO

struct, 16 bytes; also named `_PHY_ANALOG_SETTING_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucEncodeMode | UCHAR |
| 0x01 | 1 | ucPhySel | UCHAR |
| 0x02 | 2 | usSize | USHORT |
| 0x04 | 12 | asAnalogSetting | PHY_CONDITION_REG_INFO[1] |

#### PHY_ANALOG_SETTING_INFO_V2

struct, 17 bytes; also named `_PHY_ANALOG_SETTING_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucEncodeMode | UCHAR |
| 0x01 | 1 | ucPhySel | UCHAR |
| 0x02 | 2 | usSize | USHORT |
| 0x04 | 13 | asAnalogSetting | PHY_CONDITION_REG_INFO_V2[1] |

#### GFX_HAVESTING_PARAMETERS

struct, 4 bytes; also named `_GFX_HAVESTING_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucGfxBlkId | UCHAR |
| 0x01 | 1 | ucReserved | UCHAR |
| 0x02 | 1 | ucActiveUnitNumPerSH | UCHAR |
| 0x03 | 1 | ucMaxUnitNumPerSH | UCHAR |

#### VBIOS_ROM_HEADER

struct, 112 bytes; also named `_VBIOS_ROM_HEADER`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | PciRomSignature | UCHAR[2] |
| 0x02 | 1 | ucPciRomSizeIn512bytes | UCHAR |
| 0x03 | 1 | ucJumpCoreMainInitBIOS | UCHAR |
| 0x04 | 2 | usLabelCoreMainInitBIOS | USHORT |
| 0x06 | 18 | PciReservedSpace | UCHAR[18] |
| 0x18 | 2 | usPciDataStructureOffset | USHORT |
| 0x1A | 4 | Rsvd1d_1a | UCHAR[4] |
| 0x1E | 3 | strIbm | char[3] |
| 0x21 | 14 | CheckSum | UCHAR[14] |
| 0x2F | 1 | ucBiosMsgNumber | UCHAR |
| 0x30 | 16 | str761295520 | char[16] |
| 0x40 | 2 | usLabelCoreVPOSTNoMode | USHORT |
| 0x42 | 2 | usSpecialPostOffset | USHORT |
| 0x44 | 1 | ucSpeicalPostImageSizeIn512Bytes | UCHAR |
| 0x45 | 3 | Rsved47_45 | UCHAR[3] |
| 0x48 | 2 | usROM_HeaderInformationTableOffset | USHORT |
| 0x4A | 6 | Rsved4f_4a | UCHAR[6] |
| 0x50 | 20 | strBuildTimeStamp | char[20] |
| 0x64 | 1 | ucJumpCoreXFuncFarHandler | UCHAR |
| 0x65 | 2 | usCoreXFuncFarHandlerOffset | USHORT |
| 0x67 | 1 | ucRsved67 | UCHAR |
| 0x68 | 1 | ucJumpCoreVFuncFarHandler | UCHAR |
| 0x69 | 2 | usCoreVFuncFarHandlerOffset | USHORT |
| 0x6B | 3 | Rsved6d_6b | UCHAR[3] |
| 0x6E | 2 | usATOM_BIOS_MESSAGE_Offset | USHORT |

#### ATOM_DAC_INFO

struct, 8 bytes; also named `_ATOM_DAC_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usMaxFrequency | USHORT |
| 0x06 | 2 | usReserved | USHORT |

#### COMPASSIONATE_DATA

struct, 33 bytes; also named `_COMPASSIONATE_DATA`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucDAC1_BG_Adjustment | UCHAR |
| 0x05 | 1 | ucDAC1_DAC_Adjustment | UCHAR |
| 0x06 | 2 | usDAC1_FORCE_Data | USHORT |
| 0x08 | 1 | ucDAC2_CRT2_BG_Adjustment | UCHAR |
| 0x09 | 1 | ucDAC2_CRT2_DAC_Adjustment | UCHAR |
| 0x0A | 2 | usDAC2_CRT2_FORCE_Data | USHORT |
| 0x0C | 2 | usDAC2_CRT2_MUX_RegisterIndex | USHORT |
| 0x0E | 1 | ucDAC2_CRT2_MUX_RegisterInfo | UCHAR |
| 0x0F | 1 | ucDAC2_NTSC_BG_Adjustment | UCHAR |
| 0x10 | 1 | ucDAC2_NTSC_DAC_Adjustment | UCHAR |
| 0x11 | 2 | usDAC2_TV1_FORCE_Data | USHORT |
| 0x13 | 2 | usDAC2_TV1_MUX_RegisterIndex | USHORT |
| 0x15 | 1 | ucDAC2_TV1_MUX_RegisterInfo | UCHAR |
| 0x16 | 1 | ucDAC2_CV_BG_Adjustment | UCHAR |
| 0x17 | 1 | ucDAC2_CV_DAC_Adjustment | UCHAR |
| 0x18 | 2 | usDAC2_CV_FORCE_Data | USHORT |
| 0x1A | 2 | usDAC2_CV_MUX_RegisterIndex | USHORT |
| 0x1C | 1 | ucDAC2_CV_MUX_RegisterInfo | UCHAR |
| 0x1D | 1 | ucDAC2_PAL_BG_Adjustment | UCHAR |
| 0x1E | 1 | ucDAC2_PAL_DAC_Adjustment | UCHAR |
| 0x1F | 2 | usDAC2_TV2_FORCE_Data | USHORT |

#### ATOM_CONNECTOR_INFO

struct, 1 bytes; also named `_ATOM_CONNECTOR_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | bits 3:0 | bfAssociatedDAC | UCHAR |
| 0x00 | bits 7:4 | bfConnectorType | UCHAR |

#### ATOM_CONNECTOR_INFO_ACCESS

union, 1 bytes; also named `_ATOM_CONNECTOR_INFO_ACCESS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | sbfAccess | ATOM_CONNECTOR_INFO |
| 0x00 | 1 | ucAccess | UCHAR |

#### ATOM_CONNECTOR_INFO_I2C

struct, 2 bytes; also named `_ATOM_CONNECTOR_INFO_I2C`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | sucConnectorInfo | ATOM_CONNECTOR_INFO_ACCESS |
| 0x01 | 1 | sucI2cId | ATOM_I2C_ID_CONFIG_ACCESS |

#### ATOM_SUPPORTED_DEVICES_INFO

struct, 26 bytes; also named `_ATOM_SUPPORTED_DEVICES_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usDeviceSupport | USHORT |
| 0x06 | 20 | asConnInfo | ATOM_CONNECTOR_INFO_I2C[ATOM_MAX_SUPPORTED_DEVICE_INFO = 10] |

#### ATOM_CONNECTOR_INC_SRC_BITMAP

struct, 1 bytes; also named `_ATOM_CONNECTOR_INC_SRC_BITMAP`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucIntSrcBitmap | UCHAR |

#### ATOM_SUPPORTED_DEVICES_INFO_2

struct, 36 bytes; also named `_ATOM_SUPPORTED_DEVICES_INFO_2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usDeviceSupport | USHORT |
| 0x06 | 20 | asConnInfo | ATOM_CONNECTOR_INFO_I2C[ATOM_MAX_SUPPORTED_DEVICE_INFO_2 = 10] |
| 0x1A | 10 | asIntSrcInfo | ATOM_CONNECTOR_INC_SRC_BITMAP[ATOM_MAX_SUPPORTED_DEVICE_INFO_2 = 10] |

#### ATOM_SUPPORTED_DEVICES_INFO_2d1

struct, 54 bytes; also named `_ATOM_SUPPORTED_DEVICES_INFO_2d1`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usDeviceSupport | USHORT |
| 0x06 | 32 | asConnInfo | ATOM_CONNECTOR_INFO_I2C[ATOM_MAX_SUPPORTED_DEVICE = 16] |
| 0x26 | 16 | asIntSrcInfo | ATOM_CONNECTOR_INC_SRC_BITMAP[ATOM_MAX_SUPPORTED_DEVICE = 16] |

#### ATOM_MISC_CONTROL_INFO

struct, 6 bytes; also named `_ATOM_MISC_CONTROL_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usFrequency | USHORT |
| 0x02 | 1 | ucPLL_ChargePump | UCHAR |
| 0x03 | 1 | ucPLL_DutyCycle | UCHAR |
| 0x04 | 1 | ucPLL_VCO_Gain | UCHAR |
| 0x05 | 1 | ucPLL_VoltageSwing | UCHAR |

#### ATOM_TMDS_INFO

struct, 30 bytes; also named `_ATOM_TMDS_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usMaxFrequency | USHORT |
| 0x06 | 24 | asMiscInfo | ATOM_MISC_CONTROL_INFO[ATOM_MAX_MISC_INFO = 4] |

#### ATOM_ENCODER_ANALOG_ATTRIBUTE

struct, 2 bytes; also named `_ATOM_ENCODER_ANALOG_ATTRIBUTE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucTVStandard | UCHAR |
| 0x01 | 1 | ucPadding | UCHAR[1] |

#### ATOM_ENCODER_DIGITAL_ATTRIBUTE

struct, 2 bytes; also named `_ATOM_ENCODER_DIGITAL_ATTRIBUTE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucAttribute | UCHAR |
| 0x01 | 1 | ucPadding | UCHAR[1] |

#### ATOM_ENCODER_ATTRIBUTE

union, 2 bytes; also named `_ATOM_ENCODER_ATTRIBUTE`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | sAlgAttrib | ATOM_ENCODER_ANALOG_ATTRIBUTE |
| 0x00 | 2 | sDigAttrib | ATOM_ENCODER_DIGITAL_ATTRIBUTE |

#### DVO_ENCODER_CONTROL_PARAMETERS

struct, 8 bytes; also named `_DVO_ENCODER_CONTROL_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usPixelClock | USHORT |
| 0x02 | 2 | usEncoderID | USHORT |
| 0x04 | 1 | ucDeviceType | UCHAR |
| 0x05 | 1 | ucAction | UCHAR |
| 0x06 | 2 | usDevAttr | ATOM_ENCODER_ATTRIBUTE |

#### DVO_ENCODER_CONTROL_PS_ALLOCATION

struct, 16 bytes; also named `_DVO_ENCODER_CONTROL_PS_ALLOCATION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 8 | sDVOEncoder | DVO_ENCODER_CONTROL_PARAMETERS |
| 0x08 | 8 | sReserved | WRITE_ONE_BYTE_HW_I2C_DATA_PS_ALLOCATION |

#### ATOM_XTMDS_INFO

struct, 12 bytes; also named `_ATOM_XTMDS_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 2 | usSingleLinkMaxFrequency | USHORT |
| 0x06 | 1 | sucI2cId | ATOM_I2C_ID_CONFIG_ACCESS |
| 0x07 | 1 | ucXtransimitterID | UCHAR |
| 0x08 | 1 | ucSupportedLink | UCHAR |
| 0x09 | 1 | ucSequnceAlterID | UCHAR |
| 0x0A | 1 | ucMasterAddress | UCHAR |
| 0x0B | 1 | ucSlaveAddress | UCHAR |

#### DFP_DPMS_STATUS_CHANGE_PARAMETERS

struct, 4 bytes; also named `_DFP_DPMS_STATUS_CHANGE_PARAMETERS`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucEnable | UCHAR |
| 0x01 | 1 | ucDevice | UCHAR |
| 0x02 | 2 | ucPadding | UCHAR[2] |

#### ATOM_POWERMODE_INFO

struct, 21 bytes; also named `_ATOM_POWERMODE_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulMiscInfo | ULONG |
| 0x04 | 4 | ulReserved1 | ULONG |
| 0x08 | 4 | ulReserved2 | ULONG |
| 0x0C | 2 | usEngineClock | USHORT |
| 0x0E | 2 | usMemoryClock | USHORT |
| 0x10 | 1 | ucVoltageDropIndex | UCHAR |
| 0x11 | 1 | ucSelectedPanel_RefreshRate | UCHAR |
| 0x12 | 1 | ucMinTemperature | UCHAR |
| 0x13 | 1 | ucMaxTemperature | UCHAR |
| 0x14 | 1 | ucNumPciELanes | UCHAR |

#### ATOM_POWERMODE_INFO_V2

struct, 21 bytes; also named `_ATOM_POWERMODE_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulMiscInfo | ULONG |
| 0x04 | 4 | ulMiscInfo2 | ULONG |
| 0x08 | 4 | ulEngineClock | ULONG |
| 0x0C | 4 | ulMemoryClock | ULONG |
| 0x10 | 1 | ucVoltageDropIndex | UCHAR |
| 0x11 | 1 | ucSelectedPanel_RefreshRate | UCHAR |
| 0x12 | 1 | ucMinTemperature | UCHAR |
| 0x13 | 1 | ucMaxTemperature | UCHAR |
| 0x14 | 1 | ucNumPciELanes | UCHAR |

#### ATOM_POWERMODE_INFO_V3

struct, 22 bytes; also named `_ATOM_POWERMODE_INFO_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | ulMiscInfo | ULONG |
| 0x04 | 4 | ulMiscInfo2 | ULONG |
| 0x08 | 4 | ulEngineClock | ULONG |
| 0x0C | 4 | ulMemoryClock | ULONG |
| 0x10 | 1 | ucVoltageDropIndex | UCHAR |
| 0x11 | 1 | ucSelectedPanel_RefreshRate | UCHAR |
| 0x12 | 1 | ucMinTemperature | UCHAR |
| 0x13 | 1 | ucMaxTemperature | UCHAR |
| 0x14 | 1 | ucNumPciELanes | UCHAR |
| 0x15 | 1 | ucVDDCI_VoltageDropIndex | UCHAR |

#### ATOM_POWERPLAY_INFO

struct, 178 bytes; also named `_ATOM_POWERPLAY_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucOverdriveThermalController | UCHAR |
| 0x05 | 1 | ucOverdriveI2cLine | UCHAR |
| 0x06 | 1 | ucOverdriveIntBitmap | UCHAR |
| 0x07 | 1 | ucOverdriveControllerAddress | UCHAR |
| 0x08 | 1 | ucSizeOfPowerModeEntry | UCHAR |
| 0x09 | 1 | ucNumOfPowerModeEntries | UCHAR |
| 0x0A | 168 | asPowerPlayInfo | ATOM_POWERMODE_INFO[ATOM_MAX_NUMBEROF_POWER_BLOCK = 8] |

#### ATOM_POWERPLAY_INFO_V2

struct, 178 bytes; also named `_ATOM_POWERPLAY_INFO_V2`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucOverdriveThermalController | UCHAR |
| 0x05 | 1 | ucOverdriveI2cLine | UCHAR |
| 0x06 | 1 | ucOverdriveIntBitmap | UCHAR |
| 0x07 | 1 | ucOverdriveControllerAddress | UCHAR |
| 0x08 | 1 | ucSizeOfPowerModeEntry | UCHAR |
| 0x09 | 1 | ucNumOfPowerModeEntries | UCHAR |
| 0x0A | 168 | asPowerPlayInfo | ATOM_POWERMODE_INFO_V2[ATOM_MAX_NUMBEROF_POWER_BLOCK = 8] |

#### ATOM_POWERPLAY_INFO_V3

struct, 186 bytes; also named `_ATOM_POWERPLAY_INFO_V3`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | sHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 1 | ucOverdriveThermalController | UCHAR |
| 0x05 | 1 | ucOverdriveI2cLine | UCHAR |
| 0x06 | 1 | ucOverdriveIntBitmap | UCHAR |
| 0x07 | 1 | ucOverdriveControllerAddress | UCHAR |
| 0x08 | 1 | ucSizeOfPowerModeEntry | UCHAR |
| 0x09 | 1 | ucNumOfPowerModeEntries | UCHAR |
| 0x0A | 176 | asPowerPlayInfo | ATOM_POWERMODE_INFO_V3[ATOM_MAX_NUMBEROF_POWER_BLOCK = 8] |

#### ATOM_HOLE_INFO

struct, 4 bytes; also named `_ATOM_HOLE_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 2 | usOffset | USHORT |
| 0x02 | 2 | usLength | USHORT |

#### ATOM_SERVICE_DESCRIPTION

struct, 8 bytes; also named `_ATOM_SERVICE_DESCRIPTION`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 1 | ucRevision | UCHAR |
| 0x01 | 1 | ucAlgorithm | UCHAR |
| 0x02 | 1 | ucSignatureType | UCHAR |
| 0x03 | 1 | ucReserved | UCHAR |
| 0x04 | 2 | usSigOffset | USHORT |
| 0x06 | 2 | usSigLength | USHORT |

#### ATOM_SERVICE_INFO

struct, 17 bytes; also named `_ATOM_SERVICE_INFO`.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | asHeader | ATOM_COMMON_TABLE_HEADER |
| 0x04 | 8 | asDescr | ATOM_SERVICE_DESCRIPTION |
| 0x0C | 1 | ucholesNo | UCHAR |
| 0x0D | 4 | holes | ATOM_HOLE_INFO[1] |

#### AMD_ACPI_DESCRIPTION_HEADER

struct, 36 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | Signature | ULONG |
| 0x04 | 4 | TableLength | ULONG |
| 0x08 | 1 | Revision | UCHAR |
| 0x09 | 1 | Checksum | UCHAR |
| 0x0A | 6 | OemId | UCHAR[6] |
| 0x10 | 8 | OemTableId | UCHAR[8] |
| 0x18 | 4 | OemRevision | ULONG |
| 0x1C | 4 | CreatorId | ULONG |
| 0x20 | 4 | CreatorRevision | ULONG |

#### UEFI_ACPI_VFCT

struct, 76 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 36 | SHeader | AMD_ACPI_DESCRIPTION_HEADER |
| 0x24 | 16 | TableUUID | UCHAR[16] |
| 0x34 | 4 | VBIOSImageOffset | ULONG |
| 0x38 | 4 | Lib1ImageOffset | ULONG |
| 0x3C | 16 | Reserved | ULONG[4] |

#### VFCT_IMAGE_HEADER

struct, 28 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 4 | PCIBus | ULONG |
| 0x04 | 4 | PCIDevice | ULONG |
| 0x08 | 4 | PCIFunction | ULONG |
| 0x0C | 2 | VendorID | USHORT |
| 0x0E | 2 | DeviceID | USHORT |
| 0x10 | 2 | SSVID | USHORT |
| 0x12 | 2 | SSID | USHORT |
| 0x14 | 4 | Revision | ULONG |
| 0x18 | 4 | ImageLength | ULONG |

#### GOP_VBIOS_CONTENT

struct, 28 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 28 | VbiosHeader | VFCT_IMAGE_HEADER |
| 0x1C | 0 | VbiosContent | UCHAR[] |

#### GOP_LIB1_CONTENT

struct, 29 bytes.

| Off | Size or bits | Field | Type |
|-----|--------------|-------|------|
| 0x00 | 28 | Lib1Header | VFCT_IMAGE_HEADER |
| 0x1C | 1 | Lib1Content | UCHAR[1] |

### Type aliases defined as macros

These names are used for parameter-space allocations and older table names; each is the same layout as the type it names.

| Name | Same layout as |
|------|----------------|
| ATOM_FIRMWARE_INFO_LAST | ATOM_FIRMWARE_INFO_V2_2 |
| SET_CRTC_TIMING_PARAMETERS_PS_ALLOCATION | SET_CRTC_TIMING_PARAMETERS |
| ATOM_LVDS_INFO_LAST | ATOM_LVDS_INFO_V12 |
| ATOM_LCD_INFO_LAST | ATOM_LCD_INFO_V13 |
| ATOM_COMPONENT_VIDEO_INFO_LAST | ATOM_COMPONENT_VIDEO_INFO_V21 |
| ATOM_MCLK_SS_INFO | ATOM_ASIC_MVDD_INFO |
| MEMORY_PLLINIT_PS_ALLOCATION | MEMORY_PLLINIT_PARAMETERS |
| ENABLE_SCALER_PS_ALLOCATION | ENABLE_SCALER_PARAMETERS |
| MEMORY_CLEAN_UP_PS_ALLOCATION | MEMORY_CLEAN_UP_PARAMETERS |
| ATOM_VRAM_MODULE | ATOM_VRAM_MODULE_V3 |
| ATOM_VRAM_INFO_LAST | ATOM_VRAM_INFO_V3 |
| SW_I2C_CNTL_DATA_PS_ALLOCATION | SW_I2C_CNTL_DATA_PARAMETERS |
| SW_I2C_IO_DATA_PS_ALLOCATION | SW_I2C_IO_DATA_PARAMETERS |
| PROCESS_AUX_CHANNEL_TRANSACTION_PS_ALLOCATION | PROCESS_AUX_CHANNEL_TRANSACTION_PARAMETERS |
| DP_ENCODER_SERVICE_PS_ALLOCATION | WRITE_ONE_BYTE_HW_I2C_DATA_PARAMETERS |
| PROCESS_I2C_CHANNEL_TRANSACTION_PS_ALLOCATION | PROCESS_I2C_CHANNEL_TRANSACTION_PARAMETERS |
| ATOM_SUPPORTED_DEVICES_INFO_LAST | ATOM_SUPPORTED_DEVICES_INFO_2d1 |
| ATOM_ENCODER_OBJECT_TABLE | ATOM_OBJECT_TABLE |
| ATOM_CONNECTOR_OBJECT_TABLE | ATOM_OBJECT_TABLE |
| DAC1_ENCODER_CONTROL_PARAMETERS | DAC_ENCODER_CONTROL_PARAMETERS |
| DAC2_ENCODER_CONTROL_PARAMETERS | DAC_ENCODER_CONTROL_PARAMETERS |
| ENABLE_LVDS_SS_PARAMETERS_V3 | ENABLE_SPREAD_SPECTRUM_ON_PPLL |
