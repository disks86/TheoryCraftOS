# GSP-RM 535.113.01 structure layouts

Generated from the nouveau excerpts of the 535.113.01 RM headers. Offsets and sizes are in bytes, for a 64-bit
little-endian layout with natural alignment (C rules: a field is aligned to its type, a structure to its largest field,
NV_DECLARE_ALIGNED forces 8-byte alignment of 64-bit fields). Fields of nested structures named by type are listed
under that type. Anonymous nested structures and unions are expanded in place. Bit fields show the bit range inside
the storage unit. See [GspRm.md](GspRm.md) for the meaning of the structures.

## rpc_gsp_rm_alloc_v03_00

struct, size 0x20 (32), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hClient |  |
| 0x004 | 4 | NvHandle | hParent |  |
| 0x008 | 4 | NvHandle | hObject |  |
| 0x00c | 4 | NvU32 | hClass |  |
| 0x010 | 4 | NvU32 | status |  |
| 0x014 | 4 | NvU32 | paramsSize |  |
| 0x018 | 4 | NvU32 | flags |  |
| 0x01c | 4 | NvU8 | reserved[4] |  |
| 0x020 | 0 | NvU8 | params[0] |  |

## NVOS00_PARAMETERS_v03_00

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hRoot |  |
| 0x004 | 4 | NvHandle | hObjectParent |  |
| 0x008 | 4 | NvHandle | hObjectOld |  |
| 0x00c | 4 | NvV32 | status |  |

## rpc_free_v03_00

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 16 | NVOS00_PARAMETERS_v03_00 | params |  |

## rpc_gsp_rm_control_v03_00

struct, size 0x18 (24), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hClient |  |
| 0x004 | 4 | NvHandle | hObject |  |
| 0x008 | 4 | NvU32 | cmd |  |
| 0x00c | 4 | NvU32 | status |  |
| 0x010 | 4 | NvU32 | paramsSize |  |
| 0x014 | 4 | NvU32 | flags |  |
| 0x018 | 0 | NvU8 | params[0] |  |

## NV0005_ALLOC_PARAMETERS

struct, size 0x18 (24), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hParentClient |  |
| 0x004 | 4 | NvHandle | hSrcResource |  |
| 0x008 | 4 | NvV32 | hClass |  |
| 0x00c | 4 | NvV32 | notifyIndex |  |
| 0x010 | 8 | NvP64 | data |  |

## NV2080_CTRL_EVENT_SET_NOTIFICATION_PARAMS

struct, size 0x14 (20), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | event |  |
| 0x004 | 4 | NvU32 | action |  |
| 0x008 | 1 | NvBool | bNotifyState |  |
| 0x00c | 4 | NvU32 | info32 |  |
| 0x010 | 2 | NvU16 | info16 |  |

## rpc_post_event_v17_00

struct, size 0x20 (32), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hClient |  |
| 0x004 | 4 | NvHandle | hEvent |  |
| 0x008 | 4 | NvU32 | notifyIndex |  |
| 0x00c | 4 | NvU32 | data |  |
| 0x010 | 2 | NvU16 | info16 |  |
| 0x014 | 4 | NvU32 | status |  |
| 0x018 | 4 | NvU32 | eventDataSize |  |
| 0x01c | 1 | NvBool | bNotifyList |  |
| 0x01d | 0 | NvU8 | eventData[0] |  |

## NV0000_ALLOC_PARAMETERS

struct, size 0x6c (108), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hClient |  |
| 0x004 | 4 | NvU32 | processID |  |
| 0x008 | 100 | char | processName[100] |  |

## NV0080_ALLOC_PARAMETERS

struct, size 0x38 (56), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | deviceId |  |
| 0x004 | 4 | NvHandle | hClientShare |  |
| 0x008 | 4 | NvHandle | hTargetClient |  |
| 0x00c | 4 | NvHandle | hTargetDevice |  |
| 0x010 | 4 | NvV32 | flags |  |
| 0x018 | 8 | NvU64 | vaSpaceSize |  |
| 0x020 | 8 | NvU64 | vaStartInternal |  |
| 0x028 | 8 | NvU64 | vaLimitInternal |  |
| 0x030 | 4 | NvV32 | vaMode |  |

## NV2080_ALLOC_PARAMETERS

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceId |  |

## NV_VASPACE_ALLOCATION_PARAMETERS

struct, size 0x30 (48), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | index |  |
| 0x004 | 4 | NvV32 | flags |  |
| 0x008 | 8 | NvU64 | vaSize |  |
| 0x010 | 8 | NvU64 | vaStartInternal |  |
| 0x018 | 8 | NvU64 | vaLimitInternal |  |
| 0x020 | 4 | NvU32 | bigPageSize |  |
| 0x028 | 8 | NvU64 | vaBase |  |

## NV90F1_CTRL_VASPACE_COPY_SERVER_RESERVED_PDES_PARAMS

struct, size 0xb8 (184), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hSubDevice |  |
| 0x004 | 4 | NvU32 | subDeviceId |  |
| 0x008 | 8 | NvU64 | pageSize |  |
| 0x010 | 8 | NvU64 | virtAddrLo |  |
| 0x018 | 8 | NvU64 | virtAddrHi |  |
| 0x020 | 4 | NvU32 | numLevelsToCopy |  |
| 0x028 | 144 | struct | levels[6] |  |

## NV0080_CTRL_DMA_SET_PAGE_DIRECTORY_PARAMS

struct, size 0x20 (32), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | physAddress |  |
| 0x008 | 4 | NvU32 | numEntries |  |
| 0x00c | 4 | NvU32 | flags |  |
| 0x010 | 4 | NvHandle | hVASpace |  |
| 0x014 | 4 | NvU32 | chId |  |
| 0x018 | 4 | NvU32 | subDeviceId |  |
| 0x01c | 4 | NvU32 | pasid |  |

