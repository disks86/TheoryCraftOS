# GSP-RM 570.144 structure layouts

Generated from the nouveau excerpts of the 570.144 RM headers. Offsets and sizes are in bytes, for a 64-bit
little-endian layout with natural alignment (C rules: a field is aligned to its type, a structure to its largest field,
NV_DECLARE_ALIGNED forces 8-byte alignment of 64-bit fields). Fields of nested structures named by type are listed
under that type. Anonymous nested structures and unions are expanded in place. Bit fields show the bit range inside
the storage unit. See [GspRm.md](GspRm.md) for the meaning of the structures.
Only structures that the 570.144 excerpts define are listed. Every other structure keeps its 535.113.01
layout ([GspRm.R535Structures.md](GspRm.R535Structures.md)).


## NV0000_ALLOC_PARAMETERS

struct, size 0x78 (120), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hClient |  |
| 0x004 | 4 | NvU32 | processID |  |
| 0x008 | 100 | char | processName[100] |  |
| 0x070 | 8 | NvP64 | pOsPidInfo |  |

## NV_MEMORY_DESC_PARAMS

struct, size 0x18 (24), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | base |  |
| 0x008 | 8 | NvU64 | size |  |
| 0x010 | 4 | NvU32 | addressSpace |  |
| 0x014 | 4 | NvU32 | cacheAttrib |  |

## NV_CHANNEL_ALLOC_PARAMS

struct, size 0x170 (368), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hObjectError |  |
| 0x004 | 4 | NvHandle | hObjectBuffer |  |
| 0x008 | 8 | NvU64 | gpFifoOffset |  |
| 0x010 | 4 | NvU32 | gpFifoEntries |  |
| 0x014 | 4 | NvU32 | flags |  |
| 0x018 | 4 | NvHandle | hContextShare |  |
| 0x01c | 4 | NvHandle | hVASpace |  |
| 0x020 | 32 | NvHandle | hUserdMemory[8] |  |
| 0x040 | 64 | NvU64 | userdOffset[8] |  |
| 0x080 | 4 | NvU32 | engineType |  |
| 0x084 | 4 | NvU32 | cid |  |
| 0x088 | 4 | NvU32 | subDeviceId |  |
| 0x08c | 4 | NvHandle | hObjectEccError |  |
| 0x090 | 24 | NV_MEMORY_DESC_PARAMS | instanceMem |  |
| 0x0a8 | 24 | NV_MEMORY_DESC_PARAMS | userdMem |  |
| 0x0c0 | 24 | NV_MEMORY_DESC_PARAMS | ramfcMem |  |
| 0x0d8 | 24 | NV_MEMORY_DESC_PARAMS | mthdbufMem |  |
| 0x0f0 | 4 | NvHandle | hPhysChannelGroup |  |
| 0x0f4 | 4 | NvU32 | internalFlags |  |
| 0x0f8 | 24 | NV_MEMORY_DESC_PARAMS | errorNotifierMem |  |
| 0x110 | 24 | NV_MEMORY_DESC_PARAMS | eccErrorNotifierMem |  |
| 0x128 | 4 | NvU32 | ProcessID |  |
| 0x12c | 4 | NvU32 | SubProcessID |  |
| 0x130 | 12 | NvU32 | encryptIv[3] |  |
| 0x13c | 12 | NvU32 | decryptIv[3] |  |
| 0x148 | 32 | NvU32 | hmacNonce[8] |  |
| 0x168 | 4 | NvU32 | tpcConfigID |  |

## rpc_rc_triggered_v17_02

struct, size 0x30 (48), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | nv2080EngineType |  |
| 0x004 | 4 | NvU32 | chid |  |
| 0x008 | 4 | NvU32 | gfid |  |
| 0x00c | 4 | NvU32 | exceptLevel |  |
| 0x010 | 4 | NvU32 | exceptType |  |
| 0x014 | 4 | NvU32 | scope |  |
| 0x018 | 2 | NvU16 | partitionAttributionId |  |
| 0x01c | 4 | NvU32 | mmuFaultAddrLo |  |
| 0x020 | 4 | NvU32 | mmuFaultAddrHi |  |
| 0x024 | 4 | NvU32 | mmuFaultType |  |
| 0x028 | 1 | NvBool | bCallbackNeeded |  |
| 0x02c | 4 | NvU32 | rcJournalBufferSize |  |
| 0x030 | 0 | NvU8 | rcJournalBuffer[0] |  |

## NV2080_CTRL_GPU_CONSTRUCTED_FALCON_INFO

struct, size 0x14 (20), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | engDesc |  |
| 0x004 | 4 | NvU32 | ctxAttr |  |
| 0x008 | 4 | NvU32 | ctxBufferSize |  |
| 0x00c | 4 | NvU32 | addrSpaceList |  |
| 0x010 | 4 | NvU32 | registerBase |  |

## NV2080_CTRL_GPU_GET_CONSTRUCTED_FALCON_INFO_PARAMS

struct, size 0x504 (1284), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | numConstructedFalcons |  |
| 0x004 | 1280 | NV2080_CTRL_GPU_CONSTRUCTED_FALCON_INFO | constructedFalconsTable[64] |  |

