# GFX13 register table: differences from GFX12, from the Mesa register database

Companion to [Navi4x.md](Navi4x.md). Generated from `mesa/src/amd/registers/gfx13.json`, `gfx13-rsrc.json` and their `gfx12`
counterparts (Mesa commit 3a97c266) by a script; do not edit by hand. It lists what chip class `gfx13` (Mesa family
`CHIP_GFX1310`) changes against [Navi4x.Registers.md](Navi4x.Registers.md): registers that are new, registers whose address moved,
registers whose fields or enumerations changed, and registers that no longer exist. A register that is in neither list below is
identical on both classes. Conventions are those of the GFX12 table.

Counts: GFX12 has 1717 registers, GFX13 has 2134; 598 are new, 166 moved, 302 changed layout, 181 were removed.

## Registers new in GFX13

### Privileged and system registers (below 0x8000)

| Offset | Register | Fields |
|---|---|---|
| 0x00410 | SQ_WAVE_HW_ID_LEGACY | `WAVE_ID` [3:0]; `SIMD_ID` [5:4]; `PIPE_ID` [7:6]; `CU_ID` [11:8]; `SH_ID` [12]; `SE_ID` [14:13]; `TG_ID` [19:16]; `VM_ID` [23:20]; `QUEUE_ID` [26:24]; `STATE_ID` [29:27]; `ME_ID` [31:30] |
| 0x00464 | SQ_WAVE_POPS_PACKER | `POPS_EN` [0]; `POPS_PACKER_ID` [2:1] |

### SH (persistent shader) registers (0xB000 to 0xBFFF, `SET_SH_REG`)

| Offset | Register | Fields |
|---|---|---|
| 0x0B104 | SPI_SHADER_PGM_RSRC4_VS | `CU_EN` [15:0] |
| 0x0B114 | SPI_SHADER_PGM_CHKSUM_VS | (whole register, no named fields) |
| 0x0B118 | SPI_SHADER_PGM_RSRC3_VS | `CU_EN` [15:0]; `WAVE_LIMIT` [21:16]; `LOCK_LOW_THRESHOLD` [25:22] |
| 0x0B11C | SPI_SHADER_LATE_ALLOC_VS | `LIMIT` [5:0] |
| 0x0B120 | SPI_SHADER_PGM_LO_VS | (whole register, no named fields) |
| 0x0B124 | SPI_SHADER_PGM_HI_VS | `MEM_BASE` [7:0] |
| 0x0B128 | SPI_SHADER_PGM_RSRC1_VS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `DEBUG_MODE` [22]; `IEEE_MODE` [23]; `VGPR_COMP_CNT` [25:24]; `CU_GROUP_ENABLE` [26]; `MEM_ORDERED` [27]; `FWD_PROGRESS` [28]; `CDBG_USER` [30]; `FP16_OVFL` [31] |
| 0x0B12C | SPI_SHADER_PGM_RSRC2_VS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `OC_LDS_EN` [7]; `SO_BASE0_EN` [8]; `SO_BASE1_EN` [9]; `SO_BASE2_EN` [10]; `SO_BASE3_EN` [11]; `SO_EN` [12]; `EXCP_EN` [21:13] (EXCP_EN); `PC_BASE_EN` [22]; `USER_SGPR_MSB` [27]; `SHARED_VGPR_CNT` [31:28] |
| 0x0B130 | SPI_SHADER_USER_DATA_VS_0 | (whole register, no named fields) |
| 0x0B134 | SPI_SHADER_USER_DATA_VS_1 | (whole register, no named fields) |
| 0x0B138 | SPI_SHADER_USER_DATA_VS_2 | (whole register, no named fields) |
| 0x0B13C | SPI_SHADER_USER_DATA_VS_3 | (whole register, no named fields) |
| 0x0B140 | SPI_SHADER_USER_DATA_VS_4 | (whole register, no named fields) |
| 0x0B144 | SPI_SHADER_USER_DATA_VS_5 | (whole register, no named fields) |
| 0x0B148 | SPI_SHADER_USER_DATA_VS_6 | (whole register, no named fields) |
| 0x0B14C | SPI_SHADER_USER_DATA_VS_7 | (whole register, no named fields) |
| 0x0B150 | SPI_SHADER_USER_DATA_VS_8 | (whole register, no named fields) |
| 0x0B154 | SPI_SHADER_USER_DATA_VS_9 | (whole register, no named fields) |
| 0x0B158 | SPI_SHADER_USER_DATA_VS_10 | (whole register, no named fields) |
| 0x0B15C | SPI_SHADER_USER_DATA_VS_11 | (whole register, no named fields) |
| 0x0B160 | SPI_SHADER_USER_DATA_VS_12 | (whole register, no named fields) |
| 0x0B164 | SPI_SHADER_USER_DATA_VS_13 | (whole register, no named fields) |
| 0x0B168 | SPI_SHADER_USER_DATA_VS_14 | (whole register, no named fields) |
| 0x0B16C | SPI_SHADER_USER_DATA_VS_15 | (whole register, no named fields) |
| 0x0B170 | SPI_SHADER_USER_DATA_VS_16 | (whole register, no named fields) |
| 0x0B174 | SPI_SHADER_USER_DATA_VS_17 | (whole register, no named fields) |
| 0x0B178 | SPI_SHADER_USER_DATA_VS_18 | (whole register, no named fields) |
| 0x0B17C | SPI_SHADER_USER_DATA_VS_19 | (whole register, no named fields) |
| 0x0B180 | SPI_SHADER_USER_DATA_VS_20 | (whole register, no named fields) |
| 0x0B184 | SPI_SHADER_USER_DATA_VS_21 | (whole register, no named fields) |
| 0x0B188 | SPI_SHADER_USER_DATA_VS_22 | (whole register, no named fields) |
| 0x0B18C | SPI_SHADER_USER_DATA_VS_23 | (whole register, no named fields) |
| 0x0B190 | SPI_SHADER_USER_DATA_VS_24 | (whole register, no named fields) |
| 0x0B194 | SPI_SHADER_USER_DATA_VS_25 | (whole register, no named fields) |
| 0x0B198 | SPI_SHADER_USER_DATA_VS_26 | (whole register, no named fields) |
| 0x0B19C | SPI_SHADER_USER_DATA_VS_27 | (whole register, no named fields) |
| 0x0B1A0 | SPI_SHADER_USER_DATA_VS_28 | (whole register, no named fields) |
| 0x0B1A4 | SPI_SHADER_USER_DATA_VS_29 | (whole register, no named fields) |
| 0x0B1A8 | SPI_SHADER_USER_DATA_VS_30 | (whole register, no named fields) |
| 0x0B1AC | SPI_SHADER_USER_DATA_VS_31 | (whole register, no named fields) |
| 0x0B1C0 | SPI_SHADER_REQ_CTRL_VS | `SOFT_GROUPING_EN` [0]; `NUMBER_OF_REQUESTS_PER_CU` [4:1]; `SOFT_GROUPING_ALLOCATION_TIMEOUT` [8:5]; `HARD_LOCK_HYSTERESIS` [9]; `HARD_LOCK_LOW_THRESHOLD` [14:10]; `PRODUCER_REQUEST_LOCKOUT` [15]; `GLOBAL_SCANNING_EN` [16]; `ALLOCATION_RATE_THROTTLING_THRESHOLD` [19:17] |
| 0x0B1C8 | SPI_SHADER_USER_ACCUM_VS_0 | `CONTRIBUTION` [6:0] |
| 0x0B1CC | SPI_SHADER_USER_ACCUM_VS_1 | `CONTRIBUTION` [6:0] |
| 0x0B1D0 | SPI_SHADER_USER_ACCUM_VS_2 | `CONTRIBUTION` [6:0] |
| 0x0B1D4 | SPI_SHADER_USER_ACCUM_VS_3 | `CONTRIBUTION` [6:0] |
| 0x0B1E8 | SPI_SHADER_PGM_RSRC2_LS_VS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `LDS_SIZE` [15:7]; `EXCP_EN` [24:16] (EXCP_EN) |
| 0x0B1EC | SPI_SHADER_PGM_RSRC2_GS_VS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `EXCP_EN` [15:7] (EXCP_EN); `VGPR_COMP_CNT` [17:16]; `OC_LDS_EN` [18]; `LDS_SIZE` [26:19]; `SKIP_USGPR0` [27]; `USER_SGPR_MSB` [28] |
| 0x0B1F0 | SPI_SHADER_PGM_RSRC2_ES_VS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `OC_LDS_EN` [7]; `EXCP_EN` [16:8] (EXCP_EN); `LDS_SIZE` [28:20] |
| 0x0B2F0 | SPI_SHADER_PGM_RSRC2_ES_GS | same fields as SPI_SHADER_PGM_RSRC2_ES_VS |
| 0x0B31C | SPI_SHADER_PGM_RSRC3_ES | `CU_EN` [15:0]; `WAVE_LIMIT` [21:16]; `LOCK_LOW_THRESHOLD` [25:22]; `GROUP_FIFO_DEPTH` [31:26] |
| 0x0B328 | SPI_SHADER_PGM_RSRC1_ES | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `DEBUG_MODE` [22]; `IEEE_MODE` [23]; `VGPR_COMP_CNT` [25:24]; `CU_GROUP_ENABLE` [26]; `CDBG_USER` [30]; `FP16_OVFL` [31] |
| 0x0B32C | SPI_SHADER_PGM_RSRC2_ES | same fields as SPI_SHADER_PGM_RSRC2_ES_VS |
| 0x0B330 | SPI_SHADER_USER_DATA_ES_0 | (whole register, no named fields) |
| 0x0B334 | SPI_SHADER_USER_DATA_ES_1 | (whole register, no named fields) |
| 0x0B338 | SPI_SHADER_USER_DATA_ES_2 | (whole register, no named fields) |
| 0x0B33C | SPI_SHADER_USER_DATA_ES_3 | (whole register, no named fields) |
| 0x0B340 | SPI_SHADER_USER_DATA_ES_4 | (whole register, no named fields) |
| 0x0B344 | SPI_SHADER_USER_DATA_ES_5 | (whole register, no named fields) |
| 0x0B348 | SPI_SHADER_USER_DATA_ES_6 | (whole register, no named fields) |
| 0x0B34C | SPI_SHADER_USER_DATA_ES_7 | (whole register, no named fields) |
| 0x0B350 | SPI_SHADER_USER_DATA_ES_8 | (whole register, no named fields) |
| 0x0B354 | SPI_SHADER_USER_DATA_ES_9 | (whole register, no named fields) |
| 0x0B358 | SPI_SHADER_USER_DATA_ES_10 | (whole register, no named fields) |
| 0x0B35C | SPI_SHADER_USER_DATA_ES_11 | (whole register, no named fields) |
| 0x0B360 | SPI_SHADER_USER_DATA_ES_12 | (whole register, no named fields) |
| 0x0B364 | SPI_SHADER_USER_DATA_ES_13 | (whole register, no named fields) |
| 0x0B368 | SPI_SHADER_USER_DATA_ES_14 | (whole register, no named fields) |
| 0x0B36C | SPI_SHADER_USER_DATA_ES_15 | (whole register, no named fields) |
| 0x0B3F0 | SPI_SHADER_PGM_RSRC2_LS_ES | same fields as SPI_SHADER_PGM_RSRC2_LS_VS |
| 0x0B4F0 | SPI_SHADER_PGM_RSRC2_LS_HS | same fields as SPI_SHADER_PGM_RSRC2_LS_VS |
| 0x0B51C | SPI_SHADER_PGM_RSRC3_LS | same fields as SPI_SHADER_PGM_RSRC3_ES |
| 0x0B528 | SPI_SHADER_PGM_RSRC1_LS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `DEBUG_MODE` [22]; `IEEE_MODE` [23]; `VGPR_COMP_CNT` [25:24]; `CDBG_USER` [29]; `FP16_OVFL` [30] |
| 0x0B52C | SPI_SHADER_PGM_RSRC2_LS | same fields as SPI_SHADER_PGM_RSRC2_LS_VS |
| 0x0B530 | SPI_SHADER_USER_DATA_LS_0 | (whole register, no named fields) |
| 0x0B534 | SPI_SHADER_USER_DATA_LS_1 | (whole register, no named fields) |
| 0x0B538 | SPI_SHADER_USER_DATA_LS_2 | (whole register, no named fields) |
| 0x0B53C | SPI_SHADER_USER_DATA_LS_3 | (whole register, no named fields) |
| 0x0B540 | SPI_SHADER_USER_DATA_LS_4 | (whole register, no named fields) |
| 0x0B544 | SPI_SHADER_USER_DATA_LS_5 | (whole register, no named fields) |
| 0x0B548 | SPI_SHADER_USER_DATA_LS_6 | (whole register, no named fields) |
| 0x0B54C | SPI_SHADER_USER_DATA_LS_7 | (whole register, no named fields) |
| 0x0B550 | SPI_SHADER_USER_DATA_LS_8 | (whole register, no named fields) |
| 0x0B554 | SPI_SHADER_USER_DATA_LS_9 | (whole register, no named fields) |
| 0x0B558 | SPI_SHADER_USER_DATA_LS_10 | (whole register, no named fields) |
| 0x0B55C | SPI_SHADER_USER_DATA_LS_11 | (whole register, no named fields) |
| 0x0B560 | SPI_SHADER_USER_DATA_LS_12 | (whole register, no named fields) |
| 0x0B564 | SPI_SHADER_USER_DATA_LS_13 | (whole register, no named fields) |
| 0x0B568 | SPI_SHADER_USER_DATA_LS_14 | (whole register, no named fields) |
| 0x0B56C | SPI_SHADER_USER_DATA_LS_15 | (whole register, no named fields) |
| 0x0B8E8 | COMPUTE_PREALLOC_CR_DB_BUFFER_SIZE | `CR_DB_OVERRIDE` [6:0]; `CR_DB_OVERRIDE_RESV` [30:7]; `CR_DB_OVERRIDE_EN` [31] |
| 0x0B940 | COMPUTE_USER_DATA_16 | (whole register, no named fields) |
| 0x0B944 | COMPUTE_USER_DATA_17 | (whole register, no named fields) |
| 0x0B948 | COMPUTE_USER_DATA_18 | (whole register, no named fields) |
| 0x0B94C | COMPUTE_USER_DATA_19 | (whole register, no named fields) |
| 0x0B950 | COMPUTE_USER_DATA_20 | (whole register, no named fields) |
| 0x0B954 | COMPUTE_USER_DATA_21 | (whole register, no named fields) |
| 0x0B958 | COMPUTE_USER_DATA_22 | (whole register, no named fields) |
| 0x0B95C | COMPUTE_USER_DATA_23 | (whole register, no named fields) |
| 0x0B960 | COMPUTE_USER_DATA_24 | (whole register, no named fields) |
| 0x0B964 | COMPUTE_USER_DATA_25 | (whole register, no named fields) |
| 0x0B968 | COMPUTE_USER_DATA_26 | (whole register, no named fields) |
| 0x0B96C | COMPUTE_USER_DATA_27 | (whole register, no named fields) |
| 0x0B970 | COMPUTE_USER_DATA_28 | (whole register, no named fields) |
| 0x0B974 | COMPUTE_USER_DATA_29 | (whole register, no named fields) |
| 0x0B978 | COMPUTE_USER_DATA_30 | (whole register, no named fields) |
| 0x0B97C | COMPUTE_USER_DATA_31 | (whole register, no named fields) |
| 0x0B9C4 | COMPUTE_RELAUNCH3 | `CU_MASK_15_0` [15:0]; `NUM_WAVES_M1` [20:16]; `LDS_32KB_EN` [21]; `CLUSTER_EN` [22]; `WAVE_GRP_EN` [23]; `CU_MASK_19_16` [27:24]; `UNUSED` [29:28]; `IS_EVENT` [30]; `IS_STATE` [31] |
| 0x0B9C8 | COMPUTE_RELAUNCH4 | `USER_ACCUM0_RSV` [6:0]; `USER_ACCUM1_RSV` [13:7]; `USER_ACCUM2_RSV` [20:14]; `USER_ACCUM3_RSV` [27:21]; `UNUSED` [29:28]; `IS_EVENT` [30]; `IS_STATE` [31] |

### Context registers (0x28000 to 0x2FFFF, `SET_CONTEXT_REG`)