## NV0080_CTRL_DMA_UNSET_PAGE_DIRECTORY_PARAMS

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hVASpace |  |
| 0x004 | 4 | NvU32 | subDeviceId |  |

## UpdateBarPde_v15_00

struct, size 0x18 (24), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NV_RPC_UPDATE_PDE_BAR_TYPE | barType |  |
| 0x008 | 8 | NvU64 | entryValue |  |
| 0x010 | 8 | NvU64 | entryLevelShift |  |

## rpc_update_bar_pde_v15_00

struct, size 0x18 (24), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 24 | UpdateBarPde_v15_00 | info |  |

## NV2080_CTRL_FIFO_DEVICE_ENTRY

struct, size 0x64 (100), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 64 | NvU32 | engineData[16] |  |
| 0x040 | 8 | NvU32 | pbdmaIds[2] |  |
| 0x048 | 8 | NvU32 | pbdmaFaultIds[2] |  |
| 0x050 | 4 | NvU32 | numPbdmas |  |
| 0x054 | 16 | char | engineName[16] |  |

## NV2080_CTRL_FIFO_GET_DEVICE_INFO_TABLE_PARAMS

struct, size 0xc8c (3212), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | baseIndex |  |
| 0x004 | 4 | NvU32 | numEntries |  |
| 0x008 | 1 | NvBool | bMore |  |
| 0x00c | 3200 | NV2080_CTRL_FIFO_DEVICE_ENTRY | entries[32] |  |

## NV2080_CTRL_CE_GET_FAULT_METHOD_BUFFER_SIZE_PARAMS

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |

## NV2080_CTRL_INTERNAL_CONSTRUCTED_FALCON_INFO

struct, size 0x14 (20), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | engDesc |  |
| 0x004 | 4 | NvU32 | ctxAttr |  |
| 0x008 | 4 | NvU32 | ctxBufferSize |  |
| 0x00c | 4 | NvU32 | addrSpaceList |  |
| 0x010 | 4 | NvU32 | registerBase |  |

## NV2080_CTRL_INTERNAL_GET_CONSTRUCTED_FALCON_INFO_PARAMS

struct, size 0x504 (1284), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | numConstructedFalcons |  |
| 0x004 | 1280 | NV2080_CTRL_INTERNAL_CONSTRUCTED_FALCON_INFO | constructedFalconsTable[64] |  |

## NV_MEMORY_DESC_PARAMS

struct, size 0x18 (24), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | base |  |
| 0x008 | 8 | NvU64 | size |  |
| 0x010 | 4 | NvU32 | addressSpace |  |
| 0x014 | 4 | NvU32 | cacheAttrib |  |

## NV_CHANNEL_ALLOC_PARAMS

struct, size 0x168 (360), alignment 8.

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

## NVA06F_CTRL_BIND_PARAMS

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | engineType |  |

## NVA06F_CTRL_GPFIFO_SCHEDULE_PARAMS

struct, size 0x2 (2), alignment 1.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bEnable |  |
| 0x001 | 1 | NvBool | bSkipSubmit |  |

## NV2080_CTRL_GPU_PROMOTE_CTX_BUFFER_ENTRY

struct, size 0x20 (32), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | gpuPhysAddr |  |
| 0x008 | 8 | NvU64 | gpuVirtAddr |  |
| 0x010 | 8 | NvU64 | size |  |
| 0x018 | 4 | NvU32 | physAttr |  |
| 0x01c | 2 | NvU16 | bufferId |  |
| 0x01e | 1 | NvU8 | bInitialize |  |
| 0x01f | 1 | NvU8 | bNonmapped |  |

## NV2080_CTRL_GPU_PROMOTE_CTX_PARAMS

struct, size 0x230 (560), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | engineType |  |
| 0x004 | 4 | NvHandle | hClient |  |
| 0x008 | 4 | NvU32 | ChID |  |
| 0x00c | 4 | NvHandle | hChanClient |  |
| 0x010 | 4 | NvHandle | hObject |  |
| 0x014 | 4 | NvHandle | hVirtMemory |  |
| 0x018 | 8 | NvU64 | virtAddress |  |
| 0x020 | 8 | NvU64 | size |  |
| 0x028 | 4 | NvU32 | entryCount |  |
| 0x030 | 512 | NV2080_CTRL_GPU_PROMOTE_CTX_BUFFER_ENTRY | promoteEntry[16] |  |

## rpc_rc_triggered_v17_02

struct, size 0x14 (20), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | nv2080EngineType |  |
| 0x004 | 4 | NvU32 | chid |  |
| 0x008 | 4 | NvU32 | exceptType |  |
| 0x00c | 4 | NvU32 | scope |  |
| 0x010 | 2 | NvU16 | partitionAttributionId |  |

## NVC0B5_ALLOCATION_PARAMETERS

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | version |  |
| 0x004 | 4 | NvU32 | engineType |  |

## NV_BSP_ALLOCATION_PARAMETERS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |
| 0x004 | 4 | NvU32 | prohibitMultipleInstances |  |
| 0x008 | 4 | NvU32 | engineInstance |  |

## NV_MSENC_ALLOCATION_PARAMETERS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |
| 0x004 | 4 | NvU32 | prohibitMultipleInstances |  |
| 0x008 | 4 | NvU32 | engineInstance |  |

## NV_NVJPG_ALLOCATION_PARAMETERS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |
| 0x004 | 4 | NvU32 | prohibitMultipleInstances |  |
| 0x008 | 4 | NvU32 | engineInstance |  |

## NV_OFA_ALLOCATION_PARAMETERS

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |
| 0x004 | 4 | NvU32 | prohibitMultipleInstances |  |