## NV2080_CTRL_CMD_INTERNAL_FIFO_TOGGLE_ACTIVE_CHANNEL_SCHEDULING_PARAMS

struct, size 0x1 (1), alignment 1.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bDisableActiveChannels |  |

## NV_OFA_ALLOCATION_PARAMETERS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |
| 0x004 | 4 | NvU32 | prohibitMultipleInstances |  |
| 0x008 | 4 | NvU32 | engineInstance |  |

## NV2080_CTRL_INTERNAL_ENGINE_CONTEXT_BUFFER_INFO

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |
| 0x004 | 4 | NvU32 | alignment |  |

## NV2080_CTRL_INTERNAL_STATIC_GR_CONTEXT_BUFFERS_INFO

struct, size 0xd0 (208), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 208 | NV2080_CTRL_INTERNAL_ENGINE_CONTEXT_BUFFER_INFO | engine[26] |  |

## NV2080_CTRL_INTERNAL_STATIC_GR_GET_CONTEXT_BUFFERS_INFO_PARAMS

struct, size 0x680 (1664), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1664 | NV2080_CTRL_INTERNAL_STATIC_GR_CONTEXT_BUFFERS_INFO | engineContextBuffersInfo[8] |  |

## NV2080_CTRL_GPU_GET_FERMI_GPC_INFO_PARAMS

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | gpcMask |  |

## NV2080_CTRL_GPU_GET_FERMI_TPC_INFO_PARAMS

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | gpcId |  |
| 0x004 | 4 | NvU32 | tpcMask |  |

## NV2080_CTRL_INTERNAL_GR_INIT_BUG4208224_WAR_PARAMS

struct, size 0x1 (1), alignment 1.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bTeardown |  |

## NV2080_CTRL_GR_GET_ZCULL_INFO_PARAMS

struct, size 0x28 (40), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | widthAlignPixels |  |
| 0x004 | 4 | NvU32 | heightAlignPixels |  |
| 0x008 | 4 | NvU32 | pixelSquaresByAliquots |  |
| 0x00c | 4 | NvU32 | aliquotTotal |  |
| 0x010 | 4 | NvU32 | zcullRegionByteMultiplier |  |
| 0x014 | 4 | NvU32 | zcullRegionHeaderSize |  |
| 0x018 | 4 | NvU32 | zcullSubregionHeaderSize |  |
| 0x01c | 4 | NvU32 | subregionCount |  |
| 0x020 | 4 | NvU32 | subregionWidthAlignPixels |  |
| 0x024 | 4 | NvU32 | subregionHeightAlignPixels |  |

## NV2080_CTRL_INTERNAL_FBSR_INIT_PARAMS

struct, size 0x18 (24), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hClient |  |
| 0x004 | 4 | NvHandle | hSysMem |  |
| 0x008 | 1 | NvBool | bEnteringGcoffState |  |
| 0x010 | 8 | NvU64 | sysmemAddrOfSuspendResumeData |  |

## NV0080_CTRL_FB_GET_COMPBIT_STORE_INFO_PARAMS

struct, size 0x50 (80), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | Size |  |
| 0x008 | 8 | NvU64 | Address |  |
| 0x010 | 4 | NvU32 | AddressSpace |  |
| 0x014 | 4 | NvU32 | MaxCompbitLine |  |
| 0x018 | 4 | NvU32 | comptagsPerCacheLine |  |
| 0x01c | 4 | NvU32 | cacheLineSize |  |
| 0x020 | 4 | NvU32 | cacheLineSizePerSlice |  |
| 0x024 | 4 | NvU32 | cacheLineFetchAlignment |  |
| 0x028 | 8 | NvU64 | backingStoreBase |  |
| 0x030 | 4 | NvU32 | gobsPerComptagPerSlice |  |
| 0x034 | 4 | NvU32 | backingStoreCbcBase |  |
| 0x038 | 4 | NvU32 | comptaglineAllocationPolicy |  |
| 0x040 | 8 | NvU64 | privRegionStartOffset |  |
| 0x048 | 4 | NvU32 | cbcCoveragePerSlice |  |

## NV2080_CTRL_INTERNAL_MEMSYS_PROGRAM_RAW_COMPRESSION_MODE_PARAMS

struct, size 0x1 (1), alignment 1.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bRawMode |  |

## NV2080_CTRL_CMD_FB_GET_FB_REGION_FB_REGION_INFO

struct, size 0x30 (48), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | base |  |
| 0x008 | 8 | NvU64 | limit |  |
| 0x010 | 8 | NvU64 | reserved |  |
| 0x018 | 4 | NvU32 | performance |  |
| 0x01c | 1 | NvBool | supportCompressed |  |
| 0x01d | 1 | NvBool | supportISO |  |
| 0x01e | 1 | NvBool | bProtected |  |
| 0x01f | 17 | NV2080_CTRL_CMD_FB_GET_FB_REGION_SURFACE_MEM_TYPE_FLAG | blackList |  |