| Offset | Register | Fields |
|---|---|---|
| 0x28044 | DB_RENDER_OVERRIDE3 | `FORCE_SHADER_Z_ORDER` [0]; `DISABLE_FAST_NO_OP` [1] |
| 0x2804C | DB_DEPTH_INFO | `ADDR5_SWIZZLE_MASK` [3:0]; `ARRAY_MODE` [7:4]; `PIPE_CONFIG` [12:8]; `BANK_WIDTH` [14:13]; `BANK_HEIGHT` [16:15]; `MACRO_TILE_ASPECT` [18:17]; `NUM_BANKS` [20:19]; `RESOURCE_LEVEL` [31:28] |
| 0x28098 | DB_HTILE_DATA_BASE | (whole register, no named fields) |
| 0x2809C | DB_HTILE_DATA_BASE_HI | `BASE_HI` [7:0] |
| 0x280A0 | DB_DEPTH_CLEAR | (whole register, no named fields) |
| 0x280A4 | DB_STENCIL_CLEAR | `CLEAR` [7:0] |
| 0x280A8 | DB_VRS_OVERRIDE_CNTL | `VRS_OVERRIDE_RATE_COMBINER_MODE` [2:0] (VRSCombinerModeSC); `VRS_OVERRIDE_RATE_X` [5:4]; `VRS_OVERRIDE_RATE_Y` [7:6] |
| 0x280B0 | DB_DEPTH_SIZE | `PITCH_TILE_MAX` [10:0]; `HEIGHT_TILE_MAX` [21:11] |
| 0x280B8 | DB_DEPTH_SLICE | `SLICE_TILE_MAX` [21:0] |
| 0x281E0 | CP_BSM_DDID_PER_CONTEXT | `DRAW_COUNT` [11:0]; `CONTEXT_ALLOC_COUNT` [23:12]; `ROLL_TYPE` [29:28]; `ALLOCATED` [31] |
| 0x2823C | SX1_CB_SHADER_MASK | `OUTPUT0_ENABLE` [3:0]; `OUTPUT1_ENABLE` [7:4]; `OUTPUT2_ENABLE` [11:8]; `OUTPUT3_ENABLE` [15:12]; `OUTPUT4_ENABLE` [19:16]; `OUTPUT5_ENABLE` [23:20]; `OUTPUT6_ENABLE` [27:24]; `OUTPUT7_ENABLE` [31:28] |
| 0x28364 | CP_PIPEID | `PIPE_ID` [1:0] |
| 0x28368 | CP_VMID | `VMID` [3:0] |
| 0x28400 | VGT_MAX_VTX_INDX | (whole register, no named fields) |
| 0x28404 | VGT_MIN_VTX_INDX | (whole register, no named fields) |
| 0x28408 | VGT_INDX_OFFSET | (whole register, no named fields) |
| 0x28428 | CB_COVERAGE_OUT_CONTROL | `COVERAGE_OUT_ENABLE` [0]; `COVERAGE_OUT_MRT` [3:1]; `COVERAGE_OUT_CHANNEL` [5:4]; `COVERAGE_OUT_SAMPLES` [11:8] |
| 0x28A40 | VGT_GS_MODE | `MODE` [2:0] (VGT_GS_MODE_TYPE); `RESERVED_0` [3]; `CUT_MODE` [5:4]; `RESERVED_1` [10:6]; `GS_C_PACK_EN` [11]; `RESERVED_2` [12]; `ES_PASSTHRU` [13]; `COMPUTE_MODE` [14]; `FAST_COMPUTE_MODE` [15]; `ELEMENT_INFO_EN` [16]; `PARTIAL_THD_AT_EOI` [17]; `SUPPRESS_CUTS` [18]; `ES_WRITE_OPTIMIZE` [19]; `GS_WRITE_OPTIMIZE` [20]; `ONCHIP` [22:21] |
| 0x28A54 | VGT_GS_PER_ES | `GS_PER_ES` [10:0] |
| 0x28A58 | VGT_ES_PER_GS | `ES_PER_GS` [10:0] |
| 0x28A5C | VGT_GS_PER_VS | `GS_PER_VS` [3:0] |
| 0x28A60 | VGT_GSVS_RING_OFFSET_1 | `OFFSET` [14:0] |
| 0x28A64 | VGT_GSVS_RING_OFFSET_2 | `OFFSET` [14:0] |
| 0x28A68 | VGT_GSVS_RING_OFFSET_3 | `OFFSET` [14:0] |
| 0x28A94 | VGT_MULTI_PRIM_IB_RESET_EN | `RESET_EN` [0]; `MATCH_ALL_BITS` [1] |
| 0x28AA0 | VGT_INSTANCE_STEP_RATE_0 | (whole register, no named fields) |
| 0x28AA4 | VGT_INSTANCE_STEP_RATE_1 | (whole register, no named fields) |
| 0x28AA8 | IA_MULTI_VGT_PARAM | `PRIMGROUP_SIZE` [15:0]; `PARTIAL_VS_WAVE_ON` [16]; `SWITCH_ON_EOP` [17]; `PARTIAL_ES_WAVE_ON` [18]; `SWITCH_ON_EOI` [19]; `WD_SWITCH_ON_EOP` [20] |
| 0x28AAC | VGT_ESGS_RING_ITEMSIZE | `ITEMSIZE` [14:0] |
| 0x28AB0 | VGT_GSVS_RING_ITEMSIZE | `ITEMSIZE` [14:0] |
| 0x28AC8 | DB_PRELOAD_CONTROL | `START_X` [7:0]; `START_Y` [15:8]; `MAX_X` [23:16]; `MAX_Y` [31:24] |
| 0x28AD0 | VGT_STRMOUT_BUFFER_SIZE_0 | (whole register, no named fields) |
| 0x28AD4 | VGT_STRMOUT_VTX_STRIDE_0 | `STRIDE` [9:0] |
| 0x28ADC | VGT_STRMOUT_BUFFER_OFFSET_0 | (whole register, no named fields) |
| 0x28AE0 | VGT_STRMOUT_BUFFER_SIZE_1 | (whole register, no named fields) |
| 0x28AE4 | VGT_STRMOUT_VTX_STRIDE_1 | `STRIDE` [9:0] |
| 0x28AEC | VGT_STRMOUT_BUFFER_OFFSET_1 | (whole register, no named fields) |
| 0x28AF0 | VGT_STRMOUT_BUFFER_SIZE_2 | (whole register, no named fields) |
| 0x28AF4 | VGT_STRMOUT_VTX_STRIDE_2 | `STRIDE` [9:0] |
| 0x28AFC | VGT_STRMOUT_BUFFER_OFFSET_2 | (whole register, no named fields) |
| 0x28B00 | VGT_STRMOUT_BUFFER_SIZE_3 | (whole register, no named fields) |
| 0x28B04 | VGT_STRMOUT_VTX_STRIDE_3 | `STRIDE` [9:0] |
| 0x28B0C | VGT_STRMOUT_BUFFER_OFFSET_3 | (whole register, no named fields) |
| 0x28B5C | VGT_GS_VERT_ITEMSIZE | `ITEMSIZE` [14:0] |
| 0x28B60 | VGT_GS_VERT_ITEMSIZE_1 | `ITEMSIZE` [14:0] |
| 0x28B64 | VGT_GS_VERT_ITEMSIZE_2 | `ITEMSIZE` [14:0] |
| 0x28B68 | VGT_GS_VERT_ITEMSIZE_3 | `ITEMSIZE` [14:0] |
| 0x28B94 | VGT_STRMOUT_CONFIG | `STREAMOUT_0_EN` [0]; `STREAMOUT_1_EN` [1]; `STREAMOUT_2_EN` [2]; `STREAMOUT_3_EN` [3]; `RAST_STREAM` [6:4]; `EN_PRIMS_NEEDED_CNT` [7]; `RAST_STREAM_MASK` [11:8]; `USE_RAST_STREAM_MASK` [31] |
| 0x28B98 | VGT_STRMOUT_BUFFER_CONFIG | `STREAM_0_BUFFER_EN` [3:0]; `STREAM_1_BUFFER_EN` [7:4]; `STREAM_2_BUFFER_EN` [11:8]; `STREAM_3_BUFFER_EN` [15:12] |
| 0x28C64 | CB_COLOR0_PITCH | `TILE_MAX` [10:0]; `FMASK_TILE_MAX` [30:20] |
| 0x28C68 | CB_COLOR0_SLICE | `TILE_MAX` [21:0] |
| 0x28C78 | CB_COLOR0_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19]; `INDEPENDENT_128B_BLOCKS` [20] |
| 0x28C7C | CB_COLOR0_CMASK | (whole register, no named fields) |
| 0x28C80 | CB_COLOR0_CMASK_SLICE | `TILE_MAX` [13:0] |
| 0x28C84 | CB_COLOR0_FMASK | (whole register, no named fields) |
| 0x28C88 | CB_COLOR0_FMASK_SLICE | `TILE_MAX` [21:0] |
| 0x28C8C | CB_COLOR0_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28C90 | CB_COLOR0_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28C94 | CB_COLOR0_DCC_BASE | (whole register, no named fields) |
| 0x28CA0 | CB_COLOR1_PITCH | `TILE_MAX` [10:0]; `FMASK_TILE_MAX` [30:20] |
| 0x28CA4 | CB_COLOR1_SLICE | `TILE_MAX` [21:0] |
| 0x28CB4 | CB_COLOR1_DCC_CONTROL | same fields as CB_COLOR0_DCC_CONTROL |
| 0x28CB8 | CB_COLOR1_CMASK | (whole register, no named fields) |
| 0x28CBC | CB_COLOR1_CMASK_SLICE | `TILE_MAX` [13:0] |
| 0x28CC0 | CB_COLOR1_FMASK | (whole register, no named fields) |
| 0x28CC4 | CB_COLOR1_FMASK_SLICE | `TILE_MAX` [21:0] |
| 0x28CC8 | CB_COLOR1_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28CCC | CB_COLOR1_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28CD0 | CB_COLOR1_DCC_BASE | (whole register, no named fields) |
| 0x28CDC | CB_COLOR2_PITCH | `TILE_MAX` [10:0]; `FMASK_TILE_MAX` [30:20] |
| 0x28CE0 | CB_COLOR2_SLICE | `TILE_MAX` [21:0] |
| 0x28CF0 | CB_COLOR2_DCC_CONTROL | same fields as CB_COLOR0_DCC_CONTROL |
| 0x28CF4 | CB_COLOR2_CMASK | (whole register, no named fields) |
| 0x28CF8 | CB_COLOR2_CMASK_SLICE | `TILE_MAX` [13:0] |
| 0x28CFC | CB_COLOR2_FMASK | (whole register, no named fields) |
| 0x28D00 | CB_COLOR2_FMASK_SLICE | `TILE_MAX` [21:0] |
| 0x28D04 | CB_COLOR2_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28D08 | CB_COLOR2_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28D0C | CB_COLOR2_DCC_BASE | (whole register, no named fields) |
| 0x28D18 | CB_COLOR3_PITCH | `TILE_MAX` [10:0]; `FMASK_TILE_MAX` [30:20] |
| 0x28D1C | CB_COLOR3_SLICE | `TILE_MAX` [21:0] |
| 0x28D2C | CB_COLOR3_DCC_CONTROL | same fields as CB_COLOR0_DCC_CONTROL |
| 0x28D30 | CB_COLOR3_CMASK | (whole register, no named fields) |
| 0x28D34 | CB_COLOR3_CMASK_SLICE | `TILE_MAX` [13:0] |
| 0x28D38 | CB_COLOR3_FMASK | (whole register, no named fields) |
| 0x28D3C | CB_COLOR3_FMASK_SLICE | `TILE_MAX` [21:0] |
| 0x28D40 | CB_COLOR3_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28D44 | CB_COLOR3_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28D48 | CB_COLOR3_DCC_BASE | (whole register, no named fields) |
| 0x28D54 | CB_COLOR4_PITCH | `TILE_MAX` [10:0]; `FMASK_TILE_MAX` [30:20] |
| 0x28D58 | CB_COLOR4_SLICE | `TILE_MAX` [21:0] |
| 0x28D68 | CB_COLOR4_DCC_CONTROL | same fields as CB_COLOR0_DCC_CONTROL |
| 0x28D6C | CB_COLOR4_CMASK | (whole register, no named fields) |
| 0x28D70 | CB_COLOR4_CMASK_SLICE | `TILE_MAX` [13:0] |
| 0x28D74 | CB_COLOR4_FMASK | (whole register, no named fields) |
| 0x28D78 | CB_COLOR4_FMASK_SLICE | `TILE_MAX` [21:0] |
| 0x28D7C | CB_COLOR4_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28D80 | CB_COLOR4_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28D84 | CB_COLOR4_DCC_BASE | (whole register, no named fields) |
| 0x28D90 | CB_COLOR5_PITCH | `TILE_MAX` [10:0]; `FMASK_TILE_MAX` [30:20] |
| 0x28D94 | CB_COLOR5_SLICE | `TILE_MAX` [21:0] |
| 0x28DA4 | CB_COLOR5_DCC_CONTROL | same fields as CB_COLOR0_DCC_CONTROL |
| 0x28DA8 | CB_COLOR5_CMASK | (whole register, no named fields) |
| 0x28DAC | CB_COLOR5_CMASK_SLICE | `TILE_MAX` [13:0] |
| 0x28DB0 | CB_COLOR5_FMASK | (whole register, no named fields) |
| 0x28DB4 | CB_COLOR5_FMASK_SLICE | `TILE_MAX` [21:0] |
| 0x28DB8 | CB_COLOR5_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28DBC | CB_COLOR5_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28DC0 | CB_COLOR5_DCC_BASE | (whole register, no named fields) |
| 0x28DCC | CB_COLOR6_PITCH | `TILE_MAX` [10:0]; `FMASK_TILE_MAX` [30:20] |
| 0x28DD0 | CB_COLOR6_SLICE | `TILE_MAX` [21:0] |
| 0x28DE0 | CB_COLOR6_DCC_CONTROL | same fields as CB_COLOR0_DCC_CONTROL |
| 0x28DE4 | CB_COLOR6_CMASK | (whole register, no named fields) |
| 0x28DE8 | CB_COLOR6_CMASK_SLICE | `TILE_MAX` [13:0] |
| 0x28DEC | CB_COLOR6_FMASK | (whole register, no named fields) |
| 0x28DF0 | CB_COLOR6_FMASK_SLICE | `TILE_MAX` [21:0] |
| 0x28DF4 | CB_COLOR6_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28DF8 | CB_COLOR6_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28DFC | CB_COLOR6_DCC_BASE | (whole register, no named fields) |
| 0x28E08 | CB_COLOR7_PITCH | `TILE_MAX` [10:0]; `FMASK_TILE_MAX` [30:20] |
| 0x28E0C | CB_COLOR7_SLICE | `TILE_MAX` [21:0] |
| 0x28E1C | CB_COLOR7_DCC_CONTROL | same fields as CB_COLOR0_DCC_CONTROL |
| 0x28E20 | CB_COLOR7_CMASK | (whole register, no named fields) |
| 0x28E24 | CB_COLOR7_CMASK_SLICE | `TILE_MAX` [13:0] |
| 0x28E28 | CB_COLOR7_FMASK | (whole register, no named fields) |
| 0x28E2C | CB_COLOR7_FMASK_SLICE | `TILE_MAX` [21:0] |
| 0x28E30 | CB_COLOR7_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28E34 | CB_COLOR7_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28E38 | CB_COLOR7_DCC_BASE | (whole register, no named fields) |
| 0x28E60 | CB_COLOR0_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E64 | CB_COLOR1_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E68 | CB_COLOR2_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E6C | CB_COLOR3_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E70 | CB_COLOR4_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E74 | CB_COLOR5_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E78 | CB_COLOR6_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E7C | CB_COLOR7_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E80 | CB_COLOR0_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E84 | CB_COLOR1_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E88 | CB_COLOR2_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E8C | CB_COLOR3_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E90 | CB_COLOR4_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E94 | CB_COLOR5_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E98 | CB_COLOR6_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E9C | CB_COLOR7_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28EA0 | CB_COLOR0_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28EA4 | CB_COLOR1_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28EA8 | CB_COLOR2_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28EAC | CB_COLOR3_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28EB0 | CB_COLOR4_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28EB4 | CB_COLOR5_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28EB8 | CB_COLOR6_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28EBC | CB_COLOR7_DCC_BASE_EXT | `BASE_256B` [7:0] |

### User config registers (0x30000 and up, `SET_UCONFIG_REG`)