## NV2080_CTRL_INTERNAL_ENGINE_CONTEXT_BUFFER_INFO

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |
| 0x004 | 4 | NvU32 | alignment |  |

## NV2080_CTRL_INTERNAL_STATIC_GR_CONTEXT_BUFFERS_INFO

struct, size 0xc8 (200), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 200 | NV2080_CTRL_INTERNAL_ENGINE_CONTEXT_BUFFER_INFO | engine[25] |  |

## NV2080_CTRL_INTERNAL_STATIC_GR_GET_CONTEXT_BUFFERS_INFO_PARAMS

struct, size 0x640 (1600), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1600 | NV2080_CTRL_INTERNAL_STATIC_GR_CONTEXT_BUFFERS_INFO | engineContextBuffersInfo[8] |  |

## rpc_alloc_memory_v13_01

struct, size 0x38 (56), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvHandle | hClient |  |
| 0x004 | 4 | NvHandle | hDevice |  |
| 0x008 | 4 | NvHandle | hMemory |  |
| 0x00c | 4 | NvU32 | hClass |  |
| 0x010 | 4 | NvU32 | flags |  |
| 0x014 | 4 | NvU32 | pteAdjust |  |
| 0x018 | 4 | NvU32 | format |  |
| 0x020 | 8 | NvU64 | length |  |
| 0x028 | 4 | NvU32 | pageCount |  |
| 0x030 | 8 | struct pte_desc | pteDesc |  |

## NV2080_CTRL_INTERNAL_FBSR_INIT_PARAMS

struct, size 0x20 (32), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | fbsrType |  |
| 0x004 | 4 | NvU32 | numRegions |  |
| 0x008 | 4 | NvHandle | hClient |  |
| 0x00c | 4 | NvHandle | hSysMem |  |
| 0x010 | 8 | NvU64 | gspFbAllocsSysOffset |  |
| 0x018 | 1 | NvBool | bEnteringGcoffState |  |

## NV2080_CTRL_INTERNAL_FBSR_SEND_REGION_INFO_PARAMS

struct, size 0x28 (40), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | fbsrType |  |
| 0x004 | 4 | NvHandle | hClient |  |
| 0x008 | 4 | NvHandle | hVidMem |  |
| 0x010 | 8 | NvU64 | vidOffset |  |
| 0x018 | 8 | NvU64 | sysOffset |  |
| 0x020 | 8 | NvU64 | size |  |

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

## NV2080_CTRL_GPU_GET_FERMI_ZCULL_INFO_PARAMS

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | gpcId |  |
| 0x004 | 4 | NvU32 | zcullMask |  |

## NV2080_CTRL_BIOS_GET_SKU_INFO_PARAMS

struct, size 0x20 (32), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | BoardID |  |
| 0x004 | 4 | char | chipSKU[4] |  |
| 0x008 | 2 | char | chipSKUMod[2] |  |
| 0x00a | 5 | char | project[5] |  |
| 0x00f | 5 | char | projectSKU[5] |  |
| 0x014 | 6 | char | CDP[6] |  |
| 0x01a | 2 | char | projectSKUMod[2] |  |
| 0x01c | 4 | NvU32 | businessCycle |  |

## NV0080_CTRL_GPU_GET_SRIOV_CAPS_PARAMS

struct, size 0x48 (72), alignment 8.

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

## GspSMInfo

struct, size 0x24 (36), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | version |  |
| 0x004 | 4 | NvU32 | regBankCount |  |
| 0x008 | 4 | NvU32 | regBankRegCount |  |
| 0x00c | 4 | NvU32 | maxWarpsPerSM |  |
| 0x010 | 4 | NvU32 | maxThreadsPerWarp |  |
| 0x014 | 4 | NvU32 | geomGsObufEntries |  |
| 0x018 | 4 | NvU32 | geomXbufEntries |  |
| 0x01c | 4 | NvU32 | maxSPPerSM |  |
| 0x020 | 4 | NvU32 | rtCoreCount |  |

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

## GspStaticConfigInfo