## NV2080_CTRL_CMD_FB_GET_FB_REGION_INFO_PARAMS

struct, size 0x308 (776), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | numFBRegions |  |
| 0x008 | 768 | NV2080_CTRL_CMD_FB_GET_FB_REGION_FB_REGION_INFO | fbRegion[16] |  |

## NV2080_CTRL_GPU_GET_GID_INFO_PARAMS

struct, size 0x10c (268), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | index |  |
| 0x004 | 4 | NvU32 | flags |  |
| 0x008 | 4 | NvU32 | length |  |
| 0x00c | 256 | NvU8 | data[256] |  |

## NV2080_CTRL_BIOS_GET_SKU_INFO_PARAMS

struct, size 0x30 (48), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | BoardID |  |
| 0x004 | 9 | char | chipSKU[9] |  |
| 0x00d | 5 | char | chipSKUMod[5] |  |
| 0x014 | 4 | NvU32 | skuConfigVersion |  |
| 0x018 | 5 | char | project[5] |  |
| 0x01d | 5 | char | projectSKU[5] |  |
| 0x022 | 6 | char | CDP[6] |  |
| 0x028 | 2 | char | projectSKUMod[2] |  |
| 0x02c | 4 | NvU32 | businessCycle |  |

## NV0080_CTRL_GPU_GET_SRIOV_CAPS_PARAMS

struct, size 0x50 (80), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | totalVFs |  |
| 0x004 | 4 | NvU32 | firstVfOffset |  |
| 0x008 | 4 | NvU32 | vfFeatureMask |  |
| 0x010 | 8 | NvU64 | FirstVFBar0Address |  |
| 0x018 | 8 | NvU64 | FirstVFBar1Address |  |
| 0x020 | 8 | NvU64 | FirstVFBar2Address |  |
| 0x028 | 8 | NvU64 | bar0Size |  |
| 0x030 | 8 | NvU64 | bar1Size |  |
| 0x038 | 8 | NvU64 | bar2Size |  |
| 0x040 | 1 | NvBool | b64bitBar0 |  |
| 0x041 | 1 | NvBool | b64bitBar1 |  |
| 0x042 | 1 | NvBool | b64bitBar2 |  |
| 0x043 | 1 | NvBool | bSriovEnabled |  |
| 0x044 | 1 | NvBool | bSriovHeavyEnabled |  |
| 0x045 | 1 | NvBool | bEmulateVFBar0TlbInvalidationRegister |  |
| 0x046 | 1 | NvBool | bClientRmAllocatedCtxBuffer |  |
| 0x047 | 1 | NvBool | bNonPowerOf2ChannelCountSupported |  |
| 0x048 | 1 | NvBool | bVfResizableBAR1Supported |  |

## VIRTUAL_DISPLAY_GET_NUM_HEADS_PARAMS

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | numHeads |  |
| 0x004 | 4 | NvU32 | maxNumHeads |  |

## VIRTUAL_DISPLAY_GET_MAX_RESOLUTION_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | headIndex |  |
| 0x004 | 4 | NvU32 | maxHResolution |  |
| 0x008 | 4 | NvU32 | maxVResolution |  |

## EcidManufacturingInfo

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | ecidLow |  |
| 0x004 | 4 | NvU32 | ecidHigh |  |
| 0x008 | 4 | NvU32 | ecidExtended |  |

## FW_WPR_LAYOUT_OFFSET

struct, size 0x10 (16), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | nonWprHeapOffset |  |
| 0x008 | 8 | NvU64 | frtsOffset |  |

## GspStaticConfigInfo