| Offset | Register | Fields |
|---|---|---|
| 0x30018 | CP_STREAM_OUT_ADDR_LO | `STREAM_OUT_ADDR_LO` [31:2] |
| 0x3001C | CP_STREAM_OUT_ADDR_HI | `STREAM_OUT_ADDR_HI` [15:0] |
| 0x30020 | CP_NUM_PRIM_WRITTEN_COUNT0_LO | (whole register, no named fields) |
| 0x30024 | CP_NUM_PRIM_WRITTEN_COUNT0_HI | (whole register, no named fields) |
| 0x30028 | CP_NUM_PRIM_NEEDED_COUNT0_LO | (whole register, no named fields) |
| 0x3002C | CP_NUM_PRIM_NEEDED_COUNT0_HI | (whole register, no named fields) |
| 0x30030 | CP_NUM_PRIM_WRITTEN_COUNT1_LO | (whole register, no named fields) |
| 0x30034 | CP_NUM_PRIM_WRITTEN_COUNT1_HI | (whole register, no named fields) |
| 0x30038 | CP_NUM_PRIM_NEEDED_COUNT1_LO | (whole register, no named fields) |
| 0x3003C | CP_NUM_PRIM_NEEDED_COUNT1_HI | (whole register, no named fields) |
| 0x30040 | CP_NUM_PRIM_WRITTEN_COUNT2_LO | (whole register, no named fields) |
| 0x30044 | CP_NUM_PRIM_WRITTEN_COUNT2_HI | (whole register, no named fields) |
| 0x30048 | CP_NUM_PRIM_NEEDED_COUNT2_LO | (whole register, no named fields) |
| 0x3004C | CP_NUM_PRIM_NEEDED_COUNT2_HI | (whole register, no named fields) |
| 0x30050 | CP_NUM_PRIM_WRITTEN_COUNT3_LO | (whole register, no named fields) |
| 0x30054 | CP_NUM_PRIM_WRITTEN_COUNT3_HI | (whole register, no named fields) |
| 0x30058 | CP_NUM_PRIM_NEEDED_COUNT3_LO | (whole register, no named fields) |
| 0x3005C | CP_NUM_PRIM_NEEDED_COUNT3_HI | (whole register, no named fields) |
| 0x300F8 | CP_STREAM_OUT_CONTROL | `SCOPE` [24:23]; `CACHE_POLICY` [26:25] |
| 0x300FC | CP_STRMOUT_CNTL | `OFFSET_UPDATE_DONE` [0] |
| 0x30150 | CP_PFP_GDS_ATOMIC0_PREOP_LO | (whole register, no named fields) |
| 0x30154 | CP_PFP_GDS_ATOMIC0_PREOP_HI | (whole register, no named fields) |
| 0x30158 | CP_PFP_GDS_ATOMIC1_PREOP_LO | (whole register, no named fields) |
| 0x3015C | CP_PFP_GDS_ATOMIC1_PREOP_HI | (whole register, no named fields) |
| 0x3017C | CP_GDS_ATOMIC0_PREOP_LO | (whole register, no named fields) |
| 0x30180 | CP_GDS_ATOMIC0_PREOP_HI | (whole register, no named fields) |
| 0x30184 | CP_GDS_ATOMIC1_PREOP_LO | (whole register, no named fields) |
| 0x30188 | CP_GDS_ATOMIC1_PREOP_HI | (whole register, no named fields) |
| 0x3018C | CP_DMA_PIO_CONTROL | `VMID` [3:0]; `TMZ` [4]; `MEMLOG_CLEAR` [10]; `SRC_CACHE_POLICY` [14:13]; `SRC_VOLATLE` [15]; `SRC_SCOPE` [17:16]; `DST_SELECT` [21:20]; `DST_SCOPE` [23:22]; `DST_CACHE_POLICY` [26:25]; `DST_VOLATLE` [27]; `SRC_SELECT` [30:29] |
| 0x30190 | CP_DMA_PIO_SRC_ADDR | (whole register, no named fields) |
| 0x30194 | CP_DMA_PIO_SRC_ADDR_HI | `SRC_ADDR_HI` [15:0] |
| 0x30198 | CP_DMA_PIO_DST_ADDR | (whole register, no named fields) |
| 0x3019C | CP_DMA_PIO_DST_ADDR_HI | `DST_ADDR_HI` [15:0] |
| 0x301E4 | CP_COHER_BASE_HI | `COHER_BASE_HI_256B` [7:0] |
| 0x301EC | CP_COHER_START_DELAY | `START_DELAY_COUNT` [5:0] |
| 0x301F0 | CP_COHER_CNTL | `TC_NC_ACTION_ENA` [3]; `TC_WC_ACTION_ENA` [4]; `TC_INV_METADATA_ACTION_ENA` [5]; `TCL1_VOL_ACTION_ENA` [15]; `TC_WB_ACTION_ENA` [18]; `TCL1_ACTION_ENA` [22]; `TC_ACTION_ENA` [23]; `CB_ACTION_ENA` [25]; `DB_ACTION_ENA` [26]; `SH_KCACHE_ACTION_ENA` [27]; `SH_KCACHE_VOL_ACTION_ENA` [28]; `SH_ICACHE_ACTION_ENA` [29]; `SH_KCACHE_WB_ACTION_ENA` [30] |
| 0x301F4 | CP_COHER_SIZE | (whole register, no named fields) |
| 0x301F8 | CP_COHER_BASE | (whole register, no named fields) |
| 0x301FC | CP_COHER_STATUS | `SYNC` [0]; `STATUS` [31] |
| 0x30230 | CP_COHER_SIZE_HI | `COHER_SIZE_HI_256B` [7:0] |
| 0x30260 | CP_CE_IB1_OFFSET | `IB1_OFFSET` [19:0] |
| 0x30264 | CP_CE_IB2_OFFSET | `IB2_OFFSET` [19:0] |
| 0x30268 | CP_CE_COUNTER | (whole register, no named fields) |
| 0x30280 | CP_APPEND_CMD_ADDR_LO | `RSVD` [1:0]; `ADDR_LO` [31:2] |
| 0x30284 | CP_APPEND_CMD_ADDR_HI | `ADDR_HI` [15:0]; `RSVD` [31:16] |
| 0x302A0 | CP_CE_ATOMIC_PREOP_LO | (whole register, no named fields) |
| 0x302A4 | CP_CE_ATOMIC_PREOP_HI | (whole register, no named fields) |
| 0x302A8 | CP_CE_GDS_ATOMIC0_PREOP_LO | (whole register, no named fields) |
| 0x302AC | CP_CE_GDS_ATOMIC0_PREOP_HI | (whole register, no named fields) |
| 0x302B0 | CP_CE_GDS_ATOMIC1_PREOP_LO | (whole register, no named fields) |
| 0x302B4 | CP_CE_GDS_ATOMIC1_PREOP_HI | (whole register, no named fields) |
| 0x302F4 | CP_CE_INIT_CMD_BUFSZ | `INIT_CMD_REQSZ` [11:0] |
| 0x302F8 | CP_CE_IB1_CMD_BUFSZ | `IB1_CMD_REQSZ` [19:0] |
| 0x302FC | CP_CE_IB2_CMD_BUFSZ | `IB2_CMD_REQSZ` [19:0] |
| 0x3030C | CP_CE_INIT_BASE_LO | `INIT_BASE_LO` [31:5] |
| 0x30310 | CP_CE_INIT_BASE_HI | `INIT_BASE_HI` [15:0] |
| 0x30314 | CP_CE_INIT_BUFSZ | `INIT_BUFSZ` [11:0] |
| 0x30318 | CP_CE_IB1_BASE_LO | `IB1_BASE_LO` [31:2] |
| 0x3031C | CP_CE_IB1_BASE_HI | `IB1_BASE_HI` [15:0] |
| 0x30320 | CP_CE_IB1_BUFSZ | `IB1_BUFSZ` [19:0] |
| 0x30324 | CP_CE_IB2_BASE_LO | `IB2_BASE_LO` [31:2] |
| 0x30328 | CP_CE_IB2_BASE_HI | `IB2_BASE_HI` [15:0] |
| 0x3032C | CP_CE_IB2_BUFSZ | `IB2_BUFSZ` [19:0] |
| 0x30370 | CP_CE_DB_BASE_LO | `DB_BASE_LO` [31:2] |
| 0x30374 | CP_CE_DB_BASE_HI | `DB_BASE_HI` [15:0] |
| 0x30378 | CP_CE_DB_BUFSZ | `DB_BUFSZ` [19:0] |
| 0x3037C | CP_CE_DB_CMD_BUFSZ | `DB_CMD_REQSZ` [19:0] |
| 0x303A0 | CP_DMA_PIO_COMMAND | `BYTE_COUNT` [25:0]; `SAS` [26]; `DAS` [27]; `SAIC` [28]; `DAIC` [29]; `RAW_WAIT` [30]; `DIS_WC` [31] |
| 0x303B4 | CP_CE_COMPLETION_STATUS | `STATUS` [1:0] |
| 0x303C8 | CP_CE_METADATA_BASE_ADDR | (whole register, no named fields) |
| 0x303CC | CP_CE_METADATA_BASE_ADDR_HI | `ADDR_HI` [15:0] |
| 0x303EC | CP_GDS_BKUP_ADDR | (whole register, no named fields) |
| 0x303F0 | CP_GDS_BKUP_ADDR_HI | `ADDR_HI` [15:0] |
| 0x30910 | VGT_STRMOUT_BUFFER_FILLED_SIZE_0 | (whole register, no named fields) |
| 0x30914 | VGT_STRMOUT_BUFFER_FILLED_SIZE_1 | (whole register, no named fields) |
| 0x30918 | VGT_STRMOUT_BUFFER_FILLED_SIZE_2 | (whole register, no named fields) |
| 0x3091C | VGT_STRMOUT_BUFFER_FILLED_SIZE_3 | (whole register, no named fields) |
| 0x30944 | GE_DMA_FIRST_INDEX | (whole register, no named fields) |
| 0x30960 | IA_MULTI_VGT_PARAM_PIPED | `PRIMGROUP_SIZE` [15:0]; `PARTIAL_VS_WAVE_ON` [16]; `SWITCH_ON_EOP` [17]; `PARTIAL_ES_WAVE_ON` [18]; `SWITCH_ON_EOI` [19]; `WD_SWITCH_ON_EOP` [20]; `EN_INST_OPT_BASIC` [21]; `EN_INST_OPT_ADV` [22]; `HW_USE_ONLY` [23] |
| 0x30980 | GE_AID0_GE_USER_VGPR_EN | `EN_USER_VGPR1` [0]; `EN_USER_VGPR2` [1]; `EN_USER_VGPR3` [2] |
| 0x309FC | PA_SU_CULL_CNTL | `PAF_CULL_FRONT` [0]; `PAF_CULL_BACK` [1]; `PAB_CULL_FRONT` [2]; `PAB_CULL_BACK` [3] |
| 0x30D24 | SQC_WRITEBACK | `DWB` [0]; `DIRTY` [1] |
| 0x31000 | GDS_RD_ADDR | (whole register, no named fields) |
| 0x31004 | GDS_RD_DATA | (whole register, no named fields) |
| 0x31008 | GDS_RD_BURST_ADDR | (whole register, no named fields) |
| 0x3100C | GDS_RD_BURST_COUNT | (whole register, no named fields) |
| 0x31010 | GDS_RD_BURST_DATA | (whole register, no named fields) |
| 0x31014 | GDS_WR_ADDR | (whole register, no named fields) |
| 0x31018 | GDS_WR_DATA | (whole register, no named fields) |
| 0x3101C | GDS_WR_BURST_ADDR | (whole register, no named fields) |
| 0x31020 | GDS_WR_BURST_DATA | (whole register, no named fields) |
| 0x31024 | GDS_WRITE_COMPLETE | (whole register, no named fields) |
| 0x31028 | GDS_ATOM_CNTL | `AINC` [5:0]; `UNUSED1` [7:6]; `DMODE` [9:8]; `UNUSED2` [31:10] |
| 0x3102C | GDS_ATOM_COMPLETE | `COMPLETE` [0]; `UNUSED` [31:1] |
| 0x31030 | GDS_ATOM_BASE | `BASE` [15:0]; `UNUSED` [31:16] |
| 0x31034 | GDS_ATOM_SIZE | `SIZE` [15:0]; `UNUSED` [31:16] |
| 0x31038 | GDS_ATOM_OFFSET0 | `OFFSET0` [7:0]; `UNUSED` [31:8] |
| 0x3103C | GDS_ATOM_OFFSET1 | `OFFSET1` [7:0]; `UNUSED` [31:8] |
| 0x31040 | GDS_ATOM_DST | (whole register, no named fields) |
| 0x31044 | GDS_ATOM_OP | `OP` [7:0]; `UNUSED` [31:8] |
| 0x31048 | GDS_ATOM_SRC0 | (whole register, no named fields) |
| 0x3104C | GDS_ATOM_SRC0_U | (whole register, no named fields) |
| 0x31050 | GDS_ATOM_SRC1 | (whole register, no named fields) |
| 0x31054 | GDS_ATOM_SRC1_U | (whole register, no named fields) |
| 0x31058 | GDS_ATOM_READ0 | (whole register, no named fields) |
| 0x3105C | GDS_ATOM_READ0_U | (whole register, no named fields) |
| 0x31060 | GDS_ATOM_READ1 | (whole register, no named fields) |
| 0x31064 | GDS_ATOM_READ1_U | (whole register, no named fields) |
| 0x31068 | GDS_GWS_RESOURCE_CNTL | `INDEX` [5:0]; `UNUSED` [31:6] |
| 0x3106C | GDS_GWS_RESOURCE | `FLAG` [0]; `COUNTER` [12:1]; `TYPE` [13]; `DED` [14]; `RELEASE_ALL` [15]; `HEAD_QUEUE` [26:16]; `HEAD_VALID` [27]; `HEAD_FLAG` [28]; `HALTED` [29]; `HEAD_QUEUE1` [30]; `UNUSED1` [31] |
| 0x31070 | GDS_GWS_RESOURCE_CNT | `RESOURCE_CNT` [15:0]; `UNUSED` [31:16] |
| 0x31074 | GDS_OA_CNTL | `INDEX` [3:0]; `UNUSED` [31:4] |
| 0x31078 | GDS_OA_COUNTER | (whole register, no named fields) |
| 0x3107C | GDS_OA_ADDRESS | `DS_ADDRESS` [15:0]; `CRAWLER_TYPE` [19:16]; `CRAWLER` [23:20]; `UNUSED` [29:24]; `NO_ALLOC` [30]; `ENABLE` [31] |
| 0x31080 | GDS_OA_INCDEC | `VALUE` [30:0]; `INCDEC` [31] |
| 0x31084 | GDS_OA_RING_SIZE | (whole register, no named fields) |
| 0x3110C | SPI_VMW_CNTL | `DEFAULT_LDS_PARTITIONS` [2:0]; `MIN_LDS_PARTITIONS` [5:3]; `MAX_LDS_PARTITIONS` [8:6]; `IDLE_ALLOC_OPT_DIS` [9]; `CU_PARTIAL_DRAIN_DIS` [10]; `PARTIAL_DRAIN_DIS` [11]; `LDS_PINGPONG_DIS` [12] |
| 0x31130 | SPI_DDID_COUNT_VS | `PIPE0_DDID` [10:0] |
| 0x31134 | SPI_DDID_COUNT_ES | `PIPE0_DDID` [10:0] |
| 0x31138 | SPI_DDID_COUNT_GS | `PIPE0_DDID` [10:0]; `PIPE1_DDID` [26:16] |
| 0x3113C | SPI_DDID_COUNT_LS | `PIPE0_DDID` [10:0] |
| 0x31140 | SPI_DDID_COUNT_HS | `PIPE0_DDID` [10:0]; `PIPE1_DDID` [26:16] |
| 0x31144 | SPI_DDID_COUNT_CSG | `PIPE0_DDID` [10:0]; `PIPE1_DDID` [26:16] |
| 0x31148 | SPI_DDID_COUNT_CS0 | `ME1_PIPE0_DDID` [10:0]; `ME1_PIPE1_DDID` [26:16] |
| 0x3114C | SPI_DDID_COUNT_CS1 | `ME1_PIPE2_DDID` [10:0]; `ME1_PIPE3_DDID` [26:16] |
| 0x31150 | SPI_DDID_COUNT_CS2 | `ME2_PIPE0_DDID` [10:0]; `ME2_PIPE1_DDID` [26:16] |
| 0x31154 | SPI_DDID_COUNT_CS3 | `ME2_PIPE2_DDID` [10:0]; `ME2_PIPE3_DDID` [26:16] |
| 0x31158 | SPI_RESOURCE_DEBUG1 | `VGPR_OOR` [0]; `LDS_OOR` [1]; `SCRATCH_OOR` [2]; `CLUSTER_OOR` [3]; `WAVES_PER_GROUP` [9:4]; `QUEUE` [16:14]; `PIPE` [18:17]; `ME` [20:19]; `ILLEGAL_REQ` [31] |
| 0x3115C | SPI_RESOURCE_DEBUG2 | `VGPR` [6:0]; `LDS` [15:7]; `WGP_MODE` [16]; `TMPRING_WAVES` [26:17] |
| 0x31220 | GE_PH_GS_THROTTLE | `T0` [5:0]; `T1` [11:6]; `T2` [17:12]; `STALL_CYCLES0` [19:18]; `STALL_CYCLES1` [21:20]; `STALL_CYCLES2` [23:22]; `FULL_STALL_EN` [24]; `THROTTLE_EN` [31] |
| 0x31224 | GE_DIST_CNTL | `NUM_SE` [4:0]; `ENABLE` [5] |
| 0x31250 | PA_PH_WR_THROTTLE | `T0` [5:0]; `T1` [11:6]; `T2` [17:12]; `STALL_CYCLES0` [19:18]; `STALL_CYCLES1` [21:20]; `STALL_CYCLES2` [23:22]; `TEMPORAL1` [26:24]; `TEMPORAL2` [29:27]; `THROTTLE_EN` [31] |
| 0x317F0 | GRBMH_SYNC | `GFX_PIPE0_PERFMON_SYNC` [0]; `GFX_PIPE1_PERFMON_SYNC` [1]; `GFX_PIPE0_SYNC` [16]; `GFX_PIPE1_SYNC` [17]; `GFX_SYNC_SET_CLR` [31] |
| 0x34A00 | GDS_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34A04 | GDS_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34A08 | GDS_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34A0C | GDS_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34A10 | GDS_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34A14 | GDS_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34A18 | GDS_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34A1C | GDS_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34B00 | VCA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34B04 | VCA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34B08 | VCA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34B0C | VCA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34B80 | VTS_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34B84 | VTS_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34B88 | VTS_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34B8C | VTS_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34C00 | VTF_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34C04 | VTF_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34C08 | VTF_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34C0C | VTF_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34C80 | VCD_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34C84 | VCD_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34C88 | VCD_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34C8C | VCD_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34D00 | VMW_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34D04 | VMW_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34D08 | VMW_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34D0C | VMW_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34D10 | VMW_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34D14 | VMW_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34D18 | VMW_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34D1C | VMW_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34D20 | VMW_PERFCOUNTER4_LO | (whole register, no named fields) |
| 0x34D24 | VMW_PERFCOUNTER4_HI | (whole register, no named fields) |
| 0x34D28 | VMW_PERFCOUNTER5_LO | (whole register, no named fields) |
| 0x34D2C | VMW_PERFCOUNTER5_HI | (whole register, no named fields) |
| 0x34D30 | VMW_PERFCOUNTER6_LO | (whole register, no named fields) |
| 0x34D34 | VMW_PERFCOUNTER6_HI | (whole register, no named fields) |
| 0x34D38 | VMW_PERFCOUNTER7_LO | (whole register, no named fields) |
| 0x34D3C | VMW_PERFCOUNTER7_HI | (whole register, no named fields) |
| 0x34D40 | VMW_PERFCOUNTER_FILTER | `BUFFER` [0]; `FLAT` [1]; `DIM` [4:2]; `DATA_FORMAT` [11:5]; `COMPRESSION_ENABLE` [12]; `NUM_FORMAT` [16:13]; `SW_MODE` [21:17]; `NUM_SAMPLES` [23:22]; `OPCODE_TYPE` [26:24]; `TMPRL` [29:27]; `SCOPE` [31:30] |
| 0x34D44 | VMW_PERFCOUNTER_FILTER2 | `REQ_MODE` [2:0] |
| 0x34D48 | VMW_PERFCOUNTER_FILTER_EN | `BUFFER` [0]; `FLAT` [1]; `DIM` [2]; `DATA_FORMAT` [3]; `NUM_FORMAT` [4]; `SW_MODE` [5]; `NUM_SAMPLES` [6]; `OPCODE_TYPE` [7]; `TMPRL` [8]; `COMPRESSION_ENABLE` [11]; `REQ_MODE` [12]; `SCOPE` [13] |
| 0x34D4C | VMW_PERFCOUNTER_SET_DEFINE | `SET_A` [7:0]; `SET_B` [15:8]; `SET_C` [23:16]; `SET_D` [31:24] |
| 0x353D0 | GC_ATC_L2_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x353D4 | GC_ATC_L2_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x353E0 | GC_ATC_L2_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x353E4 | GC_ATC_L2_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x353F0 | GCUTCL2_FFBM_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x353F4 | GCUTCL2_FFBM_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x35400 | GCUTCL2_FFBM_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35404 | GCUTCL2_FFBM_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35410 | GC_L2TLB_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x35414 | GC_L2TLB_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x35980 | SDMA0_SDMA_PERFCNT_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x35984 | SDMA0_SDMA_PERFCNT_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x35988 | SDMA0_SDMA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x3598C | SDMA0_SDMA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35990 | SDMA0_SDMA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x35994 | SDMA0_SDMA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x359E0 | SDMA1_SDMA_PERFCNT_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x359E4 | SDMA1_SDMA_PERFCNT_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x359E8 | SDMA1_SDMA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x359EC | SDMA1_SDMA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x359F0 | SDMA1_SDMA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x359F4 | SDMA1_SDMA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35A40 | SDMA2_SDMA_PERFCNT_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x35A44 | SDMA2_SDMA_PERFCNT_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x35A48 | SDMA2_SDMA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35A4C | SDMA2_SDMA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35A50 | SDMA2_SDMA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x35A54 | SDMA2_SDMA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35AA0 | SDMA3_SDMA_PERFCNT_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x35AA4 | SDMA3_SDMA_PERFCNT_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x35AA8 | SDMA3_SDMA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35AAC | SDMA3_SDMA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35AB0 | SDMA3_SDMA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x35AB4 | SDMA3_SDMA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x36020 | CP_PERFMON_CNTL | `PERFMON_STATE` [3:0] (CP_PERFMON_STATE); `SPM_PERFMON_STATE` [7:4] (SPM_PERFMON_STATE); `PERFMON_ENABLE_MODE` [9:8] (CP_PERFMON_ENABLE_MODE); `PERFMON_SAMPLE_ENABLE` [10] |
| 0x367C8 | SQ_THREAD_TRACE_POWEROFF_RESTORE_2 | (whole register, no named fields) |
| 0x36A00 | GDS_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x36A04 | GDS_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36A08 | GDS_PERFCOUNTER2_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36A0C | GDS_PERFCOUNTER3_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36A10 | GDS_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `CNTR_MODE3` [27:24]; `CNTR_MODE2` [31:28] |
| 0x36A14 | GDS_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36A18 | GDS_PERFCOUNTER2_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36A1C | GDS_PERFCOUNTER3_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36B00 | VCA_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36B04 | VCA_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36B08 | VCA_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36B0C | VCA_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36B80 | VTS_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36B84 | VTS_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36B88 | VTS_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36B8C | VTS_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36C00 | VTF_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36C04 | VTF_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36C08 | VTF_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36C0C | VTF_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36C80 | VCD_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36C84 | VCD_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36C88 | VCD_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36C8C | VCD_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36D00 | VMW_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36D04 | VMW_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36D08 | VMW_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36D0C | VMW_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36D10 | VMW_PERFCOUNTER2_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36D14 | VMW_PERFCOUNTER2_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36D18 | VMW_PERFCOUNTER3_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36D1C | VMW_PERFCOUNTER3_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36D20 | VMW_PERFCOUNTER4_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36D24 | VMW_PERFCOUNTER4_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36D28 | VMW_PERFCOUNTER5_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36D2C | VMW_PERFCOUNTER5_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36D30 | VMW_PERFCOUNTER6_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36D34 | VMW_PERFCOUNTER6_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x36D38 | VMW_PERFCOUNTER7_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x36D3C | VMW_PERFCOUNTER7_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x37230 | RLC_SPM_SE_USER_DATA_0 | `LO` [15:0]; `HI` [31:16] |
| 0x37234 | RLC_SPM_SE_USER_DATA_1 | `LO` [15:0]; `HI` [31:16] |
| 0x37238 | RLC_SPM_SE_USER_DATA_2 | `LO` [15:0]; `HI` [31:16] |
| 0x3723C | RLC_SPM_SE_USER_DATA_3 | `LO` [15:0]; `HI` [31:16] |
| 0x37240 | RLC_SPM_FORCE_SAMPLE | `SAMPLE` [0] |
| 0x3725C | RLC_SPM_GLOBAL_USER_DATA_0 | `LO` [15:0]; `HI` [31:16] |
| 0x37260 | RLC_SPM_GLOBAL_USER_DATA_1 | `LO` [15:0]; `HI` [31:16] |
| 0x37264 | RLC_SPM_GLOBAL_USER_DATA_2 | `LO` [15:0]; `HI` [31:16] |
| 0x37268 | RLC_SPM_GLOBAL_USER_DATA_3 | `LO` [15:0]; `HI` [31:16] |
| 0x3730C | RLC_GPU_IOV_PERF_CNT_CNTL | `ENABLE` [0]; `MODE_SELECT` [1]; `RESET` [2] |
| 0x37310 | RLC_GPU_IOV_PERF_CNT_WR_ADDR | `VFID` [4:0]; `CNT_ID` [6:5]; `RESERVED` [31:7] |
| 0x37314 | RLC_GPU_IOV_PERF_CNT_WR_DATA | (whole register, no named fields) |
| 0x37318 | RLC_GPU_IOV_PERF_CNT_RD_ADDR | same fields as RLC_GPU_IOV_PERF_CNT_WR_ADDR |
| 0x3731C | RLC_GPU_IOV_PERF_CNT_RD_DATA | (whole register, no named fields) |
| 0x37600 | GC_CANE_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x37604 | GC_CANE_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x37880 | SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37884 | SDMA0_SDMA_PERFCNT_PERFCOUNTER1_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37888 | SDMA0_SDMA_PERFCNT_PERFCOUNTER2_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x3788C | SDMA0_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `START_TRIGGER` [15:8]; `STOP_TRIGGER` [23:16]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |
| 0x37890 | SDMA0_SDMA_PERFCNT_MISC_CNTL | `CMD_OP` [15:0] |
| 0x37894 | SDMA0_SDMA_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x37898 | SDMA0_SDMA_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x3789C | SDMA0_SDMA_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x378A0 | SDMA0_SDMA_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x378E0 | SDMA1_SDMA_PERFCNT_PERFCOUNTER0_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x378E4 | SDMA1_SDMA_PERFCNT_PERFCOUNTER1_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x378E8 | SDMA1_SDMA_PERFCNT_PERFCOUNTER2_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x378EC | SDMA1_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL |
| 0x378F0 | SDMA1_SDMA_PERFCNT_MISC_CNTL | `CMD_OP` [15:0] |
| 0x378F4 | SDMA1_SDMA_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x378F8 | SDMA1_SDMA_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x378FC | SDMA1_SDMA_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x37900 | SDMA1_SDMA_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x37940 | SDMA2_SDMA_PERFCNT_PERFCOUNTER0_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37944 | SDMA2_SDMA_PERFCNT_PERFCOUNTER1_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37948 | SDMA2_SDMA_PERFCNT_PERFCOUNTER2_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x3794C | SDMA2_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL |
| 0x37950 | SDMA2_SDMA_PERFCNT_MISC_CNTL | `CMD_OP` [15:0] |
| 0x37954 | SDMA2_SDMA_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x37958 | SDMA2_SDMA_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x3795C | SDMA2_SDMA_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x37960 | SDMA2_SDMA_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x379A0 | SDMA3_SDMA_PERFCNT_PERFCOUNTER0_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x379A4 | SDMA3_SDMA_PERFCNT_PERFCOUNTER1_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x379A8 | SDMA3_SDMA_PERFCNT_PERFCOUNTER2_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x379AC | SDMA3_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL |
| 0x379B0 | SDMA3_SDMA_PERFCNT_MISC_CNTL | `CMD_OP` [15:0] |
| 0x379B4 | SDMA3_SDMA_PERFCOUNTER0_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x379B8 | SDMA3_SDMA_PERFCOUNTER0_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x379BC | SDMA3_SDMA_PERFCOUNTER1_SELECT | same fields as GDS_PERFCOUNTER0_SELECT |
| 0x379C0 | SDMA3_SDMA_PERFCOUNTER1_SELECT1 | same fields as GDS_PERFCOUNTER0_SELECT1 |
| 0x37B38 | GCUTCL2_PERFCOUNTER_EVENTS_GROUP_SELECT | `SET0_GROUP` [7:0]; `SET1_GROUP` [15:8] |
| 0x37B80 | GC_ATC_L2_PERFCOUNTER0_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37B84 | GC_ATC_L2_PERFCOUNTER1_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37B88 | GC_ATC_L2_PERFCOUNTER2_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37B8C | GC_ATC_L2_PERFCOUNTER3_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37B90 | GC_ATC_L2_PERFCOUNTER4_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37B94 | GC_ATC_L2_PERFCOUNTER5_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37B98 | GC_ATC_L2_PERFCOUNTER6_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37B9C | GC_ATC_L2_PERFCOUNTER7_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37BA0 | GC_ATC_L2_PERFCOUNTER_RSLT_CNTL | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL |
| 0x37BD0 | GC_ATC_L2_PERFCOUNTER2_SELECT | `PERF_SEL0` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE0` [31:28] |
| 0x37BD4 | GC_ATC_L2_PERFCOUNTER2_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x37BD8 | GC_ATC_L2_PERFCOUNTER2_MODE | `COMPARE_MODE0` [1:0]; `COMPARE_MODE1` [3:2]; `COMPARE_MODE2` [5:4]; `COMPARE_MODE3` [7:6]; `COMPARE_VALUE0` [11:8]; `COMPARE_VALUE1` [15:12]; `COMPARE_VALUE2` [19:16]; `COMPARE_VALUE3` [23:20] |
| 0x37BE0 | GCUTCL2_FFBM_PERFCOUNTER0_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37BE4 | GCUTCL2_FFBM_PERFCOUNTER1_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37BE8 | GCUTCL2_FFBM_PERFCOUNTER2_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37BEC | GCUTCL2_FFBM_PERFCOUNTER3_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37BF0 | GCUTCL2_FFBM_PERFCOUNTER4_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37BF4 | GCUTCL2_FFBM_PERFCOUNTER5_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37BF8 | GCUTCL2_FFBM_PERFCOUNTER6_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37BFC | GCUTCL2_FFBM_PERFCOUNTER7_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37C00 | GCUTCL2_FFBM_PERFCOUNTER_RSLT_CNTL | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL |
| 0x37C30 | GCUTCL2_FFBM_PERFCOUNTER2_SELECT | same fields as GC_ATC_L2_PERFCOUNTER2_SELECT |
| 0x37C34 | GCUTCL2_FFBM_PERFCOUNTER2_SELECT1 | same fields as GC_ATC_L2_PERFCOUNTER2_SELECT1 |
| 0x37C38 | GCUTCL2_FFBM_PERFCOUNTER2_MODE | same fields as GC_ATC_L2_PERFCOUNTER2_MODE |
| 0x37C40 | GC_L2TLB_PERFCOUNTER0_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37C44 | GC_L2TLB_PERFCOUNTER1_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37C48 | GC_L2TLB_PERFCOUNTER2_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37C4C | GC_L2TLB_PERFCOUNTER3_CFG | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER0_CFG |
| 0x37C50 | GC_L2TLB_PERFCOUNTER_RSLT_CNTL | same fields as SDMA0_SDMA_PERFCNT_PERFCOUNTER_RSLT_CNTL |

## Registers whose address moved

| Register | GFX12 offset | GFX13 offset |
|---|---|---|
| SQ_WAVE_STATE_PRIV | 0x00410 | 0x0040C |
| GCVM_L2_PROTECTION_FAULT_STATUS_LO32 | 0x0A0C0 | 0x0A0BC |
| GCVM_L2_PROTECTION_FAULT_STATUS_HI32 | 0x0A0C4 | 0x0A0C0 |
| COMPUTE_TMPRING_SIZE | 0x0B860 | 0x0B858 |
| COMPUTE_RESTART_X | 0x0B86C | 0x0B85C |
| COMPUTE_RESTART_Y | 0x0B870 | 0x0B860 |
| COMPUTE_RESTART_Z | 0x0B874 | 0x0B864 |
| COMPUTE_THREAD_TRACE_ENABLE | 0x0B878 | 0x0B868 |
| COMPUTE_MISC_RESERVED | 0x0B87C | 0x0B86C |
| COMPUTE_DISPATCH_ID | 0x0B880 | 0x0B870 |
| COMPUTE_THREADGROUP_ID | 0x0B884 | 0x0B874 |
| COMPUTE_REQ_CTRL | 0x0B888 | 0x0B878 |
| COMPUTE_USER_ACCUM_0 | 0x0B890 | 0x0B87C |
| COMPUTE_USER_ACCUM_1 | 0x0B894 | 0x0B880 |
| COMPUTE_USER_ACCUM_2 | 0x0B898 | 0x0B884 |
| COMPUTE_USER_ACCUM_3 | 0x0B89C | 0x0B888 |
| COMPUTE_PGM_RSRC3 | 0x0B8A0 | 0x0B88C |
| COMPUTE_DDID_INDEX | 0x0B8A4 | 0x0B890 |
| COMPUTE_SHADER_CHKSUM | 0x0B8A8 | 0x0B894 |
| COMPUTE_DISPATCH_INTERLEAVE | 0x0B8BC | 0x0B898 |
| COMPUTE_PRESCALED_DIM_X | 0x0B8D4 | 0x0B8B4 |
| COMPUTE_PRESCALED_DIM_Y | 0x0B8D8 | 0x0B8B8 |
| COMPUTE_PRESCALED_DIM_Z | 0x0B8DC | 0x0B8BC |
| COMPUTE_DESTINATION_EN_SE0 | 0x0B858 | 0x0B8C0 |
| COMPUTE_DESTINATION_EN_SE1 | 0x0B85C | 0x0B8C4 |
| COMPUTE_DESTINATION_EN_SE2 | 0x0B864 | 0x0B8C8 |
| COMPUTE_DESTINATION_EN_SE3 | 0x0B868 | 0x0B8CC |
| COMPUTE_STATIC_THREAD_MGMT_SE4 | 0x0B8AC | 0x0B8D0 |
| COMPUTE_STATIC_THREAD_MGMT_SE5 | 0x0B8B0 | 0x0B8D4 |
| COMPUTE_STATIC_THREAD_MGMT_SE6 | 0x0B8B4 | 0x0B8D8 |
| COMPUTE_STATIC_THREAD_MGMT_SE7 | 0x0B8B8 | 0x0B8DC |
| COMPUTE_STATIC_THREAD_MGMT_SE8 | 0x0B88C | 0x0B8E0 |
| COMPUTE_RELAUNCH | 0x0B8C0 | 0x0B9B4 |
| COMPUTE_WAVE_RESTORE_ADDR_LO | 0x0B8C4 | 0x0B9B8 |
| COMPUTE_WAVE_RESTORE_ADDR_HI | 0x0B8C8 | 0x0B9BC |
| COMPUTE_RELAUNCH2 | 0x0B8CC | 0x0B9C0 |
| CB_COLOR0_VIEW | 0x28C64 | 0x2885C |
| CB_COLOR0_VIEW2 | 0x28C68 | 0x28860 |
| CB_COLOR0_ATTRIB | 0x28C6C | 0x28864 |
| CB_COLOR0_ATTRIB2 | 0x28C78 | 0x28868 |
| CB_COLOR0_ATTRIB3 | 0x28C7C | 0x2886C |
| CB_COLOR0_FDCC_CONTROL | 0x28C70 | 0x28870 |
| CB_COLOR1_VIEW | 0x28C88 | 0x28874 |
| CB_COLOR1_VIEW2 | 0x28C8C | 0x28878 |
| CB_COLOR1_ATTRIB | 0x28C90 | 0x2887C |
| CB_COLOR1_ATTRIB2 | 0x28C9C | 0x28880 |
| CB_COLOR1_ATTRIB3 | 0x28CA0 | 0x28884 |
| CB_COLOR1_FDCC_CONTROL | 0x28C94 | 0x28888 |
| CB_COLOR2_VIEW | 0x28CAC | 0x2888C |
| CB_COLOR2_VIEW2 | 0x28CB0 | 0x28890 |
| CB_COLOR2_ATTRIB | 0x28CB4 | 0x28894 |
| CB_COLOR2_ATTRIB2 | 0x28CC0 | 0x28898 |
| CB_COLOR2_ATTRIB3 | 0x28CC4 | 0x2889C |
| CB_COLOR2_FDCC_CONTROL | 0x28CB8 | 0x288A0 |
| CB_COLOR3_VIEW | 0x28CD0 | 0x288A4 |
| CB_COLOR3_VIEW2 | 0x28CD4 | 0x288A8 |
| CB_COLOR3_ATTRIB | 0x28CD8 | 0x288AC |
| CB_COLOR3_ATTRIB2 | 0x28CE4 | 0x288B0 |
| CB_COLOR3_ATTRIB3 | 0x28CE8 | 0x288B4 |
| CB_COLOR3_FDCC_CONTROL | 0x28CDC | 0x288B8 |
| CB_COLOR4_VIEW | 0x28CF4 | 0x288BC |
| CB_COLOR4_VIEW2 | 0x28CF8 | 0x288C0 |
| CB_COLOR4_ATTRIB | 0x28CFC | 0x288C4 |
| CB_COLOR4_ATTRIB2 | 0x28D08 | 0x288C8 |
| CB_COLOR4_ATTRIB3 | 0x28D0C | 0x288CC |
| CB_COLOR4_FDCC_CONTROL | 0x28D00 | 0x288D0 |
| CB_COLOR5_VIEW | 0x28D18 | 0x288D4 |
| CB_COLOR5_VIEW2 | 0x28D1C | 0x288D8 |
| CB_COLOR5_ATTRIB | 0x28D20 | 0x288DC |
| CB_COLOR5_ATTRIB2 | 0x28D2C | 0x288E0 |
| CB_COLOR5_ATTRIB3 | 0x28D30 | 0x288E4 |
| CB_COLOR5_FDCC_CONTROL | 0x28D24 | 0x288E8 |
| CB_COLOR6_VIEW | 0x28D3C | 0x288EC |
| CB_COLOR6_VIEW2 | 0x28D40 | 0x288F0 |
| CB_COLOR6_ATTRIB | 0x28D44 | 0x288F4 |
| CB_COLOR6_ATTRIB2 | 0x28D50 | 0x288F8 |
| CB_COLOR6_ATTRIB3 | 0x28D54 | 0x288FC |
| CB_COLOR6_FDCC_CONTROL | 0x28D48 | 0x28900 |
| CB_COLOR7_VIEW | 0x28D60 | 0x28904 |
| CB_COLOR7_VIEW2 | 0x28D64 | 0x28908 |
| CB_COLOR7_ATTRIB | 0x28D68 | 0x2890C |
| CB_COLOR7_ATTRIB2 | 0x28D74 | 0x28910 |
| CB_COLOR7_ATTRIB3 | 0x28D78 | 0x28914 |
| CB_COLOR7_FDCC_CONTROL | 0x28D6C | 0x28918 |
| VGT_SHADER_STAGES_EN | 0x28A98 | 0x28A20 |
| VGT_REUSE_OFF | 0x28A9C | 0x28A24 |
| VGT_DRAW_PAYLOAD_CNTL | 0x28AA0 | 0x28A28 |
| VGT_TF_PARAM | 0x28AA4 | 0x28A2C |
| CB_COLOR1_BASE | 0x28C84 | 0x28C9C |
| CB_COLOR2_BASE | 0x28CA8 | 0x28CD8 |
| CB_COLOR3_BASE | 0x28CCC | 0x28D14 |
| CB_COLOR4_BASE | 0x28CF0 | 0x28D50 |
| CB_COLOR5_BASE | 0x28D14 | 0x28D8C |
| CB_COLOR6_BASE | 0x28D38 | 0x28DC8 |
| CB_COLOR7_BASE | 0x28D5C | 0x28E04 |
| CB_COLOR0_INFO | 0x28EC0 | 0x28F20 |
| CB_COLOR1_INFO | 0x28EC4 | 0x28F24 |
| CB_COLOR2_INFO | 0x28EC8 | 0x28F28 |
| CB_COLOR3_INFO | 0x28ECC | 0x28F2C |
| CB_COLOR4_INFO | 0x28ED0 | 0x28F30 |
| CB_COLOR5_INFO | 0x28ED4 | 0x28F34 |
| CB_COLOR6_INFO | 0x28ED8 | 0x28F38 |
| CB_COLOR7_INFO | 0x28EDC | 0x28F3C |
| PA_SC_BINNER_DYNAMIC_BATCH_LIMIT | 0x28BB8 | 0x30A08 |
| PA_SC_BINNER_OUTPUT_TIMEOUT_COUNTER | 0x28C40 | 0x30A0C |
| VGT_TF_RING_SIZE | 0x30938 | 0x31200 |
| VGT_HS_OFFCHIP_PARAM | 0x3093C | 0x31204 |
| VGT_TF_MEMORY_BASE | 0x30940 | 0x31208 |
| VGT_TF_MEMORY_BASE_HI | 0x3099C | 0x3120C |
| GE_POS_RING_BASE | 0x309A0 | 0x31210 |
| GE_POS_RING_SIZE | 0x309A4 | 0x31214 |
| GE_PRIM_RING_BASE | 0x309A8 | 0x31218 |
| GE_PRIM_RING_SIZE | 0x309AC | 0x3121C |
| GCMC_VM_L2_PERFCOUNTER_LO | 0x35390 | 0x35380 |
| GCMC_VM_L2_PERFCOUNTER_HI | 0x35394 | 0x35384 |
| GCUTCL2_PERFCOUNTER_LO | 0x35398 | 0x35388 |
| GCUTCL2_PERFCOUNTER_HI | 0x3539C | 0x3538C |
| GCVML2_PERFCOUNTER2_0_LO | 0x35380 | 0x353C0 |
| GCVML2_PERFCOUNTER2_1_LO | 0x35384 | 0x353C4 |
| GCVML2_PERFCOUNTER2_0_HI | 0x35388 | 0x353C8 |
| GCVML2_PERFCOUNTER2_1_HI | 0x3538C | 0x353CC |
| PA_SC_PERFCOUNTER1_SELECT | 0x36508 | 0x3650C |
| PA_SC_PERFCOUNTER2_SELECT | 0x3650C | 0x36510 |
| PA_SC_PERFCOUNTER3_SELECT | 0x36510 | 0x36514 |
| PA_SC_PERFCOUNTER4_SELECT | 0x36514 | 0x36518 |
| PA_SC_PERFCOUNTER5_SELECT | 0x36518 | 0x3651C |
| PA_SC_PERFCOUNTER6_SELECT | 0x3651C | 0x36520 |
| PA_SC_PERFCOUNTER7_SELECT | 0x36520 | 0x36524 |
| RLC_SPM_PAUSE | 0x37288 | 0x37244 |
| RLC_SPM_STATUS | 0x3728C | 0x37248 |
| RLC_SPM_GFXCLOCK_LOWCOUNT | 0x37290 | 0x3724C |
| RLC_SPM_GFXCLOCK_HIGHCOUNT | 0x37294 | 0x37250 |
| RLC_SPM_GTS_TRIGGER_VALUE_LO | 0x37298 | 0x37254 |
| RLC_SPM_GTS_TRIGGER_VALUE_HI | 0x3729C | 0x37258 |
| RLC_SPM_MODE | 0x372B4 | 0x3726C |
| RLC_SPM_RSPM_REQ_DATA | 0x372B8 | 0x37270 |
| RLC_SPM_RSPM_REQ_OP | 0x372C0 | 0x37274 |
| RLC_SPM_RSPM_RET_DATA | 0x372C4 | 0x37278 |
| RLC_SPM_RSPM_RET_OP | 0x372C8 | 0x3727C |
| RLC_SPM_SE_RSPM_REQ_DATA | 0x372CC | 0x37280 |
| RLC_SPM_SE_RSPM_REQ_OP | 0x372D4 | 0x37284 |
| RLC_SPM_SE_RSPM_RET_DATA | 0x372D8 | 0x37288 |
| RLC_SPM_SE_RSPM_RET_OP | 0x372DC | 0x3728C |
| RLC_SPM_RSPM_CMD | 0x372E0 | 0x37290 |
| RLC_SPM_RSPM_CMD_ACK | 0x372E4 | 0x37294 |
| RLC_SPM_SPARE | 0x372FC | 0x37298 |
| GCMC_VM_L2_PERFCOUNTER0_CFG | 0x374C0 | 0x37B00 |
| GCMC_VM_L2_PERFCOUNTER1_CFG | 0x374C4 | 0x37B04 |
| GCMC_VM_L2_PERFCOUNTER2_CFG | 0x374C8 | 0x37B08 |
| GCMC_VM_L2_PERFCOUNTER3_CFG | 0x374CC | 0x37B0C |
| GCMC_VM_L2_PERFCOUNTER4_CFG | 0x374D0 | 0x37B10 |
| GCMC_VM_L2_PERFCOUNTER5_CFG | 0x374D4 | 0x37B14 |
| GCMC_VM_L2_PERFCOUNTER6_CFG | 0x374D8 | 0x37B18 |
| GCMC_VM_L2_PERFCOUNTER7_CFG | 0x374DC | 0x37B1C |
| GCMC_VM_L2_PERFCOUNTER_RSLT_CNTL | 0x374E0 | 0x37B20 |
| GCUTCL2_PERFCOUNTER0_CFG | 0x374E4 | 0x37B24 |
| GCUTCL2_PERFCOUNTER1_CFG | 0x374E8 | 0x37B28 |
| GCUTCL2_PERFCOUNTER2_CFG | 0x374EC | 0x37B2C |
| GCUTCL2_PERFCOUNTER3_CFG | 0x374F0 | 0x37B30 |
| GCUTCL2_PERFCOUNTER_RSLT_CNTL | 0x374F4 | 0x37B34 |
| GCVML2_PERFCOUNTER2_0_SELECT | 0x37480 | 0x37B40 |
| GCVML2_PERFCOUNTER2_1_SELECT | 0x37484 | 0x37B44 |
| GCVML2_PERFCOUNTER2_0_SELECT1 | 0x37488 | 0x37B48 |
| GCVML2_PERFCOUNTER2_1_SELECT1 | 0x3748C | 0x37B4C |
| GCVML2_PERFCOUNTER2_0_MODE | 0x37490 | 0x37B50 |
| GCVML2_PERFCOUNTER2_1_MODE | 0x37494 | 0x37B54 |

## Registers whose fields changed (GFX13 layout shown)

### Privileged and system registers (below 0x8000)

| Offset | Register | Fields |
|---|---|---|
| 0x00404 | SQ_WAVE_MODE | `FP_ROUND` [3:0]; `FP_DENORM` [7:4]; `DX10_CLAMP` [8]; `IEEE` [9]; `LOD_CLAMPED` [10]; `CHAIN_START` [12]; `CHAIN_END` [13]; `FP16_OVFL` [23]; `SCALAR_PREFETCH_EN` [24]; `FLAT_SCRATCH_IS_NV` [26]; `DISABLE_PERF` [27]; `VSKIP` [28]; `VSPLIT` [29]; `STREAMING_INST` [30] |
| 0x00408 | SQ_WAVE_STATUS | `SCC` [0]; `SPI_PRIO` [2:1]; `USER_PRIO` [4:3]; `PRIV` [5]; `TRAP_EN` [6]; `EXPORT_RDY` [8]; `EXECZ` [9]; `VCCZ` [10]; `IN_WG` [11]; `TRAP` [14]; `TRAP_BARRIER_COMPLETE` [15]; `VALID` [16]; `CLUSTER_TRAP_BARRIER_COMPLETE` [17]; `SKIP_EXPORT` [18]; `COND_DBG_USER` [20]; `COND_DBG_SYS` [21]; `OREO_CONFLICT` [22]; `FATAL_HALT` [23]; `NO_VGPRS` [24]; `LDS_PARAM_READY` [25]; `MUST_GS_ALLOC` [26]; `MUST_EXPORT` [27]; `IDLE` [28]; `WAVE64` [29]; `DVGPR_EN` [30]; `WGP_TAKEOVER` [31] |
| 0x0040C | SQ_WAVE_STATE_PRIV | `WG_RR_EN` [0]; `SLEEP_WAKEUP` [1]; `BARRIER_COMPLETE` [2]; `NAMED_BARRIER_COMPLETE` [3]; `NAMED_BARRIER_ID` [8:4]; `SCC` [9]; `SYS_PRIO` [11:10]; `USER_PRIO` [13:12]; `HALT` [14]; `POISON_ERR` [15]; `COND_DBG_USER` [16]; `COND_DBG_SYS` [17]; `SCRATCH_EN` [18]; `PERF_EN` [19]; `TTRACE_EN` [20]; `CLUSTER_BARRIER_COMPLETE` [21]; `CLUSTER_NAMED_BARRIER_COMPLETE` [22]; `CLUSTER_NAMED_BARRIER_ID` [25:23] |
| 0x0041C | SQ_WAVE_IB_STS | `EXP_CNT` [1:0]; `DS_CNT` [3:2]; `LOAD_CNT` [5:4]; `STORE_CNT` [7:6]; `KM_CNT` [9:8]; `ASYNC_CNT` [11:10]; `SWC_CNT` [13:12]; `RTS_CNT` [15:14]; `TENSOR_CNT` [17:16]; `SAMPLE_CNT` [19:18] |
| 0x00434 | SQ_WAVE_IB_DBG1 | `WAVE_INACTIVITY_TIMEOUT` [23]; `WAVE_IDLE` [24]; `MISC_CNT` [31:25] |
| 0x00444 | SQ_WAVE_EXCP_FLAG_PRIV | `ADDR_WATCH` [3:0]; `MEMVIOL` [4]; `SAVE_CONTEXT` [5]; `ILLEGAL_INST` [6]; `HOST_TRAP` [7]; `WAVE_START` [8]; `WAVE_END` [9]; `PERF_SNAPSHOT` [10]; `TRAP_AFTER_INST` [11]; `XNACK_ERROR` [12]; `GDS_NACK_STAT` [14:13]; `FIRST_MEMVIOL_SOURCE` [31:30] |
| 0x00448 | SQ_WAVE_EXCP_FLAG_USER | `ALU_INVALID` [0]; `ALU_INPUT_DENORM` [1]; `ALU_FLOAT_DIV0` [2]; `ALU_OVERFLOW` [3]; `ALU_UNDERFLOW` [4]; `ALU_INEXACT` [5]; `ALU_INT_DIV0` [6]; `ALU_CONSUME_NAN` [7]; `BUFFER_OOB` [30]; `LOD_CLAMPED` [31] |
| 0x0044C | SQ_WAVE_TRAP_CTRL | `ALU_INVALID` [0]; `ALU_INPUT_DENORM` [1]; `ALU_FLOAT_DIV0` [2]; `ALU_OVERFLOW` [3]; `ALU_UNDERFLOW` [4]; `ALU_INEXACT` [5]; `ALU_INT_DIV0` [6]; `ADDR_WATCH` [7]; `WAVE_END` [8]; `TRAP_AFTER_INST` [9]; `ALU_CONSUME_NAN` [10] |
| 0x0045C | SQ_WAVE_HW_ID1 | `WAVE_ID` [4:0]; `SIMD_ID` [9:8]; `WGP_ID` [13:10]; `SA_ID` [16]; `SE_ID` [20:18] |
| 0x00468 | SQ_WAVE_SCHED_MODE | `DEP_MODE` [1:0]; `DISABLE_XDL_ARB_STALL` [4]; `VALU_COEXEC_DISABLE` [5] |
| 0x00470 | SQ_WAVE_IB_STS2 | `NO_IC_HASH` [24]; `MWAIT` [25]; `RESOURCE_OVERRIDE` [26]; `GEN` [29:27]; `FWD_PROGRESS` [30]; `TTRACE_EN_SPI` [31] |

### Config registers (0x8000 to 0xAFFF)

| Offset | Register | Fields |
|---|---|---|
| 0x08008 | GRBM_STATUS2 | `ME0PIPE1_CMDFIFO_AVAIL` [3:0]; `ME0PIPE1_CF_RQ_PENDING` [4]; `ME0PIPE1_PF_RQ_PENDING` [5]; `ME1PIPE0_RQ_PENDING` [6]; `ME1PIPE1_RQ_PENDING` [7]; `ME1PIPE2_RQ_PENDING` [8]; `ME1PIPE3_RQ_PENDING` [9]; `ME2PIPE0_RQ_PENDING` [10]; `ME2PIPE1_RQ_PENDING` [11]; `ME2PIPE2_RQ_PENDING` [12]; `ME2PIPE3_RQ_PENDING` [13]; `RLC_RQ_PENDING` [14]; `UTCL2_BUSY` [15]; `EA_BUSY` [16]; `UTCL2_RQ_PENDING` [18]; `SDMA_SCH_RQ_PENDING` [19]; `EA_LINK_BUSY` [20]; `SDMA_BUSY` [21]; `SDMA0_RQ_PENDING` [22]; `SDMA1_RQ_PENDING` [23]; `SDMA2_RQ_PENDING` [24]; `SDMA3_RQ_PENDING` [25]; `RLC_BUSY` [26]; `VMW_BUSY` [27]; `CPF_BUSY` [28]; `CPC_BUSY` [29]; `CPG_BUSY` [30] |
| 0x08010 | GRBM_STATUS | `ME0PIPE0_CMDFIFO_AVAIL` [3:0]; `SDMA_RQ_PENDING` [6]; `ME0PIPE0_CF_RQ_PENDING` [7]; `ME0PIPE0_PF_RQ_PENDING` [8]; `GDS_DMA_RQ_PENDING` [9]; `SC_CLEAN` [11]; `DB_CLEAN` [12]; `CB_CLEAN` [13]; `VX_BUSY` [14]; `GDS_BUSY` [15]; `GE_BUSY_NO_DMA` [16]; `SX_BUSY` [20]; `GE_BUSY` [21]; `SPI_BUSY` [22]; `BCI_BUSY` [23]; `SC_BUSY` [24]; `PA_BUSY` [25]; `DB_BUSY` [26]; `ANY_ACTIVE` [27]; `CP_COHERENCY_BUSY` [28]; `CP_BUSY` [29]; `CB_BUSY` [30]; `GUI_ACTIVE` [31] |
| 0x08014 | GRBM_STATUS_SE0 | `SC_CLEAN` [0]; `DB_CLEAN` [1]; `CB_CLEAN` [2]; `UTCL1_BUSY` [3]; `VMW_BUSY` [4]; `GL1CC_BUSY` [5]; `GL1XCC_BUSY` [6]; `PC_BUSY` [7]; `RTS_BUSY` [9]; `SWC_BUSY` [10]; `BCI_BUSY` [22]; `PA_BUSY` [24]; `VX_BUSY` [25]; `SX_BUSY` [26]; `SPI_BUSY` [27]; `SC_BUSY` [29]; `DB_BUSY` [30]; `CB_BUSY` [31] |
| 0x08018 | GRBM_STATUS_SE1 | same fields as GRBM_STATUS_SE0 |
| 0x0801C | GRBM_STATUS3 | `ME0PIPE0_BARRIER` [0]; `ME0PIPE1_BARRIER` [1]; `CANE_BUSY` [2]; `CANE_LINK_BUSY` [3]; `MEC_RQ_PENDING` [4]; `GRBM_CPF_INTR_CREDIT_PENDING` [7]; `MESPIPE0_RQ_PENDING` [8]; `MESPIPE1_RQ_PENDING` [9]; `CH_BUSY` [14]; `GL2CC_BUSY` [15]; `GL1CC_BUSY` [16]; `RTS_BUSY` [18]; `SWC_BUSY` [19]; `PC_BUSY` [26]; `GL1XCC_BUSY` [27]; `UTCL1_BUSY` [30]; `PMM_BUSY` [31] |
| 0x08038 | GRBM_STATUS_SE2 | same fields as GRBM_STATUS_SE0 |
| 0x0803C | GRBM_STATUS_SE3 | same fields as GRBM_STATUS_SE0 |
| 0x08210 | CP_CPC_STATUS | `MEC1_BUSY` [0]; `MEC2_BUSY` [1]; `DC0_BUSY` [2]; `DC1_BUSY` [3]; `RCIU1_BUSY` [4]; `RCIU2_BUSY` [5]; `ROQ1_BUSY` [6]; `ROQ2_BUSY` [7]; `TCIU_BUSY` [10]; `SCRATCH_RAM_BUSY` [11]; `QU_BUSY` [12]; `UTCL2IU_BUSY` [13]; `SAVE_RESTORE_BUSY` [14]; `GCRIU_BUSY` [15]; `MES_BUSY` [16]; `MES_SCRATCH_RAM_BUSY` [17]; `RCIU3_BUSY` [18]; `MES_INSTRUCTION_CACHE_BUSY` [19]; `MES_DATA_CACHE_BUSY` [20]; `MEC_DATA_CACHE_BUSY` [21]; `CANEIU_BUSY` [22]; `CPF_CPC_BUSY` [29]; `CPG_CPC_BUSY` [30]; `CPC_BUSY` [31] |
| 0x08228 | CP_CPC_BUSY_STAT2 | `MES_LOAD_BUSY` [0]; `MES_MUTEX_BUSY` [2]; `MES_MESSAGE_BUSY` [3]; `MES_TC_BUSY` [7]; `MES_DMA_BUSY` [8]; `MES_PIPE0_BUSY` [10]; `MES_PIPE1_BUSY` [11]; `MES_PIPE2_BUSY` [12]; `MES_PIPE3_BUSY` [13]; `MES_PIPE0_DC_BUSY` [14]; `MES_PIPE1_DC_BUSY` [15]; `MES_PIPE2_DC_BUSY` [16]; `MES_PIPE3_DC_BUSY` [17]; `MEC1_PIPE0_DC_BUSY` [18]; `MEC1_PIPE1_DC_BUSY` [19]; `MEC1_PIPE2_DC_BUSY` [20]; `MEC1_PIPE3_DC_BUSY` [21]; `MEC1_KD_QUEUE_BUSY` [22]; `MEC2_KD_QUEUE_BUSY` [23] |
| 0x08240 | CP_CPC_SCRATCH_INDEX | `SCRATCH_INDEX` [9:0]; `SCRATCH_INDEX_64BIT_MODE` [31] |
| 0x098F8 | GB_ADDR_CONFIG | `NUM_PIPES` [2:0]; `PIPE_INTERLEAVE_SIZE` [5:3]; `MAX_COMPRESSED_FRAGS` [7:6]; `NUM_PKRS` [10:8]; `BIT8_2D_XOR` [12]; `NUM_SHADER_ENGINES` [22:19]; `NUM_RB_PER_SE` [27:26] |
| 0x0A0BC | GCVM_L2_PROTECTION_FAULT_STATUS_LO32 | `MORE_FAULTS` [0]; `WALKER_ERROR` [4:1]; `PERMISSION_FAULTS` [9:5]; `MAPPING_ERROR` [10]; `CID` [19:11]; `RW` [20]; `ATOMIC` [21]; `VMID` [25:22]; `VF` [26]; `VFID` [31:27] |
| 0x0A0C0 | GCVM_L2_PROTECTION_FAULT_STATUS_HI32 | `PRT` [0]; `UCE` [1]; `FED` [2] |

### SH (persistent shader) registers (0xB000 to 0xBFFF, `SET_SH_REG`)

| Offset | Register | Fields |
|---|---|---|
| 0x0B01C | SPI_SHADER_PGM_RSRC4_PS | `WAVE_LIMIT` [9:0]; `LDS_GROUP_SIZE` [11:10]; `DIDT_THROTTLE` [12]; `INST_PREF_SIZE` [23:16]; `IMAGE_OP` [31] |
| 0x0B024 | SPI_SHADER_PGM_HI_PS | `MEM_BASE` [7:0]; `RSVD` [31:8] |
| 0x0B028 | SPI_SHADER_PGM_RSRC1_PS | `VGPRS` [6:0]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `WG_RR_EN` [21]; `DEBUG_MODE` [22]; `DISABLE_PERF` [23]; `CU_GROUP_DISABLE` [24]; `FWD_PROGRESS` [26]; `LOAD_PROVOKING_VTX` [27]; `CDBG_USER` [28]; `FP16_OVFL` [29] |
| 0x0B02C | SPI_SHADER_PGM_RSRC2_PS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `WAVE_CNT_EN` [7]; `EXTRA_LDS_SIZE` [15:8]; `EXCP_EN` [24:16] (EXCP_EN); `LOAD_COLLISION_WAVEID` [25]; `LOAD_INTRAWAVE_COLLISION` [26]; `USER_SGPR_MSB` [27]; `RSVD` [31:28] |
| 0x0B220 | SPI_SHADER_PGM_RSRC4_GS | `WAVE_LIMIT` [9:0]; `GLG_EN_OVERRIDE` [10]; `GLG_FORCE_DISABLE` [11]; `DIDT_THROTTLE` [12]; `PH_THROTTLE_EN` [14]; `SPI_THROTTLE_EN` [15]; `SPI_SHADER_LATE_ALLOC_GS` [22:16]; `INST_PREF_SIZE` [30:23]; `IMAGE_OP` [31] |
| 0x0B228 | SPI_SHADER_PGM_RSRC1_GS | `VGPRS` [6:0]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `WG_RR_EN` [21]; `DEBUG_MODE` [22]; `DISABLE_PERF` [23]; `CU_GROUP_ENABLE` [24]; `FWD_PROGRESS` [26]; `WGP_MODE` [27]; `CDBG_USER` [28]; `GS_VGPR_COMP_CNT` [30:29]; `FP16_OVFL` [31] |
| 0x0B22C | SPI_SHADER_PGM_RSRC2_GS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `EXCP_EN` [15:7] (EXCP_EN); `ES_VGPR_COMP_CNT` [17:16]; `OC_LDS_EN` [18]; `LDS_SIZE` [26:19]; `USER_SGPR_MSB` [27]; `RSVD` [31:28] |
| 0x0B420 | SPI_SHADER_PGM_RSRC4_HS | `WAVE_LIMIT` [9:0]; `GLG_EN_OVERRIDE` [10]; `GLG_FORCE_DISABLE` [11]; `DIDT_THROTTLE` [12]; `INST_PREF_SIZE` [23:16]; `IMAGE_OP` [31] |
| 0x0B428 | SPI_SHADER_PGM_RSRC1_HS | `VGPRS` [6:0]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `WG_RR_EN` [21]; `DEBUG_MODE` [22]; `DISABLE_PERF` [23]; `FWD_PROGRESS` [25]; `WGP_MODE` [26]; `CDBG_USER` [27]; `LS_VGPR_COMP_CNT` [29:28]; `FP16_OVFL` [30] |
| 0x0B42C | SPI_SHADER_PGM_RSRC2_HS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `OC_LDS_EN` [7]; `TG_SIZE_EN` [8]; `EXCP_EN` [17:9] (EXCP_EN); `LDS_SIZE` [26:18]; `USER_SGPR_MSB` [27]; `RSVD` [31:28] |
| 0x0B800 | COMPUTE_DISPATCH_INITIATOR | `COMPUTE_SHADER_EN` [0]; `PARTIAL_TG_EN` [1]; `FORCE_START_AT_000` [2]; `ORDERED_APPEND_ENBL` [3]; `ORDERED_APPEND_MODE` [4]; `USE_THREAD_DIMENSIONS` [5]; `ORDER_MODE` [7:6]; `SCALAR_L1_INV_VOL` [10]; `VECTOR_L1_INV_VOL` [11]; `PING_PONG_EN` [12]; `TUNNEL_ENABLE` [13]; `RESTORE` [14]; `CS_W32_EN` [15]; `AMP_SHADER_EN` [16]; `DISABLE_DISP_PREMPT_EN` [17]; `INTERLEAVE_2D_EN` [18]; `CLUSTER_EN` [20]; `WAVEGROUP_EN` [21]; `SPATIAL_CLUSTER_MODE` [22]; `CLUSTER_ASYM_CLAMP_TO_PHYS` [24]; `HP_TUNNEL_ENABLE` [25]; `TTRACE_QUEUE_ID` [31:29] |
| 0x0B848 | COMPUTE_PGM_RSRC1 | `VGPRS` [6:0]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `WG_RR_EN` [21]; `DEBUG_MODE` [22]; `DISABLE_PERF` [23]; `BULKY` [24]; `CDBG_USER` [25]; `FP16_OVFL` [26]; `FLAT_SCRATCH_IS_NV` [27]; `LDS_ALIGN_ALLOC` [28]; `WGP_MODE` [29]; `FWD_PROGRESS` [31] |
| 0x0B84C | COMPUTE_PGM_RSRC2 | `SCRATCH_EN` [0]; `USER_SGPR` [6:1]; `TGID_X_EN` [7]; `TGID_Y_EN` [8]; `TGID_Z_EN` [9]; `TG_SIZE_EN` [10]; `TIDIG_COMP_CNT` [12:11]; `EXCP_EN_MSB` [14:13]; `LDS_SIZE` [23:15]; `EXCP_EN` [30:24] (EXCP_EN); `DYNAMIC_VGPR` [31] |
| 0x0B854 | COMPUTE_RESOURCE_LIMITS | `WAVES_PER_SH` [9:0]; `TG_PER_CU` [15:12]; `LOCK_THRESHOLD` [21:16]; `SIMD_DEST_CNTL` [22]; `FORCE_SIMD_DIST` [23]; `CU_GROUP_COUNT` [26:24]; `CLUSTER_PER_SE` [30:27] |
| 0x0B87C | COMPUTE_USER_ACCUM_0 | `CONTRIBUTION` [6:0]; `RESERVATION` [13:7] |
| 0x0B880 | COMPUTE_USER_ACCUM_1 | `CONTRIBUTION` [6:0]; `RESERVATION` [13:7] |
| 0x0B884 | COMPUTE_USER_ACCUM_2 | `CONTRIBUTION` [6:0]; `RESERVATION` [13:7] |
| 0x0B888 | COMPUTE_USER_ACCUM_3 | `CONTRIBUTION` [6:0]; `RESERVATION` [13:7] |
| 0x0B88C | COMPUTE_PGM_RSRC3 | `INST_PREF_SIZE` [11:4]; `GLG_EN` [13]; `NAMED_BAR_CNT` [16:14]; `VMW_SPLIT` [20:18]; `DIDT_THROTTLE` [21]; `IMAGE_OP` [31] |
| 0x0B898 | COMPUTE_DISPATCH_INTERLEAVE | `INTERLEAVE_1D` [9:0]; `INTERLEAVE_2D_X_SIZE` [20:16]; `INTERLEAVE_2D_Y_SIZE` [25:21]; `INTERLEAVE_Z_SIZE` [30:26] |
| 0x0B9B4 | COMPUTE_RELAUNCH | `VGPRS` [6:0]; `LDS_SPLIT` [9:7]; `LDS_SIZE` [18:10]; `TG_PER_CU` [22:19]; `SCRATCH_EN` [23]; `W32_EN` [24]; `WGP_CENTRIC` [25]; `NAMED_BAR_CNT` [28:26]; `DYNAMIC_VGPR` [29]; `IS_EVENT` [30]; `IS_STATE` [31] |
| 0x0B9C0 | COMPUTE_RELAUNCH2 | `USER_ACCUM0` [6:0]; `USER_ACCUM1` [13:7]; `USER_ACCUM2` [20:14]; `USER_ACCUM3` [27:21]; `BULKY` [28]; `UNUSED` [29]; `IS_EVENT` [30]; `IS_STATE` [31] |
| 0x0B9F4 | COMPUTE_DISPATCH_TUNNEL | `OFF_DELAY` [12:0]; `IMMEDIATE` [13]; `HP_IGNORE_HALT_DISCARD` [14] |

### Context registers (0x28000 to 0x2FFFF, `SET_CONTEXT_REG`)

| Offset | Register | Fields |
|---|---|---|
| 0x28000 | DB_RENDER_CONTROL | `DEPTH_CLEAR_ENABLE` [0]; `STENCIL_CLEAR_ENABLE` [1]; `DEPTH_COPY` [2]; `STENCIL_COPY` [3]; `RESERVED_FIELD_4` [4]; `STENCIL_COMPRESS_DISABLE` [5]; `DEPTH_COMPRESS_DISABLE` [6]; `COPY_CENTROID` [7]; `COPY_SAMPLE` [11:8]; `DECOMPRESS_ENABLE` [12]; `PS_INVOKE_DISABLE` [14]; `FORCE_EXPORT_ORDER` [19]; `MAX_ALLOWED_TILES_IN_WAVE` [23:20] |
| 0x2800C | DB_RENDER_OVERRIDE | `FORCE_HIZ_ENABLE` [1:0] (ForceControl); `FORCE_HIS_ENABLE0` [3:2] (ForceControl); `FORCE_HIS_ENABLE1` [5:4] (ForceControl); `FORCE_SHADER_Z_ORDER` [6]; `FAST_Z_DISABLE` [7]; `FAST_STENCIL_DISABLE` [8]; `NOOP_CULL_DISABLE` [9]; `FORCE_COLOR_KILL` [10]; `FORCE_Z_READ` [11]; `FORCE_STENCIL_READ` [12]; `FORCE_FULL_Z_RANGE` [14:13] (ForceControl); `FORCE_Z_ALLOC` [15]; `DISABLE_VIEWPORT_CLAMP` [16]; `IGNORE_SC_ZRANGE` [17]; `DISABLE_FULLY_COVERED` [18]; `FORCE_Z_LIMIT_SUMM` [20:19] (ZLimitSumm); `MAX_TILES_IN_PTC` [25:21]; `DISABLE_TILE_RATE_TILES` [26]; `FORCE_Z_DIRTY` [27]; `FORCE_STENCIL_DIRTY` [28]; `FORCE_Z_VALID` [29]; `FORCE_STENCIL_VALID` [30]; `PRESERVE_COMPRESSION` [31] |
| 0x28010 | DB_RENDER_OVERRIDE2 | `PARTIAL_SQUAD_LAUNCH_CONTROL` [1:0] (DbPSLControl); `PARTIAL_SQUAD_LAUNCH_COUNTDOWN` [4:2]; `DISABLE_ZMASK_EXPCLEAR_OPTIMIZATION` [5]; `DISABLE_SMEM_EXPCLEAR_OPTIMIZATION` [6]; `DISABLE_COLOR_ON_VALIDATION` [7]; `DECOMPRESS_Z_ON_FLUSH` [8]; `DISABLE_REG_SNOOP` [9]; `DEPTH_BOUNDS_HIER_DEPTH_DISABLE` [10]; `SEPARATE_HIZS_FUNC_ENABLE` [11]; `HIZ_ZFUNC` [14:12] (CompareFrag); `HIS_SFUNC_FF` [17:15]; `HIS_SFUNC_BF` [20:18]; `PRESERVE_ZRANGE` [21]; `PRESERVE_SRESULTS` [22]; `DISABLE_FAST_PASS` [23]; `RESERVED` [24]; `ALLOW_PARTIAL_RES_HIER_KILL` [25]; `FORCE_VRS_RATE_FINE` [26]; `CENTROID_COMPUTATION_MODE` [28:27]; `DISABLE_NOZ` [29]; `FORCE_SUMM_Z_RANGE_TO_MAX` [30]; `FORCE_SUMM_STENCIL_RANGE_TO_MAX` [31] |
| 0x28018 | DB_Z_INFO | `FORMAT` [1:0] (ZFormat); `NUM_SAMPLES` [3:2]; `SW_MODE` [8:4]; `FAULT_BEHAVIOR` [10:9] (DbPRTFaultBehavior); `ITERATE_FLUSH` [11]; `PARTIALLY_RESIDENT` [12]; `TILE_SPLIT` [15:13]; `MAXMIP` [19:16]; `MAXMIP_HI` [20]; `DECOMPRESS_ON_N_ZPLANES` [26:23]; `ALLOW_EXPCLEAR` [27]; `READ_SIZE` [28]; `TILE_SURFACE_ENABLE` [29]; `ZRANGE_PRECISION` [31] |
| 0x2801C | DB_STENCIL_INFO | `FORMAT` [0] (StencilFormat); `SW_MODE` [8:4]; `FAULT_BEHAVIOR` [10:9] (DbPRTFaultBehavior); `ITERATE_FLUSH` [11]; `PARTIALLY_RESIDENT` [12]; `TILE_SPLIT` [15:13]; `ITERATE_256` [20]; `ALLOW_EXPCLEAR` [27]; `TILE_STENCIL_DISABLE` [29] |
| 0x28040 | DB_GL1_INTERFACE_CONTROL | `Z_READ_COMPRESSION_MODE` [7:6]; `Z_WRITE_COMPRESSION_MODE` [9:8]; `STENCIL_READ_COMPRESSION_MODE` [11:10]; `STENCIL_WRITE_COMPRESSION_MODE` [13:12]; `OCCLUSION_WRITE_COMPRESSION_MODE` [15:14]; `PSD_COMPRESSION_MODE` [17:16] |
| 0x28048 | DB_MEM_TEMPORAL | `Z_TEMPORAL_READ` [2:0]; `Z_TEMPORAL_WRITE` [5:3]; `STENCIL_TEMPORAL_READ` [8:6]; `STENCIL_TEMPORAL_WRITE` [11:9]; `OCCLUSION_TEMPORAL_WRITE` [14:12]; `PSD_TEMPORAL_WRITE` [17:15]; `Z_SPECULATIVE_READ` [19:18]; `STENCIL_SPECULATIVE_READ` [21:20]; `HTILE_SPECULATIVE_READ` [23:22]; `Z_MAX_COMPRESSED_BLK_SIZE` [25:24]; `STENCIL_MAX_COMPRESSED_BLK_SIZE` [27:26]; `Z_MAX_UNCOMPRESSED_BLK_SIZE` [28]; `STENCIL_MAX_UNCOMPRESSED_BLK_SIZE` [29] |
| 0x28060 | DB_COUNT_CONTROL | `PERFECT_ZPASS_COUNTS` [1]; `DISABLE_CONSERVATIVE_ZPASS_COUNTS` [2]; `ENHANCED_CONSERVATIVE_ZPASS_COUNTS` [3]; `SAMPLE_RATE` [6:4]; `ZPASS_ENABLE` [11:8]; `ZFAIL_ENABLE` [15:12]; `SFAIL_ENABLE` [19:16]; `DBFAIL_ENABLE` [23:20]; `SLICE_EVEN_ENABLE` [27:24]; `SLICE_ODD_ENABLE` [31:28] |
| 0x2806C | DB_SHADER_CONTROL | `Z_EXPORT_ENABLE` [0]; `STENCIL_TEST_VAL_EXPORT_ENABLE` [1]; `STENCIL_OP_VAL_EXPORT_ENABLE` [2]; `Z_ORDER` [5:4] (ZOrder); `KILL_ENABLE` [6]; `COVERAGE_TO_MASK_ENABLE` [7]; `MASK_EXPORT_ENABLE` [8]; `EXEC_ON_HIER_FAIL` [9]; `EXEC_ON_NOOP` [10]; `ALPHA_TO_MASK_DISABLE` [11]; `DEPTH_BEFORE_SHADER` [12]; `CONSERVATIVE_Z_EXPORT` [14:13] (ConservativeZExport); `DUAL_QUAD_DISABLE` [15]; `PRIMITIVE_ORDERED_PIXEL_SHADER` [16]; `EXEC_IF_OVERLAPPED` [17]; `POPS_OVERLAP_NUM_SAMPLES` [22:20]; `PRE_SHADER_DEPTH_COVERAGE_ENABLE` [23]; `OVERRIDE_INTRINSIC_RATE_ENABLE` [25]; `OVERRIDE_INTRINSIC_RATE` [28:26] |
| 0x28078 | DB_EQAA | `MAX_ANCHOR_SAMPLES` [2:0]; `PS_ITER_SAMPLES` [6:4]; `MASK_EXPORT_NUM_SAMPLES` [10:8]; `ALPHA_TO_MASK_NUM_SAMPLES` [14:12]; `HIGH_QUALITY_INTERSECTIONS` [16]; `INCOHERENT_EQAA_READS` [17]; `INTERPOLATE_COMP_Z` [18]; `INTERPOLATE_SRC_Z` [19]; `STATIC_ANCHOR_ASSOCIATIONS` [20]; `ALPHA_TO_MASK_EQAA_DISABLE` [21]; `OVERRASTERIZATION_AMOUNT` [26:24]; `ENABLE_POSTZ_OVERRASTERIZATION` [27] |
| 0x2835C | PA_SC_TILE_STEERING_OVERRIDE | `ENABLE` [0]; `NUM_SE` [2:1]; `NUM_RB_PER_SE` [6:5]; `NUM_SC` [13:12]; `NUM_RB_PER_SC` [17:16]; `NUM_PACKER_PER_SC` [21:20] |
| 0x28410 | CB_RMI_GL2_CACHE_CONTROL | `CMASK_WR_POLICY` [1:0] (WritePolicy); `FMASK_WR_POLICY` [3:2] (WritePolicy); `DCC_WR_POLICY` [5:4] (WritePolicy); `COLOR_WR_POLICY` [7:6] (WritePolicy); `CMASK_RD_POLICY` [17:16] (ReadPolicy); `FMASK_RD_POLICY` [19:18] (ReadPolicy); `DCC_RD_POLICY` [21:20] (ReadPolicy); `COLOR_RD_POLICY` [23:22] (ReadPolicy); `FMASK_BIG_PAGE` [30]; `COLOR_BIG_PAGE` [31] |
| 0x28780 | CB_BLEND0_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x28784 | CB_BLEND1_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x28788 | CB_BLEND2_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x2878C | CB_BLEND3_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x28790 | CB_BLEND4_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x28794 | CB_BLEND5_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x28798 | CB_BLEND6_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x2879C | CB_BLEND7_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x287F0 | VGT_DRAW_INITIATOR | `SOURCE_SELECT` [1:0] (VGT_DI_SOURCE_SELECT); `NOT_EOP` [5]; `USE_OPAQUE` [6] |
| 0x2881C | PA_SU_SC_MODE_CNTL | `RESERVED` [1:0]; `FACE` [2]; `POLY_MODE` [4:3] (PA_SU_SC_MODE_CNTL__POLY_MODE); `POLYMODE_FRONT_PTYPE` [7:5] (PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE); `POLYMODE_BACK_PTYPE` [10:8] (PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE); `POLY_OFFSET_FRONT_ENABLE` [11]; `POLY_OFFSET_BACK_ENABLE` [12]; `POLY_OFFSET_PARA_ENABLE` [13]; `VTX_WINDOW_OFFSET_ENABLE` [16]; `PROVOKING_VTX_LAST` [19]; `PERSP_CORR_DIS` [20]; `MULTI_PRIM_IB_ENA` [21]; `RIGHT_TRIANGLE_ALTERNATE_GRADIENT_REF` [22]; `NEW_QUAD_DECOMPOSITION` [23] |
| 0x28858 | CB_COLOR_CONTROL | `DISABLE_DUAL_QUAD` [0]; `ENABLE_1FRAG_PS_INVOKE` [1]; `DEGAMMA_ENABLE` [3]; `MODE` [6:4] (CBMode); `ROP3` [23:16] (ROP3) |
| 0x2886C | CB_COLOR0_ATTRIB3 | `MIP0_DEPTH` [13:0]; `COLOR_SW_MODE` [18:14]; `MAX_MIP` [23:19]; `RESOURCE_TYPE` [25:24]; `RESOURCE_LEVEL` [30:28] |
| 0x28870 | CB_COLOR0_FDCC_CONTROL | `PHYS_DCC_MAX_UNCOMPRESSED_FMASK_BLOCK_SIZE` [1]; `PHYS_DCC_MAX_UNCOMPRESSED_BLOCK_SIZE` [2]; `PHYS_DCC_MAX_COMPRESSED_FMASK_BLOCK_SIZE` [4:3]; `PHYS_DCC_MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `FMASK_READ_COMPRESSION_MODE` [12:11]; `FMASK_WRITE_COMPRESSION_MODE` [14:13]; `COLOR_READ_COMPRESSION_MODE` [16:15]; `COLOR_WRITE_COMPRESSION_MODE` [18:17]; `FMASK_SW_MODE` [23:19]; `FRAGMENT_COMPRESS_DISABLE` [24]; `ENABLE_MAX_COMP_FRAG_OVERRIDE` [28]; `MAX_COMP_FRAGS` [30:29]; `PHYS_DCC_COLOR_CLEAR_ENABLE` [31] |
| 0x28884 | CB_COLOR1_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28888 | CB_COLOR1_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x2889C | CB_COLOR2_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x288A0 | CB_COLOR2_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x288B4 | CB_COLOR3_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x288B8 | CB_COLOR3_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x288CC | CB_COLOR4_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x288D0 | CB_COLOR4_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x288E4 | CB_COLOR5_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x288E8 | CB_COLOR5_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x288FC | CB_COLOR6_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28900 | CB_COLOR6_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28914 | CB_COLOR7_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28918 | CB_COLOR7_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28A0C | PA_SC_LINE_STIPPLE | `LINE_PATTERN` [15:0]; `REPEAT_COUNT` [23:16]; `PATTERN_BIT_ORDER` [28]; `AUTO_RESET_CNTL` [30:29] |
| 0x28A28 | VGT_DRAW_PAYLOAD_CNTL | `EN_PRIM_PAYLOAD` [3]; `EN_DRAW_VP` [4]; `EN_FSR` [5]; `EN_VRS_RATE` [6] |
| 0x28A2C | VGT_TF_PARAM | `TYPE` [1:0] (VGT_TESS_TYPE); `PARTITIONING` [4:2] (VGT_TESS_PARTITION); `TOPOLOGY` [7:5] (VGT_TESS_TOPOLOGY); `DISABLE_DONUTS` [14]; `TEMPORAL` [16:15]; `DISTRIBUTION_MODE` [18:17] (VGT_DIST_MODE); `DETECT_ONE` [19] (VGT_DETECT_ONE); `DETECT_ZERO` [20] (VGT_DETECT_ZERO); `MTYPE` [24:23]; `SPEC_DATA_READ` [29:28] |
| 0x28A4C | PA_SC_MODE_CNTL_1 | `WALK_SIZE` [0]; `WALK_ALIGNMENT` [1]; `WALK_ALIGN8_PRIM_FITS_ST` [2]; `WALK_FENCE_ENABLE` [3]; `WALK_FENCE_SIZE` [6:4]; `SUPERTILE_WALK_ORDER_ENABLE` [7]; `TILE_WALK_ORDER_ENABLE` [8]; `TILE_COVER_DISABLE` [9]; `TILE_COVER_NO_SCISSOR` [10]; `ZMM_LINE_EXTENT` [11]; `ZMM_LINE_OFFSET` [12]; `ZMM_RECT_EXTENT` [13]; `KILL_PIX_POST_HI_Z` [14]; `KILL_PIX_POST_DETAIL_MASK` [15]; `PS_ITER_SAMPLE` [16]; `MULTI_SHADER_ENGINE_PRIM_DISCARD_ENABLE` [17]; `MULTI_GPU_SUPERTILE_ENABLE` [18]; `GPU_ID_OVERRIDE_ENABLE` [19]; `GPU_ID_OVERRIDE` [23:20]; `MULTI_GPU_PRIM_DISCARD_ENABLE` [24]; `FORCE_EOV_CNTDWN_ENABLE` [25]; `FORCE_EOV_REZ_ENABLE` [26]; `OUT_OF_ORDER_PRIMITIVE_ENABLE` [27]; `OUT_OF_ORDER_WATER_MARK` [30:28]; `SUPERTILE_WALK_ORDER_ALT` [31] |
| 0x28A7C | VGT_DMA_INDEX_TYPE | `INDEX_TYPE` [1:0] (VGT_INDEX_TYPE_MODE); `RDREQ_POLICY` [7:6] (VGT_RDREQ_POLICY); `NOT_EOP` [9]; `MTYPE` [12:11]; `DISABLE_INSTANCE_PACKING` [14]; `TEMPORAL` [16:15]; `SPEC_DATA_READ` [18:17] |
| 0x28A90 | VGT_EVENT_INITIATOR | `EVENT_TYPE` [5:0] (VGT_EVENT_TYPE); `ADDRESS_HI` [26:10]; `EXTENDED_EVENT` [27] |
| 0x28ABC | DB_HTILE_SURFACE | `LINEAR` [0]; `FULL_CACHE` [1]; `RESERVED_FIELD_2` [2]; `RESERVED_FIELD_3` [3]; `RESERVED_FIELD_4` [9:4]; `RESERVED_FIELD_5` [15:10]; `DST_OUTSIDE_ZERO_TO_ONE` [16]; `TC_COMPATIBLE` [17]; `PIPE_ALIGNED` [18]; `VRS_HTILE_ENCODING` [20:19] (VRSHtileEncoding) |
| 0x28AC0 | DB_SRESULTS_COMPARE_STATE0 | `COMPAREFUNC0` [2:0] (CompareFrag); `COMPAREVALUE0` [11:4]; `COMPAREMASK0` [19:12]; `ENABLE0` [24] |
| 0x28AC4 | DB_SRESULTS_COMPARE_STATE1 | `COMPAREFUNC1` [2:0] (CompareFrag); `COMPAREVALUE1` [11:4]; `COMPAREMASK1` [19:12]; `ENABLE1` [24] |
| 0x28BE0 | PA_SC_AA_CONFIG | `MSAA_NUM_SAMPLES` [2:0]; `AA_MASK_CENTROID_DTMN` [4]; `MAX_SAMPLE_DIST` [16:13]; `MSAA_EXPOSED_SAMPLES` [22:20]; `DETAIL_TO_EXPOSED_MODE` [25:24]; `COVERAGE_TO_SHADER_SELECT` [27:26] (CovToShaderSel); `SAMPLE_COVERAGE_ENCODING` [28]; `COVERED_CENTROID_IS_CENTER` [29]; `PS_ITER_SAMPLES` [31:30] |
| 0x28C4C | PA_SC_BINNER_CNTL_2 | `CONTEXT_DONE_EVENTS_PER_BIN` [10:7]; `DISABLE_NOPCEXPORT_BREAKBATCH_CONDITION` [21]; `ENABLE_PING_PONG_BIN_ORDER` [23]; `PING_PONG_BIN_ORDER_FLIP` [25:24] |
| 0x28C50 | PA_SC_NGG_MODE_CNTL | `MAX_DEALLOCS_IN_WAVE` [10:0]; `DISABLE_FPOG_AND_DEALLOC_CONFLICT` [12]; `MAX_FPOVS_IN_WAVE` [23:16] |
| 0x28F00 | CB_MEM0_INFO | `TEMPORAL_FMASK_READ` [8:6]; `TEMPORAL_FMASK_WRITE` [11:9]; `TEMPORAL_COLOR_READ` [14:12]; `TEMPORAL_COLOR_WRITE` [17:15]; `SPECULATIVE_FMASK_READ` [21:20]; `SPECULATIVE_COLOR_READ` [23:22] |
| 0x28F04 | CB_MEM1_INFO | same fields as CB_MEM0_INFO |
| 0x28F08 | CB_MEM2_INFO | same fields as CB_MEM0_INFO |
| 0x28F0C | CB_MEM3_INFO | same fields as CB_MEM0_INFO |
| 0x28F10 | CB_MEM4_INFO | same fields as CB_MEM0_INFO |
| 0x28F14 | CB_MEM5_INFO | same fields as CB_MEM0_INFO |
| 0x28F18 | CB_MEM6_INFO | same fields as CB_MEM0_INFO |
| 0x28F1C | CB_MEM7_INFO | same fields as CB_MEM0_INFO |
| 0x28F20 | CB_COLOR0_INFO | `FORMAT` [4:0] (ColorFormat); `LINEAR_GENERAL` [7]; `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `DISABLE_WA_FOR_PARTIAL_TARGET_MASK_ALL` [19] |
| 0x28F24 | CB_COLOR1_INFO | same fields as CB_COLOR0_INFO |
| 0x28F28 | CB_COLOR2_INFO | same fields as CB_COLOR0_INFO |
| 0x28F2C | CB_COLOR3_INFO | same fields as CB_COLOR0_INFO |
| 0x28F30 | CB_COLOR4_INFO | same fields as CB_COLOR0_INFO |
| 0x28F34 | CB_COLOR5_INFO | same fields as CB_COLOR0_INFO |
| 0x28F38 | CB_COLOR6_INFO | same fields as CB_COLOR0_INFO |
| 0x28F3C | CB_COLOR7_INFO | same fields as CB_COLOR0_INFO |

### User config registers (0x30000 and up, `SET_UCONFIG_REG`)

| Offset | Register | Fields |
|---|---|---|
| 0x300F4 | CP_PIPE_STATS_CONTROL | `SCOPE` [24:23]; `CACHE_POLICY` [26:25] |
| 0x30164 | CP_APPEND_ADDR_HI | `MEM_ADDR_HI` [15:0]; `CS_PS_SEL` [17:16]; `FENCE_SIZE` [18]; `PWS_ENABLE` [19]; `CACHE_POLICY` [26:25]; `SCOPE` [28:27]; `COMMAND` [31:29] |
| 0x301A8 | CP_ME_MC_WADDR_HI | `ME_MC_WADDR_HI` [15:0]; `WRITE_CONFIRM` [17]; `WRITE64` [18]; `SCOPE` [21:20]; `CACHE_POLICY` [23:22]; `VMID` [27:24]; `RINGID` [29:28]; `PRIVILEGE` [31] |
| 0x301B8 | CP_ME_MC_RADDR_HI | `ME_MC_RADDR_HI` [15:0]; `SIZE` [19:16]; `SCOPE` [21:20]; `CACHE_POLICY` [23:22]; `VMID` [27:24]; `PRIVILEGE` [31] |
| 0x301DC | CP_DMA_PFP_CONTROL | `VMID` [3:0]; `TMZ` [4]; `MEMLOG_CLEAR` [10]; `SRC_CACHE_POLICY` [14:13]; `SRC_VOLATLE` [15]; `SRC_SCOPE` [17:16]; `DST_SELECT` [21:20]; `DST_SCOPE` [23:22]; `DST_CACHE_POLICY` [26:25]; `DST_VOLATLE` [27]; `SRC_SELECT` [30:29] |
| 0x301E0 | CP_DMA_ME_CONTROL | same fields as CP_DMA_PFP_CONTROL |
| 0x3023C | CP_SCRATCH_INDEX | `SCRATCH_INDEX` [9:0]; `SCRATCH_INDEX_64BIT_MODE` [31] |
| 0x30354 | CP_EOP_DONE_EVENT_CNTL | `GL2_CLR_CODE` [3:0]; `GL2_MED_CLR` [4]; `GL2_FAST_CLR` [5]; `GL2_CLR_UNCOMP` [6]; `SCOPE` [8:7]; `GCR_CNTL` [24:12]; `CACHE_POLICY` [26:25]; `EOP_VOLATILE` [27]; `EXECUTE` [29:28]; `GLK_INV` [30]; `PWS_ENABLE` [31] |
| 0x30500 | RLC_GPM_PERF_COUNT_0 | `FEATURE_SEL` [3:0]; `SE_INDEX` [7:4]; `SA_INDEX` [11:8]; `WGP_INDEX` [15:12]; `EVENT_SEL` [17:16]; `UNUSED` [19:18]; `ENABLE` [20] |
| 0x30504 | RLC_GPM_PERF_COUNT_1 | same fields as RLC_GPM_PERF_COUNT_0 |
| 0x3097C | GE_STEREO_CNTL | `RT_SLICE` [2:0]; `VIEWPORT` [6:3]; `FSR_SELECT` [7]; `EN_STEREO` [8] |
| 0x31100 | SPI_CONFIG_CNTL | `GPR_WRITE_PRIORITY` [20:0]; `EXP_PRIORITY_ORDER` [23:21]; `ALLOC_ARB_LRU_ENA` [28]; `EXP_ARB_LRU_ENA` [29]; `PS_PKR_PRIORITY_CNTL` [31:30] |
| 0x31104 | SPI_CONFIG_CNTL_1 | `INTERP_ONE_PRIM_PER_ROW` [0]; `PS_GROUP_TIMEOUT_MODE` [8]; `OREO_EXPALLOC_STALL` [9]; `LBPW_CU_CHK_CNT` [13:10]; `CSC_PWR_SAVE_DISABLE` [14]; `CSG_PWR_SAVE_DISABLE` [15]; `EN_USER_ACCUM` [21]; `SA_SCREEN_MAP` [22]; `PS_GROUP_TIMEOUT` [31:23] |
| 0x31108 | SPI_CONFIG_CNTL_2 | `CONTEXT_SAVE_WAIT_GDS_REQUEST_CYCLE_OVHD` [3:0]; `CONTEXT_SAVE_WAIT_GDS_GRANT_CYCLE_OVHD` [7:4]; `PWS_CSG_WAIT_DISABLE` [8]; `PWS_HS_WAIT_DISABLE` [9]; `PWS_GS_WAIT_DISABLE` [10]; `PWS_PS_WAIT_DISABLE` [11]; `CSC_HALT_ACK_DELAY` [16:12]; `SPP_TIMEOUT_CTR` [20:17]; `PC_CONTEXT_DONE_SYNC_ENABLE` [21]; `NGG_VS_SYNC` [22]; `DI_BCD_ENABLE` [23]; `WCT_FORCE_CONFLICT` [24]; `USE_PARAM_EXP_BUF` [26] |
| 0x3111C | SPI_ATTRIBUTE_RING_SIZE | `MEM_SIZE` [7:0]; `FILL_CTRL` [15:14]; `GL1_PERF_COUNTER_DISABLE` [22]; `CMM_USE_POLICY` [26:24]; `SPECULATIVE_DATA_READ` [28:27]; `CMM_SCOPE` [30:29] |
| 0x31128 | SPI_GRP_LAUNCH_GUARANTEE_ENABLE | `ENABLE` [0]; `HS_ASSIST_EN` [1]; `GS_ASSIST_EN` [2]; `MRT_ASSIST_EN` [3]; `CS_GLG_DISABLE` [4]; `GFX_NUM_LOCK_WGP` [7:5]; `CS_NUM_LOCK_WGP` [10:8]; `LOCK_PERIOD` [14:11]; `LOCK_MAINT_COUNT` [17:15]; `RELAUNCH_GLG_DISABLE` [18] |
| 0x3121C | GE_PRIM_RING_SIZE | `MEM_SIZE` [10:0]; `SCOPE` [17:16]; `PAF_TEMPORAL` [20:18]; `PAB_TEMPORAL` [23:21]; `SPEC_DATA_READ` [25:24]; `FORCE_SE_SCOPE` [26]; `PAB_NOFILL` [27]; `PAB_CSB_TEMPORAL` [30:28] |
| 0x36100 | GRBM_PERFCOUNTER0_SELECT | `PERF_SEL` [5:0]; `SC_CLEAN_USER_DEFINED_MASK` [9]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `VX_BUSY_USER_DEFINED_MASK` [13]; `SX_BUSY_USER_DEFINED_MASK` [14]; `SPI_BUSY_USER_DEFINED_MASK` [16]; `SC_BUSY_USER_DEFINED_MASK` [17]; `PA_BUSY_USER_DEFINED_MASK` [18]; `GRBM_BUSY_USER_DEFINED_MASK` [19]; `DB_BUSY_USER_DEFINED_MASK` [20]; `CB_BUSY_USER_DEFINED_MASK` [21]; `CP_BUSY_USER_DEFINED_MASK` [22]; `GDS_BUSY_USER_DEFINED_MASK` [24]; `BCI_BUSY_USER_DEFINED_MASK` [25]; `RLC_BUSY_USER_DEFINED_MASK` [26]; `VMW_BUSY_USER_DEFINED_MASK` [27]; `GE_BUSY_USER_DEFINED_MASK` [28]; `UTCL2_BUSY_USER_DEFINED_MASK` [29]; `EA_BUSY_USER_DEFINED_MASK` [30]; `CANE_BUSY_USER_DEFINED_MASK` [31] |
| 0x36104 | GRBM_PERFCOUNTER1_SELECT | same fields as GRBM_PERFCOUNTER0_SELECT |
| 0x36134 | GRBM_PERFCOUNTER0_SELECT_HI | `UTCL1_BUSY_USER_DEFINED_MASK` [1]; `GL2CC_BUSY_USER_DEFINED_MASK` [2]; `SDMA_BUSY_USER_DEFINED_MASK` [3]; `CH_BUSY_USER_DEFINED_MASK` [4]; `PMM_BUSY_USER_DEFINED_MASK` [6]; `GL1CC_BUSY_USER_DEFINED_MASK` [8]; `GL1XCC_BUSY_USER_DEFINED_MASK` [9]; `PC_BUSY_USER_DEFINED_MASK` [10]; `EA_STAT_LINK_BUSY_USER_DEFINED_MASK` [13]; `RTS_BUSY_USER_DEFINED_MASK` [14]; `SWC_BUSY_USER_DEFINED_MASK` [15]; `CANE_STAT_LINK_BUSY_USER_DEFINED_MASK` [16] |
| 0x36138 | GRBM_PERFCOUNTER1_SELECT_HI | same fields as GRBM_PERFCOUNTER0_SELECT_HI |
| 0x36290 | GE1_PERFCOUNTER0_SELECT | `PERF_SEL0` [9:0]; `PERF_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x36294 | GE1_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `CNTR_MODE3` [27:24]; `CNTR_MODE2` [31:28] |
| 0x36298 | GE1_PERFCOUNTER1_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x3629C | GE1_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362A0 | GE1_PERFCOUNTER2_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362A4 | GE1_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362A8 | GE1_PERFCOUNTER3_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362AC | GE1_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362B0 | GE2_DIST_PERFCOUNTER0_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362B4 | GE2_DIST_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362B8 | GE2_DIST_PERFCOUNTER1_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362BC | GE2_DIST_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362C0 | GE2_DIST_PERFCOUNTER2_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362C4 | GE2_DIST_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362C8 | GE2_DIST_PERFCOUNTER3_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362CC | GE2_DIST_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362D0 | GE2_SE_PERFCOUNTER0_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362D4 | GE2_SE_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362D8 | GE2_SE_PERFCOUNTER1_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362DC | GE2_SE_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362E0 | GE2_SE_PERFCOUNTER2_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362E4 | GE2_SE_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x362E8 | GE2_SE_PERFCOUNTER3_SELECT | same fields as GE1_PERFCOUNTER0_SELECT |
| 0x362EC | GE2_SE_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x363E0 | GRBMH_PERFCOUNTER0_SELECT | `PERF_SEL` [5:0]; `GL1CC_BUSY_USER_DEFINED_MASK` [6]; `GL1XCC_BUSY_USER_DEFINED_MASK` [7]; `SQG_BUSY_USER_DEFINED_MASK` [8]; `SC_CLEAN_USER_DEFINED_MASK` [9]; `DB_CLEAN_USER_DEFINED_MASK` [11]; `CB_CLEAN_USER_DEFINED_MASK` [12]; `VX_BUSY_USER_DEFINED_MASK` [13]; `SX_BUSY_USER_DEFINED_MASK` [14]; `GL2C_BUSY_USER_DEFINED_MASK` [15]; `SPI_BUSY_USER_DEFINED_MASK` [16]; `SC_BUSY_USER_DEFINED_MASK` [17]; `PA_BUSY_USER_DEFINED_MASK` [18]; `GL2A_BUSY_USER_DEFINED_MASK` [19]; `DB_BUSY_USER_DEFINED_MASK` [20]; `CB_BUSY_USER_DEFINED_MASK` [21]; `PC_BUSY_USER_DEFINED_MASK` [22]; `EA_LINK_BUSY_USER_DEFINED_MASK` [23]; `GL1A_BUSY_USER_DEFINED_MASK` [24]; `BCI_BUSY_USER_DEFINED_MASK` [25]; `RLC_BUSY_USER_DEFINED_MASK` [26]; `VMW_BUSY_USER_DEFINED_MASK` [27]; `GE_BUSY_USER_DEFINED_MASK` [28]; `UTCL1_BUSY_USER_DEFINED_MASK` [29]; `EA_BUSY_USER_DEFINED_MASK` [30] |
| 0x363E4 | GRBMH_PERFCOUNTER1_SELECT | same fields as GRBMH_PERFCOUNTER0_SELECT |
| 0x36400 | PA_SU_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x36404 | PA_SU_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36408 | PA_SU_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3640C | PA_SU_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36410 | PA_SU_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36414 | PA_SU_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36418 | PA_SU_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3641C | PA_SU_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36500 | PA_SC_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36504 | PA_SC_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36600 | SPI_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36604 | SPI_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36608 | SPI_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3660C | SPI_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36610 | SPI_PERFCOUNTER4_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36614 | SPI_PERFCOUNTER5_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36618 | SPI_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3661C | SPI_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36620 | SPI_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36624 | SPI_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36628 | SPI_PERFCOUNTER4_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3662C | SPI_PERFCOUNTER5_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36640 | PC_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36644 | PC_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36648 | PC_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3664C | PC_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36650 | PC_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36654 | PC_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36658 | PC_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3665C | PC_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36700 | SQ_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `SPM_MODE` [23:20]; `CNTR_MODE0` [31:28] |
| 0x36704 | SQ_PERFCOUNTER1_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36708 | SQ_PERFCOUNTER2_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x3670C | SQ_PERFCOUNTER3_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36710 | SQ_PERFCOUNTER4_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36714 | SQ_PERFCOUNTER5_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36718 | SQ_PERFCOUNTER6_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x3671C | SQ_PERFCOUNTER7_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36720 | SQ_PERFCOUNTER8_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36724 | SQ_PERFCOUNTER9_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36728 | SQ_PERFCOUNTER10_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x3672C | SQ_PERFCOUNTER11_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36730 | SQ_PERFCOUNTER12_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36734 | SQ_PERFCOUNTER13_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36738 | SQ_PERFCOUNTER14_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x3673C | SQ_PERFCOUNTER15_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36740 | SQG_PERFCOUNTER0_SELECT | `PERF_SEL` [8:0]; `SPM_MODE` [23:20]; `CNTR_MODE0` [31:28] |
| 0x36744 | SQG_PERFCOUNTER1_SELECT | same fields as SQG_PERFCOUNTER0_SELECT |
| 0x36748 | SQG_PERFCOUNTER2_SELECT | same fields as SQG_PERFCOUNTER0_SELECT |
| 0x3674C | SQG_PERFCOUNTER3_SELECT | same fields as SQG_PERFCOUNTER0_SELECT |
| 0x36750 | SQG_PERFCOUNTER4_SELECT | same fields as SQG_PERFCOUNTER0_SELECT |
| 0x36754 | SQG_PERFCOUNTER5_SELECT | same fields as SQG_PERFCOUNTER0_SELECT |
| 0x36758 | SQG_PERFCOUNTER6_SELECT | same fields as SQG_PERFCOUNTER0_SELECT |
| 0x3675C | SQG_PERFCOUNTER7_SELECT | same fields as SQG_PERFCOUNTER0_SELECT |
| 0x36760 | SQG_PERFCOUNTER_CTRL | `PS_EN` [0]; `VS_EN` [1]; `GS_EN` [2] (VGT_STAGES_GS_EN); `ES_EN` [3]; `HS_EN` [4] (VGT_STAGES_HS_EN); `LS_EN` [5]; `CS_EN` [6]; `DISABLE_ME0PIPE0_PERF` [14]; `DISABLE_ME0PIPE1_PERF` [15]; `DISABLE_ME1PIPE0_PERF` [16]; `DISABLE_ME1PIPE1_PERF` [17]; `DISABLE_ME1PIPE2_PERF` [18]; `DISABLE_ME1PIPE3_PERF` [19]; `POLL_BEFORE_PERF_READ` [31] |
| 0x36780 | SQ_PERFCOUNTER_CTRL | `PS_EN` [0]; `VS_EN` [1]; `GS_EN` [2] (VGT_STAGES_GS_EN); `ES_EN` [3]; `HS_EN` [4] (VGT_STAGES_HS_EN); `LS_EN` [5]; `CS_EN` [6]; `DISABLE_ME0PIPE0_PERF` [14]; `DISABLE_ME0PIPE1_PERF` [15]; `DISABLE_ME1PIPE0_PERF` [16]; `DISABLE_ME1PIPE1_PERF` [17]; `DISABLE_ME1PIPE2_PERF` [18]; `DISABLE_ME1PIPE3_PERF` [19] |
| 0x367B0 | SQ_THREAD_TRACE_CTRL | `MODE` [1:0]; `GL1_PERF_EN` [3]; `INTERRUPT_EN` [4]; `DOUBLE_BUFFER` [5]; `HIWATER` [8:6]; `REG_AT_HWM` [10:9]; `SPI_STALL_EN` [11]; `SQ_STALL_EN` [12]; `STALL_ALL_SIMDS` [13]; `UTIL_TIMER` [14]; `WAVESTART_MODE` [16:15]; `SYNC_COUNT_MARKERS` [18]; `SYNC_COUNT_DRAWS` [19]; `LOWATER_OFFSET` [22:20]; `GL1_PREFETCH_PAGE` [26:23]; `AUTO_FLUSH_PADDING_DIS` [28]; `AUTO_FLUSH_MODE` [29]; `NCP_REG_TOKEN_EN` [30]; `DRAW_EVENT_EN` [31] |
| 0x367B4 | SQ_THREAD_TRACE_MASK | `SIMD_SEL` [1:0]; `WGP_SEL` [7:4]; `SA_SEL` [9]; `WTYPE_INCLUDE` [16:10]; `EXCLUDE_NONDETAIL_SHADERDATA` [17]; `EXCLUDE_NONDETAIL_WAVESTART_EXT` [18]; `EXCLUDE_NONDETAIL_ALLOC` [19]; `SIMD_POWER` [20]; `SIMD_POWER_FREQ` [21] |
| 0x367B8 | SQ_THREAD_TRACE_TOKEN_MASK | `TOKEN_EXCLUDE` [11:0] (ThreadTraceTokenExclude); `TTRACE_EXEC` [12]; `BOP_EVENTS_TOKEN_INCLUDE` [13]; `EXCLUDE_BARRIER_WAIT` [14]; `EXCLUDE_ALUEXEC5` [15]; `REG_INCLUDE` [23:16] (ThreadTraceRegInclude); `INST_EXCLUDE` [25:24]; `REG_EXCLUDE` [28:26]; `REG_DETAIL_ALL` [31] |
| 0x367EC | SQ_THREAD_TRACE_FINISH_DONE_DEBUG | `GFX0` [9:0]; `EXP0` [15:10]; `GFX1` [25:16]; `EXP1` [31:26] |
| 0x36880 | GC_EA_SE_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36884 | GC_EA_SE_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36888 | GC_EA_SE_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [31:28] |
| 0x36900 | SX_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36904 | SX_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36908 | SX_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3690C | SX_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36910 | SX_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36914 | SX_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36918 | SX_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3691C | SX_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36E00 | GL2C_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E04 | GL2C_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `CNTR_MODE2` [27:24]; `CNTR_MODE3` [31:28] |
| 0x36E08 | GL2C_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E0C | GL2C_PERFCOUNTER1_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E10 | GL2C_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E14 | GL2C_PERFCOUNTER2_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E18 | GL2C_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E1C | GL2C_PERFCOUNTER3_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E40 | GL2A_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E44 | GL2A_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E48 | GL2A_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E4C | GL2A_PERFCOUNTER1_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E50 | GL2A_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E54 | GL2A_PERFCOUNTER2_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E58 | GL2A_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E5C | GL2A_PERFCOUNTER3_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E80 | GL1C_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E84 | GL1C_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E88 | GL1C_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E8C | GL1C_PERFCOUNTER1_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E90 | GL1C_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E94 | GL1C_PERFCOUNTER2_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E98 | GL1C_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E9C | GL1C_PERFCOUNTER3_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36F00 | CHC_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36F04 | CHC_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36F08 | CHC_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36F0C | CHC_PERFCOUNTER1_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36F10 | CHC_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36F14 | CHC_PERFCOUNTER2_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36F18 | CHC_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36F1C | CHC_PERFCOUNTER3_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37004 | CB_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37008 | CB_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3700C | CB_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [31:28] |
| 0x37010 | CB_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [31:28] |
| 0x37014 | CB_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [31:28] |
| 0x37100 | DB_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37104 | DB_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37108 | DB_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3710C | DB_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37110 | DB_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37114 | DB_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37118 | DB_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3711C | DB_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37218 | RLC_SPM_SEGMENT_THRESHOLD | `NUM_SEGMENT_THRESHOLD` [15:0] |
| 0x37220 | RLC_SPM_GLOBAL_MUXSEL_ADDR | `ADDR` [10:0] |
| 0x37228 | RLC_SPM_SE_MUXSEL_ADDR | `ADDR` [10:0] |
| 0x37248 | RLC_SPM_STATUS | `CTL_BUSY` [0]; `SPM_RSPM_REG_BUSY` [1]; `SPM_RSPM_IO_BUSY` [3]; `SE_RSPM_IO_BUSY` [11:4]; `RESERVED_15` [15]; `FSM_MASTER_STATE` [19:16]; `FSM_MEMORY_STATE` [23:20]; `CTL_REQ_STATE` [25:24]; `CTL_RET_STATE` [26] |
| 0x37294 | RLC_SPM_RSPM_CMD_ACK | `SE0_ACK` [0]; `SE1_ACK` [1]; `SE2_ACK` [2]; `SE3_ACK` [3]; `SPM_ACK` [16] |
| 0x37580 | GCR_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37584 | GCR_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37588 | GCR_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3758C | GCR_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37700 | GL1A_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37704 | GL1A_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37708 | GL1A_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3770C | GL1A_PERFCOUNTER1_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37710 | GL1A_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37714 | GL1A_PERFCOUNTER2_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37718 | GL1A_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3771C | GL1A_PERFCOUNTER3_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37780 | CHA_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37784 | CHA_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37788 | CHA_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3778C | CHA_PERFCOUNTER1_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37790 | CHA_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37794 | CHA_PERFCOUNTER2_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37798 | CHA_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3779C | CHA_PERFCOUNTER3_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |

## Registers removed in GFX13

| GFX12 offset | Register |
|---|---|
| 0x08204 | CP_CPC_DEBUG_DATA |
| 0x280F8 | SC_MEM_TEMPORAL |
| 0x280FC | SC_MEM_SPEC_READ |
| 0x28364 | CP_CP_PIPEID |
| 0x28368 | CP_CP_VMID |
| 0x283D0 | PA_SC_VRS_OVERRIDE_CNTL |
| 0x283D4 | PA_SC_VRS_RATE_FEEDBACK_BASE |
| 0x283D8 | PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x283DC | PA_SC_VRS_RATE_FEEDBACK_SIZE_XY |
| 0x283E0 | PA_SC_VRS_INFO |
| 0x283F0 | PA_SC_VRS_RATE_BASE |
| 0x283F4 | PA_SC_VRS_RATE_BASE_EXT |
| 0x283F8 | PA_SC_VRS_RATE_SIZE_XY |
| 0x28B94 | PA_SC_HIZ_INFO |
| 0x28B98 | PA_SC_HIS_INFO |
| 0x28B9C | PA_SC_HIZ_BASE |
| 0x28BA0 | PA_SC_HIZ_BASE_EXT |
| 0x28BA4 | PA_SC_HIZ_SIZE_XY |
| 0x28BA8 | PA_SC_HIS_BASE |
| 0x28BAC | PA_SC_HIS_BASE_EXT |
| 0x28BB0 | PA_SC_HIS_SIZE_XY |
| 0x28BBC | PA_SC_HISZ_CONTROL |
| 0x28BC0 | PA_SC_HISZ_RENDER_OVERRIDE |
| 0x30980 | GE_USER_VGPR_EN |
| 0x34980 | GC_EA_CPWD_PERFCOUNTER0_LO |
| 0x34984 | GC_EA_CPWD_PERFCOUNTER0_HI |
| 0x34988 | GC_EA_CPWD_PERFCOUNTER1_LO |
| 0x3498C | GC_EA_CPWD_PERFCOUNTER1_HI |
| 0x34B00 | TA_PERFCOUNTER0_LO |
| 0x34B04 | TA_PERFCOUNTER0_HI |
| 0x34B08 | TA_PERFCOUNTER1_LO |
| 0x34B0C | TA_PERFCOUNTER1_HI |
| 0x34C00 | TD_PERFCOUNTER0_LO |
| 0x34C04 | TD_PERFCOUNTER0_HI |
| 0x34C08 | TD_PERFCOUNTER1_LO |
| 0x34C0C | TD_PERFCOUNTER1_HI |
| 0x34D00 | TCP_PERFCOUNTER0_LO |
| 0x34D04 | TCP_PERFCOUNTER0_HI |
| 0x34D08 | TCP_PERFCOUNTER1_LO |
| 0x34D0C | TCP_PERFCOUNTER1_HI |
| 0x34D10 | TCP_PERFCOUNTER2_LO |
| 0x34D14 | TCP_PERFCOUNTER2_HI |
| 0x34D18 | TCP_PERFCOUNTER3_LO |
| 0x34D1C | TCP_PERFCOUNTER3_HI |
| 0x34D20 | TCP_PERFCOUNTER_FILTER |
| 0x34D24 | TCP_PERFCOUNTER_FILTER2 |
| 0x34D28 | TCP_PERFCOUNTER_FILTER_EN |
| 0x34EA0 | GL1XC_PERFCOUNTER0_LO |
| 0x34EA4 | GL1XC_PERFCOUNTER0_HI |
| 0x34EA8 | GL1XC_PERFCOUNTER1_LO |
| 0x34EAC | GL1XC_PERFCOUNTER1_HI |
| 0x34EB0 | GL1XC_PERFCOUNTER2_LO |
| 0x34EB4 | GL1XC_PERFCOUNTER2_HI |
| 0x34EB8 | GL1XC_PERFCOUNTER3_LO |
| 0x34EBC | GL1XC_PERFCOUNTER3_HI |
| 0x35300 | RMI_PERFCOUNTER0_LO |
| 0x35304 | RMI_PERFCOUNTER0_HI |
| 0x35308 | RMI_PERFCOUNTER1_LO |
| 0x3530C | RMI_PERFCOUNTER1_HI |
| 0x35310 | RMI_PERFCOUNTER2_LO |
| 0x35314 | RMI_PERFCOUNTER2_HI |
| 0x35318 | RMI_PERFCOUNTER3_LO |
| 0x3531C | RMI_PERFCOUNTER3_HI |
| 0x35600 | PA_PH_PERFCOUNTER0_LO |
| 0x35604 | PA_PH_PERFCOUNTER0_HI |
| 0x35608 | PA_PH_PERFCOUNTER1_LO |
| 0x3560C | PA_PH_PERFCOUNTER1_HI |
| 0x35610 | PA_PH_PERFCOUNTER2_LO |
| 0x35614 | PA_PH_PERFCOUNTER2_HI |
| 0x35618 | PA_PH_PERFCOUNTER3_LO |
| 0x3561C | PA_PH_PERFCOUNTER3_HI |
| 0x35620 | PA_PH_PERFCOUNTER4_LO |
| 0x35624 | PA_PH_PERFCOUNTER4_HI |
| 0x35628 | PA_PH_PERFCOUNTER5_LO |
| 0x3562C | PA_PH_PERFCOUNTER5_HI |
| 0x35630 | PA_PH_PERFCOUNTER6_LO |
| 0x35634 | PA_PH_PERFCOUNTER6_HI |
| 0x35638 | PA_PH_PERFCOUNTER7_LO |
| 0x3563C | PA_PH_PERFCOUNTER7_HI |
| 0x35720 | GL1XA_PERFCOUNTER0_LO |
| 0x35724 | GL1XA_PERFCOUNTER0_HI |
| 0x35728 | GL1XA_PERFCOUNTER1_LO |
| 0x3572C | GL1XA_PERFCOUNTER1_HI |
| 0x35730 | GL1XA_PERFCOUNTER2_LO |
| 0x35734 | GL1XA_PERFCOUNTER2_HI |
| 0x35738 | GL1XA_PERFCOUNTER3_LO |
| 0x3573C | GL1XA_PERFCOUNTER3_HI |
| 0x35980 | SDMA0_PERFCNT_PERFCOUNTER_LO |
| 0x35984 | SDMA0_PERFCNT_PERFCOUNTER_HI |
| 0x35988 | SDMA0_PERFCOUNTER0_LO |
| 0x3598C | SDMA0_PERFCOUNTER0_HI |
| 0x35990 | SDMA0_PERFCOUNTER1_LO |
| 0x35994 | SDMA0_PERFCOUNTER1_HI |
| 0x359B0 | SDMA1_PERFCNT_PERFCOUNTER_LO |
| 0x359B4 | SDMA1_PERFCNT_PERFCOUNTER_HI |
| 0x359B8 | SDMA1_PERFCOUNTER0_LO |
| 0x359BC | SDMA1_PERFCOUNTER0_HI |
| 0x359C0 | SDMA1_PERFCOUNTER1_LO |
| 0x359C4 | SDMA1_PERFCOUNTER1_HI |
| 0x36020 | CP_CP_PERFMON_CNTL |
| 0x36800 | GC_EA_CPWD_PERFCOUNTER0_SELECT |
| 0x36804 | GC_EA_CPWD_PERFCOUNTER0_SELECT1 |
| 0x36808 | GC_EA_CPWD_PERFCOUNTER1_SELECT |
| 0x36B00 | TA_PERFCOUNTER0_SELECT |
| 0x36B04 | TA_PERFCOUNTER0_SELECT1 |
| 0x36B08 | TA_PERFCOUNTER1_SELECT |
| 0x36C00 | TD_PERFCOUNTER0_SELECT |
| 0x36C04 | TD_PERFCOUNTER0_SELECT1 |
| 0x36C08 | TD_PERFCOUNTER1_SELECT |
| 0x36D00 | TCP_PERFCOUNTER0_SELECT |
| 0x36D04 | TCP_PERFCOUNTER0_SELECT1 |
| 0x36D08 | TCP_PERFCOUNTER1_SELECT |
| 0x36D0C | TCP_PERFCOUNTER1_SELECT1 |
| 0x36D10 | TCP_PERFCOUNTER2_SELECT |
| 0x36D14 | TCP_PERFCOUNTER3_SELECT |
| 0x36EA0 | GL1XC_PERFCOUNTER0_SELECT |
| 0x36EA4 | GL1XC_PERFCOUNTER0_SELECT1 |
| 0x36EA8 | GL1XC_PERFCOUNTER1_SELECT |
| 0x36EAC | GL1XC_PERFCOUNTER1_SELECT1 |
| 0x36EB0 | GL1XC_PERFCOUNTER2_SELECT |
| 0x36EB4 | GL1XC_PERFCOUNTER2_SELECT1 |
| 0x36EB8 | GL1XC_PERFCOUNTER3_SELECT |
| 0x36EBC | GL1XC_PERFCOUNTER3_SELECT1 |
| 0x37248 | RLC_SPM_ACCUM_DATARAM_ADDR |
| 0x3724C | RLC_SPM_ACCUM_DATARAM_DATA |
| 0x37250 | RLC_SPM_ACCUM_SWA_DATARAM_ADDR |
| 0x37254 | RLC_SPM_ACCUM_SWA_DATARAM_DATA |
| 0x37258 | RLC_SPM_ACCUM_CTRLRAM_ADDR |
| 0x3725C | RLC_SPM_ACCUM_CTRLRAM_DATA |
| 0x37260 | RLC_SPM_ACCUM_CTRLRAM_ADDR_OFFSET |
| 0x37264 | RLC_SPM_ACCUM_STATUS |
| 0x37268 | RLC_SPM_ACCUM_CTRL |
| 0x3726C | RLC_SPM_ACCUM_MODE |
| 0x37270 | RLC_SPM_ACCUM_THRESHOLD |
| 0x37274 | RLC_SPM_ACCUM_SAMPLES_REQUESTED |
| 0x37278 | RLC_SPM_ACCUM_DATARAM_WRCOUNT |
| 0x3727C | RLC_SPM_ACCUM_DATARAM_32BITCNTRS_REGIONS |
| 0x37300 | RLC_PERFMON_CNTL |
| 0x37400 | RMI_PERFCOUNTER0_SELECT |
| 0x37404 | RMI_PERFCOUNTER0_SELECT1 |
| 0x37408 | RMI_PERFCOUNTER1_SELECT |
| 0x3740C | RMI_PERFCOUNTER2_SELECT |
| 0x37410 | RMI_PERFCOUNTER2_SELECT1 |
| 0x37414 | RMI_PERFCOUNTER3_SELECT |
| 0x37418 | RMI_PERF_COUNTER_CNTL |
| 0x37600 | PA_PH_PERFCOUNTER0_SELECT |
| 0x37604 | PA_PH_PERFCOUNTER0_SELECT1 |
| 0x37608 | PA_PH_PERFCOUNTER1_SELECT |
| 0x3760C | PA_PH_PERFCOUNTER2_SELECT |
| 0x37610 | PA_PH_PERFCOUNTER3_SELECT |
| 0x37614 | PA_PH_PERFCOUNTER4_SELECT |
| 0x37618 | PA_PH_PERFCOUNTER5_SELECT |
| 0x3761C | PA_PH_PERFCOUNTER6_SELECT |
| 0x37620 | PA_PH_PERFCOUNTER7_SELECT |
| 0x37640 | PA_PH_PERFCOUNTER1_SELECT1 |
| 0x37644 | PA_PH_PERFCOUNTER2_SELECT1 |
| 0x37648 | PA_PH_PERFCOUNTER3_SELECT1 |
| 0x37720 | GL1XA_PERFCOUNTER0_SELECT |
| 0x37724 | GL1XA_PERFCOUNTER0_SELECT1 |
| 0x37728 | GL1XA_PERFCOUNTER1_SELECT |
| 0x3772C | GL1XA_PERFCOUNTER1_SELECT1 |
| 0x37730 | GL1XA_PERFCOUNTER2_SELECT |
| 0x37734 | GL1XA_PERFCOUNTER2_SELECT1 |
| 0x37738 | GL1XA_PERFCOUNTER3_SELECT |
| 0x3773C | GL1XA_PERFCOUNTER3_SELECT1 |
| 0x37880 | SDMA0_PERFCNT_PERFCOUNTER0_CFG |
| 0x37884 | SDMA0_PERFCNT_PERFCOUNTER1_CFG |
| 0x37888 | SDMA0_PERFCNT_PERFCOUNTER_RSLT_CNTL |
| 0x3788C | SDMA0_PERFCNT_MISC_CNTL |
| 0x37890 | SDMA0_PERFCOUNTER0_SELECT |
| 0x37894 | SDMA0_PERFCOUNTER0_SELECT1 |
| 0x37898 | SDMA0_PERFCOUNTER1_SELECT |
| 0x3789C | SDMA0_PERFCOUNTER1_SELECT1 |
| 0x378B0 | SDMA1_PERFCNT_PERFCOUNTER0_CFG |
| 0x378B4 | SDMA1_PERFCNT_PERFCOUNTER1_CFG |
| 0x378B8 | SDMA1_PERFCNT_PERFCOUNTER_RSLT_CNTL |
| 0x378BC | SDMA1_PERFCNT_MISC_CNTL |
| 0x378C0 | SDMA1_PERFCOUNTER0_SELECT |
| 0x378C4 | SDMA1_PERFCOUNTER0_SELECT1 |
| 0x378C8 | SDMA1_PERFCOUNTER1_SELECT |
| 0x378CC | SDMA1_PERFCOUNTER1_SELECT1 |