struct, size 0x878 (2168), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 23 | NvU8 | grCapsBits[23] |  |
| 0x018 | 268 | NV2080_CTRL_GPU_GET_GID_INFO_PARAMS | gidInfo |  |
| 0x124 | 4 | NV2080_CTRL_GPU_GET_FERMI_GPC_INFO_PARAMS | gpcInfo |  |
| 0x128 | 256 | NV2080_CTRL_GPU_GET_FERMI_TPC_INFO_PARAMS | tpcInfo[32] |  |
| 0x228 | 256 | NV2080_CTRL_GPU_GET_FERMI_ZCULL_INFO_PARAMS | zcullInfo[32] |  |
| 0x328 | 32 | NV2080_CTRL_BIOS_GET_SKU_INFO_PARAMS | SKUInfo |  |
| 0x348 | 776 | NV2080_CTRL_CMD_FB_GET_FB_REGION_INFO_PARAMS | fbRegionInfoParams |  |
| 0x650 | 4 | COMPUTE_BRANDING_TYPE | computeBranding |  |
| 0x658 | 72 | NV0080_CTRL_GPU_GET_SRIOV_CAPS_PARAMS | sriovCaps |  |
| 0x6a0 | 4 | NvU32 | sriovMaxGfid |  |
| 0x6a4 | 8 | NvU32 | engineCaps[2] |  |
| 0x6ac | 36 | GspSMInfo | SM_info |  |
| 0x6d0 | 1 | NvBool | poisonFuseEnabled |  |
| 0x6d8 | 8 | NvU64 | fb_length |  |
| 0x6e0 | 4 | NvU32 | fbio_mask |  |
| 0x6e4 | 4 | NvU32 | fb_bus_width |  |
| 0x6e8 | 4 | NvU32 | fb_ram_type |  |
| 0x6ec | 4 | NvU32 | fbp_mask |  |
| 0x6f0 | 4 | NvU32 | l2_cache_size |  |
| 0x6f4 | 20 | NvU32 | gfxpBufferSize[5] |  |
| 0x708 | 20 | NvU32 | gfxpBufferAlignment[5] |  |
| 0x71c | 64 | NvU8 | gpuNameString[64] |  |
| 0x75c | 64 | NvU8 | gpuShortNameString[64] |  |
| 0x79c | 128 | NvU16 | gpuNameString_Unicode[64] |  |
| 0x81c | 1 | NvBool | bGpuInternalSku |  |
| 0x81d | 1 | NvBool | bIsQuadroGeneric |  |
| 0x81e | 1 | NvBool | bIsQuadroAd |  |
| 0x81f | 1 | NvBool | bIsNvidiaNvs |  |
| 0x820 | 1 | NvBool | bIsVgx |  |
| 0x821 | 1 | NvBool | bGeforceSmb |  |
| 0x822 | 1 | NvBool | bIsTitan |  |
| 0x823 | 1 | NvBool | bIsTesla |  |
| 0x824 | 1 | NvBool | bIsMobile |  |
| 0x825 | 1 | NvBool | bIsGc6Rtd3Allowed |  |
| 0x826 | 1 | NvBool | bIsGcOffRtd3Allowed |  |
| 0x827 | 1 | NvBool | bIsGcoffLegacyAllowed |  |
| 0x828 | 8 | NvU64 | bar1PdeBase |  |
| 0x830 | 8 | NvU64 | bar2PdeBase |  |
| 0x838 | 1 | NvBool | bVbiosValid |  |
| 0x83c | 4 | NvU32 | vbiosSubVendor |  |
| 0x840 | 4 | NvU32 | vbiosSubDevice |  |
| 0x844 | 1 | NvBool | bPageRetirementSupported |  |
| 0x845 | 1 | NvBool | bSplitVasBetweenServerClientRm |  |
| 0x846 | 1 | NvBool | bClRootportNeedsNosnoopWAR |  |
| 0x848 | 8 | VIRTUAL_DISPLAY_GET_NUM_HEADS_PARAMS | displaylessMaxHeads |  |
| 0x850 | 12 | VIRTUAL_DISPLAY_GET_MAX_RESOLUTION_PARAMS | displaylessMaxResolution |  |
| 0x860 | 8 | NvU64 | displaylessMaxPixels |  |
| 0x868 | 4 | NvHandle | hInternalClient |  |
| 0x86c | 4 | NvHandle | hInternalDevice |  |
| 0x870 | 4 | NvHandle | hInternalSubdevice |  |
| 0x874 | 1 | NvBool | bSelfHostedMode |  |
| 0x875 | 1 | NvBool | bAtsSupported |  |
| 0x876 | 1 | NvBool | bIsGpuUefi |  |

## rpc_unloading_guest_driver_v1F_07

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bInPMTransition |  |
| 0x001 | 1 | NvBool | bGc6Entering |  |
| 0x004 | 4 | NvU32 | newLevel |  |

## PACKED_REGISTRY_ENTRY

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | nameOffset |  |
| 0x004 | 1 | NvU8 | type |  |
| 0x008 | 4 | NvU32 | data |  |
| 0x00c | 4 | NvU32 | length |  |

## PACKED_REGISTRY_TABLE

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | size |  |
| 0x004 | 4 | NvU32 | numEntries |  |
| 0x008 | 0 | PACKED_REGISTRY_ENTRY | entries[0] |  |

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

struct, size 0x184 (388), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | tableLen |  |
| 0x004 | 192 | MUX_METHOD_DATA_ELEMENT | acpiIdMuxModeTable[16] |  |
| 0x0c4 | 192 | MUX_METHOD_DATA_ELEMENT | acpiIdMuxPartTable[16] |  |

## CAPS_METHOD_DATA

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NV_STATUS | status |  |
| 0x004 | 4 | NvU32 | optimusCaps |  |

## ACPI_METHOD_DATA

struct, size 0x1e4 (484), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bValid |  |
| 0x004 | 72 | DOD_METHOD_DATA | dodMethodData |  |
| 0x04c | 12 | JT_METHOD_DATA | jtMethodData |  |
| 0x058 | 388 | MUX_METHOD_DATA | muxMethodData |  |
| 0x1dc | 8 | CAPS_METHOD_DATA | capsMethodData |  |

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

## GspSystemInfo

struct, size 0x298 (664), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | gpuPhysAddr |  |
| 0x008 | 8 | NvU64 | gpuPhysFbAddr |  |
| 0x010 | 8 | NvU64 | gpuPhysInstAddr |  |
| 0x018 | 8 | NvU64 | nvDomainBusDeviceFunc |  |
| 0x020 | 8 | NvU64 | simAccessBufPhysAddr |  |
| 0x028 | 8 | NvU64 | pcieAtomicsOpMask |  |
| 0x030 | 8 | NvU64 | consoleMemSize |  |
| 0x038 | 8 | NvU64 | maxUserVa |  |
| 0x040 | 4 | NvU32 | pciConfigMirrorBase |  |
| 0x044 | 4 | NvU32 | pciConfigMirrorSize |  |
| 0x048 | 1 | NvU8 | oorArch |  |
| 0x050 | 8 | NvU64 | clPdbProperties |  |
| 0x058 | 4 | NvU32 | Chipset |  |
| 0x05c | 1 | NvBool | bGpuBehindBridge |  |
| 0x05d | 1 | NvBool | bMnocAvailable |  |
| 0x05e | 1 | NvBool | bUpstreamL0sUnsupported |  |
| 0x05f | 1 | NvBool | bUpstreamL1Unsupported |  |
| 0x060 | 1 | NvBool | bUpstreamL1PorSupported |  |
| 0x061 | 1 | NvBool | bUpstreamL1PorMobileOnly |  |
| 0x062 | 1 | NvU8 | upstreamAddressValid |  |
| 0x064 | 10 | BUSINFO | FHBBusInfo |  |
| 0x06e | 10 | BUSINFO | chipsetIDInfo |  |
| 0x078 | 484 | ACPI_METHOD_DATA | acpiMethodData |  |
| 0x25c | 4 | NvU32 | hypervisorType |  |
| 0x260 | 1 | NvBool | bIsPassthru |  |
| 0x268 | 8 | NvU64 | sysTimerOffsetNs |  |
| 0x270 | 40 | GSP_VF_INFO | gspVFInfo |  |