struct, size 0x678 (1656), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 23 | NvU8 | grCapsBits[23] |  |
| 0x018 | 268 | NV2080_CTRL_GPU_GET_GID_INFO_PARAMS | gidInfo |  |
| 0x124 | 48 | NV2080_CTRL_BIOS_GET_SKU_INFO_PARAMS | SKUInfo |  |
| 0x158 | 776 | NV2080_CTRL_CMD_FB_GET_FB_REGION_INFO_PARAMS | fbRegionInfoParams |  |
| 0x460 | 80 | NV0080_CTRL_GPU_GET_SRIOV_CAPS_PARAMS | sriovCaps |  |
| 0x4b0 | 4 | NvU32 | sriovMaxGfid |  |
| 0x4b4 | 12 | NvU32 | engineCaps[3] |  |
| 0x4c0 | 1 | NvBool | poisonFuseEnabled |  |
| 0x4c8 | 8 | NvU64 | fb_length |  |
| 0x4d0 | 8 | NvU64 | fbio_mask |  |
| 0x4d8 | 4 | NvU32 | fb_bus_width |  |
| 0x4dc | 4 | NvU32 | fb_ram_type |  |
| 0x4e0 | 8 | NvU64 | fbp_mask |  |
| 0x4e8 | 4 | NvU32 | l2_cache_size |  |
| 0x4ec | 64 | NvU8 | gpuNameString[64] |  |
| 0x52c | 64 | NvU8 | gpuShortNameString[64] |  |
| 0x56c | 128 | NvU16 | gpuNameString_Unicode[64] |  |
| 0x5ec | 1 | NvBool | bGpuInternalSku |  |
| 0x5ed | 1 | NvBool | bIsQuadroGeneric |  |
| 0x5ee | 1 | NvBool | bIsQuadroAd |  |
| 0x5ef | 1 | NvBool | bIsNvidiaNvs |  |
| 0x5f0 | 1 | NvBool | bIsVgx |  |
| 0x5f1 | 1 | NvBool | bGeforceSmb |  |
| 0x5f2 | 1 | NvBool | bIsTitan |  |
| 0x5f3 | 1 | NvBool | bIsTesla |  |
| 0x5f4 | 1 | NvBool | bIsMobile |  |
| 0x5f5 | 1 | NvBool | bIsGc6Rtd3Allowed |  |
| 0x5f6 | 1 | NvBool | bIsGc8Rtd3Allowed |  |
| 0x5f7 | 1 | NvBool | bIsGcOffRtd3Allowed |  |
| 0x5f8 | 1 | NvBool | bIsGcoffLegacyAllowed |  |
| 0x5f9 | 1 | NvBool | bIsMigSupported |  |
| 0x5fa | 2 | NvU16 | RTD3GC6TotalBoardPower |  |
| 0x5fc | 2 | NvU16 | RTD3GC6PerstDelay |  |
| 0x600 | 8 | NvU64 | bar1PdeBase |  |
| 0x608 | 8 | NvU64 | bar2PdeBase |  |
| 0x610 | 1 | NvBool | bVbiosValid |  |
| 0x614 | 4 | NvU32 | vbiosSubVendor |  |
| 0x618 | 4 | NvU32 | vbiosSubDevice |  |
| 0x61c | 1 | NvBool | bPageRetirementSupported |  |
| 0x61d | 1 | NvBool | bSplitVasBetweenServerClientRm |  |
| 0x61e | 1 | NvBool | bClRootportNeedsNosnoopWAR |  |
| 0x620 | 8 | VIRTUAL_DISPLAY_GET_NUM_HEADS_PARAMS | displaylessMaxHeads |  |
| 0x628 | 12 | VIRTUAL_DISPLAY_GET_MAX_RESOLUTION_PARAMS | displaylessMaxResolution |  |
| 0x638 | 8 | NvU64 | displaylessMaxPixels |  |
| 0x640 | 4 | NvHandle | hInternalClient |  |
| 0x644 | 4 | NvHandle | hInternalDevice |  |
| 0x648 | 4 | NvHandle | hInternalSubdevice |  |
| 0x64c | 1 | NvBool | bSelfHostedMode |  |
| 0x64d | 1 | NvBool | bAtsSupported |  |
| 0x64e | 1 | NvBool | bIsGpuUefi |  |
| 0x64f | 1 | NvBool | bIsEfiInit |  |
| 0x650 | 24 | EcidManufacturingInfo | ecidInfo[2] |  |
| 0x668 | 16 | FW_WPR_LAYOUT_OFFSET | fwWprLayoutOffset |  |

## BUSINFO

struct, size 0xa (10), alignment 2.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 2 | NvU16 | deviceID |  |
| 0x002 | 2 | NvU16 | vendorID |  |
| 0x004 | 2 | NvU16 | subdeviceID |  |
| 0x006 | 2 | NvU16 | subvendorID |  |
| 0x008 | 1 | NvU8 | revisionID |  |

## DOD_METHOD_DATA

struct, size 0x48 (72), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NV_STATUS | status |  |
| 0x004 | 4 | NvU32 | acpiIdListLen |  |
| 0x008 | 64 | NvU32 | acpiIdList[16] |  |

## JT_METHOD_DATA

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NV_STATUS | status |  |
| 0x004 | 4 | NvU32 | jtCaps |  |
| 0x008 | 2 | NvU16 | jtRevId |  |
| 0x00a | 1 | NvBool | bSBIOSCaps |  |

## MUX_METHOD_DATA_ELEMENT

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | acpiId |  |
| 0x004 | 4 | NvU32 | mode |  |
| 0x008 | 4 | NV_STATUS | status |  |

## MUX_METHOD_DATA

struct, size 0x244 (580), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | tableLen |  |
| 0x004 | 192 | MUX_METHOD_DATA_ELEMENT | acpiIdMuxModeTable[16] |  |
| 0x0c4 | 192 | MUX_METHOD_DATA_ELEMENT | acpiIdMuxPartTable[16] |  |
| 0x184 | 192 | MUX_METHOD_DATA_ELEMENT | acpiIdMuxStateTable[16] |  |

## CAPS_METHOD_DATA

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NV_STATUS | status |  |
| 0x004 | 4 | NvU32 | optimusCaps |  |

## ACPI_METHOD_DATA

struct, size 0x2a4 (676), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bValid |  |
| 0x004 | 72 | DOD_METHOD_DATA | dodMethodData |  |
| 0x04c | 12 | JT_METHOD_DATA | jtMethodData |  |
| 0x058 | 580 | MUX_METHOD_DATA | muxMethodData |  |
| 0x29c | 8 | CAPS_METHOD_DATA | capsMethodData |  |