## Enumerations (GFX13 values)

| Enumeration | Values |
|---|---|
| BlendOp | 0 = `BLEND_ZERO`; 1 = `BLEND_ONE`; 2 = `BLEND_SRC_COLOR`; 3 = `BLEND_ONE_MINUS_SRC_COLOR`; 4 = `BLEND_SRC_ALPHA`; 5 = `BLEND_ONE_MINUS_SRC_ALPHA`; 6 = `BLEND_DST_ALPHA`; 7 = `BLEND_ONE_MINUS_DST_ALPHA`; 8 = `BLEND_DST_COLOR`; 9 = `BLEND_ONE_MINUS_DST_COLOR`; 10 = `BLEND_SRC_ALPHA_SATURATE`; 11 = `BLEND_BOTH_SRC_ALPHA`; 12 = `BLEND_BOTH_INV_SRC_ALPHA`; 13 = `BLEND_CONSTANT_COLOR`; 14 = `BLEND_ONE_MINUS_CONSTANT_COLOR`; 15 = `BLEND_SRC1_COLOR`; 16 = `BLEND_INV_SRC1_COLOR`; 17 = `BLEND_SRC1_ALPHA`; 18 = `BLEND_INV_SRC1_ALPHA`; 19 = `BLEND_CONSTANT_ALPHA`; 20 = `BLEND_ONE_MINUS_CONSTANT_ALPHA` |
| CBMode | 0 = `CB_DISABLE`; 1 = `CB_NORMAL`; 2 = `CB_ELIMINATE_FAST_CLEAR`; 3 = `CB_RESOLVE`; 4 = `CB_RENDER_FAST_CLEAR`; 5 = `CB_FMASK_DECOMPRESS`; 6 = `CB_DCC_DECOMPRESS`; 7 = `CB_RESERVED` |
| CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE | 0 = `MAX_BLOCK_SIZE_64B`; 1 = `MAX_BLOCK_SIZE_128B`; 2 = `MAX_BLOCK_SIZE_256B` |
| CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE | 0 = `MIN_BLOCK_SIZE_32B`; 1 = `MIN_BLOCK_SIZE_64B` |
| CP_PERFMON_ENABLE_MODE | 0 = `CP_PERFMON_ENABLE_MODE_ALWAYS_COUNT`; 1 = `CP_PERFMON_ENABLE_MODE_RESERVED_1`; 2 = `CP_PERFMON_ENABLE_MODE_COUNT_CONTEXT_TRUE`; 3 = `CP_PERFMON_ENABLE_MODE_COUNT_CONTEXT_FALSE` |
| CP_PERFMON_STATE | 0 = `CP_PERFMON_STATE_DISABLE_AND_RESET`; 1 = `CP_PERFMON_STATE_START_COUNTING`; 2 = `CP_PERFMON_STATE_STOP_COUNTING`; 3 = `CP_PERFMON_STATE_RESERVED_3`; 4 = `CP_PERFMON_STATE_DISABLE_AND_RESET_PHANTOM`; 5 = `CP_PERFMON_STATE_COUNT_AND_DUMP_PHANTOM` |
| ColorFormat | 0 = `COLOR_INVALID`; 1 = `COLOR_8`; 2 = `COLOR_16`; 3 = `COLOR_8_8`; 4 = `COLOR_32`; 5 = `COLOR_16_16`; 6 = `COLOR_10_11_11`; 7 = `COLOR_11_11_10`; 8 = `COLOR_10_10_10_2`; 9 = `COLOR_2_10_10_10`; 10 = `COLOR_8_8_8_8`; 11 = `COLOR_32_32`; 12 = `COLOR_16_16_16_16`; 14 = `COLOR_32_32_32_32`; 16 = `COLOR_5_6_5`; 17 = `COLOR_1_5_5_5`; 18 = `COLOR_5_5_5_1`; 19 = `COLOR_4_4_4_4`; 20 = `COLOR_8_24`; 21 = `COLOR_24_8`; 22 = `COLOR_X24_8_32_FLOAT`; 24 = `COLOR_5_9_9_9` |
| CombFunc | 0 = `COMB_DST_PLUS_SRC`; 1 = `COMB_SRC_MINUS_DST`; 2 = `COMB_MIN_DST_SRC`; 3 = `COMB_MAX_DST_SRC`; 4 = `COMB_DST_MINUS_SRC` |
| CompareFrag | 0 = `FRAG_NEVER`; 1 = `FRAG_LESS`; 2 = `FRAG_EQUAL`; 3 = `FRAG_LEQUAL`; 4 = `FRAG_GREATER`; 5 = `FRAG_NOTEQUAL`; 6 = `FRAG_GEQUAL`; 7 = `FRAG_ALWAYS` |
| ConservativeZExport | 0 = `EXPORT_ANY_Z`; 1 = `EXPORT_LESS_THAN_Z`; 2 = `EXPORT_GREATER_THAN_Z`; 3 = `EXPORT_RESERVED` |
| CovToShaderSel | 0 = `INPUT_COVERAGE`; 1 = `INPUT_INNER_COVERAGE`; 2 = `INPUT_DEPTH_COVERAGE`; 3 = `RAW` |
| DbPRTFaultBehavior | 0 = `FAULT_ZERO`; 1 = `FAULT_ONE`; 2 = `FAULT_FAIL`; 3 = `FAULT_PASS` |
| DbPSLControl | 0 = `PSLC_AUTO`; 1 = `PSLC_ON_HANG_ONLY`; 2 = `PSLC_ASAP`; 3 = `PSLC_COUNTDOWN` |
| EXCP_EN | 1 = `INVALID`; 2 = `INPUT_DENORMAL`; 4 = `DIVIDE_BY_ZERO`; 8 = `OVERFLOW`; 16 = `UNDERFLOW`; 32 = `INEXACT`; 64 = `INT_DIVIDE_BY_ZERO`; 128 = `ADDRESS_WATCH`; 256 = `MEMORY_VIOLATION` |
| FLOAT_MODE | 3 = `FP_32_ROUND_TOWARDS_ZERO`; 12 = `FP_16_64_ROUND_TOWARDS_ZERO`; 48 = `FP_32_DENORMS`; 192 = `FP_16_64_DENORMS` |
| ForceControl | 0 = `FORCE_OFF`; 1 = `FORCE_ENABLE`; 2 = `FORCE_DISABLE`; 3 = `FORCE_RESERVED` |
| PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE | 0 = `X_DRAW_POINTS`; 1 = `X_DRAW_LINES`; 2 = `X_DRAW_TRIANGLES` |
| PA_SU_SC_MODE_CNTL__POLY_MODE | 0 = `X_DISABLE_POLY_MODE`; 1 = `X_DUAL_MODE` |
| ROP3 | 0 = `ROP3_CLEAR`; 5 = `X_0X05`; 10 = `X_0X0A`; 15 = `X_0X0F`; 17 = `ROP3_NOR`; 34 = `ROP3_AND_INVERTED`; 51 = `ROP3_COPY_INVERTED`; 68 = `ROP3_AND_REVERSE`; 80 = `X_0X50`; 85 = `ROP3_INVERT`; 90 = `X_0X5A`; 95 = `X_0X5F`; 102 = `ROP3_XOR`; 119 = `ROP3_NAND`; 136 = `ROP3_AND`; 153 = `ROP3_EQUIVALENT`; 160 = `X_0XA0`; 165 = `X_0XA5`; 170 = `ROP3_NO_OP`; 175 = `X_0XAF`; 187 = `ROP3_OR_INVERTED`; 204 = `ROP3_COPY`; 221 = `ROP3_OR_REVERSE`; 238 = `ROP3_OR`; 240 = `X_0XF0`; 245 = `X_0XF5`; 250 = `X_0XFA`; 255 = `ROP3_SET` |
| ReadPolicy | 0 = `CACHE_LRU_RD`; 1 = `CACHE_STREAM_RD`; 2 = `CACHE_NOA`; 3 = `RESERVED_RDPOLICY` |
| SPM_PERFMON_STATE | 0 = `STRM_PERFMON_STATE_DISABLE_AND_RESET`; 1 = `STRM_PERFMON_STATE_START_COUNTING`; 2 = `STRM_PERFMON_STATE_STOP_COUNTING`; 3 = `STRM_PERFMON_STATE_RESERVED_3`; 4 = `STRM_PERFMON_STATE_DISABLE_AND_RESET_PHANTOM`; 5 = `STRM_PERFMON_STATE_COUNT_AND_DUMP_PHANTOM` |
| StencilFormat | 0 = `STENCIL_INVALID`; 1 = `STENCIL_8` |
| SurfaceNumber | 0 = `NUMBER_UNORM`; 1 = `NUMBER_SNORM`; 2 = `NUMBER_USCALED`; 3 = `NUMBER_SSCALED`; 4 = `NUMBER_UINT`; 5 = `NUMBER_SINT`; 6 = `NUMBER_SRGB`; 7 = `NUMBER_FLOAT` |
| SurfaceSwap | 0 = `SWAP_STD`; 1 = `SWAP_ALT`; 2 = `SWAP_STD_REV`; 3 = `SWAP_ALT_REV` |
| ThreadTraceRegInclude | 1 = `REG_INCLUDE_SQDEC`; 2 = `REG_INCLUDE_SHDEC`; 4 = `REG_INCLUDE_GFXUDEC`; 8 = `REG_INCLUDE_COMP`; 16 = `REG_INCLUDE_CONTEXT`; 32 = `REG_INCLUDE_CONFIG`; 64 = `REG_INCLUDE_OTHER`; 128 = `REG_INCLUDE_READS` |
| ThreadTraceTokenExclude | 1 = `TOKEN_EXCLUDE_VMEMEXEC`; 2 = `TOKEN_EXCLUDE_ALUEXEC`; 4 = `TOKEN_EXCLUDE_VALUINST`; 8 = `TOKEN_EXCLUDE_WAVERDY`; 16 = `TOKEN_EXCLUDE_IMMED1`; 32 = `TOKEN_EXCLUDE_IMMEDIATE`; 64 = `TOKEN_EXCLUDE_REG`; 128 = `TOKEN_EXCLUDE_EVENT`; 256 = `TOKEN_EXCLUDE_INST`; 512 = `TOKEN_EXCLUDE_UTILCTR`; 1024 = `TOKEN_EXCLUDE_WAVEALLOC`; 2048 = `TOKEN_EXCLUDE_PERF` |
| VGT_DETECT_ONE | 0 = `ENABLE_TF1_OPT`; 1 = `DISABLE_TF1_OPT` |
| VGT_DETECT_ZERO | 0 = `ENABLE_TF0_OPT`; 1 = `DISABLE_TF0_OPT` |
| VGT_DIST_MODE | 0 = `NO_DIST`; 1 = `PATCHES`; 2 = `DONUTS`; 3 = `TRAPEZOIDS` |
| VGT_DI_SOURCE_SELECT | 0 = `DI_SRC_SEL_DMA`; 1 = `DI_SRC_SEL_IMMEDIATE`; 2 = `DI_SRC_SEL_AUTO_INDEX`; 3 = `DI_SRC_SEL_RESERVED` |
| VGT_EVENT_TYPE | 0 = `Reserved_0x00`; 1 = `SAMPLE_STREAMOUTSTATS1`; 2 = `SAMPLE_STREAMOUTSTATS2`; 3 = `SAMPLE_STREAMOUTSTATS3`; 4 = `CACHE_FLUSH_TS`; 5 = `CONTEXT_DONE`; 6 = `CACHE_FLUSH`; 7 = `CS_PARTIAL_FLUSH`; 8 = `VGT_STREAMOUT_SYNC`; 9 = `EVENT_STATE_CHANGE`; 10 = `VGT_STREAMOUT_RESET`; 11 = `END_OF_PIPE_INCR_DE`; 12 = `END_OF_PIPE_IB_END`; 13 = `RST_PIX_CNT`; 14 = `BREAK_BATCH`; 15 = `VS_PARTIAL_FLUSH`; 16 = `PS_PARTIAL_FLUSH`; 17 = `FLUSH_HS_OUTPUT`; 18 = `FLUSH_DFSM`; 19 = `RESET_TO_LOWEST_VGT`; 20 = `CACHE_FLUSH_AND_INV_TS_EVENT`; 21 = `WAIT_SYNC`; 22 = `CACHE_FLUSH_AND_INV_EVENT`; 23 = `PERFCOUNTER_START`; 24 = `PERFCOUNTER_STOP`; 25 = `PIPELINESTAT_START`; 26 = `PIPELINESTAT_STOP`; 27 = `PERFCOUNTER_SAMPLE`; 28 = `FLUSH_ES_OUTPUT`; 29 = `BIN_CONF_OVERRIDE_CHECK`; 30 = `SAMPLE_PIPELINESTAT`; 31 = `SO_VGTSTREAMOUT_FLUSH`; 32 = `SAMPLE_STREAMOUTSTATS`; 33 = `RESET_VTX_CNT`; 34 = `BLOCK_CONTEXT_DONE`; 35 = `CS_CONTEXT_DONE`; 36 = `VGT_FLUSH`; 37 = `TGID_ROLLOVER`; 38 = `SQ_NON_EVENT`; 39 = `SC_SEND_DB_VPZ`; 40 = `BOTTOM_OF_PIPE_TS`; 41 = `FLUSH_SX_TS`; 42 = `DB_CACHE_FLUSH_AND_INV`; 43 = `FLUSH_AND_INV_DB_DATA_TS`; 44 = `FLUSH_AND_INV_DB_META`; 45 = `FLUSH_AND_INV_CB_DATA_TS`; 46 = `FLUSH_AND_INV_CB_META`; 47 = `CS_DONE`; 48 = `PS_DONE`; 49 = `FLUSH_AND_INV_CB_PIXEL_DATA`; 50 = `SX_CB_RAT_ACK_REQUEST`; 51 = `THREAD_TRACE_START`; 52 = `THREAD_TRACE_STOP`; 53 = `THREAD_TRACE_MARKER`; 54 = `THREAD_TRACE_DRAW`; 55 = `THREAD_TRACE_FINISH`; 56 = `PIXEL_PIPE_STAT_CONTROL`; 57 = `PIXEL_PIPE_STAT_DUMP`; 58 = `PIXEL_PIPE_STAT_RESET`; 59 = `CONTEXT_SUSPEND`; 60 = `OFFCHIP_HS_DEALLOC`; 61 = `ENABLE_NGG_PIPELINE`; 62 = `ENABLE_PIPELINE_NOT_USED`; 63 = `DRAW_DONE` |
| VGT_GS_MODE_TYPE | 0 = `GS_OFF`; 1 = `GS_SCENARIO_A`; 2 = `GS_SCENARIO_B`; 3 = `GS_SCENARIO_G`; 4 = `GS_SCENARIO_C`; 5 = `SPRITE_EN` |
| VGT_INDEX_TYPE_MODE | 0 = `VGT_INDEX_16`; 1 = `VGT_INDEX_32`; 2 = `VGT_INDEX_8` |
| VGT_RDREQ_POLICY | 0 = `VGT_POLICY_LRU`; 1 = `VGT_POLICY_STREAM`; 2 = `VGT_POLICY_BYPASS` |
| VGT_STAGES_GS_EN | 0 = `GS_STAGE_OFF`; 1 = `GS_STAGE_ON` |
| VGT_STAGES_HS_EN | 0 = `HS_STAGE_OFF`; 1 = `HS_STAGE_ON` |
| VGT_TESS_PARTITION | 0 = `PART_INTEGER`; 1 = `PART_POW2`; 2 = `PART_FRAC_ODD`; 3 = `PART_FRAC_EVEN` |
| VGT_TESS_TOPOLOGY | 0 = `OUTPUT_POINT`; 1 = `OUTPUT_LINE`; 2 = `OUTPUT_TRIANGLE_CW`; 3 = `OUTPUT_TRIANGLE_CCW` |
| VGT_TESS_TYPE | 0 = `TESS_ISOLINE`; 1 = `TESS_TRIANGLE`; 2 = `TESS_QUAD` |
| VRSCombinerModeSC | 0 = `SC_VRS_COMB_MODE_PASSTHRU`; 1 = `SC_VRS_COMB_MODE_OVERRIDE`; 2 = `SC_VRS_COMB_MODE_MIN`; 3 = `SC_VRS_COMB_MODE_MAX`; 4 = `SC_VRS_COMB_MODE_SATURATE` |
| VRSHtileEncoding | 0 = `VRS_HTILE_DISABLE`; 1 = `VRS_HTILE_2BIT_ENCODING`; 2 = `VRS_HTILE_4BIT_ENCODING` |
| WritePolicy | 0 = `CACHE_LRU_WR`; 1 = `CACHE_STREAM`; 2 = `CACHE_NOA_WR`; 3 = `CACHE_BYPASS` |
| ZFormat | 0 = `Z_INVALID`; 1 = `Z_16`; 2 = `Z_24`; 3 = `Z_32_FLOAT` |
| ZLimitSumm | 0 = `FORCE_SUMM_OFF`; 1 = `FORCE_SUMM_MINZ`; 2 = `FORCE_SUMM_MAXZ`; 3 = `FORCE_SUMM_BOTH` |
| ZOrder | 0 = `LATE_Z`; 1 = `EARLY_Z_THEN_LATE_Z`; 2 = `RE_Z`; 3 = `EARLY_Z_THEN_RE_Z` |