## rpc_os_error_log_v17_00

struct, size 0x10c (268), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | exceptType |  |
| 0x004 | 4 | NvU32 | runlistId |  |
| 0x008 | 4 | NvU32 | chid |  |
| 0x00c | 256 | char | errString[256] |  |

## rpc_run_cpu_sequencer_v17_00

struct, size 0x28 (40), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | bufferSizeDWord |  |
| 0x004 | 4 | NvU32 | cmdIndex |  |
| 0x008 | 32 | NvU32 | regSaveArea[8] |  |
| 0x028 | 0 | NvU32 | commandBuffer[0] |  |

## GSP_SEQ_BUF_PAYLOAD_REG_WRITE

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | addr |  |
| 0x004 | 4 | NvU32 | val |  |

## GSP_SEQ_BUF_PAYLOAD_REG_MODIFY

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | addr |  |
| 0x004 | 4 | NvU32 | mask |  |
| 0x008 | 4 | NvU32 | val |  |

## GSP_SEQ_BUF_PAYLOAD_REG_POLL

struct, size 0x14 (20), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | addr |  |
| 0x004 | 4 | NvU32 | mask |  |
| 0x008 | 4 | NvU32 | val |  |
| 0x00c | 4 | NvU32 | timeout |  |
| 0x010 | 4 | NvU32 | error |  |

## GSP_SEQ_BUF_PAYLOAD_DELAY_US

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | val |  |

## GSP_SEQ_BUF_PAYLOAD_REG_STORE

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | addr |  |
| 0x004 | 4 | NvU32 | index |  |

## GSP_SEQUENCER_BUFFER_CMD

struct, size 0x18 (24), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | GSP_SEQ_BUF_OPCODE | opCode |  |
| 0x004 | 20 | union | payload |  |
| 0x004 | 8 | GSP_SEQ_BUF_PAYLOAD_REG_WRITE | payload.regWrite |  |
| 0x004 | 12 | GSP_SEQ_BUF_PAYLOAD_REG_MODIFY | payload.regModify |  |
| 0x004 | 20 | GSP_SEQ_BUF_PAYLOAD_REG_POLL | payload.regPoll |  |
| 0x004 | 4 | GSP_SEQ_BUF_PAYLOAD_DELAY_US | payload.delayUs |  |
| 0x004 | 8 | GSP_SEQ_BUF_PAYLOAD_REG_STORE | payload.regStore |  |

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
| 0x0f1 | 7 | NvU8 | padding[7] |  |
| 0x0f8 | 8 | NvU64 | verified |  |

## msgqTxHeader

struct, size 0x20 (32), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | version |  |
| 0x004 | 4 | NvU32 | size |  |
| 0x008 | 4 | NvU32 | msgSize |  |
| 0x00c | 4 | NvU32 | msgCount |  |
| 0x010 | 4 | NvU32 | writePtr |  |
| 0x014 | 4 | NvU32 | flags |  |
| 0x018 | 4 | NvU32 | rxHdrOff |  |
| 0x01c | 4 | NvU32 | entryOff |  |

## msgqRxHeader

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | readPtr |  |

## MESSAGE_QUEUE_INIT_ARGUMENTS

struct, size 0x30 (48), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | RmPhysAddr | sharedMemPhysAddr |  |
| 0x008 | 4 | NvU32 | pageTableEntryCount |  |
| 0x010 | 8 | NvLength | cmdQueueOffset |  |
| 0x018 | 8 | NvLength | statQueueOffset |  |
| 0x020 | 8 | NvLength | locklessCmdQueueOffset |  |
| 0x028 | 8 | NvLength | locklessStatQueueOffset |  |

## GSP_SR_INIT_ARGUMENTS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | oldLevel |  |
| 0x004 | 4 | NvU32 | flags |  |
| 0x008 | 1 | NvBool | bInPMTransition |  |

## GSP_ARGUMENTS_CACHED

struct, size 0x50 (80), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 48 | MESSAGE_QUEUE_INIT_ARGUMENTS | messageQueueInitArguments |  |
| 0x030 | 12 | GSP_SR_INIT_ARGUMENTS | srInitArguments |  |
| 0x03c | 4 | NvU32 | gpuInstance |  |
| 0x040 | 16 | struct | profilerArgs |  |
| 0x040 | 8 | NvU64 | profilerArgs.pa |  |
| 0x048 | 8 | NvU64 | profilerArgs.size |  |

## LibosMemoryRegionInitArgument

struct, size 0x20 (32), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | LibosAddress | id8 |  |
| 0x008 | 8 | LibosAddress | pa |  |
| 0x010 | 8 | LibosAddress | size |  |
| 0x018 | 1 | NvU8 | kind |  |
| 0x019 | 1 | NvU8 | loc |  |

## GspFwSRMeta