## GSP_VF_INFO

struct, size 0x28 (40), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | totalVFs |  |
| 0x004 | 4 | NvU32 | firstVFOffset |  |
| 0x008 | 8 | NvU64 | FirstVFBar0Address |  |
| 0x010 | 8 | NvU64 | FirstVFBar1Address |  |
| 0x018 | 8 | NvU64 | FirstVFBar2Address |  |
| 0x020 | 1 | NvBool | b64bitBar0 |  |
| 0x021 | 1 | NvBool | b64bitBar1 |  |
| 0x022 | 1 | NvBool | b64bitBar2 |  |

## GSP_PCIE_CONFIG_REG

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | linkCap |  |

## GspSystemInfo

struct, size 0x3a0 (928), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | gpuPhysAddr |  |
| 0x008 | 8 | NvU64 | gpuPhysFbAddr |  |
| 0x010 | 8 | NvU64 | gpuPhysInstAddr |  |
| 0x018 | 8 | NvU64 | gpuPhysIoAddr |  |
| 0x020 | 8 | NvU64 | nvDomainBusDeviceFunc |  |
| 0x028 | 8 | NvU64 | simAccessBufPhysAddr |  |
| 0x030 | 8 | NvU64 | notifyOpSharedSurfacePhysAddr |  |
| 0x038 | 8 | NvU64 | pcieAtomicsOpMask |  |
| 0x040 | 8 | NvU64 | consoleMemSize |  |
| 0x048 | 8 | NvU64 | maxUserVa |  |
| 0x050 | 4 | NvU32 | pciConfigMirrorBase |  |
| 0x054 | 4 | NvU32 | pciConfigMirrorSize |  |
| 0x058 | 4 | NvU32 | PCIDeviceID |  |
| 0x05c | 4 | NvU32 | PCISubDeviceID |  |
| 0x060 | 4 | NvU32 | PCIRevisionID |  |
| 0x064 | 4 | NvU32 | pcieAtomicsCplDeviceCapMask |  |
| 0x068 | 1 | NvU8 | oorArch |  |
| 0x070 | 8 | NvU64 | clPdbProperties |  |
| 0x078 | 4 | NvU32 | Chipset |  |
| 0x07c | 1 | NvBool | bGpuBehindBridge |  |
| 0x07d | 1 | NvBool | bFlrSupported |  |
| 0x07e | 1 | NvBool | b64bBar0Supported |  |
| 0x07f | 1 | NvBool | bMnocAvailable |  |
| 0x080 | 4 | NvU32 | chipsetL1ssEnable |  |
| 0x084 | 1 | NvBool | bUpstreamL0sUnsupported |  |
| 0x085 | 1 | NvBool | bUpstreamL1Unsupported |  |
| 0x086 | 1 | NvBool | bUpstreamL1PorSupported |  |
| 0x087 | 1 | NvBool | bUpstreamL1PorMobileOnly |  |
| 0x088 | 1 | NvBool | bSystemHasMux |  |
| 0x089 | 1 | NvU8 | upstreamAddressValid |  |
| 0x08a | 10 | BUSINFO | FHBBusInfo |  |
| 0x094 | 10 | BUSINFO | chipsetIDInfo |  |
| 0x0a0 | 676 | ACPI_METHOD_DATA | acpiMethodData |  |
| 0x344 | 4 | NvU32 | hypervisorType |  |
| 0x348 | 1 | NvBool | bIsPassthru |  |
| 0x350 | 8 | NvU64 | sysTimerOffsetNs |  |
| 0x358 | 40 | GSP_VF_INFO | gspVFInfo |  |
| 0x380 | 1 | NvBool | bIsPrimary |  |
| 0x381 | 1 | NvBool | isGridBuild |  |
| 0x384 | 4 | GSP_PCIE_CONFIG_REG | pcieConfigReg |  |
| 0x388 | 4 | NvU32 | gridBuildCsp |  |
| 0x38c | 1 | NvBool | bPreserveVideoMemoryAllocations |  |
| 0x38d | 1 | NvBool | bTdrEventSupported |  |
| 0x38e | 1 | NvBool | bFeatureStretchVblankCapable |  |
| 0x38f | 1 | NvBool | bEnableDynamicGranularityPageArrays |  |
| 0x390 | 1 | NvBool | bClockBoostSupported |  |
| 0x391 | 1 | NvBool | bRouteDispIntrsToCPU |  |
| 0x398 | 8 | NvU64 | hostPageSize |  |

## rpc_os_error_log_v17_00

struct, size 0x110 (272), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | exceptType |  |
| 0x004 | 4 | NvU32 | runlistId |  |
| 0x008 | 4 | NvU32 | chid |  |
| 0x00c | 256 | char | errString[256] |  |
| 0x10c | 4 | NvU32 | preemptiveRemovalPreviousXid |  |

## GspFwWprMeta