## Resource descriptor words (GFX13)

| Dword offset (bytes) | Name | Fields |
|---|---|---|
| 0x8F00 | SQ_BUF_RSRC_WORD0 | (whole register, no named fields) |
| 0x8F04 | SQ_BUF_RSRC_WORD1 | `BASE_ADDRESS_HI` [15:0]; `NUM_RECORDS_1` [31:25] |
| 0x8F08 | SQ_BUF_RSRC_WORD2 | (whole register, no named fields) |
| 0x8F0C | SQ_BUF_RSRC_WORD3 | `NUM_RECORDS_3` [5:0]; `WRITE_COMPRESS_ENABLE` [6]; `COMPRESSION_EN` [7]; `COMPRESSION_ACCESS_MODE` [9:8]; `STRIDE` [25:12]; `STRIDE_SCALE` [27:26]; `SWIZZLE_ENABLE` [28]; `OOB_SELECT` [29]; `TYPE` [31:30] |
| 0x8F10 | SQ_BUF_RSRC_WORD4 | `DST_SEL_X` [2:0]; `DST_SEL_Y` [5:3]; `DST_SEL_Z` [8:6]; `DST_SEL_W` [11:9]; `FORMAT` [18:12] (GFX13_FORMAT) |
| 0x8F30 | SQ_IMG_SAMP_WORD0 | `CLAMP_X` [2:0]; `CLAMP_Y` [5:3]; `CLAMP_Z` [8:6]; `MAX_ANISO_RATIO` [11:9]; `DEPTH_COMPARE_FUNC` [14:12]; `FORCE_UNNORMALIZED` [15]; `ANISO_THRESHOLD` [18:16]; `MC_COORD_TRUNC` [19]; `FORCE_DEGAMMA` [20]; `ANISO_BIAS` [26:21]; `TRUNC_COORD` [27]; `DISABLE_CUBE_WRAP` [28]; `FILTER_MODE` [30:29]; `SKIP_DEGAMMA` [31] |
| 0x8F34 | SQ_IMG_SAMP_WORD1 | `MIN_LOD` [12:0]; `MAX_LOD` [25:13]; `PERF_Z` [31:28] |
| 0x8F38 | SQ_IMG_SAMP_WORD2 | `LOD_BIAS` [13:0]; `LOD_BIAS_SEC` [19:14]; `XY_MAG_FILTER` [21:20]; `XY_MIN_FILTER` [23:22]; `Z_FILTER` [25:24]; `MIP_FILTER` [27:26]; `ANISO_OVERRIDE` [29]; `PERF_MIP_LO` [31:30] |
| 0x8F3C | SQ_IMG_SAMP_WORD3 | `PERF_MIP_HI` [1:0]; `BORDER_COLOR_PTR` [29:18]; `BORDER_COLOR_TYPE` [31:30] |
| 0xA000 | SQ_IMG_RSRC_WORD0 | (whole register, no named fields) |
| 0xA004 | SQ_IMG_RSRC_WORD1 | `BASE_ADDRESS_HI` [7:0]; `MAX_MIP` [14:10]; `FORMAT` [23:15] (GFX13_FORMAT); `BASE_LEVEL` [28:24] |
| 0xA008 | SQ_IMG_RSRC_WORD2 | `WIDTH` [15:0]; `HEIGHT` [31:16] |
| 0xA00C | SQ_IMG_RSRC_WORD3 | `DST_SEL_X` [4:2]; `DST_SEL_Y` [7:5]; `DST_SEL_Z` [10:8]; `DST_SEL_W` [13:11]; `NO_EDGE_CLAMP` [14]; `LAST_LEVEL` [19:15]; `SW_MODE` [24:20]; `BC_SWIZZLE` [27:25] (SQ_IMG_RSRC_WORD3__BC_SWIZZLE); `TYPE` [31:28] |
| 0xA010 | SQ_IMG_RSRC_WORD4 | `DEPTH` [13:0]; `PITCH_MSB` [15:14]; `BASE_ARRAY` [29:16] |
| 0xA014 | SQ_IMG_RSRC_WORD5 | `UAV3D` [1]; `MIN_LOD_WARN` [14:2]; `PERF_MOD` [19:17]; `CORNER_SAMPLES` [20]; `LOD_HDW_CNT_EN` [22]; `MIN_LOD_LO` [31:23] |
| 0xA018 | SQ_IMG_RSRC_WORD6 | `MIN_LOD_HI` [3:0]; `SAMPLE_PATTERN_OFFSET` [14:11]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [15]; `MAX_COMPRESSED_BLOCK_SIZE` [18:17]; `WRITE_COMPRESS_ENABLE` [20]; `COMPRESSION_EN` [21]; `COMPRESSION_ACCESS_MODE` [23:22]; `COUNTER_BANK_ID_LO` [31:26] |
| 0xA01C | SQ_IMG_RSRC_WORD7 | (whole register, no named fields) |