struct, size 0x100 (256), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | magic |  |
| 0x008 | 8 | NvU64 | revision |  |
| 0x010 | 8 | NvU64 | sysmemAddrOfSuspendResumeData |  |
| 0x018 | 8 | NvU64 | sizeOfSuspendResumeData |  |
| 0x020 | 32 | NvU8 | hmac[32] |  |
| 0x040 | 32 | NvU8 | wprMetaHash[32] |  |
| 0x060 | 32 | NvU8 | heapFreeListHash[32] |  |
| 0x080 | 32 | NvU8 | dataHash[32] |  |
| 0x0a0 | 96 | NvU32 | padding[24] |  |

## RM_RISCV_UCODE_DESC

struct, size 0x54 (84), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | version |  |
| 0x004 | 4 | NvU32 | bootloaderOffset |  |
| 0x008 | 4 | NvU32 | bootloaderSize |  |
| 0x00c | 4 | NvU32 | bootloaderParamOffset |  |
| 0x010 | 4 | NvU32 | bootloaderParamSize |  |
| 0x014 | 4 | NvU32 | riscvElfOffset |  |
| 0x018 | 4 | NvU32 | riscvElfSize |  |
| 0x01c | 4 | NvU32 | appVersion |  |
| 0x020 | 4 | NvU32 | manifestOffset |  |
| 0x024 | 4 | NvU32 | manifestSize |  |
| 0x028 | 4 | NvU32 | monitorDataOffset |  |
| 0x02c | 4 | NvU32 | monitorDataSize |  |
| 0x030 | 4 | NvU32 | monitorCodeOffset |  |
| 0x034 | 4 | NvU32 | monitorCodeSize |  |
| 0x038 | 4 | NvU32 | bIsMonitorEnabled |  |
| 0x03c | 4 | NvU32 | swbromCodeOffset |  |
| 0x040 | 4 | NvU32 | swbromCodeSize |  |
| 0x044 | 4 | NvU32 | swbromDataOffset |  |
| 0x048 | 4 | NvU32 | swbromDataSize |  |
| 0x04c | 4 | NvU32 | fbReservedSize |  |
| 0x050 | 4 | NvU32 | bSignedAsCode |  |

## NV2080_CTRL_INTERNAL_INTR_GET_KERNEL_TABLE_ENTRY

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 2 | NvU16 | engineIdx |  |
| 0x004 | 4 | NvU32 | pmcIntrMask |  |
| 0x008 | 4 | NvU32 | vectorStall |  |
| 0x00c | 4 | NvU32 | vectorNonStall |  |

## NV2080_INTR_CATEGORY_SUBTREE_MAP

struct, size 0x2 (2), alignment 1.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvU8 | subtreeStart |  |
| 0x001 | 1 | NvU8 | subtreeEnd |  |

## NV2080_CTRL_INTERNAL_INTR_GET_KERNEL_TABLE_PARAMS

struct, size 0x814 (2068), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | tableLen |  |
| 0x004 | 2048 | NV2080_CTRL_INTERNAL_INTR_GET_KERNEL_TABLE_ENTRY | table[128] |  |
| 0x804 | 14 | NV2080_INTR_CATEGORY_SUBTREE_MAP | subtreeMap[7] |  |

## NV2080_CTRL_INTERNAL_MEMSYS_GET_STATIC_CONFIG_PARAMS

struct, size 0x28 (40), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvBool | bOneToOneComptagLineAllocation |  |
| 0x001 | 1 | NvBool | bUseOneToFourComptagLineAllocation |  |
| 0x002 | 1 | NvBool | bUseRawModeComptaglineAllocation |  |
| 0x003 | 1 | NvBool | bDisableCompbitBacking |  |
| 0x004 | 1 | NvBool | bDisablePostL2Compression |  |
| 0x005 | 1 | NvBool | bEnabledEccFBPA |  |
| 0x006 | 1 | NvBool | bL2PreFill |  |
| 0x008 | 8 | NvU64 | l2CacheSize |  |
| 0x010 | 1 | NvBool | bFbpaPresent |  |
| 0x014 | 4 | NvU32 | comprPageSize |  |
| 0x018 | 4 | NvU32 | comprPageShift |  |
| 0x01c | 4 | NvU32 | ramType |  |
| 0x020 | 4 | NvU32 | ltcCount |  |
| 0x024 | 4 | NvU32 | ltsPerLtcCount |  |

## rpc_message_rpc_union_field_v03_00

union, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | spare |  |
| 0x000 | 4 | NvU32 | cpuRmGfid |  |

## rpc_message_header_v03_00

struct, size 0x20 (32), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | header_version |  |
| 0x004 | 4 | NvU32 | signature |  |
| 0x008 | 4 | NvU32 | length |  |
| 0x00c | 4 | NvU32 | function |  |
| 0x010 | 4 | NvU32 | rpc_result |  |
| 0x014 | 4 | NvU32 | rpc_result_private |  |
| 0x018 | 4 | NvU32 | sequence |  |
| 0x01c | 4 | rpc_message_rpc_union_field_v | u |  |
| 0x020 | 0 | rpc_generic_union | rpc_message_data[0] |  |

## GSP_MSG_QUEUE_ELEMENT

struct, size 0x50 (80), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 16 | NvU8 | authTagBuffer[16] |  |
| 0x010 | 16 | NvU8 | aadBuffer[16] |  |
| 0x020 | 4 | NvU32 | checkSum |  |
| 0x024 | 4 | NvU32 | seqNum |  |
| 0x028 | 4 | NvU32 | elemCount |  |
| 0x030 | 32 | rpc_message_header_v | rpc |  |

## NV2080_CTRL_INTERNAL_DISPLAY_WRITE_INST_MEM_PARAMS