struct, size 0x100 (256), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | magic |  |
| 0x008 | 8 | NvU64 | revision |  |
| 0x010 | 8 | NvU64 | sysmemAddrOfRadix3Elf |  |
| 0x018 | 8 | NvU64 | sizeOfRadix3Elf |  |
| 0x020 | 8 | NvU64 | sysmemAddrOfBootloader |  |
| 0x028 | 8 | NvU64 | sizeOfBootloader |  |
| 0x030 | 8 | NvU64 | bootloaderCodeOffset |  |
| 0x038 | 8 | NvU64 | bootloaderDataOffset |  |
| 0x040 | 8 | NvU64 | bootloaderManifestOffset |  |
| 0x048 | 16 | union | (anonymous) |  |
| 0x048 | 16 | struct | (anonymous) |  |
| 0x048 | 8 | NvU64 | sysmemAddrOfSignature |  |
| 0x050 | 8 | NvU64 | sizeOfSignature |  |
| 0x048 | 16 | struct | (anonymous) |  |
| 0x048 | 4 | NvU32 | gspFwHeapFreeListWprOffset |  |
| 0x04c | 4 | NvU32 | unused0 |  |
| 0x050 | 8 | NvU64 | unused1 |  |
| 0x058 | 8 | NvU64 | gspFwRsvdStart |  |
| 0x060 | 8 | NvU64 | nonWprHeapOffset |  |
| 0x068 | 8 | NvU64 | nonWprHeapSize |  |
| 0x070 | 8 | NvU64 | gspFwWprStart |  |
| 0x078 | 8 | NvU64 | gspFwHeapOffset |  |
| 0x080 | 8 | NvU64 | gspFwHeapSize |  |
| 0x088 | 8 | NvU64 | gspFwOffset |  |
| 0x090 | 8 | NvU64 | bootBinOffset |  |
| 0x098 | 8 | NvU64 | frtsOffset |  |
| 0x0a0 | 8 | NvU64 | frtsSize |  |
| 0x0a8 | 8 | NvU64 | gspFwWprEnd |  |
| 0x0b0 | 8 | NvU64 | fbSize |  |
| 0x0b8 | 8 | NvU64 | vgaWorkspaceOffset |  |
| 0x0c0 | 8 | NvU64 | vgaWorkspaceSize |  |
| 0x0c8 | 8 | NvU64 | bootCount |  |
| 0x0d0 | 32 | union | (anonymous) |  |
| 0x0d0 | 32 | struct | (anonymous) |  |
| 0x0d0 | 8 | NvU64 | partitionRpcAddr |  |
| 0x0d8 | 2 | NvU16 | partitionRpcRequestOffset |  |
| 0x0da | 2 | NvU16 | partitionRpcReplyOffset |  |
| 0x0dc | 4 | NvU32 | elfCodeOffset |  |
| 0x0e0 | 4 | NvU32 | elfDataOffset |  |
| 0x0e4 | 4 | NvU32 | elfCodeSize |  |
| 0x0e8 | 4 | NvU32 | elfDataSize |  |
| 0x0ec | 4 | NvU32 | lsUcodeVersion |  |
| 0x0d0 | 32 | struct | (anonymous) |  |
| 0x0d0 | 16 | NvU32 | partitionRpcPadding[4] |  |
| 0x0e0 | 8 | NvU64 | sysmemAddrOfCrashReportQueue |  |
| 0x0e8 | 4 | NvU32 | sizeOfCrashReportQueue |  |
| 0x0ec | 4 | NvU32 | lsUcodeVersionPadding[1] |  |
| 0x0f0 | 1 | NvU8 | gspFwHeapVfPartitionCount |  |
| 0x0f1 | 1 | NvU8 | flags |  |
| 0x0f2 | 2 | NvU8 | padding[2] |  |
| 0x0f4 | 4 | NvU32 | pmuReservedSize |  |
| 0x0f8 | 8 | NvU64 | verified |  |

## MESSAGE_QUEUE_INIT_ARGUMENTS

struct, size 0x20 (32), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | sharedMemPhysAddr |  |
| 0x008 | 4 | NvU32 | pageTableEntryCount |  |
| 0x010 | 8 | NvLength | cmdQueueOffset |  |
| 0x018 | 8 | NvLength | statQueueOffset |  |

## GSP_SR_INIT_ARGUMENTS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | oldLevel |  |
| 0x004 | 4 | NvU32 | flags |  |
| 0x008 | 1 | NvBool | bInPMTransition |  |

## GSP_ARGUMENTS_CACHED

struct, size 0x48 (72), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 32 | MESSAGE_QUEUE_INIT_ARGUMENTS | messageQueueInitArguments |  |
| 0x020 | 12 | GSP_SR_INIT_ARGUMENTS | srInitArguments |  |
| 0x02c | 4 | NvU32 | gpuInstance |  |
| 0x030 | 1 | NvBool | bDmemStack |  |
| 0x038 | 16 | struct | profilerArgs |  |
| 0x038 | 8 | NvU64 | profilerArgs.pa |  |
| 0x040 | 8 | NvU64 | profilerArgs.size |  |

## GspFwSRMeta