### Descriptor enumerations

| Enumeration | Values |
|---|---|
| GFX13_FORMAT | 0 = `GFX13_FORMAT_INVALID`; 1 = `GFX13_FORMAT_8_UNORM`; 2 = `GFX13_FORMAT_8_SNORM`; 3 = `GFX13_FORMAT_8_USCALED`; 4 = `GFX13_FORMAT_8_SSCALED`; 5 = `GFX13_FORMAT_8_UINT`; 6 = `GFX13_FORMAT_8_SINT`; 7 = `GFX13_FORMAT_16_UNORM`; 8 = `GFX13_FORMAT_16_SNORM`; 9 = `GFX13_FORMAT_16_USCALED`; 10 = `GFX13_FORMAT_16_SSCALED`; 11 = `GFX13_FORMAT_16_UINT`; 12 = `GFX13_FORMAT_16_SINT`; 13 = `GFX13_FORMAT_16_FLOAT`; 14 = `GFX13_FORMAT_8_8_UNORM`; 15 = `GFX13_FORMAT_8_8_SNORM`; 16 = `GFX13_FORMAT_8_8_USCALED`; 17 = `GFX13_FORMAT_8_8_SSCALED`; 18 = `GFX13_FORMAT_8_8_UINT`; 19 = `GFX13_FORMAT_8_8_SINT`; 20 = `GFX13_FORMAT_32_UINT`; 21 = `GFX13_FORMAT_32_SINT`; 22 = `GFX13_FORMAT_32_FLOAT`; 23 = `GFX13_FORMAT_16_16_UNORM`; 24 = `GFX13_FORMAT_16_16_SNORM`; 25 = `GFX13_FORMAT_16_16_USCALED`; 26 = `GFX13_FORMAT_16_16_SSCALED`; 27 = `GFX13_FORMAT_16_16_UINT`; 28 = `GFX13_FORMAT_16_16_SINT`; 29 = `GFX13_FORMAT_16_16_FLOAT`; 36 = `GFX13_FORMAT_10_11_11_FLOAT`; 43 = `GFX13_FORMAT_11_11_10_FLOAT`; 44 = `GFX13_FORMAT_10_10_10_2_UNORM`; 45 = `GFX13_FORMAT_10_10_10_2_SNORM`; 48 = `GFX13_FORMAT_10_10_10_2_UINT`; 49 = `GFX13_FORMAT_10_10_10_2_SINT`; 50 = `GFX13_FORMAT_2_10_10_10_UNORM`; 51 = `GFX13_FORMAT_2_10_10_10_SNORM`; 52 = `GFX13_FORMAT_2_10_10_10_USCALED`; 53 = `GFX13_FORMAT_2_10_10_10_SSCALED`; 54 = `GFX13_FORMAT_2_10_10_10_UINT`; 55 = `GFX13_FORMAT_2_10_10_10_SINT`; 56 = `GFX13_FORMAT_8_8_8_8_UNORM`; 57 = `GFX13_FORMAT_8_8_8_8_SNORM`; 58 = `GFX13_FORMAT_8_8_8_8_USCALED`; 59 = `GFX13_FORMAT_8_8_8_8_SSCALED`; 60 = `GFX13_FORMAT_8_8_8_8_UINT`; 61 = `GFX13_FORMAT_8_8_8_8_SINT`; 62 = `GFX13_FORMAT_32_32_UINT`; 63 = `GFX13_FORMAT_32_32_SINT`; 64 = `GFX13_FORMAT_32_32_FLOAT`; 65 = `GFX13_FORMAT_16_16_16_16_UNORM`; 66 = `GFX13_FORMAT_16_16_16_16_SNORM`; 67 = `GFX13_FORMAT_16_16_16_16_USCALED`; 68 = `GFX13_FORMAT_16_16_16_16_SSCALED`; 69 = `GFX13_FORMAT_16_16_16_16_UINT`; 70 = `GFX13_FORMAT_16_16_16_16_SINT`; 71 = `GFX13_FORMAT_16_16_16_16_FLOAT`; 72 = `GFX13_FORMAT_32_32_32_UINT`; 73 = `GFX13_FORMAT_32_32_32_SINT`; 74 = `GFX13_FORMAT_32_32_32_FLOAT`; 75 = `GFX13_FORMAT_32_32_32_32_UINT`; 76 = `GFX13_FORMAT_32_32_32_32_SINT`; 77 = `GFX13_FORMAT_32_32_32_32_FLOAT`; 128 = `GFX13_FORMAT_8_SRGB`; 129 = `GFX13_FORMAT_8_8_SRGB`; 130 = `GFX13_FORMAT_8_8_8_8_SRGB`; 132 = `GFX13_FORMAT_5_9_9_9_FLOAT`; 133 = `GFX13_FORMAT_5_6_5_UNORM`; 134 = `GFX13_FORMAT_1_5_5_5_UNORM`; 135 = `GFX13_FORMAT_5_5_5_1_UNORM`; 136 = `GFX13_FORMAT_4_4_4_4_UNORM`; 137 = `GFX13_FORMAT_4_4_UNORM`; 138 = `GFX13_FORMAT_1_UNORM`; 139 = `GFX13_FORMAT_1_REVERSED_UNORM`; 140 = `GFX13_FORMAT_32_FLOAT_CLAMP`; 141 = `GFX13_FORMAT_8_24_UNORM`; 142 = `GFX13_FORMAT_8_24_UINT`; 143 = `GFX13_FORMAT_24_8_UNORM`; 144 = `GFX13_FORMAT_24_8_UINT`; 145 = `GFX13_FORMAT_X24_8_32_UINT`; 146 = `GFX13_FORMAT_X24_8_32_FLOAT`; 147 = `GFX13_FORMAT_GB_GR_UNORM`; 148 = `GFX13_FORMAT_GB_GR_SNORM`; 149 = `GFX13_FORMAT_GB_GR_UINT`; 150 = `GFX13_FORMAT_GB_GR_SRGB`; 151 = `GFX13_FORMAT_BG_RG_UNORM`; 152 = `GFX13_FORMAT_BG_RG_SNORM`; 153 = `GFX13_FORMAT_BG_RG_UINT`; 154 = `GFX13_FORMAT_BG_RG_SRGB`; 169 = `GFX13_FORMAT_BC1_UNORM`; 170 = `GFX13_FORMAT_BC1_SRGB`; 171 = `GFX13_FORMAT_BC2_UNORM`; 172 = `GFX13_FORMAT_BC2_SRGB`; 173 = `GFX13_FORMAT_BC3_UNORM`; 174 = `GFX13_FORMAT_BC3_SRGB`; 175 = `GFX13_FORMAT_BC4_UNORM`; 176 = `GFX13_FORMAT_BC4_SNORM`; 177 = `GFX13_FORMAT_BC5_UNORM`; 178 = `GFX13_FORMAT_BC5_SNORM`; 179 = `GFX13_FORMAT_BC6_UFLOAT`; 180 = `GFX13_FORMAT_BC6_SFLOAT`; 181 = `GFX13_FORMAT_BC7_UNORM`; 182 = `GFX13_FORMAT_BC7_SRGB` |
| SQ_IMG_RSRC_WORD3__BC_SWIZZLE | 0 = `BC_SWIZZLE_XYZW`; 1 = `BC_SWIZZLE_XWYZ`; 2 = `BC_SWIZZLE_WZYX`; 3 = `BC_SWIZZLE_WXYZ`; 4 = `BC_SWIZZLE_ZYXW`; 5 = `BC_SWIZZLE_YXWZ` |