struct, size 0x18 (24), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 8 | NvU64 | instMemPhysAddr |  |
| 0x008 | 8 | NvU64 | instMemSize |  |
| 0x010 | 4 | NvU32 | instMemAddrSpace |  |
| 0x014 | 4 | NvU32 | instMemCpuCacheAttr |  |

## NV2080_CTRL_INTERNAL_DISPLAY_GET_STATIC_INFO_PARAMS

struct, size 0x1c (28), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | feHwSysCap |  |
| 0x004 | 4 | NvU32 | windowPresentMask |  |
| 0x008 | 1 | NvBool | bFbRemapperEnabled |  |
| 0x00c | 4 | NvU32 | numHeads |  |
| 0x010 | 1 | NvBool | bPrimaryVga |  |
| 0x014 | 4 | NvU32 | i2cPort |  |
| 0x018 | 4 | NvU32 | internalDispActiveMask |  |

## NV2080_CTRL_INTERNAL_INIT_BRIGHTC_STATE_LOAD_PARAMS

struct, size 0x1008 (4104), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | status |  |
| 0x004 | 2 | NvU16 | backLightDataSize |  |
| 0x006 | 4096 | NvU8 | backLightData[4096] |  |

## NV0073_CTRL_CMD_DP_SET_MANUAL_DISPLAYPORT_PARAMS

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |

## NV0073_CTRL_SYSTEM_GET_NUM_HEADS_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | flags |  |
| 0x008 | 4 | NvU32 | numHeads |  |

## NV0073_CTRL_SPECIFIC_GET_ALL_HEAD_MASK_PARAMS

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | headMask |  |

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

## NV0073_CTRL_SPECIFIC_OR_GET_INFO_PARAMS

struct, size 0x38 (56), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | index |  |
| 0x00c | 4 | NvU32 | type |  |
| 0x010 | 4 | NvU32 | protocol |  |
| 0x014 | 4 | NvU32 | ditherType |  |
| 0x018 | 4 | NvU32 | ditherAlgo |  |
| 0x01c | 4 | NvU32 | location |  |
| 0x020 | 4 | NvU32 | rootPortId |  |
| 0x024 | 4 | NvU32 | dcbIndex |  |
| 0x028 | 8 | NvU64 | vbiosAddress |  |
| 0x030 | 1 | NvBool | bIsLitByVbios |  |
| 0x031 | 1 | NvBool | bIsDispDynamic |  |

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

struct, size 0x38 (56), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | sorIndex |  |
| 0x008 | 4 | NvU32 | maxLinkRate |  |
| 0x00c | 4 | NvU32 | dpVersionsSupported |  |
| 0x010 | 4 | NvU32 | UHBRSupported |  |
| 0x014 | 1 | NvBool | bIsMultistreamSupported |  |
| 0x015 | 1 | NvBool | bIsSCEnabled |  |
| 0x016 | 1 | NvBool | bHasIncreasedWatermarkLimits |  |
| 0x017 | 1 | NvBool | bIsPC2Disabled |  |
| 0x018 | 1 | NvBool | isSingleHeadMSTSupported |  |
| 0x019 | 1 | NvBool | bFECSupported |  |
| 0x01a | 1 | NvBool | bIsTrainPhyRepeater |  |
| 0x01b | 1 | NvBool | bOverrideLinkBw |  |
| 0x01c | 28 | NV0073_CTRL_CMD_DSC_CAP_PARAMS | DSC |  |

## Nv2080HotplugNotification

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | plugDisplayMask |  |
| 0x004 | 4 | NvU32 | unplugDisplayMask |  |

## Nv2080DpIrqNotification

struct, size 0x4 (4), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | displayId |  |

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
| 0x00c | 4 | NvU32 | flags2 |  |

## NV0073_CTRL_SYSTEM_GET_ACTIVE_PARAMS

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | head |  |
| 0x008 | 4 | NvU32 | flags |  |
| 0x00c | 4 | NvU32 | displayId |  |

## NV0073_CTRL_DFP_ASSIGN_SOR_INFO

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | displayMask |  |
| 0x004 | 4 | NvU32 | sorType |  |

## NV0073_CTRL_DFP_ASSIGN_SOR_PARAMS

struct, size 0x50 (80), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 1 | NvU8 | sorExcludeMask |  |
| 0x00c | 4 | NvU32 | slaveDisplayId |  |
| 0x010 | 4 | NV0073_CTRL_DFP_ASSIGN_SOR_LINKCONFIG | forceSublinkConfig |  |
| 0x014 | 1 | NvBool | bIs2Head1Or |  |
| 0x018 | 16 | NvU32 | sorAssignList[4] |  |
| 0x028 | 32 | NV0073_CTRL_DFP_ASSIGN_SOR_INFO | sorAssignListWithTag[4] |  |
| 0x048 | 1 | NvU8 | reservedSorMask |  |
| 0x04c | 4 | NvU32 | flags |  |

## NV0073_CTRL_SPECIFIC_BACKLIGHT_BRIGHTNESS_PARAMS

struct, size 0x10 (16), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | brightness |  |
| 0x00c | 1 | NvBool | bUncalibrated |  |

## NV0073_CTRL_DFP_SET_ELD_AUDIO_CAP_PARAMS

struct, size 0x78 (120), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | numELDSize |  |
| 0x00c | 96 | NvU8 | bufferELD[96] |  |
| 0x06c | 4 | NvU32 | maxFreqSupported |  |
| 0x070 | 4 | NvU32 | ctrl |  |
| 0x074 | 4 | NvU32 | deviceEntry |  |

## NV0073_CTRL_SPECIFIC_GET_EDID_V2_PARAMS

struct, size 0x810 (2064), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | bufferSize |  |
| 0x00c | 4 | NvU32 | flags |  |
| 0x010 | 2048 | NvU8 | edidBuffer[2048] |  |