struct, size 0x100 (256), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | magic |  |
| 0x008 | 8 | NvU64 | revision |  |
| 0x010 | 8 | NvU64 | sysmemAddrOfSuspendResumeData |  |
| 0x018 | 8 | NvU64 | sizeOfSuspendResumeData |  |
| 0x020 | 128 | NvU32 | internal[32] |  |
| 0x0a0 | 4 | NvU32 | flags |  |
| 0x0a4 | 4 | NvU32 | subrevision |  |
| 0x0a8 | 88 | NvU32 | padding[22] |  |

## GSP_FMC_INIT_PARAMS

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | regkeys |  |

## GSP_ACR_BOOT_GSP_RM_PARAMS

struct, size 0x20 (32), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | GSP_DMA_TARGET | target |  |
| 0x004 | 4 | NvU32 | gspRmDescSize |  |
| 0x008 | 8 | NvU64 | gspRmDescOffset |  |
| 0x010 | 8 | NvU64 | wprCarveoutOffset |  |
| 0x018 | 4 | NvU32 | wprCarveoutSize |  |
| 0x01c | 1 | NvBool | bIsGspRmBoot |  |

## GSP_RM_PARAMS

struct, size 0x10 (16), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | GSP_DMA_TARGET | target |  |
| 0x008 | 8 | NvU64 | bootArgsOffset |  |

## GSP_SPDM_PARAMS

struct, size 0x18 (24), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | GSP_DMA_TARGET | target |  |
| 0x008 | 8 | NvU64 | payloadBufferOffset |  |
| 0x010 | 4 | NvU32 | payloadBufferSize |  |

## GSP_FMC_BOOT_PARAMS

struct, size 0x50 (80), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | GSP_FMC_INIT_PARAMS | initParams |  |
| 0x008 | 32 | GSP_ACR_BOOT_GSP_RM_PARAMS | bootGspRmParams |  |
| 0x028 | 16 | GSP_RM_PARAMS | gspRmParams |  |
| 0x038 | 24 | GSP_SPDM_PARAMS | gspSpdmParams |  |

## NV2080_CTRL_INTERNAL_GCX_ENTRY_PREREQUISITE_PARAMS

struct, size 0x2 (2), alignment 1.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bIsGC6Satisfied |  |
| 0x001 | 1 | NvBool | bIsGCOFFSatisfied |  |

## NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS

struct, size 0x24 (36), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | feHwSysCap |  |
| 0x004 | 4 | NvU32 | windowPresentMask |  |
| 0x008 | 1 | NvBool | bFbRemapperEnabled |  |
| 0x00c | 4 | NvU32 | numHeads |  |
| 0x010 | 4 | NvU32 | i2cPort |  |
| 0x014 | 4 | NvU32 | internalDispActiveMask |  |
| 0x018 | 4 | NvU32 | embeddedDisplayPortMask |  |
| 0x01c | 1 | NvBool | bExternalMuxSupported |  |
| 0x01d | 1 | NvBool | bInternalMuxSupported |  |
| 0x020 | 4 | NvU32 | numDispChannels |  |

## NV0073_CTRL_SYSTEM_GET_SUPPORTED_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayMask |  |
| 0x008 | 4 | NvU32 | displayMaskDDC |  |

## NV0073_CTRL_SPECIFIC_GET_CONNECTOR_DATA_PARAMS

struct, size 0x48 (72), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | flags |  |
| 0x00c | 4 | NvU32 | DDCPartners |  |
| 0x010 | 4 | NvU32 | count |  |
| 0x014 | 48 | struct | data[4] |  |
| 0x044 | 4 | NvU32 | platform |  |

## NV0073_CTRL_CMD_DSC_CAP_PARAMS

struct, size 0x1c (28), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bDscSupported |  |
| 0x004 | 4 | NvU32 | encoderColorFormatMask |  |
| 0x008 | 4 | NvU32 | lineBufferSizeKB |  |
| 0x00c | 4 | NvU32 | rateBufferSizeKB |  |
| 0x010 | 4 | NvU32 | bitsPerPixelPrecision |  |
| 0x014 | 4 | NvU32 | maxNumHztSlices |  |
| 0x018 | 4 | NvU32 | lineBufferBitDepth |  |

## NV0073_CTRL_CMD_DP_GET_CAPS_PARAMS

struct, size 0x40 (64), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | sorIndex |  |
| 0x008 | 4 | NvU32 | maxLinkRate |  |
| 0x00c | 4 | NvU32 | dpVersionsSupported |  |
| 0x010 | 4 | NvU32 | UHBRSupportedByGpu |  |
| 0x014 | 4 | NvU32 | minPClkForCompressed |  |
| 0x018 | 1 | NvBool | bIsMultistreamSupported |  |
| 0x019 | 1 | NvBool | bIsSCEnabled |  |
| 0x01a | 1 | NvBool | bHasIncreasedWatermarkLimits |  |
| 0x01b | 1 | NvBool | bIsPC2Disabled |  |
| 0x01c | 1 | NvBool | isSingleHeadMSTSupported |  |
| 0x01d | 1 | NvBool | bFECSupported |  |
| 0x01e | 1 | NvBool | bIsTrainPhyRepeater |  |
| 0x01f | 1 | NvBool | bOverrideLinkBw |  |
| 0x020 | 1 | NvBool | bUseRgFlushSequence |  |
| 0x021 | 1 | NvBool | bSupportDPDownSpread |  |
| 0x024 | 28 | NV0073_CTRL_CMD_DSC_CAP_PARAMS | DSC |  |