## NV0073_CTRL_SPECIFIC_SET_HDMI_ENABLE_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvU8 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 1 | NvU8 | enable |  |

## NV0073_CTRL_SPECIFIC_SET_HDMI_SINK_CAPS_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | caps |  |

## NV0073_CTRL_SPECIFIC_SET_OD_PACKET_PARAMS

struct, size 0x3c (60), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | transmitControl |  |
| 0x00c | 4 | NvU32 | packetSize |  |
| 0x010 | 4 | NvU32 | targetHead |  |
| 0x014 | 1 | NvBool | bUsePsrHeadforSdp |  |
| 0x015 | 36 | NvU8 | aPacket[36] |  |

## NV0073_CTRL_CMD_SPECIFIC_SET_HDMI_AUDIO_MUTESTREAM_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 1 | NvU8 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 1 | NvU8 | mute |  |

## NV0073_CTRL_DP_AUXCH_CTRL_PARAMS

struct, size 0x30 (48), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 1 | NvBool | bAddrOnly |  |
| 0x00c | 4 | NvU32 | cmd |  |
| 0x010 | 4 | NvU32 | addr |  |
| 0x014 | 16 | NvU8 | data[16] |  |
| 0x024 | 4 | NvU32 | size |  |
| 0x028 | 4 | NvU32 | replyType |  |
| 0x02c | 4 | NvU32 | retryTimeMs |  |

## NV0073_CTRL_CMD_DP_CONFIG_INDEXED_LINK_RATES_PARAMS

struct, size 0x24 (36), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 16 | NvU16 | linkRateTbl[8] |  |
| 0x018 | 8 | NvU8 | linkBwTbl[8] |  |
| 0x020 | 1 | NvU8 | linkBwCount |  |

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

## NV0073_CTRL_DP_LANE_DATA_PARAMS

struct, size 0x2c (44), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | numLanes |  |
| 0x00c | 32 | NvU32 | data[8] |  |

## NV0073_CTRL_CMD_DP_TOPOLOGY_ALLOCATE_DISPLAYID_PARAMS

struct, size 0x18 (24), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | preferredDisplayId |  |
| 0x00c | 1 | NvBool | force |  |
| 0x00d | 1 | NvBool | useBFM |  |
| 0x010 | 4 | NvU32 | displayIdAssigned |  |
| 0x014 | 4 | NvU32 | allDisplayMask |  |

## NV0073_CTRL_CMD_DP_TOPOLOGY_FREE_DISPLAYID_PARAMS

struct, size 0x8 (8), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |

## NV0073_CTRL_CMD_DP_CONFIG_STREAM_PARAMS

struct, size 0x74 (116), alignment 4.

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
| 0x044 | 48 | struct | SST |  |
| 0x044 | 1 | NvBool | SST.bEnhancedFraming |  |
| 0x048 | 4 | NvU32 | SST.tuSize |  |
| 0x04c | 4 | NvU32 | SST.waterMark |  |
| 0x050 | 4 | NvU32 | SST.actualPclkHz |  |
| 0x054 | 4 | NvU32 | SST.linkClkFreqHz |  |
| 0x058 | 1 | NvBool | SST.bEnableAudioOverRightPanel |  |
| 0x05c | 24 | struct | SST.Legacy |  |
| 0x05c | 4 | NvU32 | SST.Legacy.activeCnt |  |
| 0x060 | 4 | NvU32 | SST.Legacy.activeFrac |  |
| 0x064 | 4 | NvU32 | SST.Legacy.activePolarity |  |
| 0x068 | 1 | NvBool | SST.Legacy.mvidWarEnabled |  |
| 0x06c | 8 | struct | SST.Legacy.MvidWarParams |  |
| 0x06c | 4 | NvU32 | SST.Legacy.MvidWarParams.actualPclkHz |  |
| 0x070 | 4 | NvU32 | SST.Legacy.MvidWarParams.linkClkFreqHz |  |

## NV0073_CTRL_DFP_SET_AUDIO_ENABLE_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 1 | NvBool | enable |  |

## NV0073_CTRL_DP_SET_AUDIO_MUTESTREAM_PARAMS

struct, size 0xc (12), alignment 4.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | subDeviceInstance |  |
| 0x004 | 4 | NvU32 | displayId |  |
| 0x008 | 4 | NvU32 | mute |  |

## NV2080_CTRL_INTERNAL_DISPLAY_CHANNEL_PUSHBUFFER_PARAMS

struct, size 0x28 (40), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvU32 | addressSpace |  |
| 0x008 | 8 | NvU64 | physicalAddr |  |
| 0x010 | 8 | NvU64 | limit |  |
| 0x018 | 4 | NvU32 | cacheSnoop |  |
| 0x01c | 4 | NvU32 | hclass |  |
| 0x020 | 4 | NvU32 | channelInstance |  |
| 0x024 | 1 | NvBool | valid |  |

## NV50VAIO_CHANNELPIO_ALLOCATION_PARAMETERS

struct, size 0x10 (16), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvV32 | channelInstance |  |
| 0x004 | 4 | NvHandle | hObjectNotify |  |
| 0x008 | 8 | NvP64 | pControl |  |

## NV50VAIO_CHANNELDMA_ALLOCATION_PARAMETERS

struct, size 0x20 (32), alignment 8.

| Offset | Size | Type | Field | Note |
|---|---|---|---|---|
| 0x000 | 4 | NvV32 | channelInstance |  |
| 0x004 | 4 | NvHandle | hObjectBuffer |  |
| 0x008 | 4 | NvHandle | hObjectNotify |  |
| 0x00c | 4 | NvU32 | offset |  |
| 0x010 | 8 | NvP64 | pControl |  |
| 0x018 | 4 | NvU32 | flags |  |