## NV0073_CTRL_SYSTEM_GET_CONNECT_STATE_PARAMS

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | flags |  |
| 0x008 | 4 | NvU32 | displayMask |  |
| 0x00c | 4 | NvU32 | retryTimeMs |  |

## NV0073_CTRL_DFP_GET_INFO_PARAMS

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | flags |  |
| 0x00c | 4 | NvU32 | UHBRSupportedByDfp |  |

## NV0073_CTRL_SYSTEM_GET_ACTIVE_PARAMS

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | head |  |
| 0x008 | 4 | NvU32 | flags |  |
| 0x00c | 4 | NvU32 | displayId |  |

## NV0073_CTRL_SPECIFIC_BACKLIGHT_BRIGHTNESS_PARAMS

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | brightness |  |
| 0x00c | 1 | NvBool | bUncalibrated |  |
| 0x00d | 1 | NvU8 | brightnessType |  |

## NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES_PARAMS

struct, size 0x2c (44), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 16 | NvU16 | linkRateTbl[8] |  |
| 0x018 | 16 | NvU16 | linkBwTbl[8] |  |
| 0x028 | 1 | NvU8 | linkBwCount |  |

## NV0073_CTRL_DP_CTRL_PARAMS

struct, size 0x1c (28), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | cmd |  |
| 0x00c | 4 | NvU32 | data |  |
| 0x010 | 4 | NvU32 | err |  |
| 0x014 | 4 | NvU32 | retryTimeMs |  |
| 0x018 | 4 | NvU32 | eightLaneDpcdBaseAddr |  |

## NV0073_CTRL_CMD_DP_CONFIG_STREAM_PARAMS

struct, size 0x54 (84), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | head |  |
| 0x008 | 4 | NvU32 | sorIndex |  |
| 0x00c | 4 | NvU32 | dpLink |  |
| 0x010 | 1 | NvBool | bEnableOverride |  |
| 0x011 | 1 | NvBool | bMST |  |
| 0x014 | 4 | NvU32 | singleHeadMultistreamMode |  |
| 0x018 | 4 | NvU32 | hBlankSym |  |
| 0x01c | 4 | NvU32 | vBlankSym |  |
| 0x020 | 4 | NvU32 | colorFormat |  |
| 0x024 | 1 | NvBool | bEnableTwoHeadOneOr |  |
| 0x028 | 28 | struct | MST |  |
| 0x028 | 4 | NvU32 | MST.slotStart |  |
| 0x02c | 4 | NvU32 | MST.slotEnd |  |
| 0x030 | 4 | NvU32 | MST.PBN |  |
| 0x034 | 4 | NvU32 | MST.Timeslice |  |
| 0x038 | 1 | NvBool | MST.sendACT |  |
| 0x03c | 4 | NvU32 | MST.singleHeadMSTPipeline |  |
| 0x040 | 1 | NvBool | MST.bEnableAudioOverRightPanel |  |
| 0x044 | 16 | struct | SST |  |
| 0x044 | 1 | NvBool | SST.bEnhancedFraming |  |
| 0x048 | 4 | NvU32 | SST.tuSize |  |
| 0x04c | 4 | NvU32 | SST.waterMark |  |
| 0x050 | 1 | NvBool | SST.bEnableAudioOverRightPanel |  |

## NV0073_CTRL_DP_SET_AUDIO_MUTESTREAM_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | mute |  |

## NV2080_CTRL_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER_PARAMS

struct, size 0x38 (56), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | addressSpace |  |
| 0x008 | 8 | NvU64 | physicalAddr |  |
| 0x010 | 8 | NvU64 | limit |  |
| 0x018 | 4 | NvU32 | cacheSnoop |  |
| 0x01c | 4 | NvU32 | hclass |  |
| 0x020 | 4 | NvU32 | channelInstance |  |
| 0x024 | 1 | NvBool | valid |  |
| 0x028 | 4 | NvU32 | pbTargetAperture |  |
| 0x02c | 4 | NvU32 | channelPBSize |  |
| 0x030 | 4 | NvU32 | subDeviceId |  |

## NV50VAIO_CHANNELDMA_ALLOCATION_PARAMETERS

struct, size 0x28 (40), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvV32 | channelInstance |  |
| 0x004 | 4 | NvHandle | hObjectBuffer |  |
| 0x008 | 4 | NvHandle | hObjectNotify |  |
| 0x00c | 4 | NvU32 | offset |  |
| 0x010 | 8 | NvP64 | pControl |  |
| 0x018 | 4 | NvU32 | flags |  |
| 0x01c | 4 | ChannelPBSize | channelPBSize |  |
| 0x020 | 4 | NvU32 | subDeviceId |  |

