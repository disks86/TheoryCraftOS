# Vega (GFX9) register table: graphics core, from the Mesa register database

Companion to [Vega.md](Vega.md). Generated from `mesa/src/amd/registers/gfx9.json`, `gfx940.json` and
`registers-manually-defined.json` (Mesa commit 3a97c266) by a script; do not edit by hand. Every register the database lists for
chip class `gfx9` (Vega 10/12/20, Raven/Picasso/Raven2, Renoir/Cezanne, Arcturus, Aldebaran) is here; the last part lists
the registers whose layout differs on GC 9.4.3 (`gfx940`: MI300).

- **Offset** is the byte address in the register BAR (the kernel headers use dword indices: byte address / 4).
- In a PM4 `SET_*_REG` packet the register is addressed as `(offset - range base) / 4`; the range bases are 0x8000 (config),
  0xB000 (SH), 0x28000 (context) and 0x30000 (user config).
- Fields are written `NAME [high:low]`; a name in parentheses after a field is the enumeration listed under
  [Enumerations](#enumerations). All registers are 32 bits wide. Bits not listed are reserved.
- The `SQ_BUF_RSRC_WORDn`, `SQ_IMG_RSRC_WORDn` and `SQ_IMG_SAMP_WORDn` "registers" at 0x8F00-0x8F3C are not registers: they
  are the layouts of the buffer, image and sampler descriptor dwords that shaders read from memory.


## Privileged and system registers (below 0x8000)

| Offset | Register | Fields |
|---|---|---|
| 0x00044 | SQ_WAVE_MODE | `FP_ROUND` [3:0]; `FP_DENORM` [7:4]; `DX10_CLAMP` [8]; `IEEE` [9]; `LOD_CLAMPED` [10]; `DEBUG_EN` [11]; `EXCP_EN` [20:12] (EXCP_EN); `FP16_OVFL` [23]; `POPS_PACKER0` [24]; `POPS_PACKER1` [25]; `DISABLE_PERF` [26]; `GPR_IDX_EN` [27]; `VSKIP` [28]; `CSP` [31:29] |
| 0x00048 | SQ_WAVE_STATUS | `SCC` [0]; `SPI_PRIO` [2:1]; `USER_PRIO` [4:3]; `PRIV` [5]; `TRAP_EN` [6]; `TTRACE_EN` [7]; `EXPORT_RDY` [8]; `EXECZ` [9]; `VCCZ` [10]; `IN_TG` [11]; `IN_BARRIER` [12]; `HALT` [13]; `TRAP` [14]; `TTRACE_CU_EN` [15]; `VALID` [16]; `ECC_ERR` [17]; `SKIP_EXPORT` [18]; `PERF_EN` [19]; `COND_DBG_USER` [20]; `COND_DBG_SYS` [21]; `ALLOW_REPLAY` [22]; `FATAL_HALT` [23]; `MUST_EXPORT` [27] |
| 0x0004C | SQ_WAVE_TRAPSTS | `EXCP` [8:0] (EXCP_EN); `SAVECTX` [10]; `ILLEGAL_INST` [11]; `EXCP_HI` [14:12]; `EXCP_CYCLE` [21:16]; `XNACK_ERROR` [28]; `DP_RATE` [31:29] |
| 0x00050 | SQ_WAVE_HW_ID | `WAVE_ID` [3:0]; `SIMD_ID` [5:4]; `PIPE_ID` [7:6]; `CU_ID` [11:8]; `SH_ID` [12]; `SE_ID` [14:13]; `TG_ID` [19:16]; `VM_ID` [23:20]; `QUEUE_ID` [26:24]; `STATE_ID` [29:27]; `ME_ID` [31:30] |
| 0x00054 | SQ_WAVE_GPR_ALLOC | `VGPR_BASE` [5:0]; `VGPR_SIZE` [13:8]; `SGPR_BASE` [21:16]; `SGPR_SIZE` [27:24] |
| 0x00058 | SQ_WAVE_LDS_ALLOC | `LDS_BASE` [7:0]; `LDS_SIZE` [20:12] |
| 0x0005C | SQ_WAVE_IB_STS | `VM_CNT` [3:0]; `EXP_CNT` [6:4]; `LGKM_CNT` [11:8]; `VALU_CNT` [14:12]; `FIRST_REPLAY` [15]; `RCNT` [20:16]; `VM_CNT_HI` [23:22] |
| 0x00060 | SQ_WAVE_PC_LO | (whole register, no named fields) |
| 0x00064 | SQ_WAVE_PC_HI | `PC_HI` [15:0] |
| 0x00068 | SQ_WAVE_INST_DW0 | (whole register, no named fields) |
| 0x0006C | SQ_WAVE_INST_DW1 | (whole register, no named fields) |
| 0x00070 | SQ_WAVE_IB_DBG0 | `IBUF_ST` [2:0]; `PC_INVALID` [3]; `NEED_NEXT_DW` [4]; `NO_PREFETCH_CNT` [7:5]; `IBUF_RPTR` [9:8]; `IBUF_WPTR` [11:10]; `INST_STR_ST` [19:16]; `ECC_ST` [25:24]; `IS_HYB` [26]; `HYB_CNT` [28:27]; `KILL` [29]; `NEED_KILL_IFETCH` [30]; `NO_PREFETCH_CNT_HI` [31] |
| 0x00074 | SQ_WAVE_IB_DBG1 | `IXNACK` [0]; `XNACK` [1]; `TA_NEED_RESET` [2]; `XCNT` [8:4]; `QCNT` [15:11]; `RCNT` [22:18]; `MISC_CNT` [31:25] |
| 0x00078 | SQ_WAVE_FLUSH_IB | (whole register, no named fields) |
| 0x009B0 | SQ_WAVE_TTMP0 | (whole register, no named fields) |
| 0x009B4 | SQ_WAVE_TTMP1 | (whole register, no named fields) |
| 0x009B8 | SQ_WAVE_TTMP2 | (whole register, no named fields) |
| 0x009BC | SQ_WAVE_TTMP3 | (whole register, no named fields) |
| 0x009C0 | SQ_WAVE_TTMP4 | (whole register, no named fields) |
| 0x009C4 | SQ_WAVE_TTMP5 | (whole register, no named fields) |
| 0x009C8 | SQ_WAVE_TTMP6 | (whole register, no named fields) |
| 0x009CC | SQ_WAVE_TTMP7 | (whole register, no named fields) |
| 0x009D0 | SQ_WAVE_TTMP8 | (whole register, no named fields) |
| 0x009D4 | SQ_WAVE_TTMP9 | (whole register, no named fields) |
| 0x009D8 | SQ_WAVE_TTMP10 | (whole register, no named fields) |
| 0x009DC | SQ_WAVE_TTMP11 | (whole register, no named fields) |
| 0x009E0 | SQ_WAVE_TTMP12 | (whole register, no named fields) |
| 0x009E4 | SQ_WAVE_TTMP13 | (whole register, no named fields) |
| 0x009E8 | SQ_WAVE_TTMP14 | (whole register, no named fields) |
| 0x009EC | SQ_WAVE_TTMP15 | (whole register, no named fields) |
| 0x009F0 | SQ_WAVE_M0 | (whole register, no named fields) |
| 0x009F8 | SQ_WAVE_EXEC_LO | (whole register, no named fields) |
| 0x009FC | SQ_WAVE_EXEC_HI | (whole register, no named fields) |

## Config registers (0x8000-0xAFFF, SET_CONFIG_REG / direct MMIO)

| Offset | Register | Fields |
|---|---|---|
| 0x08008 | GRBM_STATUS2 | `ME0PIPE1_CMDFIFO_AVAIL` [3:0]; `ME0PIPE1_CF_RQ_PENDING` [4]; `ME0PIPE1_PF_RQ_PENDING` [5]; `ME1PIPE0_RQ_PENDING` [6]; `ME1PIPE1_RQ_PENDING` [7]; `ME1PIPE2_RQ_PENDING` [8]; `ME1PIPE3_RQ_PENDING` [9]; `ME2PIPE0_RQ_PENDING` [10]; `ME2PIPE1_RQ_PENDING` [11]; `ME2PIPE2_RQ_PENDING` [12]; `ME2PIPE3_RQ_PENDING` [13]; `RLC_RQ_PENDING` [14]; `UTCL2_BUSY` [15]; `EA_BUSY` [16]; `RMI_BUSY` [17]; `UTCL2_RQ_PENDING` [18]; `CPF_RQ_PENDING` [19]; `EA_LINK_BUSY` [20]; `RLC_BUSY` [24]; `TC_BUSY` [25]; `TCC_CC_RESIDENT` [26]; `CPF_BUSY` [28]; `CPC_BUSY` [29]; `CPG_BUSY` [30]; `CPAXI_BUSY` [31] |
| 0x08010 | GRBM_STATUS | `ME0PIPE0_CMDFIFO_AVAIL` [3:0]; `RSMU_RQ_PENDING` [5]; `ME0PIPE0_CF_RQ_PENDING` [7]; `ME0PIPE0_PF_RQ_PENDING` [8]; `GDS_DMA_RQ_PENDING` [9]; `DB_CLEAN` [12]; `CB_CLEAN` [13]; `TA_BUSY` [14]; `GDS_BUSY` [15]; `WD_BUSY_NO_DMA` [16]; `VGT_BUSY` [17]; `IA_BUSY_NO_DMA` [18]; `IA_BUSY` [19]; `SX_BUSY` [20]; `WD_BUSY` [21]; `SPI_BUSY` [22]; `BCI_BUSY` [23]; `SC_BUSY` [24]; `PA_BUSY` [25]; `DB_BUSY` [26]; `CP_COHERENCY_BUSY` [28]; `CP_BUSY` [29]; `CB_BUSY` [30]; `GUI_ACTIVE` [31] |
| 0x08014 | GRBM_STATUS_SE0 | `DB_CLEAN` [1]; `CB_CLEAN` [2]; `RMI_BUSY` [21]; `BCI_BUSY` [22]; `VGT_BUSY` [23]; `PA_BUSY` [24]; `TA_BUSY` [25]; `SX_BUSY` [26]; `SPI_BUSY` [27]; `SC_BUSY` [29]; `DB_BUSY` [30]; `CB_BUSY` [31] |
| 0x08018 | GRBM_STATUS_SE1 | `DB_CLEAN` [1]; `CB_CLEAN` [2]; `RMI_BUSY` [21]; `BCI_BUSY` [22]; `VGT_BUSY` [23]; `PA_BUSY` [24]; `TA_BUSY` [25]; `SX_BUSY` [26]; `SPI_BUSY` [27]; `SC_BUSY` [29]; `DB_BUSY` [30]; `CB_BUSY` [31] |
| 0x08038 | GRBM_STATUS_SE2 | `DB_CLEAN` [1]; `CB_CLEAN` [2]; `RMI_BUSY` [21]; `BCI_BUSY` [22]; `VGT_BUSY` [23]; `PA_BUSY` [24]; `TA_BUSY` [25]; `SX_BUSY` [26]; `SPI_BUSY` [27]; `SC_BUSY` [29]; `DB_BUSY` [30]; `CB_BUSY` [31] |
| 0x0803C | GRBM_STATUS_SE3 | `DB_CLEAN` [1]; `CB_CLEAN` [2]; `RMI_BUSY` [21]; `BCI_BUSY` [22]; `VGT_BUSY` [23]; `PA_BUSY` [24]; `TA_BUSY` [25]; `SX_BUSY` [26]; `SPI_BUSY` [27]; `SC_BUSY` [29]; `DB_BUSY` [30]; `CB_BUSY` [31] |
| 0x08210 | CP_CPC_STATUS | `MEC1_BUSY` [0]; `MEC2_BUSY` [1]; `DC0_BUSY` [2]; `DC1_BUSY` [3]; `RCIU1_BUSY` [4]; `RCIU2_BUSY` [5]; `ROQ1_BUSY` [6]; `ROQ2_BUSY` [7]; `TCIU_BUSY` [10]; `SCRATCH_RAM_BUSY` [11]; `QU_BUSY` [12]; `UTCL2IU_BUSY` [13]; `SAVE_RESTORE_BUSY` [14]; `CPG_CPC_BUSY` [29]; `CPF_CPC_BUSY` [30]; `CPC_BUSY` [31] |
| 0x08214 | CP_CPC_BUSY_STAT | `MEC1_LOAD_BUSY` [0]; `MEC1_SEMAPOHRE_BUSY` [1]; `MEC1_MUTEX_BUSY` [2]; `MEC1_MESSAGE_BUSY` [3]; `MEC1_EOP_QUEUE_BUSY` [4]; `MEC1_IQ_QUEUE_BUSY` [5]; `MEC1_IB_QUEUE_BUSY` [6]; `MEC1_TC_BUSY` [7]; `MEC1_DMA_BUSY` [8]; `MEC1_PARTIAL_FLUSH_BUSY` [9]; `MEC1_PIPE0_BUSY` [10]; `MEC1_PIPE1_BUSY` [11]; `MEC1_PIPE2_BUSY` [12]; `MEC1_PIPE3_BUSY` [13]; `MEC2_LOAD_BUSY` [16]; `MEC2_SEMAPOHRE_BUSY` [17]; `MEC2_MUTEX_BUSY` [18]; `MEC2_MESSAGE_BUSY` [19]; `MEC2_EOP_QUEUE_BUSY` [20]; `MEC2_IQ_QUEUE_BUSY` [21]; `MEC2_IB_QUEUE_BUSY` [22]; `MEC2_TC_BUSY` [23]; `MEC2_DMA_BUSY` [24]; `MEC2_PARTIAL_FLUSH_BUSY` [25]; `MEC2_PIPE0_BUSY` [26]; `MEC2_PIPE1_BUSY` [27]; `MEC2_PIPE2_BUSY` [28]; `MEC2_PIPE3_BUSY` [29] |
| 0x08218 | CP_CPC_STALLED_STAT1 | `RCIU_TX_FREE_STALL` [3]; `RCIU_PRIV_VIOLATION` [4]; `TCIU_TX_FREE_STALL` [6]; `MEC1_DECODING_PACKET` [8]; `MEC1_WAIT_ON_RCIU` [9]; `MEC1_WAIT_ON_RCIU_READ` [10]; `MEC1_WAIT_ON_ROQ_DATA` [13]; `MEC2_DECODING_PACKET` [16]; `MEC2_WAIT_ON_RCIU` [17]; `MEC2_WAIT_ON_RCIU_READ` [18]; `MEC2_WAIT_ON_ROQ_DATA` [21]; `UTCL2IU_WAITING_ON_FREE` [22]; `UTCL2IU_WAITING_ON_TAGS` [23]; `UTCL1_WAITING_ON_TRANS` [24] |
| 0x0821C | CP_CPF_STATUS | `POST_WPTR_GFX_BUSY` [0]; `CSF_BUSY` [1]; `ROQ_ALIGN_BUSY` [4]; `ROQ_RING_BUSY` [5]; `ROQ_INDIRECT1_BUSY` [6]; `ROQ_INDIRECT2_BUSY` [7]; `ROQ_STATE_BUSY` [8]; `ROQ_CE_RING_BUSY` [9]; `ROQ_CE_INDIRECT1_BUSY` [10]; `ROQ_CE_INDIRECT2_BUSY` [11]; `SEMAPHORE_BUSY` [12]; `INTERRUPT_BUSY` [13]; `TCIU_BUSY` [14]; `HQD_BUSY` [15]; `PRT_BUSY` [16]; `UTCL2IU_BUSY` [17]; `CPF_GFX_BUSY` [26]; `CPF_CMP_BUSY` [27]; `GRBM_CPF_STAT_BUSY` [29:28]; `CPC_CPF_BUSY` [30]; `CPF_BUSY` [31] |
| 0x08220 | CP_CPF_BUSY_STAT | `REG_BUS_FIFO_BUSY` [0]; `CSF_RING_BUSY` [1]; `CSF_INDIRECT1_BUSY` [2]; `CSF_INDIRECT2_BUSY` [3]; `CSF_STATE_BUSY` [4]; `CSF_CE_INDR1_BUSY` [5]; `CSF_CE_INDR2_BUSY` [6]; `CSF_ARBITER_BUSY` [7]; `CSF_INPUT_BUSY` [8]; `OUTSTANDING_READ_TAGS` [9]; `HPD_PROCESSING_EOP_BUSY` [11]; `HQD_DISPATCH_BUSY` [12]; `HQD_IQ_TIMER_BUSY` [13]; `HQD_DMA_OFFLOAD_BUSY` [14]; `HQD_WAIT_SEMAPHORE_BUSY` [15]; `HQD_SIGNAL_SEMAPHORE_BUSY` [16]; `HQD_MESSAGE_BUSY` [17]; `HQD_PQ_FETCHER_BUSY` [18]; `HQD_IB_FETCHER_BUSY` [19]; `HQD_IQ_FETCHER_BUSY` [20]; `HQD_EOP_FETCHER_BUSY` [21]; `HQD_CONSUMED_RPTR_BUSY` [22]; `HQD_FETCHER_ARB_BUSY` [23]; `HQD_ROQ_ALIGN_BUSY` [24]; `HQD_ROQ_EOP_BUSY` [25]; `HQD_ROQ_IQ_BUSY` [26]; `HQD_ROQ_PQ_BUSY` [27]; `HQD_ROQ_IB_BUSY` [28]; `HQD_WPTR_POLL_BUSY` [29]; `HQD_PQ_BUSY` [30]; `HQD_IB_BUSY` [31] |
| 0x08224 | CP_CPF_STALLED_STAT1 | `RING_FETCHING_DATA` [0]; `INDR1_FETCHING_DATA` [1]; `INDR2_FETCHING_DATA` [2]; `STATE_FETCHING_DATA` [3]; `TCIU_WAITING_ON_FREE` [5]; `TCIU_WAITING_ON_TAGS` [6]; `UTCL2IU_WAITING_ON_FREE` [7]; `UTCL2IU_WAITING_ON_TAGS` [8]; `GFX_UTCL1_WAITING_ON_TRANS` [9]; `CMP_UTCL1_WAITING_ON_TRANS` [10]; `RCIU_WAITING_ON_FREE` [11] |
| 0x0822C | CP_CPC_GRBM_FREE_COUNT | `FREE_COUNT` [5:0] |
| 0x08240 | CP_CPC_SCRATCH_INDEX | `SCRATCH_INDEX` [8:0] |
| 0x08244 | CP_CPC_SCRATCH_DATA | (whole register, no named fields) |
| 0x08248 | CP_CPF_GRBM_FREE_COUNT | `FREE_COUNT` [2:0] |
| 0x0829C | CP_CPC_HALT_HYST_COUNT | `COUNT` [3:0] |
| 0x08F00 | SQ_BUF_RSRC_WORD0 | (whole register, no named fields) |
| 0x08F04 | SQ_BUF_RSRC_WORD1 | `BASE_ADDRESS_HI` [15:0]; `STRIDE` [29:16]; `CACHE_SWIZZLE` [30]; `SWIZZLE_ENABLE` [31] |
| 0x08F08 | SQ_BUF_RSRC_WORD2 | (whole register, no named fields) |
| 0x08F0C | SQ_BUF_RSRC_WORD3 | `DST_SEL_X` [2:0] (SQ_SEL_XYZW01); `DST_SEL_Y` [5:3] (SQ_SEL_XYZW01); `DST_SEL_Z` [8:6] (SQ_SEL_XYZW01); `DST_SEL_W` [11:9] (SQ_SEL_XYZW01); `NUM_FORMAT` [14:12] (BUF_NUM_FORMAT); `DATA_FORMAT` [18:15] (BUF_DATA_FORMAT); `USER_VM_ENABLE` [19]; `USER_VM_MODE` [20]; `INDEX_STRIDE` [22:21]; `ADD_TID_ENABLE` [23]; `NV` [27]; `TYPE` [31:30] (SQ_RSRC_BUF_TYPE) |
| 0x08F10 | SQ_IMG_RSRC_WORD0 | (whole register, no named fields) |
| 0x08F14 | SQ_IMG_RSRC_WORD1 | `BASE_ADDRESS_HI` [7:0]; `MIN_LOD` [19:8]; `DATA_FORMAT` [25:20] (IMG_DATA_FORMAT); `DATA_FORMAT_STENCIL` [25:20] (IMG_DATA_FORMAT_STENCIL); `NUM_FORMAT` [29:26] (IMG_NUM_FORMAT); `NUM_FORMAT_FMASK` [29:26] (IMG_NUM_FORMAT_FMASK); `NV` [30]; `META_DIRECT` [31] |
| 0x08F18 | SQ_IMG_RSRC_WORD2 | `WIDTH` [13:0]; `HEIGHT` [27:14]; `PERF_MOD` [30:28] |
| 0x08F1C | SQ_IMG_RSRC_WORD3 | `DST_SEL_X` [2:0] (SQ_SEL_XYZW01); `DST_SEL_Y` [5:3] (SQ_SEL_XYZW01); `DST_SEL_Z` [8:6] (SQ_SEL_XYZW01); `DST_SEL_W` [11:9] (SQ_SEL_XYZW01); `BASE_LEVEL` [15:12]; `LAST_LEVEL` [19:16]; `SW_MODE` [24:20]; `TYPE` [31:28] (SQ_RSRC_IMG_TYPE) |
| 0x08F20 | SQ_IMG_RSRC_WORD4 | `DEPTH` [12:0]; `PITCH` [28:13]; `BC_SWIZZLE` [31:29] (SQ_IMG_RSRC_WORD4__BC_SWIZZLE) |
| 0x08F24 | SQ_IMG_RSRC_WORD5 | `BASE_ARRAY` [12:0]; `ARRAY_PITCH` [16:13]; `META_DATA_ADDRESS` [24:17]; `META_LINEAR` [25]; `META_PIPE_ALIGNED` [26]; `META_RB_ALIGNED` [27]; `MAX_MIP` [31:28] |
| 0x08F28 | SQ_IMG_RSRC_WORD6 | `MIN_LOD_WARN` [11:0]; `COUNTER_BANK_ID` [19:12]; `LOD_HDW_CNT_EN` [20]; `COMPRESSION_EN` [21]; `ALPHA_IS_ON_MSB` [22]; `COLOR_TRANSFORM` [23]; `LOST_ALPHA_BITS` [27:24]; `LOST_COLOR_BITS` [31:28] |
| 0x08F2C | SQ_IMG_RSRC_WORD7 | (whole register, no named fields) |
| 0x08F30 | SQ_IMG_SAMP_WORD0 | `CLAMP_X` [2:0] (SQ_TEX_CLAMP); `CLAMP_Y` [5:3] (SQ_TEX_CLAMP); `CLAMP_Z` [8:6] (SQ_TEX_CLAMP); `MAX_ANISO_RATIO` [11:9]; `DEPTH_COMPARE_FUNC` [14:12] (SQ_TEX_DEPTH_COMPARE); `FORCE_UNNORMALIZED` [15]; `ANISO_THRESHOLD` [18:16]; `MC_COORD_TRUNC` [19]; `FORCE_DEGAMMA` [20]; `ANISO_BIAS` [26:21]; `TRUNC_COORD` [27]; `DISABLE_CUBE_WRAP` [28]; `FILTER_MODE` [30:29] (SQ_IMG_FILTER_TYPE); `COMPAT_MODE` [31] |
| 0x08F34 | SQ_IMG_SAMP_WORD1 | `MIN_LOD` [11:0]; `MAX_LOD` [23:12]; `PERF_MIP` [27:24]; `PERF_Z` [31:28] |
| 0x08F38 | SQ_IMG_SAMP_WORD2 | `LOD_BIAS` [13:0]; `LOD_BIAS_SEC` [19:14]; `XY_MAG_FILTER` [21:20] (SQ_TEX_XY_FILTER); `XY_MIN_FILTER` [23:22] (SQ_TEX_XY_FILTER); `Z_FILTER` [25:24] (SQ_TEX_Z_FILTER); `MIP_FILTER` [27:26] (SQ_TEX_MIP_FILTER); `MIP_POINT_PRECLAMP` [28]; `BLEND_ZERO_PRT` [29]; `FILTER_PREC_FIX` [30]; `ANISO_OVERRIDE` [31] |
| 0x08F3C | SQ_IMG_SAMP_WORD3 | `BORDER_COLOR_PTR` [11:0]; `SKIP_DEGAMMA` [12]; `BORDER_COLOR_TYPE` [31:30] (SQ_TEX_BORDER_COLOR) |
| 0x098F8 | GB_ADDR_CONFIG | `NUM_PIPES` [2:0]; `PIPE_INTERLEAVE_SIZE` [5:3]; `MAX_COMPRESSED_FRAGS` [7:6]; `BANK_INTERLEAVE_SIZE` [10:8]; `NUM_BANKS` [14:12] (NumBanks); `SHADER_ENGINE_TILE_SIZE` [18:16]; `NUM_SHADER_ENGINES` [20:19]; `NUM_GPUS` [23:21]; `MULTI_GPU_TILE_SIZE` [25:24]; `NUM_RB_PER_SE` [27:26]; `ROW_SIZE` [29:28]; `NUM_LOWER_PIPES` [30]; `SE_ENABLE` [31] |
| 0x09910 | GB_TILE_MODE0 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09914 | GB_TILE_MODE1 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09918 | GB_TILE_MODE2 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x0991C | GB_TILE_MODE3 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09920 | GB_TILE_MODE4 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09924 | GB_TILE_MODE5 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09928 | GB_TILE_MODE6 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x0992C | GB_TILE_MODE7 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09930 | GB_TILE_MODE8 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09934 | GB_TILE_MODE9 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09938 | GB_TILE_MODE10 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x0993C | GB_TILE_MODE11 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09940 | GB_TILE_MODE12 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09944 | GB_TILE_MODE13 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09948 | GB_TILE_MODE14 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x0994C | GB_TILE_MODE15 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09950 | GB_TILE_MODE16 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09954 | GB_TILE_MODE17 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09958 | GB_TILE_MODE18 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x0995C | GB_TILE_MODE19 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09960 | GB_TILE_MODE20 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09964 | GB_TILE_MODE21 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09968 | GB_TILE_MODE22 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x0996C | GB_TILE_MODE23 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09970 | GB_TILE_MODE24 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09974 | GB_TILE_MODE25 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09978 | GB_TILE_MODE26 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x0997C | GB_TILE_MODE27 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09980 | GB_TILE_MODE28 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09984 | GB_TILE_MODE29 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09988 | GB_TILE_MODE30 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x0998C | GB_TILE_MODE31 | `ARRAY_MODE` [5:2] (ArrayMode); `PIPE_CONFIG` [10:6] (PipeConfig); `TILE_SPLIT` [13:11] (TileSplit); `MICRO_TILE_MODE_NEW` [24:22] (MicroTileMode); `SAMPLE_SPLIT` [26:25] |
| 0x09990 | GB_MACROTILE_MODE0 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x09994 | GB_MACROTILE_MODE1 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x09998 | GB_MACROTILE_MODE2 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x0999C | GB_MACROTILE_MODE3 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099A0 | GB_MACROTILE_MODE4 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099A4 | GB_MACROTILE_MODE5 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099A8 | GB_MACROTILE_MODE6 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099AC | GB_MACROTILE_MODE7 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099B0 | GB_MACROTILE_MODE8 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099B4 | GB_MACROTILE_MODE9 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099B8 | GB_MACROTILE_MODE10 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099BC | GB_MACROTILE_MODE11 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099C0 | GB_MACROTILE_MODE12 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099C4 | GB_MACROTILE_MODE13 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099C8 | GB_MACROTILE_MODE14 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |
| 0x099CC | GB_MACROTILE_MODE15 | `BANK_WIDTH` [1:0] (BankWidth); `BANK_HEIGHT` [3:2] (BankHeight); `MACRO_TILE_ASPECT` [5:4] (MacroTileAspect); `NUM_BANKS` [7:6] (NumBanks) |

## SH registers (0xB000-0xBFFF, SET_SH_REG)

| Offset | Register | Fields |
|---|---|---|
| 0x0B01C | SPI_SHADER_PGM_RSRC3_PS | `CU_EN` [15:0]; `WAVE_LIMIT` [21:16]; `LOCK_LOW_THRESHOLD` [25:22]; `SIMD_DISABLE` [29:26] |
| 0x0B020 | SPI_SHADER_PGM_LO_PS | (whole register, no named fields) |
| 0x0B024 | SPI_SHADER_PGM_HI_PS | `MEM_BASE` [7:0] |
| 0x0B028 | SPI_SHADER_PGM_RSRC1_PS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `DEBUG_MODE` [22]; `IEEE_MODE` [23]; `CU_GROUP_DISABLE` [24]; `CDBG_USER` [28]; `FP16_OVFL` [29] |
| 0x0B02C | SPI_SHADER_PGM_RSRC2_PS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `WAVE_CNT_EN` [7]; `EXTRA_LDS_SIZE` [15:8]; `EXCP_EN` [24:16] (EXCP_EN); `LOAD_COLLISION_WAVEID` [25]; `LOAD_INTRAWAVE_COLLISION` [26]; `SKIP_USGPR0` [27]; `USER_SGPR_MSB` [28] |
| 0x0B030 | SPI_SHADER_USER_DATA_PS_0 | (whole register, no named fields) |
| 0x0B034 | SPI_SHADER_USER_DATA_PS_1 | (whole register, no named fields) |
| 0x0B038 | SPI_SHADER_USER_DATA_PS_2 | (whole register, no named fields) |
| 0x0B03C | SPI_SHADER_USER_DATA_PS_3 | (whole register, no named fields) |
| 0x0B040 | SPI_SHADER_USER_DATA_PS_4 | (whole register, no named fields) |
| 0x0B044 | SPI_SHADER_USER_DATA_PS_5 | (whole register, no named fields) |
| 0x0B048 | SPI_SHADER_USER_DATA_PS_6 | (whole register, no named fields) |
| 0x0B04C | SPI_SHADER_USER_DATA_PS_7 | (whole register, no named fields) |
| 0x0B050 | SPI_SHADER_USER_DATA_PS_8 | (whole register, no named fields) |
| 0x0B054 | SPI_SHADER_USER_DATA_PS_9 | (whole register, no named fields) |
| 0x0B058 | SPI_SHADER_USER_DATA_PS_10 | (whole register, no named fields) |
| 0x0B05C | SPI_SHADER_USER_DATA_PS_11 | (whole register, no named fields) |
| 0x0B060 | SPI_SHADER_USER_DATA_PS_12 | (whole register, no named fields) |
| 0x0B064 | SPI_SHADER_USER_DATA_PS_13 | (whole register, no named fields) |
| 0x0B068 | SPI_SHADER_USER_DATA_PS_14 | (whole register, no named fields) |
| 0x0B06C | SPI_SHADER_USER_DATA_PS_15 | (whole register, no named fields) |
| 0x0B070 | SPI_SHADER_USER_DATA_PS_16 | (whole register, no named fields) |
| 0x0B074 | SPI_SHADER_USER_DATA_PS_17 | (whole register, no named fields) |
| 0x0B078 | SPI_SHADER_USER_DATA_PS_18 | (whole register, no named fields) |
| 0x0B07C | SPI_SHADER_USER_DATA_PS_19 | (whole register, no named fields) |
| 0x0B080 | SPI_SHADER_USER_DATA_PS_20 | (whole register, no named fields) |
| 0x0B084 | SPI_SHADER_USER_DATA_PS_21 | (whole register, no named fields) |
| 0x0B088 | SPI_SHADER_USER_DATA_PS_22 | (whole register, no named fields) |
| 0x0B08C | SPI_SHADER_USER_DATA_PS_23 | (whole register, no named fields) |
| 0x0B090 | SPI_SHADER_USER_DATA_PS_24 | (whole register, no named fields) |
| 0x0B094 | SPI_SHADER_USER_DATA_PS_25 | (whole register, no named fields) |
| 0x0B098 | SPI_SHADER_USER_DATA_PS_26 | (whole register, no named fields) |
| 0x0B09C | SPI_SHADER_USER_DATA_PS_27 | (whole register, no named fields) |
| 0x0B0A0 | SPI_SHADER_USER_DATA_PS_28 | (whole register, no named fields) |
| 0x0B0A4 | SPI_SHADER_USER_DATA_PS_29 | (whole register, no named fields) |
| 0x0B0A8 | SPI_SHADER_USER_DATA_PS_30 | (whole register, no named fields) |
| 0x0B0AC | SPI_SHADER_USER_DATA_PS_31 | (whole register, no named fields) |
| 0x0B118 | SPI_SHADER_PGM_RSRC3_VS | `CU_EN` [15:0]; `WAVE_LIMIT` [21:16]; `LOCK_LOW_THRESHOLD` [25:22]; `SIMD_DISABLE` [29:26] |
| 0x0B11C | SPI_SHADER_LATE_ALLOC_VS | `LIMIT` [5:0] |
| 0x0B120 | SPI_SHADER_PGM_LO_VS | (whole register, no named fields) |
| 0x0B124 | SPI_SHADER_PGM_HI_VS | `MEM_BASE` [7:0] |
| 0x0B128 | SPI_SHADER_PGM_RSRC1_VS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `DEBUG_MODE` [22]; `IEEE_MODE` [23]; `VGPR_COMP_CNT` [25:24]; `CU_GROUP_ENABLE` [26]; `CDBG_USER` [30]; `FP16_OVFL` [31] |
| 0x0B12C | SPI_SHADER_PGM_RSRC2_VS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `OC_LDS_EN` [7]; `SO_BASE0_EN` [8]; `SO_BASE1_EN` [9]; `SO_BASE2_EN` [10]; `SO_BASE3_EN` [11]; `SO_EN` [12]; `EXCP_EN` [21:13] (EXCP_EN); `PC_BASE_EN` [22]; `DISPATCH_DRAW_EN` [24]; `SKIP_USGPR0` [27]; `USER_SGPR_MSB` [28] |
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
| 0x0B1F0 | SPI_SHADER_PGM_RSRC2_GS_VS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `EXCP_EN` [15:7] (EXCP_EN); `VGPR_COMP_CNT` [17:16]; `OC_LDS_EN` [18]; `LDS_SIZE` [26:19]; `SKIP_USGPR0` [27]; `USER_SGPR_MSB` [28] |
| 0x0B204 | SPI_SHADER_PGM_RSRC4_GS | `GROUP_FIFO_DEPTH` [6:0]; `SPI_SHADER_LATE_ALLOC_GS` [13:7] |
| 0x0B208 | SPI_SHADER_USER_DATA_ADDR_LO_GS | (whole register, no named fields) |
| 0x0B20C | SPI_SHADER_USER_DATA_ADDR_HI_GS | (whole register, no named fields) |
| 0x0B210 | SPI_SHADER_PGM_LO_ES | (whole register, no named fields) |
| 0x0B214 | SPI_SHADER_PGM_HI_ES | `MEM_BASE` [7:0] |
| 0x0B21C | SPI_SHADER_PGM_RSRC3_GS | `CU_EN` [15:0]; `WAVE_LIMIT` [21:16]; `LOCK_LOW_THRESHOLD` [25:22]; `SIMD_DISABLE` [29:26] |
| 0x0B220 | SPI_SHADER_PGM_LO_GS | (whole register, no named fields) |
| 0x0B224 | SPI_SHADER_PGM_HI_GS | `MEM_BASE` [7:0] |
| 0x0B228 | SPI_SHADER_PGM_RSRC1_GS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `DEBUG_MODE` [22]; `IEEE_MODE` [23]; `CU_GROUP_ENABLE` [24]; `CDBG_USER` [28]; `GS_VGPR_COMP_CNT` [30:29]; `FP16_OVFL` [31] |
| 0x0B22C | SPI_SHADER_PGM_RSRC2_GS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `EXCP_EN` [15:7] (EXCP_EN); `ES_VGPR_COMP_CNT` [17:16]; `OC_LDS_EN` [18]; `LDS_SIZE` [26:19]; `SKIP_USGPR0` [27]; `USER_SGPR_MSB` [28] |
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
| 0x0B370 | SPI_SHADER_USER_DATA_ES_16 | (whole register, no named fields) |
| 0x0B374 | SPI_SHADER_USER_DATA_ES_17 | (whole register, no named fields) |
| 0x0B378 | SPI_SHADER_USER_DATA_ES_18 | (whole register, no named fields) |
| 0x0B37C | SPI_SHADER_USER_DATA_ES_19 | (whole register, no named fields) |
| 0x0B380 | SPI_SHADER_USER_DATA_ES_20 | (whole register, no named fields) |
| 0x0B384 | SPI_SHADER_USER_DATA_ES_21 | (whole register, no named fields) |
| 0x0B388 | SPI_SHADER_USER_DATA_ES_22 | (whole register, no named fields) |
| 0x0B38C | SPI_SHADER_USER_DATA_ES_23 | (whole register, no named fields) |
| 0x0B390 | SPI_SHADER_USER_DATA_ES_24 | (whole register, no named fields) |
| 0x0B394 | SPI_SHADER_USER_DATA_ES_25 | (whole register, no named fields) |
| 0x0B398 | SPI_SHADER_USER_DATA_ES_26 | (whole register, no named fields) |
| 0x0B39C | SPI_SHADER_USER_DATA_ES_27 | (whole register, no named fields) |
| 0x0B3A0 | SPI_SHADER_USER_DATA_ES_28 | (whole register, no named fields) |
| 0x0B3A4 | SPI_SHADER_USER_DATA_ES_29 | (whole register, no named fields) |
| 0x0B3A8 | SPI_SHADER_USER_DATA_ES_30 | (whole register, no named fields) |
| 0x0B3AC | SPI_SHADER_USER_DATA_ES_31 | (whole register, no named fields) |
| 0x0B404 | SPI_SHADER_PGM_RSRC4_HS | `GROUP_FIFO_DEPTH` [6:0] |
| 0x0B408 | SPI_SHADER_USER_DATA_ADDR_LO_HS | (whole register, no named fields) |
| 0x0B40C | SPI_SHADER_USER_DATA_ADDR_HI_HS | (whole register, no named fields) |
| 0x0B410 | SPI_SHADER_PGM_LO_LS | (whole register, no named fields) |
| 0x0B414 | SPI_SHADER_PGM_HI_LS | `MEM_BASE` [7:0] |
| 0x0B41C | SPI_SHADER_PGM_RSRC3_HS | `WAVE_LIMIT` [5:0]; `LOCK_LOW_THRESHOLD` [9:6]; `SIMD_DISABLE` [13:10]; `CU_EN` [31:16] |
| 0x0B420 | SPI_SHADER_PGM_LO_HS | (whole register, no named fields) |
| 0x0B424 | SPI_SHADER_PGM_HI_HS | `MEM_BASE` [7:0] |
| 0x0B428 | SPI_SHADER_PGM_RSRC1_HS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `DEBUG_MODE` [22]; `IEEE_MODE` [23]; `CDBG_USER` [27]; `LS_VGPR_COMP_CNT` [29:28]; `FP16_OVFL` [30] |
| 0x0B42C | SPI_SHADER_PGM_RSRC2_HS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `EXCP_EN` [15:7] (EXCP_EN); `LDS_SIZE` [24:16]; `SKIP_USGPR0` [27]; `USER_SGPR_MSB` [28] |
| 0x0B430 | SPI_SHADER_USER_DATA_LS_0 | (whole register, no named fields) |
| 0x0B434 | SPI_SHADER_USER_DATA_LS_1 | (whole register, no named fields) |
| 0x0B438 | SPI_SHADER_USER_DATA_LS_2 | (whole register, no named fields) |
| 0x0B43C | SPI_SHADER_USER_DATA_LS_3 | (whole register, no named fields) |
| 0x0B440 | SPI_SHADER_USER_DATA_LS_4 | (whole register, no named fields) |
| 0x0B444 | SPI_SHADER_USER_DATA_LS_5 | (whole register, no named fields) |
| 0x0B448 | SPI_SHADER_USER_DATA_LS_6 | (whole register, no named fields) |
| 0x0B44C | SPI_SHADER_USER_DATA_LS_7 | (whole register, no named fields) |
| 0x0B450 | SPI_SHADER_USER_DATA_LS_8 | (whole register, no named fields) |
| 0x0B454 | SPI_SHADER_USER_DATA_LS_9 | (whole register, no named fields) |
| 0x0B458 | SPI_SHADER_USER_DATA_LS_10 | (whole register, no named fields) |
| 0x0B45C | SPI_SHADER_USER_DATA_LS_11 | (whole register, no named fields) |
| 0x0B460 | SPI_SHADER_USER_DATA_LS_12 | (whole register, no named fields) |
| 0x0B464 | SPI_SHADER_USER_DATA_LS_13 | (whole register, no named fields) |
| 0x0B468 | SPI_SHADER_USER_DATA_LS_14 | (whole register, no named fields) |
| 0x0B46C | SPI_SHADER_USER_DATA_LS_15 | (whole register, no named fields) |
| 0x0B470 | SPI_SHADER_USER_DATA_LS_16 | (whole register, no named fields) |
| 0x0B474 | SPI_SHADER_USER_DATA_LS_17 | (whole register, no named fields) |
| 0x0B478 | SPI_SHADER_USER_DATA_LS_18 | (whole register, no named fields) |
| 0x0B47C | SPI_SHADER_USER_DATA_LS_19 | (whole register, no named fields) |
| 0x0B480 | SPI_SHADER_USER_DATA_LS_20 | (whole register, no named fields) |
| 0x0B484 | SPI_SHADER_USER_DATA_LS_21 | (whole register, no named fields) |
| 0x0B488 | SPI_SHADER_USER_DATA_LS_22 | (whole register, no named fields) |
| 0x0B48C | SPI_SHADER_USER_DATA_LS_23 | (whole register, no named fields) |
| 0x0B490 | SPI_SHADER_USER_DATA_LS_24 | (whole register, no named fields) |
| 0x0B494 | SPI_SHADER_USER_DATA_LS_25 | (whole register, no named fields) |
| 0x0B498 | SPI_SHADER_USER_DATA_LS_26 | (whole register, no named fields) |
| 0x0B49C | SPI_SHADER_USER_DATA_LS_27 | (whole register, no named fields) |
| 0x0B4A0 | SPI_SHADER_USER_DATA_LS_28 | (whole register, no named fields) |
| 0x0B4A4 | SPI_SHADER_USER_DATA_LS_29 | (whole register, no named fields) |
| 0x0B4A8 | SPI_SHADER_USER_DATA_LS_30 | (whole register, no named fields) |
| 0x0B4AC | SPI_SHADER_USER_DATA_LS_31 | (whole register, no named fields) |
| 0x0B530 | SPI_SHADER_USER_DATA_COMMON_0 | (whole register, no named fields) |
| 0x0B534 | SPI_SHADER_USER_DATA_COMMON_1 | (whole register, no named fields) |
| 0x0B538 | SPI_SHADER_USER_DATA_COMMON_2 | (whole register, no named fields) |
| 0x0B53C | SPI_SHADER_USER_DATA_COMMON_3 | (whole register, no named fields) |
| 0x0B540 | SPI_SHADER_USER_DATA_COMMON_4 | (whole register, no named fields) |
| 0x0B544 | SPI_SHADER_USER_DATA_COMMON_5 | (whole register, no named fields) |
| 0x0B548 | SPI_SHADER_USER_DATA_COMMON_6 | (whole register, no named fields) |
| 0x0B54C | SPI_SHADER_USER_DATA_COMMON_7 | (whole register, no named fields) |
| 0x0B550 | SPI_SHADER_USER_DATA_COMMON_8 | (whole register, no named fields) |
| 0x0B554 | SPI_SHADER_USER_DATA_COMMON_9 | (whole register, no named fields) |
| 0x0B558 | SPI_SHADER_USER_DATA_COMMON_10 | (whole register, no named fields) |
| 0x0B55C | SPI_SHADER_USER_DATA_COMMON_11 | (whole register, no named fields) |
| 0x0B560 | SPI_SHADER_USER_DATA_COMMON_12 | (whole register, no named fields) |
| 0x0B564 | SPI_SHADER_USER_DATA_COMMON_13 | (whole register, no named fields) |
| 0x0B568 | SPI_SHADER_USER_DATA_COMMON_14 | (whole register, no named fields) |
| 0x0B56C | SPI_SHADER_USER_DATA_COMMON_15 | (whole register, no named fields) |
| 0x0B570 | SPI_SHADER_USER_DATA_COMMON_16 | (whole register, no named fields) |
| 0x0B574 | SPI_SHADER_USER_DATA_COMMON_17 | (whole register, no named fields) |
| 0x0B578 | SPI_SHADER_USER_DATA_COMMON_18 | (whole register, no named fields) |
| 0x0B57C | SPI_SHADER_USER_DATA_COMMON_19 | (whole register, no named fields) |
| 0x0B580 | SPI_SHADER_USER_DATA_COMMON_20 | (whole register, no named fields) |
| 0x0B584 | SPI_SHADER_USER_DATA_COMMON_21 | (whole register, no named fields) |
| 0x0B588 | SPI_SHADER_USER_DATA_COMMON_22 | (whole register, no named fields) |
| 0x0B58C | SPI_SHADER_USER_DATA_COMMON_23 | (whole register, no named fields) |
| 0x0B590 | SPI_SHADER_USER_DATA_COMMON_24 | (whole register, no named fields) |
| 0x0B594 | SPI_SHADER_USER_DATA_COMMON_25 | (whole register, no named fields) |
| 0x0B598 | SPI_SHADER_USER_DATA_COMMON_26 | (whole register, no named fields) |
| 0x0B59C | SPI_SHADER_USER_DATA_COMMON_27 | (whole register, no named fields) |
| 0x0B5A0 | SPI_SHADER_USER_DATA_COMMON_28 | (whole register, no named fields) |
| 0x0B5A4 | SPI_SHADER_USER_DATA_COMMON_29 | (whole register, no named fields) |
| 0x0B5A8 | SPI_SHADER_USER_DATA_COMMON_30 | (whole register, no named fields) |
| 0x0B5AC | SPI_SHADER_USER_DATA_COMMON_31 | (whole register, no named fields) |
| 0x0B800 | COMPUTE_DISPATCH_INITIATOR | `COMPUTE_SHADER_EN` [0]; `PARTIAL_TG_EN` [1]; `FORCE_START_AT_000` [2]; `ORDERED_APPEND_ENBL` [3]; `ORDERED_APPEND_MODE` [4]; `USE_THREAD_DIMENSIONS` [5]; `ORDER_MODE` [6]; `SCALAR_L1_INV_VOL` [10]; `VECTOR_L1_INV_VOL` [11]; `RESERVED` [12]; `RESTORE` [14] |
| 0x0B804 | COMPUTE_DIM_X | (whole register, no named fields) |
| 0x0B808 | COMPUTE_DIM_Y | (whole register, no named fields) |
| 0x0B80C | COMPUTE_DIM_Z | (whole register, no named fields) |
| 0x0B810 | COMPUTE_START_X | (whole register, no named fields) |
| 0x0B814 | COMPUTE_START_Y | (whole register, no named fields) |
| 0x0B818 | COMPUTE_START_Z | (whole register, no named fields) |
| 0x0B81C | COMPUTE_NUM_THREAD_X | `NUM_THREAD_FULL` [15:0]; `NUM_THREAD_PARTIAL` [31:16] |
| 0x0B820 | COMPUTE_NUM_THREAD_Y | `NUM_THREAD_FULL` [15:0]; `NUM_THREAD_PARTIAL` [31:16] |
| 0x0B824 | COMPUTE_NUM_THREAD_Z | `NUM_THREAD_FULL` [15:0]; `NUM_THREAD_PARTIAL` [31:16] |
| 0x0B828 | COMPUTE_PIPELINESTAT_ENABLE | `PIPELINESTAT_ENABLE` [0] |
| 0x0B82C | COMPUTE_PERFCOUNT_ENABLE | `PERFCOUNT_ENABLE` [0] |
| 0x0B830 | COMPUTE_PGM_LO | (whole register, no named fields) |
| 0x0B834 | COMPUTE_PGM_HI | `DATA` [7:0] |
| 0x0B838 | COMPUTE_DISPATCH_PKT_ADDR_LO | (whole register, no named fields) |
| 0x0B83C | COMPUTE_DISPATCH_PKT_ADDR_HI | `DATA` [7:0] |
| 0x0B840 | COMPUTE_DISPATCH_SCRATCH_BASE_LO | (whole register, no named fields) |
| 0x0B844 | COMPUTE_DISPATCH_SCRATCH_BASE_HI | `DATA` [7:0] |
| 0x0B848 | COMPUTE_PGM_RSRC1 | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `DEBUG_MODE` [22]; `IEEE_MODE` [23]; `BULKY` [24]; `CDBG_USER` [25]; `FP16_OVFL` [26] |
| 0x0B84C | COMPUTE_PGM_RSRC2 | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `TGID_X_EN` [7]; `TGID_Y_EN` [8]; `TGID_Z_EN` [9]; `TG_SIZE_EN` [10]; `TIDIG_COMP_CNT` [12:11]; `EXCP_EN_MSB` [14:13]; `LDS_SIZE` [23:15]; `EXCP_EN` [30:24] (EXCP_EN); `SKIP_USGPR0` [31] |
| 0x0B850 | COMPUTE_VMID | `DATA` [3:0] |
| 0x0B854 | COMPUTE_RESOURCE_LIMITS | `WAVES_PER_SH` [9:0]; `TG_PER_CU` [15:12]; `LOCK_THRESHOLD` [21:16]; `SIMD_DEST_CNTL` [22]; `FORCE_SIMD_DIST` [23]; `CU_GROUP_COUNT` [26:24]; `SIMD_DISABLE` [30:27] |
| 0x0B858 | COMPUTE_STATIC_THREAD_MGMT_SE0 | `SH0_CU_EN` [15:0]; `SH1_CU_EN` [31:16] |
| 0x0B85C | COMPUTE_STATIC_THREAD_MGMT_SE1 | `SH0_CU_EN` [15:0]; `SH1_CU_EN` [31:16] |
| 0x0B860 | COMPUTE_TMPRING_SIZE | `WAVES` [11:0]; `WAVESIZE` [24:12] |
| 0x0B864 | COMPUTE_STATIC_THREAD_MGMT_SE2 | `SH0_CU_EN` [15:0]; `SH1_CU_EN` [31:16] |
| 0x0B868 | COMPUTE_STATIC_THREAD_MGMT_SE3 | `SH0_CU_EN` [15:0]; `SH1_CU_EN` [31:16] |
| 0x0B86C | COMPUTE_RESTART_X | (whole register, no named fields) |
| 0x0B870 | COMPUTE_RESTART_Y | (whole register, no named fields) |
| 0x0B874 | COMPUTE_RESTART_Z | (whole register, no named fields) |
| 0x0B878 | COMPUTE_THREAD_TRACE_ENABLE | `THREAD_TRACE_ENABLE` [0] |
| 0x0B87C | COMPUTE_MISC_RESERVED | `SEND_SEID` [1:0]; `RESERVED2` [2]; `RESERVED3` [3]; `RESERVED4` [4]; `WAVE_ID_BASE` [16:5] |
| 0x0B880 | COMPUTE_DISPATCH_ID | (whole register, no named fields) |
| 0x0B884 | COMPUTE_THREADGROUP_ID | (whole register, no named fields) |
| 0x0B888 | COMPUTE_RELAUNCH | `PAYLOAD` [29:0]; `IS_EVENT` [30]; `IS_STATE` [31] |
| 0x0B88C | COMPUTE_WAVE_RESTORE_ADDR_LO | (whole register, no named fields) |
| 0x0B890 | COMPUTE_WAVE_RESTORE_ADDR_HI | `ADDR` [15:0] |
| 0x0B894 | COMPUTE_SHADER_CHKSUM | (whole register, no named fields) |
| 0x0B894 | COMPUTE_STATIC_THREAD_MGMT_SE4 | (whole register, no named fields) |
| 0x0B898 | COMPUTE_STATIC_THREAD_MGMT_SE5 | (whole register, no named fields) |
| 0x0B89C | COMPUTE_STATIC_THREAD_MGMT_SE6 | (whole register, no named fields) |
| 0x0B8A0 | COMPUTE_STATIC_THREAD_MGMT_SE7 | (whole register, no named fields) |
| 0x0B900 | COMPUTE_USER_DATA_0 | (whole register, no named fields) |
| 0x0B904 | COMPUTE_USER_DATA_1 | (whole register, no named fields) |
| 0x0B908 | COMPUTE_USER_DATA_2 | (whole register, no named fields) |
| 0x0B90C | COMPUTE_USER_DATA_3 | (whole register, no named fields) |
| 0x0B910 | COMPUTE_USER_DATA_4 | (whole register, no named fields) |
| 0x0B914 | COMPUTE_USER_DATA_5 | (whole register, no named fields) |
| 0x0B918 | COMPUTE_USER_DATA_6 | (whole register, no named fields) |
| 0x0B91C | COMPUTE_USER_DATA_7 | (whole register, no named fields) |
| 0x0B920 | COMPUTE_USER_DATA_8 | (whole register, no named fields) |
| 0x0B924 | COMPUTE_USER_DATA_9 | (whole register, no named fields) |
| 0x0B928 | COMPUTE_USER_DATA_10 | (whole register, no named fields) |
| 0x0B92C | COMPUTE_USER_DATA_11 | (whole register, no named fields) |
| 0x0B930 | COMPUTE_USER_DATA_12 | (whole register, no named fields) |
| 0x0B934 | COMPUTE_USER_DATA_13 | (whole register, no named fields) |
| 0x0B938 | COMPUTE_USER_DATA_14 | (whole register, no named fields) |
| 0x0B93C | COMPUTE_USER_DATA_15 | (whole register, no named fields) |
| 0x0B9F8 | COMPUTE_DISPATCH_END | (whole register, no named fields) |
| 0x0B9FC | COMPUTE_NOWHERE | (whole register, no named fields) |

## Context registers (0x28000-0x2FFFF, SET_CONTEXT_REG)

| Offset | Register | Fields |
|---|---|---|
| 0x28000 | DB_RENDER_CONTROL | `DEPTH_CLEAR_ENABLE` [0]; `STENCIL_CLEAR_ENABLE` [1]; `DEPTH_COPY` [2]; `STENCIL_COPY` [3]; `RESUMMARIZE_ENABLE` [4]; `STENCIL_COMPRESS_DISABLE` [5]; `DEPTH_COMPRESS_DISABLE` [6]; `COPY_CENTROID` [7]; `COPY_SAMPLE` [11:8]; `DECOMPRESS_ENABLE` [12] |
| 0x28004 | DB_COUNT_CONTROL | `ZPASS_INCREMENT_DISABLE` [0]; `PERFECT_ZPASS_COUNTS` [1]; `SAMPLE_RATE` [6:4]; `ZPASS_ENABLE` [11:8]; `ZFAIL_ENABLE` [15:12]; `SFAIL_ENABLE` [19:16]; `DBFAIL_ENABLE` [23:20]; `SLICE_EVEN_ENABLE` [27:24]; `SLICE_ODD_ENABLE` [31:28] |
| 0x28008 | DB_DEPTH_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `Z_READ_ONLY` [24]; `STENCIL_READ_ONLY` [25]; `MIPID` [29:26] |
| 0x2800C | DB_RENDER_OVERRIDE | `FORCE_HIZ_ENABLE` [1:0] (ForceControl); `FORCE_HIS_ENABLE0` [3:2] (ForceControl); `FORCE_HIS_ENABLE1` [5:4] (ForceControl); `FORCE_SHADER_Z_ORDER` [6]; `FAST_Z_DISABLE` [7]; `FAST_STENCIL_DISABLE` [8]; `NOOP_CULL_DISABLE` [9]; `FORCE_COLOR_KILL` [10]; `FORCE_Z_READ` [11]; `FORCE_STENCIL_READ` [12]; `FORCE_FULL_Z_RANGE` [14:13] (ForceControl); `FORCE_QC_SMASK_CONFLICT` [15]; `DISABLE_VIEWPORT_CLAMP` [16]; `IGNORE_SC_ZRANGE` [17]; `DISABLE_FULLY_COVERED` [18]; `FORCE_Z_LIMIT_SUMM` [20:19] (ZLimitSumm); `MAX_TILES_IN_DTT` [25:21]; `DISABLE_TILE_RATE_TILES` [26]; `FORCE_Z_DIRTY` [27]; `FORCE_STENCIL_DIRTY` [28]; `FORCE_Z_VALID` [29]; `FORCE_STENCIL_VALID` [30]; `PRESERVE_COMPRESSION` [31] |
| 0x28010 | DB_RENDER_OVERRIDE2 | `PARTIAL_SQUAD_LAUNCH_CONTROL` [1:0] (DbPSLControl); `PARTIAL_SQUAD_LAUNCH_COUNTDOWN` [4:2]; `DISABLE_ZMASK_EXPCLEAR_OPTIMIZATION` [5]; `DISABLE_SMEM_EXPCLEAR_OPTIMIZATION` [6]; `DISABLE_COLOR_ON_VALIDATION` [7]; `DECOMPRESS_Z_ON_FLUSH` [8]; `DISABLE_REG_SNOOP` [9]; `DEPTH_BOUNDS_HIER_DEPTH_DISABLE` [10]; `SEPARATE_HIZS_FUNC_ENABLE` [11]; `HIZ_ZFUNC` [14:12] (CompareFrag); `HIS_SFUNC_FF` [17:15]; `HIS_SFUNC_BF` [20:18]; `PRESERVE_ZRANGE` [21]; `PRESERVE_SRESULTS` [22]; `DISABLE_FAST_PASS` [23]; `ALLOW_PARTIAL_RES_HIER_KILL` [25] |
| 0x28014 | DB_HTILE_DATA_BASE | (whole register, no named fields) |
| 0x28018 | DB_HTILE_DATA_BASE_HI | `BASE_HI` [7:0] |
| 0x2801C | DB_DEPTH_SIZE | `X_MAX` [13:0]; `Y_MAX` [29:16] |
| 0x28020 | DB_DEPTH_BOUNDS_MIN | (whole register, no named fields) |
| 0x28024 | DB_DEPTH_BOUNDS_MAX | (whole register, no named fields) |
| 0x28028 | DB_STENCIL_CLEAR | `CLEAR` [7:0] |
| 0x2802C | DB_DEPTH_CLEAR | (whole register, no named fields) |
| 0x28030 | PA_SC_SCREEN_SCISSOR_TL | `TL_X` [15:0]; `TL_Y` [31:16] |
| 0x28034 | PA_SC_SCREEN_SCISSOR_BR | `BR_X` [15:0]; `BR_Y` [31:16] |
| 0x28038 | DB_Z_INFO | `FORMAT` [1:0] (ZFormat); `NUM_SAMPLES` [3:2]; `SW_MODE` [8:4]; `PARTIALLY_RESIDENT` [12]; `FAULT_BEHAVIOR` [14:13] (DbPRTFaultBehavior); `ITERATE_FLUSH` [15]; `MAXMIP` [19:16]; `DECOMPRESS_ON_N_ZPLANES` [26:23]; `ALLOW_EXPCLEAR` [27]; `READ_SIZE` [28]; `TILE_SURFACE_ENABLE` [29]; `CLEAR_DISALLOWED` [30]; `ZRANGE_PRECISION` [31] |
| 0x2803C | DB_STENCIL_INFO | `FORMAT` [0] (StencilFormat); `SW_MODE` [8:4]; `PARTIALLY_RESIDENT` [12]; `FAULT_BEHAVIOR` [14:13] (DbPRTFaultBehavior); `ITERATE_FLUSH` [15]; `ALLOW_EXPCLEAR` [27]; `TILE_STENCIL_DISABLE` [29]; `CLEAR_DISALLOWED` [30] |
| 0x28040 | DB_Z_READ_BASE | (whole register, no named fields) |
| 0x28044 | DB_Z_READ_BASE_HI | `BASE_HI` [7:0] |
| 0x28048 | DB_STENCIL_READ_BASE | (whole register, no named fields) |
| 0x2804C | DB_STENCIL_READ_BASE_HI | `BASE_HI` [7:0] |
| 0x28050 | DB_Z_WRITE_BASE | (whole register, no named fields) |
| 0x28054 | DB_Z_WRITE_BASE_HI | `BASE_HI` [7:0] |
| 0x28058 | DB_STENCIL_WRITE_BASE | (whole register, no named fields) |
| 0x2805C | DB_STENCIL_WRITE_BASE_HI | `BASE_HI` [7:0] |
| 0x28060 | DB_DFSM_CONTROL | `PUNCHOUT_MODE` [1:0] (DB_DFSM_CONTROL__PUNCHOUT_MODE); `POPS_DRAIN_PS_ON_OVERLAP` [2]; `DISALLOW_OVERFLOW` [3] |
| 0x28068 | DB_Z_INFO2 | `EPITCH` [15:0] |
| 0x2806C | DB_STENCIL_INFO2 | `EPITCH` [15:0] |
| 0x28080 | TA_BC_BASE_ADDR | (whole register, no named fields) |
| 0x28084 | TA_BC_BASE_ADDR_HI | `ADDRESS` [7:0] |
| 0x281E8 | COHER_DEST_BASE_HI_0 | `DEST_BASE_HI_256B` [7:0] |
| 0x281EC | COHER_DEST_BASE_HI_1 | `DEST_BASE_HI_256B` [7:0] |
| 0x281F0 | COHER_DEST_BASE_HI_2 | `DEST_BASE_HI_256B` [7:0] |
| 0x281F4 | COHER_DEST_BASE_HI_3 | `DEST_BASE_HI_256B` [7:0] |
| 0x281F8 | COHER_DEST_BASE_2 | (whole register, no named fields) |
| 0x281FC | COHER_DEST_BASE_3 | (whole register, no named fields) |
| 0x28200 | PA_SC_WINDOW_OFFSET | `WINDOW_X_OFFSET` [15:0]; `WINDOW_Y_OFFSET` [31:16] |
| 0x28204 | PA_SC_WINDOW_SCISSOR_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x28208 | PA_SC_WINDOW_SCISSOR_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x2820C | PA_SC_CLIPRECT_RULE | `CLIP_RULE` [15:0] (CLIP_RULE) |
| 0x28210 | PA_SC_CLIPRECT_0_TL | `TL_X` [14:0]; `TL_Y` [30:16] |
| 0x28214 | PA_SC_CLIPRECT_0_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28218 | PA_SC_CLIPRECT_1_TL | `TL_X` [14:0]; `TL_Y` [30:16] |
| 0x2821C | PA_SC_CLIPRECT_1_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28220 | PA_SC_CLIPRECT_2_TL | `TL_X` [14:0]; `TL_Y` [30:16] |
| 0x28224 | PA_SC_CLIPRECT_2_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28228 | PA_SC_CLIPRECT_3_TL | `TL_X` [14:0]; `TL_Y` [30:16] |
| 0x2822C | PA_SC_CLIPRECT_3_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28230 | PA_SC_EDGERULE | `ER_TRI` [3:0]; `ER_POINT` [7:4]; `ER_RECT` [11:8]; `ER_LINE_LR` [17:12]; `ER_LINE_RL` [23:18]; `ER_LINE_TB` [27:24]; `ER_LINE_BT` [31:28] |
| 0x28234 | PA_SU_HARDWARE_SCREEN_OFFSET | `HW_SCREEN_OFFSET_X` [8:0]; `HW_SCREEN_OFFSET_Y` [24:16] |
| 0x28238 | CB_TARGET_MASK | `TARGET0_ENABLE` [3:0]; `TARGET1_ENABLE` [7:4]; `TARGET2_ENABLE` [11:8]; `TARGET3_ENABLE` [15:12]; `TARGET4_ENABLE` [19:16]; `TARGET5_ENABLE` [23:20]; `TARGET6_ENABLE` [27:24]; `TARGET7_ENABLE` [31:28] |
| 0x2823C | CB_SHADER_MASK | `OUTPUT0_ENABLE` [3:0]; `OUTPUT1_ENABLE` [7:4]; `OUTPUT2_ENABLE` [11:8]; `OUTPUT3_ENABLE` [15:12]; `OUTPUT4_ENABLE` [19:16]; `OUTPUT5_ENABLE` [23:20]; `OUTPUT6_ENABLE` [27:24]; `OUTPUT7_ENABLE` [31:28] |
| 0x28240 | PA_SC_GENERIC_SCISSOR_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x28244 | PA_SC_GENERIC_SCISSOR_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28248 | COHER_DEST_BASE_0 | (whole register, no named fields) |
| 0x2824C | COHER_DEST_BASE_1 | (whole register, no named fields) |
| 0x28250 | PA_SC_VPORT_SCISSOR_0_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x28254 | PA_SC_VPORT_SCISSOR_0_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28258 | PA_SC_VPORT_SCISSOR_1_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x2825C | PA_SC_VPORT_SCISSOR_1_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28260 | PA_SC_VPORT_SCISSOR_2_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x28264 | PA_SC_VPORT_SCISSOR_2_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28268 | PA_SC_VPORT_SCISSOR_3_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x2826C | PA_SC_VPORT_SCISSOR_3_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28270 | PA_SC_VPORT_SCISSOR_4_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x28274 | PA_SC_VPORT_SCISSOR_4_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28278 | PA_SC_VPORT_SCISSOR_5_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x2827C | PA_SC_VPORT_SCISSOR_5_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28280 | PA_SC_VPORT_SCISSOR_6_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x28284 | PA_SC_VPORT_SCISSOR_6_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28288 | PA_SC_VPORT_SCISSOR_7_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x2828C | PA_SC_VPORT_SCISSOR_7_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28290 | PA_SC_VPORT_SCISSOR_8_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x28294 | PA_SC_VPORT_SCISSOR_8_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x28298 | PA_SC_VPORT_SCISSOR_9_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x2829C | PA_SC_VPORT_SCISSOR_9_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x282A0 | PA_SC_VPORT_SCISSOR_10_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x282A4 | PA_SC_VPORT_SCISSOR_10_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x282A8 | PA_SC_VPORT_SCISSOR_11_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x282AC | PA_SC_VPORT_SCISSOR_11_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x282B0 | PA_SC_VPORT_SCISSOR_12_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x282B4 | PA_SC_VPORT_SCISSOR_12_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x282B8 | PA_SC_VPORT_SCISSOR_13_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x282BC | PA_SC_VPORT_SCISSOR_13_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x282C0 | PA_SC_VPORT_SCISSOR_14_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x282C4 | PA_SC_VPORT_SCISSOR_14_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x282C8 | PA_SC_VPORT_SCISSOR_15_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x282CC | PA_SC_VPORT_SCISSOR_15_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x282D0 | PA_SC_VPORT_ZMIN_0 | (whole register, no named fields) |
| 0x282D4 | PA_SC_VPORT_ZMAX_0 | (whole register, no named fields) |
| 0x282D8 | PA_SC_VPORT_ZMIN_1 | (whole register, no named fields) |
| 0x282DC | PA_SC_VPORT_ZMAX_1 | (whole register, no named fields) |
| 0x282E0 | PA_SC_VPORT_ZMIN_2 | (whole register, no named fields) |
| 0x282E4 | PA_SC_VPORT_ZMAX_2 | (whole register, no named fields) |
| 0x282E8 | PA_SC_VPORT_ZMIN_3 | (whole register, no named fields) |
| 0x282EC | PA_SC_VPORT_ZMAX_3 | (whole register, no named fields) |
| 0x282F0 | PA_SC_VPORT_ZMIN_4 | (whole register, no named fields) |
| 0x282F4 | PA_SC_VPORT_ZMAX_4 | (whole register, no named fields) |
| 0x282F8 | PA_SC_VPORT_ZMIN_5 | (whole register, no named fields) |
| 0x282FC | PA_SC_VPORT_ZMAX_5 | (whole register, no named fields) |
| 0x28300 | PA_SC_VPORT_ZMIN_6 | (whole register, no named fields) |
| 0x28304 | PA_SC_VPORT_ZMAX_6 | (whole register, no named fields) |
| 0x28308 | PA_SC_VPORT_ZMIN_7 | (whole register, no named fields) |
| 0x2830C | PA_SC_VPORT_ZMAX_7 | (whole register, no named fields) |
| 0x28310 | PA_SC_VPORT_ZMIN_8 | (whole register, no named fields) |
| 0x28314 | PA_SC_VPORT_ZMAX_8 | (whole register, no named fields) |
| 0x28318 | PA_SC_VPORT_ZMIN_9 | (whole register, no named fields) |
| 0x2831C | PA_SC_VPORT_ZMAX_9 | (whole register, no named fields) |
| 0x28320 | PA_SC_VPORT_ZMIN_10 | (whole register, no named fields) |
| 0x28324 | PA_SC_VPORT_ZMAX_10 | (whole register, no named fields) |
| 0x28328 | PA_SC_VPORT_ZMIN_11 | (whole register, no named fields) |
| 0x2832C | PA_SC_VPORT_ZMAX_11 | (whole register, no named fields) |
| 0x28330 | PA_SC_VPORT_ZMIN_12 | (whole register, no named fields) |
| 0x28334 | PA_SC_VPORT_ZMAX_12 | (whole register, no named fields) |
| 0x28338 | PA_SC_VPORT_ZMIN_13 | (whole register, no named fields) |
| 0x2833C | PA_SC_VPORT_ZMAX_13 | (whole register, no named fields) |
| 0x28340 | PA_SC_VPORT_ZMIN_14 | (whole register, no named fields) |
| 0x28344 | PA_SC_VPORT_ZMAX_14 | (whole register, no named fields) |
| 0x28348 | PA_SC_VPORT_ZMIN_15 | (whole register, no named fields) |
| 0x2834C | PA_SC_VPORT_ZMAX_15 | (whole register, no named fields) |
| 0x28350 | PA_SC_RASTER_CONFIG | `RB_MAP_PKR0` [1:0] (RbMap); `RB_MAP_PKR1` [3:2] (RbMap); `RB_XSEL2` [5:4] (RbXsel2); `RB_XSEL` [6] (RbXsel); `RB_YSEL` [7] (RbYsel); `PKR_MAP` [9:8] (PkrMap); `PKR_XSEL` [11:10] (PkrXsel); `PKR_YSEL` [13:12] (PkrYsel); `PKR_XSEL2` [15:14] (PkrXsel2); `SC_MAP` [17:16] (ScMap); `SC_XSEL` [19:18] (ScXsel); `SC_YSEL` [21:20] (ScYsel); `SE_MAP` [25:24] (SeMap); `SE_XSEL` [28:26] (SeXsel); `SE_YSEL` [31:29] (SeYsel) |
| 0x28354 | PA_SC_RASTER_CONFIG_1 | `SE_PAIR_MAP` [1:0] (SePairMap); `SE_PAIR_XSEL` [4:2] (SePairXsel); `SE_PAIR_YSEL` [7:5] (SePairYsel) |
| 0x28358 | PA_SC_SCREEN_EXTENT_CONTROL | `SLICE_EVEN_ENABLE` [1:0]; `SLICE_ODD_ENABLE` [3:2] |
| 0x2835C | PA_SC_TILE_STEERING_OVERRIDE | `ENABLE` [0]; `NUM_SE` [2:1]; `NUM_RB_PER_SE` [6:5] |
| 0x28360 | CP_PERFMON_CNTX_CNTL | `PERFMON_ENABLE` [31] |
| 0x28364 | CP_PIPEID | `PIPE_ID` [1:0] |
| 0x28368 | CP_VMID | `VMID` [3:0] |
| 0x283A0 | PA_SC_RIGHT_VERT_GRID | `LEFT_QTR` [7:0]; `LEFT_HALF` [15:8]; `RIGHT_HALF` [23:16]; `RIGHT_QTR` [31:24] |
| 0x283A4 | PA_SC_LEFT_VERT_GRID | `LEFT_QTR` [7:0]; `LEFT_HALF` [15:8]; `RIGHT_HALF` [23:16]; `RIGHT_QTR` [31:24] |
| 0x283A8 | PA_SC_HORIZ_GRID | `TOP_QTR` [7:0]; `TOP_HALF` [15:8]; `BOT_HALF` [23:16]; `BOT_QTR` [31:24] |
| 0x2840C | VGT_MULTI_PRIM_IB_RESET_INDX | (whole register, no named fields) |
| 0x28414 | CB_BLEND_RED | (whole register, no named fields) |
| 0x28418 | CB_BLEND_GREEN | (whole register, no named fields) |
| 0x2841C | CB_BLEND_BLUE | (whole register, no named fields) |
| 0x28420 | CB_BLEND_ALPHA | (whole register, no named fields) |
| 0x28424 | CB_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `OVERWRITE_COMBINER_MRT_SHARING_DISABLE` [1]; `OVERWRITE_COMBINER_WATERMARK` [6:2]; `DISABLE_CONSTANT_ENCODE_AC01` [8]; `DISABLE_CONSTANT_ENCODE_SINGLE` [9]; `DISABLE_CONSTANT_ENCODE_REG` [10]; `DISABLE_ELIMFC_SKIP_OF_AC01` [12]; `DISABLE_ELIMFC_SKIP_OF_SINGLE` [13]; `ENABLE_ELIMFC_SKIP_OF_REG` [14] |
| 0x2842C | DB_STENCIL_CONTROL | `STENCILFAIL` [3:0] (StencilOp); `STENCILZPASS` [7:4] (StencilOp); `STENCILZFAIL` [11:8] (StencilOp); `STENCILFAIL_BF` [15:12] (StencilOp); `STENCILZPASS_BF` [19:16] (StencilOp); `STENCILZFAIL_BF` [23:20] (StencilOp) |
| 0x28430 | DB_STENCILREFMASK | `STENCILTESTVAL` [7:0]; `STENCILMASK` [15:8]; `STENCILWRITEMASK` [23:16]; `STENCILOPVAL` [31:24] |
| 0x28434 | DB_STENCILREFMASK_BF | `STENCILTESTVAL_BF` [7:0]; `STENCILMASK_BF` [15:8]; `STENCILWRITEMASK_BF` [23:16]; `STENCILOPVAL_BF` [31:24] |
| 0x2843C | PA_CL_VPORT_XSCALE | (whole register, no named fields) |
| 0x28440 | PA_CL_VPORT_XOFFSET | (whole register, no named fields) |
| 0x28444 | PA_CL_VPORT_YSCALE | (whole register, no named fields) |
| 0x28448 | PA_CL_VPORT_YOFFSET | (whole register, no named fields) |
| 0x2844C | PA_CL_VPORT_ZSCALE | (whole register, no named fields) |
| 0x28450 | PA_CL_VPORT_ZOFFSET | (whole register, no named fields) |
| 0x28454 | PA_CL_VPORT_XSCALE_1 | (whole register, no named fields) |
| 0x28458 | PA_CL_VPORT_XOFFSET_1 | (whole register, no named fields) |
| 0x2845C | PA_CL_VPORT_YSCALE_1 | (whole register, no named fields) |
| 0x28460 | PA_CL_VPORT_YOFFSET_1 | (whole register, no named fields) |
| 0x28464 | PA_CL_VPORT_ZSCALE_1 | (whole register, no named fields) |
| 0x28468 | PA_CL_VPORT_ZOFFSET_1 | (whole register, no named fields) |
| 0x2846C | PA_CL_VPORT_XSCALE_2 | (whole register, no named fields) |
| 0x28470 | PA_CL_VPORT_XOFFSET_2 | (whole register, no named fields) |
| 0x28474 | PA_CL_VPORT_YSCALE_2 | (whole register, no named fields) |
| 0x28478 | PA_CL_VPORT_YOFFSET_2 | (whole register, no named fields) |
| 0x2847C | PA_CL_VPORT_ZSCALE_2 | (whole register, no named fields) |
| 0x28480 | PA_CL_VPORT_ZOFFSET_2 | (whole register, no named fields) |
| 0x28484 | PA_CL_VPORT_XSCALE_3 | (whole register, no named fields) |
| 0x28488 | PA_CL_VPORT_XOFFSET_3 | (whole register, no named fields) |
| 0x2848C | PA_CL_VPORT_YSCALE_3 | (whole register, no named fields) |
| 0x28490 | PA_CL_VPORT_YOFFSET_3 | (whole register, no named fields) |
| 0x28494 | PA_CL_VPORT_ZSCALE_3 | (whole register, no named fields) |
| 0x28498 | PA_CL_VPORT_ZOFFSET_3 | (whole register, no named fields) |
| 0x2849C | PA_CL_VPORT_XSCALE_4 | (whole register, no named fields) |
| 0x284A0 | PA_CL_VPORT_XOFFSET_4 | (whole register, no named fields) |
| 0x284A4 | PA_CL_VPORT_YSCALE_4 | (whole register, no named fields) |
| 0x284A8 | PA_CL_VPORT_YOFFSET_4 | (whole register, no named fields) |
| 0x284AC | PA_CL_VPORT_ZSCALE_4 | (whole register, no named fields) |
| 0x284B0 | PA_CL_VPORT_ZOFFSET_4 | (whole register, no named fields) |
| 0x284B4 | PA_CL_VPORT_XSCALE_5 | (whole register, no named fields) |
| 0x284B8 | PA_CL_VPORT_XOFFSET_5 | (whole register, no named fields) |
| 0x284BC | PA_CL_VPORT_YSCALE_5 | (whole register, no named fields) |
| 0x284C0 | PA_CL_VPORT_YOFFSET_5 | (whole register, no named fields) |
| 0x284C4 | PA_CL_VPORT_ZSCALE_5 | (whole register, no named fields) |
| 0x284C8 | PA_CL_VPORT_ZOFFSET_5 | (whole register, no named fields) |
| 0x284CC | PA_CL_VPORT_XSCALE_6 | (whole register, no named fields) |
| 0x284D0 | PA_CL_VPORT_XOFFSET_6 | (whole register, no named fields) |
| 0x284D4 | PA_CL_VPORT_YSCALE_6 | (whole register, no named fields) |
| 0x284D8 | PA_CL_VPORT_YOFFSET_6 | (whole register, no named fields) |
| 0x284DC | PA_CL_VPORT_ZSCALE_6 | (whole register, no named fields) |
| 0x284E0 | PA_CL_VPORT_ZOFFSET_6 | (whole register, no named fields) |
| 0x284E4 | PA_CL_VPORT_XSCALE_7 | (whole register, no named fields) |
| 0x284E8 | PA_CL_VPORT_XOFFSET_7 | (whole register, no named fields) |
| 0x284EC | PA_CL_VPORT_YSCALE_7 | (whole register, no named fields) |
| 0x284F0 | PA_CL_VPORT_YOFFSET_7 | (whole register, no named fields) |
| 0x284F4 | PA_CL_VPORT_ZSCALE_7 | (whole register, no named fields) |
| 0x284F8 | PA_CL_VPORT_ZOFFSET_7 | (whole register, no named fields) |
| 0x284FC | PA_CL_VPORT_XSCALE_8 | (whole register, no named fields) |
| 0x28500 | PA_CL_VPORT_XOFFSET_8 | (whole register, no named fields) |
| 0x28504 | PA_CL_VPORT_YSCALE_8 | (whole register, no named fields) |
| 0x28508 | PA_CL_VPORT_YOFFSET_8 | (whole register, no named fields) |
| 0x2850C | PA_CL_VPORT_ZSCALE_8 | (whole register, no named fields) |
| 0x28510 | PA_CL_VPORT_ZOFFSET_8 | (whole register, no named fields) |
| 0x28514 | PA_CL_VPORT_XSCALE_9 | (whole register, no named fields) |
| 0x28518 | PA_CL_VPORT_XOFFSET_9 | (whole register, no named fields) |
| 0x2851C | PA_CL_VPORT_YSCALE_9 | (whole register, no named fields) |
| 0x28520 | PA_CL_VPORT_YOFFSET_9 | (whole register, no named fields) |
| 0x28524 | PA_CL_VPORT_ZSCALE_9 | (whole register, no named fields) |
| 0x28528 | PA_CL_VPORT_ZOFFSET_9 | (whole register, no named fields) |
| 0x2852C | PA_CL_VPORT_XSCALE_10 | (whole register, no named fields) |
| 0x28530 | PA_CL_VPORT_XOFFSET_10 | (whole register, no named fields) |
| 0x28534 | PA_CL_VPORT_YSCALE_10 | (whole register, no named fields) |
| 0x28538 | PA_CL_VPORT_YOFFSET_10 | (whole register, no named fields) |
| 0x2853C | PA_CL_VPORT_ZSCALE_10 | (whole register, no named fields) |
| 0x28540 | PA_CL_VPORT_ZOFFSET_10 | (whole register, no named fields) |
| 0x28544 | PA_CL_VPORT_XSCALE_11 | (whole register, no named fields) |
| 0x28548 | PA_CL_VPORT_XOFFSET_11 | (whole register, no named fields) |
| 0x2854C | PA_CL_VPORT_YSCALE_11 | (whole register, no named fields) |
| 0x28550 | PA_CL_VPORT_YOFFSET_11 | (whole register, no named fields) |
| 0x28554 | PA_CL_VPORT_ZSCALE_11 | (whole register, no named fields) |
| 0x28558 | PA_CL_VPORT_ZOFFSET_11 | (whole register, no named fields) |
| 0x2855C | PA_CL_VPORT_XSCALE_12 | (whole register, no named fields) |
| 0x28560 | PA_CL_VPORT_XOFFSET_12 | (whole register, no named fields) |
| 0x28564 | PA_CL_VPORT_YSCALE_12 | (whole register, no named fields) |
| 0x28568 | PA_CL_VPORT_YOFFSET_12 | (whole register, no named fields) |
| 0x2856C | PA_CL_VPORT_ZSCALE_12 | (whole register, no named fields) |
| 0x28570 | PA_CL_VPORT_ZOFFSET_12 | (whole register, no named fields) |
| 0x28574 | PA_CL_VPORT_XSCALE_13 | (whole register, no named fields) |
| 0x28578 | PA_CL_VPORT_XOFFSET_13 | (whole register, no named fields) |
| 0x2857C | PA_CL_VPORT_YSCALE_13 | (whole register, no named fields) |
| 0x28580 | PA_CL_VPORT_YOFFSET_13 | (whole register, no named fields) |
| 0x28584 | PA_CL_VPORT_ZSCALE_13 | (whole register, no named fields) |
| 0x28588 | PA_CL_VPORT_ZOFFSET_13 | (whole register, no named fields) |
| 0x2858C | PA_CL_VPORT_XSCALE_14 | (whole register, no named fields) |
| 0x28590 | PA_CL_VPORT_XOFFSET_14 | (whole register, no named fields) |
| 0x28594 | PA_CL_VPORT_YSCALE_14 | (whole register, no named fields) |
| 0x28598 | PA_CL_VPORT_YOFFSET_14 | (whole register, no named fields) |
| 0x2859C | PA_CL_VPORT_ZSCALE_14 | (whole register, no named fields) |
| 0x285A0 | PA_CL_VPORT_ZOFFSET_14 | (whole register, no named fields) |
| 0x285A4 | PA_CL_VPORT_XSCALE_15 | (whole register, no named fields) |
| 0x285A8 | PA_CL_VPORT_XOFFSET_15 | (whole register, no named fields) |
| 0x285AC | PA_CL_VPORT_YSCALE_15 | (whole register, no named fields) |
| 0x285B0 | PA_CL_VPORT_YOFFSET_15 | (whole register, no named fields) |
| 0x285B4 | PA_CL_VPORT_ZSCALE_15 | (whole register, no named fields) |
| 0x285B8 | PA_CL_VPORT_ZOFFSET_15 | (whole register, no named fields) |
| 0x285BC | PA_CL_UCP_0_X | (whole register, no named fields) |
| 0x285C0 | PA_CL_UCP_0_Y | (whole register, no named fields) |
| 0x285C4 | PA_CL_UCP_0_Z | (whole register, no named fields) |
| 0x285C8 | PA_CL_UCP_0_W | (whole register, no named fields) |
| 0x285CC | PA_CL_UCP_1_X | (whole register, no named fields) |
| 0x285D0 | PA_CL_UCP_1_Y | (whole register, no named fields) |
| 0x285D4 | PA_CL_UCP_1_Z | (whole register, no named fields) |
| 0x285D8 | PA_CL_UCP_1_W | (whole register, no named fields) |
| 0x285DC | PA_CL_UCP_2_X | (whole register, no named fields) |
| 0x285E0 | PA_CL_UCP_2_Y | (whole register, no named fields) |
| 0x285E4 | PA_CL_UCP_2_Z | (whole register, no named fields) |
| 0x285E8 | PA_CL_UCP_2_W | (whole register, no named fields) |
| 0x285EC | PA_CL_UCP_3_X | (whole register, no named fields) |
| 0x285F0 | PA_CL_UCP_3_Y | (whole register, no named fields) |
| 0x285F4 | PA_CL_UCP_3_Z | (whole register, no named fields) |
| 0x285F8 | PA_CL_UCP_3_W | (whole register, no named fields) |
| 0x285FC | PA_CL_UCP_4_X | (whole register, no named fields) |
| 0x28600 | PA_CL_UCP_4_Y | (whole register, no named fields) |
| 0x28604 | PA_CL_UCP_4_Z | (whole register, no named fields) |
| 0x28608 | PA_CL_UCP_4_W | (whole register, no named fields) |
| 0x2860C | PA_CL_UCP_5_X | (whole register, no named fields) |
| 0x28610 | PA_CL_UCP_5_Y | (whole register, no named fields) |
| 0x28614 | PA_CL_UCP_5_Z | (whole register, no named fields) |
| 0x28618 | PA_CL_UCP_5_W | (whole register, no named fields) |
| 0x2861C | PA_CL_PROG_NEAR_CLIP_Z | (whole register, no named fields) |
| 0x28644 | SPI_PS_INPUT_CNTL_0 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28648 | SPI_PS_INPUT_CNTL_1 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x2864C | SPI_PS_INPUT_CNTL_2 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28650 | SPI_PS_INPUT_CNTL_3 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28654 | SPI_PS_INPUT_CNTL_4 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28658 | SPI_PS_INPUT_CNTL_5 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x2865C | SPI_PS_INPUT_CNTL_6 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28660 | SPI_PS_INPUT_CNTL_7 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28664 | SPI_PS_INPUT_CNTL_8 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28668 | SPI_PS_INPUT_CNTL_9 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x2866C | SPI_PS_INPUT_CNTL_10 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28670 | SPI_PS_INPUT_CNTL_11 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28674 | SPI_PS_INPUT_CNTL_12 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28678 | SPI_PS_INPUT_CNTL_13 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x2867C | SPI_PS_INPUT_CNTL_14 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28680 | SPI_PS_INPUT_CNTL_15 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28684 | SPI_PS_INPUT_CNTL_16 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28688 | SPI_PS_INPUT_CNTL_17 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x2868C | SPI_PS_INPUT_CNTL_18 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28690 | SPI_PS_INPUT_CNTL_19 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `CYL_WRAP` [16:13]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28694 | SPI_PS_INPUT_CNTL_20 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28698 | SPI_PS_INPUT_CNTL_21 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x2869C | SPI_PS_INPUT_CNTL_22 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286A0 | SPI_PS_INPUT_CNTL_23 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286A4 | SPI_PS_INPUT_CNTL_24 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286A8 | SPI_PS_INPUT_CNTL_25 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286AC | SPI_PS_INPUT_CNTL_26 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286B0 | SPI_PS_INPUT_CNTL_27 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286B4 | SPI_PS_INPUT_CNTL_28 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286B8 | SPI_PS_INPUT_CNTL_29 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286BC | SPI_PS_INPUT_CNTL_30 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286C0 | SPI_PS_INPUT_CNTL_31 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x286C4 | SPI_VS_OUT_CONFIG | `VS_EXPORT_COUNT` [5:1]; `VS_HALF_PACK` [6] |
| 0x286CC | SPI_PS_INPUT_ENA | `PERSP_SAMPLE_ENA` [0]; `PERSP_CENTER_ENA` [1]; `PERSP_CENTROID_ENA` [2]; `PERSP_PULL_MODEL_ENA` [3]; `LINEAR_SAMPLE_ENA` [4]; `LINEAR_CENTER_ENA` [5]; `LINEAR_CENTROID_ENA` [6]; `LINE_STIPPLE_TEX_ENA` [7]; `POS_X_FLOAT_ENA` [8]; `POS_Y_FLOAT_ENA` [9]; `POS_Z_FLOAT_ENA` [10]; `POS_W_FLOAT_ENA` [11]; `FRONT_FACE_ENA` [12]; `ANCILLARY_ENA` [13]; `SAMPLE_COVERAGE_ENA` [14]; `POS_FIXED_PT_ENA` [15] |
| 0x286D0 | SPI_PS_INPUT_ADDR | `PERSP_SAMPLE_ENA` [0]; `PERSP_CENTER_ENA` [1]; `PERSP_CENTROID_ENA` [2]; `PERSP_PULL_MODEL_ENA` [3]; `LINEAR_SAMPLE_ENA` [4]; `LINEAR_CENTER_ENA` [5]; `LINEAR_CENTROID_ENA` [6]; `LINE_STIPPLE_TEX_ENA` [7]; `POS_X_FLOAT_ENA` [8]; `POS_Y_FLOAT_ENA` [9]; `POS_Z_FLOAT_ENA` [10]; `POS_W_FLOAT_ENA` [11]; `FRONT_FACE_ENA` [12]; `ANCILLARY_ENA` [13]; `SAMPLE_COVERAGE_ENA` [14]; `POS_FIXED_PT_ENA` [15] |
| 0x286D4 | SPI_INTERP_CONTROL_0 | `FLAT_SHADE_ENA` [0]; `PNT_SPRITE_ENA` [1]; `PNT_SPRITE_OVRD_X` [4:2] (SPI_PNT_SPRITE_OVERRIDE); `PNT_SPRITE_OVRD_Y` [7:5] (SPI_PNT_SPRITE_OVERRIDE); `PNT_SPRITE_OVRD_Z` [10:8] (SPI_PNT_SPRITE_OVERRIDE); `PNT_SPRITE_OVRD_W` [13:11] (SPI_PNT_SPRITE_OVERRIDE); `PNT_SPRITE_TOP_1` [14] |
| 0x286D8 | SPI_PS_IN_CONTROL | `NUM_INTERP` [5:0]; `PARAM_GEN` [6]; `OFFCHIP_PARAM_EN` [7]; `LATE_PC_DEALLOC` [8]; `BC_OPTIMIZE_DISABLE` [14] |
| 0x286E0 | SPI_BARYC_CNTL | `PERSP_CENTER_CNTL` [0]; `PERSP_CENTROID_CNTL` [4]; `LINEAR_CENTER_CNTL` [8]; `LINEAR_CENTROID_CNTL` [12]; `POS_FLOAT_LOCATION` [17:16]; `POS_FLOAT_ULC` [20]; `FRONT_FACE_ALL_BITS` [24] |
| 0x286E8 | SPI_TMPRING_SIZE | `WAVES` [11:0]; `WAVESIZE` [24:12] |
| 0x2870C | SPI_SHADER_POS_FORMAT | `POS0_EXPORT_FORMAT` [3:0] (SPI_SHADER_FORMAT); `POS1_EXPORT_FORMAT` [7:4] (SPI_SHADER_FORMAT); `POS2_EXPORT_FORMAT` [11:8] (SPI_SHADER_FORMAT); `POS3_EXPORT_FORMAT` [15:12] (SPI_SHADER_FORMAT) |
| 0x28710 | SPI_SHADER_Z_FORMAT | `Z_EXPORT_FORMAT` [3:0] (SPI_SHADER_EX_FORMAT) |
| 0x28714 | SPI_SHADER_COL_FORMAT | `COL0_EXPORT_FORMAT` [3:0] (SPI_SHADER_EX_FORMAT); `COL1_EXPORT_FORMAT` [7:4] (SPI_SHADER_EX_FORMAT); `COL2_EXPORT_FORMAT` [11:8] (SPI_SHADER_EX_FORMAT); `COL3_EXPORT_FORMAT` [15:12] (SPI_SHADER_EX_FORMAT); `COL4_EXPORT_FORMAT` [19:16] (SPI_SHADER_EX_FORMAT); `COL5_EXPORT_FORMAT` [23:20] (SPI_SHADER_EX_FORMAT); `COL6_EXPORT_FORMAT` [27:24] (SPI_SHADER_EX_FORMAT); `COL7_EXPORT_FORMAT` [31:28] (SPI_SHADER_EX_FORMAT) |
| 0x28754 | SX_PS_DOWNCONVERT | `MRT0` [3:0] (SX_DOWNCONVERT_FORMAT); `MRT1` [7:4] (SX_DOWNCONVERT_FORMAT); `MRT2` [11:8] (SX_DOWNCONVERT_FORMAT); `MRT3` [15:12] (SX_DOWNCONVERT_FORMAT); `MRT4` [19:16] (SX_DOWNCONVERT_FORMAT); `MRT5` [23:20] (SX_DOWNCONVERT_FORMAT); `MRT6` [27:24] (SX_DOWNCONVERT_FORMAT); `MRT7` [31:28] (SX_DOWNCONVERT_FORMAT) |
| 0x28758 | SX_BLEND_OPT_EPSILON | `MRT0_EPSILON` [3:0] (SX_BLEND_OPT_EPSILON__MRT0_EPSILON); `MRT1_EPSILON` [7:4]; `MRT2_EPSILON` [11:8]; `MRT3_EPSILON` [15:12]; `MRT4_EPSILON` [19:16]; `MRT5_EPSILON` [23:20]; `MRT6_EPSILON` [27:24]; `MRT7_EPSILON` [31:28] |
| 0x2875C | SX_BLEND_OPT_CONTROL | `MRT0_COLOR_OPT_DISABLE` [0]; `MRT0_ALPHA_OPT_DISABLE` [1]; `MRT1_COLOR_OPT_DISABLE` [4]; `MRT1_ALPHA_OPT_DISABLE` [5]; `MRT2_COLOR_OPT_DISABLE` [8]; `MRT2_ALPHA_OPT_DISABLE` [9]; `MRT3_COLOR_OPT_DISABLE` [12]; `MRT3_ALPHA_OPT_DISABLE` [13]; `MRT4_COLOR_OPT_DISABLE` [16]; `MRT4_ALPHA_OPT_DISABLE` [17]; `MRT5_COLOR_OPT_DISABLE` [20]; `MRT5_ALPHA_OPT_DISABLE` [21]; `MRT6_COLOR_OPT_DISABLE` [24]; `MRT6_ALPHA_OPT_DISABLE` [25]; `MRT7_COLOR_OPT_DISABLE` [28]; `MRT7_ALPHA_OPT_DISABLE` [29]; `PIXEN_ZERO_OPT_DISABLE` [31] |
| 0x28760 | SX_MRT0_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x28764 | SX_MRT1_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x28768 | SX_MRT2_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x2876C | SX_MRT3_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x28770 | SX_MRT4_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x28774 | SX_MRT5_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x28778 | SX_MRT6_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x2877C | SX_MRT7_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x28780 | CB_BLEND0_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x28784 | CB_BLEND1_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x28788 | CB_BLEND2_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x2878C | CB_BLEND3_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x28790 | CB_BLEND4_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x28794 | CB_BLEND5_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x28798 | CB_BLEND6_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x2879C | CB_BLEND7_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x287A0 | CB_MRT0_EPITCH | `EPITCH` [15:0] |
| 0x287A4 | CB_MRT1_EPITCH | `EPITCH` [15:0] |
| 0x287A8 | CB_MRT2_EPITCH | `EPITCH` [15:0] |
| 0x287AC | CB_MRT3_EPITCH | `EPITCH` [15:0] |
| 0x287B0 | CB_MRT4_EPITCH | `EPITCH` [15:0] |
| 0x287B4 | CB_MRT5_EPITCH | `EPITCH` [15:0] |
| 0x287B8 | CB_MRT6_EPITCH | `EPITCH` [15:0] |
| 0x287BC | CB_MRT7_EPITCH | `EPITCH` [15:0] |
| 0x287CC | CS_COPY_STATE | `SRC_STATE_ID` [2:0] |
| 0x287D0 | GFX_COPY_STATE | `SRC_STATE_ID` [2:0] |
| 0x287D4 | PA_CL_POINT_X_RAD | (whole register, no named fields) |
| 0x287D8 | PA_CL_POINT_Y_RAD | (whole register, no named fields) |
| 0x287DC | PA_CL_POINT_SIZE | (whole register, no named fields) |
| 0x287E0 | PA_CL_POINT_CULL_RAD | (whole register, no named fields) |
| 0x287E4 | VGT_DMA_BASE_HI | `BASE_ADDR` [15:0] |
| 0x287E8 | VGT_DMA_BASE | (whole register, no named fields) |
| 0x287F0 | VGT_DRAW_INITIATOR | `SOURCE_SELECT` [1:0] (VGT_DI_SOURCE_SELECT); `MAJOR_MODE` [3:2] (VGT_DI_MAJOR_MODE_SELECT); `SPRITE_EN_R6XX` [4]; `NOT_EOP` [5]; `USE_OPAQUE` [6]; `UNROLLED_INST` [7]; `GRBM_SKEW_NO_DEC` [8]; `REG_RT_INDEX` [31:29] |
| 0x287F4 | VGT_IMMED_DATA | (whole register, no named fields) |
| 0x287F8 | VGT_EVENT_ADDRESS_REG | `ADDRESS_LOW` [27:0] |
| 0x28800 | DB_DEPTH_CONTROL | `STENCIL_ENABLE` [0]; `Z_ENABLE` [1]; `Z_WRITE_ENABLE` [2]; `DEPTH_BOUNDS_ENABLE` [3]; `ZFUNC` [6:4] (CompareFrag); `BACKFACE_ENABLE` [7]; `STENCILFUNC` [10:8] (CompareFrag); `STENCILFUNC_BF` [22:20] (CompareFrag); `ENABLE_COLOR_WRITES_ON_DEPTH_FAIL` [30]; `DISABLE_COLOR_WRITES_ON_DEPTH_PASS` [31] |
| 0x28804 | DB_EQAA | `MAX_ANCHOR_SAMPLES` [2:0]; `PS_ITER_SAMPLES` [6:4]; `MASK_EXPORT_NUM_SAMPLES` [10:8]; `ALPHA_TO_MASK_NUM_SAMPLES` [14:12]; `HIGH_QUALITY_INTERSECTIONS` [16]; `INCOHERENT_EQAA_READS` [17]; `INTERPOLATE_COMP_Z` [18]; `INTERPOLATE_SRC_Z` [19]; `STATIC_ANCHOR_ASSOCIATIONS` [20]; `ALPHA_TO_MASK_EQAA_DISABLE` [21]; `OVERRASTERIZATION_AMOUNT` [26:24]; `ENABLE_POSTZ_OVERRASTERIZATION` [27] |
| 0x28808 | CB_COLOR_CONTROL | `DISABLE_DUAL_QUAD` [0]; `DEGAMMA_ENABLE` [3]; `MODE` [6:4] (CBMode); `ROP3` [23:16] (ROP3) |
| 0x2880C | DB_SHADER_CONTROL | `Z_EXPORT_ENABLE` [0]; `STENCIL_TEST_VAL_EXPORT_ENABLE` [1]; `STENCIL_OP_VAL_EXPORT_ENABLE` [2]; `Z_ORDER` [5:4] (ZOrder); `KILL_ENABLE` [6]; `COVERAGE_TO_MASK_ENABLE` [7]; `MASK_EXPORT_ENABLE` [8]; `EXEC_ON_HIER_FAIL` [9]; `EXEC_ON_NOOP` [10]; `ALPHA_TO_MASK_DISABLE` [11]; `DEPTH_BEFORE_SHADER` [12]; `CONSERVATIVE_Z_EXPORT` [14:13] (ConservativeZExport); `DUAL_QUAD_DISABLE` [15]; `PRIMITIVE_ORDERED_PIXEL_SHADER` [16]; `EXEC_IF_OVERLAPPED` [17]; `POPS_OVERLAP_NUM_SAMPLES` [22:20] |
| 0x28810 | PA_CL_CLIP_CNTL | `UCP_ENA_0` [0]; `UCP_ENA_1` [1]; `UCP_ENA_2` [2]; `UCP_ENA_3` [3]; `UCP_ENA_4` [4]; `UCP_ENA_5` [5]; `PS_UCP_Y_SCALE_NEG` [13]; `PS_UCP_MODE` [15:14]; `CLIP_DISABLE` [16]; `UCP_CULL_ONLY_ENA` [17]; `BOUNDARY_EDGE_FLAG_ENA` [18]; `DX_CLIP_SPACE_DEF` [19]; `DIS_CLIP_ERR_DETECT` [20]; `VTX_KILL_OR` [21]; `DX_RASTERIZATION_KILL` [22]; `DX_LINEAR_ATTR_CLIP_ENA` [24]; `VTE_VPORT_PROVOKE_DISABLE` [25]; `ZCLIP_NEAR_DISABLE` [26]; `ZCLIP_FAR_DISABLE` [27]; `ZCLIP_PROG_NEAR_ENA` [28] |
| 0x28814 | PA_SU_SC_MODE_CNTL | `CULL_FRONT` [0]; `CULL_BACK` [1]; `FACE` [2]; `POLY_MODE` [4:3] (PA_SU_SC_MODE_CNTL__POLY_MODE); `POLYMODE_FRONT_PTYPE` [7:5] (PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE); `POLYMODE_BACK_PTYPE` [10:8] (PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE); `POLY_OFFSET_FRONT_ENABLE` [11]; `POLY_OFFSET_BACK_ENABLE` [12]; `POLY_OFFSET_PARA_ENABLE` [13]; `VTX_WINDOW_OFFSET_ENABLE` [16]; `PROVOKING_VTX_LAST` [19]; `PERSP_CORR_DIS` [20]; `MULTI_PRIM_IB_ENA` [21]; `RIGHT_TRIANGLE_ALTERNATE_GRADIENT_REF` [22]; `NEW_QUAD_DECOMPOSITION` [23] |
| 0x28818 | PA_CL_VTE_CNTL | `VPORT_X_SCALE_ENA` [0]; `VPORT_X_OFFSET_ENA` [1]; `VPORT_Y_SCALE_ENA` [2]; `VPORT_Y_OFFSET_ENA` [3]; `VPORT_Z_SCALE_ENA` [4]; `VPORT_Z_OFFSET_ENA` [5]; `VTX_XY_FMT` [8]; `VTX_Z_FMT` [9]; `VTX_W0_FMT` [10]; `PERFCOUNTER_REF` [11] |
| 0x2881C | PA_CL_VS_OUT_CNTL | `CLIP_DIST_ENA_0` [0]; `CLIP_DIST_ENA_1` [1]; `CLIP_DIST_ENA_2` [2]; `CLIP_DIST_ENA_3` [3]; `CLIP_DIST_ENA_4` [4]; `CLIP_DIST_ENA_5` [5]; `CLIP_DIST_ENA_6` [6]; `CLIP_DIST_ENA_7` [7]; `CULL_DIST_ENA_0` [8]; `CULL_DIST_ENA_1` [9]; `CULL_DIST_ENA_2` [10]; `CULL_DIST_ENA_3` [11]; `CULL_DIST_ENA_4` [12]; `CULL_DIST_ENA_5` [13]; `CULL_DIST_ENA_6` [14]; `CULL_DIST_ENA_7` [15]; `USE_VTX_POINT_SIZE` [16]; `USE_VTX_EDGE_FLAG` [17]; `USE_VTX_RENDER_TARGET_INDX` [18]; `USE_VTX_VIEWPORT_INDX` [19]; `USE_VTX_KILL_FLAG` [20]; `VS_OUT_MISC_VEC_ENA` [21]; `VS_OUT_CCDIST0_VEC_ENA` [22]; `VS_OUT_CCDIST1_VEC_ENA` [23]; `VS_OUT_MISC_SIDE_BUS_ENA` [24]; `USE_VTX_GS_CUT_FLAG` [25]; `USE_VTX_LINE_WIDTH` [26]; `USE_VTX_SHD_OBJPRIM_ID` [27] |
| 0x28820 | PA_CL_NANINF_CNTL | `VTE_XY_INF_DISCARD` [0]; `VTE_Z_INF_DISCARD` [1]; `VTE_W_INF_DISCARD` [2]; `VTE_0XNANINF_IS_0` [3]; `VTE_XY_NAN_RETAIN` [4]; `VTE_Z_NAN_RETAIN` [5]; `VTE_W_NAN_RETAIN` [6]; `VTE_W_RECIP_NAN_IS_0` [7]; `VS_XY_NAN_TO_INF` [8]; `VS_XY_INF_RETAIN` [9]; `VS_Z_NAN_TO_INF` [10]; `VS_Z_INF_RETAIN` [11]; `VS_W_NAN_TO_INF` [12]; `VS_W_INF_RETAIN` [13]; `VS_CLIP_DIST_INF_DISCARD` [14]; `VTE_NO_OUTPUT_NEG_0` [20] |
| 0x28824 | PA_SU_LINE_STIPPLE_CNTL | `LINE_STIPPLE_RESET` [1:0]; `EXPAND_FULL_LENGTH` [2]; `FRACTIONAL_ACCUM` [3]; `DIAMOND_ADJUST` [4] |
| 0x28828 | PA_SU_LINE_STIPPLE_SCALE | (whole register, no named fields) |
| 0x2882C | PA_SU_PRIM_FILTER_CNTL | `TRIANGLE_FILTER_DISABLE` [0]; `LINE_FILTER_DISABLE` [1]; `POINT_FILTER_DISABLE` [2]; `RECTANGLE_FILTER_DISABLE` [3]; `TRIANGLE_EXPAND_ENA` [4]; `LINE_EXPAND_ENA` [5]; `POINT_EXPAND_ENA` [6]; `RECTANGLE_EXPAND_ENA` [7]; `PRIM_EXPAND_CONSTANT` [15:8]; `XMAX_RIGHT_EXCLUSION` [30]; `YMAX_BOTTOM_EXCLUSION` [31] |
| 0x28830 | PA_SU_SMALL_PRIM_FILTER_CNTL | `SMALL_PRIM_FILTER_ENABLE` [0]; `TRIANGLE_FILTER_DISABLE` [1]; `LINE_FILTER_DISABLE` [2]; `POINT_FILTER_DISABLE` [3]; `RECTANGLE_FILTER_DISABLE` [4]; `SC_1XMSAA_COMPATIBLE_DISABLE` [6] |
| 0x28834 | PA_CL_OBJPRIM_ID_CNTL | `OBJ_ID_SEL` [0]; `ADD_PIPED_PRIM_ID` [1]; `EN_32BIT_OBJPRIMID` [2] |
| 0x28838 | PA_CL_NGG_CNTL | `VERTEX_REUSE_OFF` [0]; `INDEX_BUF_EDGE_FLAG_ENA` [1] |
| 0x2883C | PA_SU_OVER_RASTERIZATION_CNTL | `DISCARD_0_AREA_TRIANGLES` [0]; `DISCARD_0_AREA_LINES` [1]; `DISCARD_0_AREA_POINTS` [2]; `DISCARD_0_AREA_RECTANGLES` [3]; `USE_PROVOKING_ZW` [4] |
| 0x28840 | PA_STEREO_CNTL | `EN_STEREO` [0]; `STEREO_MODE` [4:1]; `RT_SLICE_MODE` [7:5]; `RT_SLICE_OFFSET` [9:8]; `VP_ID_MODE` [12:10]; `VP_ID_OFFSET` [16:13] |
| 0x28A00 | PA_SU_POINT_SIZE | `HEIGHT` [15:0]; `WIDTH` [31:16] |
| 0x28A04 | PA_SU_POINT_MINMAX | `MIN_SIZE` [15:0]; `MAX_SIZE` [31:16] |
| 0x28A08 | PA_SU_LINE_CNTL | `WIDTH` [15:0] |
| 0x28A0C | PA_SC_LINE_STIPPLE | `LINE_PATTERN` [15:0]; `REPEAT_COUNT` [23:16]; `PATTERN_BIT_ORDER` [28]; `AUTO_RESET_CNTL` [30:29] |
| 0x28A10 | VGT_OUTPUT_PATH_CNTL | `PATH_SELECT` [2:0] |
| 0x28A14 | VGT_HOS_CNTL | `TESS_MODE` [1:0] |
| 0x28A18 | VGT_HOS_MAX_TESS_LEVEL | (whole register, no named fields) |
| 0x28A1C | VGT_HOS_MIN_TESS_LEVEL | (whole register, no named fields) |
| 0x28A20 | VGT_HOS_REUSE_DEPTH | `REUSE_DEPTH` [7:0] |
| 0x28A24 | VGT_GROUP_PRIM_TYPE | `PRIM_TYPE` [4:0] (VGT_DI_PRIM_TYPE); `RETAIN_ORDER` [14]; `RETAIN_QUADS` [15]; `PRIM_ORDER` [18:16] |
| 0x28A28 | VGT_GROUP_FIRST_DECR | `FIRST_DECR` [3:0] |
| 0x28A2C | VGT_GROUP_DECR | `DECR` [3:0] |
| 0x28A30 | VGT_GROUP_VECT_0_CNTL | `COMP_X_EN` [0]; `COMP_Y_EN` [1]; `COMP_Z_EN` [2]; `COMP_W_EN` [3]; `STRIDE` [15:8]; `SHIFT` [23:16] |
| 0x28A34 | VGT_GROUP_VECT_1_CNTL | `COMP_X_EN` [0]; `COMP_Y_EN` [1]; `COMP_Z_EN` [2]; `COMP_W_EN` [3]; `STRIDE` [15:8]; `SHIFT` [23:16] |
| 0x28A38 | VGT_GROUP_VECT_0_FMT_CNTL | `X_CONV` [3:0]; `X_OFFSET` [7:4]; `Y_CONV` [11:8]; `Y_OFFSET` [15:12]; `Z_CONV` [19:16]; `Z_OFFSET` [23:20]; `W_CONV` [27:24]; `W_OFFSET` [31:28] |
| 0x28A3C | VGT_GROUP_VECT_1_FMT_CNTL | `X_CONV` [3:0]; `X_OFFSET` [7:4]; `Y_CONV` [11:8]; `Y_OFFSET` [15:12]; `Z_CONV` [19:16]; `Z_OFFSET` [23:20]; `W_CONV` [27:24]; `W_OFFSET` [31:28] |
| 0x28A40 | VGT_GS_MODE | `MODE` [2:0] (VGT_GS_MODE_TYPE); `RESERVED_0` [3]; `CUT_MODE` [5:4] (VGT_GS_CUT_MODE); `RESERVED_1` [10:6]; `GS_C_PACK_EN` [11]; `RESERVED_2` [12]; `ES_PASSTHRU` [13]; `RESERVED_3` [14]; `RESERVED_4` [15]; `RESERVED_5` [16]; `PARTIAL_THD_AT_EOI` [17]; `SUPPRESS_CUTS` [18]; `ES_WRITE_OPTIMIZE` [19]; `GS_WRITE_OPTIMIZE` [20]; `ONCHIP` [22:21] |
| 0x28A44 | VGT_GS_ONCHIP_CNTL | `ES_VERTS_PER_SUBGRP` [10:0]; `GS_PRIMS_PER_SUBGRP` [21:11]; `GS_INST_PRIMS_IN_SUBGRP` [31:22] |
| 0x28A48 | PA_SC_MODE_CNTL_0 | `MSAA_ENABLE` [0]; `VPORT_SCISSOR_ENABLE` [1]; `LINE_STIPPLE_ENABLE` [2]; `SEND_UNLIT_STILES_TO_PKR` [3]; `SCALE_LINE_WIDTH_PAD` [4]; `ALTERNATE_RBS_PER_TILE` [5]; `COARSE_TILE_STARTS_ON_EVEN_RB` [6] |
| 0x28A4C | PA_SC_MODE_CNTL_1 | `WALK_SIZE` [0]; `WALK_ALIGNMENT` [1]; `WALK_ALIGN8_PRIM_FITS_ST` [2]; `WALK_FENCE_ENABLE` [3]; `WALK_FENCE_SIZE` [6:4]; `SUPERTILE_WALK_ORDER_ENABLE` [7]; `TILE_WALK_ORDER_ENABLE` [8]; `TILE_COVER_DISABLE` [9]; `TILE_COVER_NO_SCISSOR` [10]; `ZMM_LINE_EXTENT` [11]; `ZMM_LINE_OFFSET` [12]; `ZMM_RECT_EXTENT` [13]; `KILL_PIX_POST_HI_Z` [14]; `KILL_PIX_POST_DETAIL_MASK` [15]; `PS_ITER_SAMPLE` [16]; `MULTI_SHADER_ENGINE_PRIM_DISCARD_ENABLE` [17]; `MULTI_GPU_SUPERTILE_ENABLE` [18]; `GPU_ID_OVERRIDE_ENABLE` [19]; `GPU_ID_OVERRIDE` [23:20]; `MULTI_GPU_PRIM_DISCARD_ENABLE` [24]; `FORCE_EOV_CNTDWN_ENABLE` [25]; `FORCE_EOV_REZ_ENABLE` [26]; `OUT_OF_ORDER_PRIMITIVE_ENABLE` [27]; `OUT_OF_ORDER_WATER_MARK` [30:28] |
| 0x28A50 | VGT_ENHANCE | (whole register, no named fields) |
| 0x28A54 | VGT_GS_PER_ES | `GS_PER_ES` [10:0] |
| 0x28A58 | VGT_ES_PER_GS | `ES_PER_GS` [10:0] |
| 0x28A5C | VGT_GS_PER_VS | `GS_PER_VS` [3:0] |
| 0x28A60 | VGT_GSVS_RING_OFFSET_1 | `OFFSET` [14:0] |
| 0x28A64 | VGT_GSVS_RING_OFFSET_2 | `OFFSET` [14:0] |
| 0x28A68 | VGT_GSVS_RING_OFFSET_3 | `OFFSET` [14:0] |
| 0x28A6C | VGT_GS_OUT_PRIM_TYPE | `OUTPRIM_TYPE` [5:0] (VGT_GS_OUTPRIM_TYPE); `OUTPRIM_TYPE_1` [13:8] (VGT_GS_OUTPRIM_TYPE); `OUTPRIM_TYPE_2` [21:16] (VGT_GS_OUTPRIM_TYPE); `OUTPRIM_TYPE_3` [27:22] (VGT_GS_OUTPRIM_TYPE); `UNIQUE_TYPE_PER_STREAM` [31] |
| 0x28A70 | IA_ENHANCE | (whole register, no named fields) |
| 0x28A74 | VGT_DMA_SIZE | (whole register, no named fields) |
| 0x28A78 | VGT_DMA_MAX_SIZE | (whole register, no named fields) |
| 0x28A7C | VGT_DMA_INDEX_TYPE | `INDEX_TYPE` [1:0] (VGT_INDEX_TYPE_MODE); `SWAP_MODE` [3:2] (VGT_DMA_SWAP_MODE); `BUF_TYPE` [5:4] (VGT_DMA_BUF_TYPE); `RDREQ_POLICY` [6] (VGT_RDREQ_POLICY); `PRIMGEN_EN` [8]; `NOT_EOP` [9]; `REQ_PATH` [10] |
| 0x28A80 | WD_ENHANCE | (whole register, no named fields) |
| 0x28A84 | VGT_PRIMITIVEID_EN | `PRIMITIVEID_EN` [0]; `DISABLE_RESET_ON_EOI` [1]; `NGG_DISABLE_PROVOK_REUSE` [2] |
| 0x28A88 | VGT_DMA_NUM_INSTANCES | (whole register, no named fields) |
| 0x28A8C | VGT_PRIMITIVEID_RESET | (whole register, no named fields) |
| 0x28A90 | VGT_EVENT_INITIATOR | `EVENT_TYPE` [5:0] (VGT_EVENT_TYPE); `ADDRESS_HI` [26:10]; `EXTENDED_EVENT` [27] |
| 0x28A94 | VGT_GS_MAX_PRIMS_PER_SUBGROUP | `MAX_PRIMS_PER_SUBGROUP` [15:0] |
| 0x28A98 | VGT_DRAW_PAYLOAD_CNTL | `OBJPRIM_ID_EN` [0]; `EN_REG_RT_INDEX` [1]; `EN_PIPELINE_PRIMID` [2]; `OBJECT_ID_INST_EN` [3] |
| 0x28AA0 | VGT_INSTANCE_STEP_RATE_0 | (whole register, no named fields) |
| 0x28AA4 | VGT_INSTANCE_STEP_RATE_1 | (whole register, no named fields) |
| 0x28AAC | VGT_ESGS_RING_ITEMSIZE | `ITEMSIZE` [14:0] |
| 0x28AB0 | VGT_GSVS_RING_ITEMSIZE | `ITEMSIZE` [14:0] |
| 0x28AB4 | VGT_REUSE_OFF | `REUSE_OFF` [0] |
| 0x28AB8 | VGT_VTX_CNT_EN | `VTX_CNT_EN` [0] |
| 0x28ABC | DB_HTILE_SURFACE | `FULL_CACHE` [1]; `HTILE_USES_PRELOAD_WIN` [2]; `PRELOAD` [3]; `PREFETCH_WIDTH` [9:4]; `PREFETCH_HEIGHT` [15:10]; `DST_OUTSIDE_ZERO_TO_ONE` [16]; `PIPE_ALIGNED` [18]; `RB_ALIGNED` [19] |
| 0x28AC0 | DB_SRESULTS_COMPARE_STATE0 | `COMPAREFUNC0` [2:0] (CompareFrag); `COMPAREVALUE0` [11:4]; `COMPAREMASK0` [19:12]; `ENABLE0` [24] |
| 0x28AC4 | DB_SRESULTS_COMPARE_STATE1 | `COMPAREFUNC1` [2:0] (CompareFrag); `COMPAREVALUE1` [11:4]; `COMPAREMASK1` [19:12]; `ENABLE1` [24] |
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
| 0x28B28 | VGT_STRMOUT_DRAW_OPAQUE_OFFSET | (whole register, no named fields) |
| 0x28B2C | VGT_STRMOUT_DRAW_OPAQUE_BUFFER_FILLED_SIZE | (whole register, no named fields) |
| 0x28B30 | VGT_STRMOUT_DRAW_OPAQUE_VERTEX_STRIDE | `VERTEX_STRIDE` [8:0] |
| 0x28B38 | VGT_GS_MAX_VERT_OUT | `MAX_VERT_OUT` [10:0] |
| 0x28B50 | VGT_TESS_DISTRIBUTION | `ACCUM_ISOLINE` [7:0]; `ACCUM_TRI` [15:8]; `ACCUM_QUAD` [23:16]; `DONUT_SPLIT` [28:24]; `TRAP_SPLIT` [31:29] |
| 0x28B54 | VGT_SHADER_STAGES_EN | `LS_EN` [1:0] (VGT_STAGES_LS_EN); `HS_EN` [2] (VGT_STAGES_HS_EN); `ES_EN` [4:3] (VGT_STAGES_ES_EN); `GS_EN` [5] (VGT_STAGES_GS_EN); `VS_EN` [7:6] (VGT_STAGES_VS_EN); `DISPATCH_DRAW_EN` [9]; `DIS_DEALLOC_ACCUM_0` [10]; `DIS_DEALLOC_ACCUM_1` [11]; `VS_WAVE_ID_EN` [12]; `PRIMGEN_EN` [13]; `ORDERED_ID_MODE` [14]; `MAX_PRIMGRP_IN_WAVE` [18:15]; `GS_FAST_LAUNCH` [20:19] |
| 0x28B58 | VGT_LS_HS_CONFIG | `NUM_PATCHES` [7:0]; `HS_NUM_INPUT_CP` [13:8]; `HS_NUM_OUTPUT_CP` [19:14] |
| 0x28B5C | VGT_GS_VERT_ITEMSIZE | `ITEMSIZE` [14:0] |
| 0x28B60 | VGT_GS_VERT_ITEMSIZE_1 | `ITEMSIZE` [14:0] |
| 0x28B64 | VGT_GS_VERT_ITEMSIZE_2 | `ITEMSIZE` [14:0] |
| 0x28B68 | VGT_GS_VERT_ITEMSIZE_3 | `ITEMSIZE` [14:0] |
| 0x28B6C | VGT_TF_PARAM | `TYPE` [1:0] (VGT_TESS_TYPE); `PARTITIONING` [4:2] (VGT_TESS_PARTITION); `TOPOLOGY` [7:5] (VGT_TESS_TOPOLOGY); `RESERVED_REDUC_AXIS` [8]; `DEPRECATED` [9]; `DISABLE_DONUTS` [14]; `RDREQ_POLICY` [15] (VGT_RDREQ_POLICY); `DISTRIBUTION_MODE` [18:17] (VGT_DIST_MODE) |
| 0x28B70 | DB_ALPHA_TO_MASK | `ALPHA_TO_MASK_ENABLE` [0]; `ALPHA_TO_MASK_OFFSET0` [9:8]; `ALPHA_TO_MASK_OFFSET1` [11:10]; `ALPHA_TO_MASK_OFFSET2` [13:12]; `ALPHA_TO_MASK_OFFSET3` [15:14]; `OFFSET_ROUND` [16] |
| 0x28B74 | VGT_DISPATCH_DRAW_INDEX | (whole register, no named fields) |
| 0x28B78 | PA_SU_POLY_OFFSET_DB_FMT_CNTL | `POLY_OFFSET_NEG_NUM_DB_BITS` [7:0]; `POLY_OFFSET_DB_IS_FLOAT_FMT` [8] |
| 0x28B7C | PA_SU_POLY_OFFSET_CLAMP | (whole register, no named fields) |
| 0x28B80 | PA_SU_POLY_OFFSET_FRONT_SCALE | (whole register, no named fields) |
| 0x28B84 | PA_SU_POLY_OFFSET_FRONT_OFFSET | (whole register, no named fields) |
| 0x28B88 | PA_SU_POLY_OFFSET_BACK_SCALE | (whole register, no named fields) |
| 0x28B8C | PA_SU_POLY_OFFSET_BACK_OFFSET | (whole register, no named fields) |
| 0x28B90 | VGT_GS_INSTANCE_CNT | `ENABLE` [0]; `CNT` [8:2] |
| 0x28B94 | VGT_STRMOUT_CONFIG | `STREAMOUT_0_EN` [0]; `STREAMOUT_1_EN` [1]; `STREAMOUT_2_EN` [2]; `STREAMOUT_3_EN` [3]; `RAST_STREAM` [6:4]; `EN_PRIMS_NEEDED_CNT` [7]; `RAST_STREAM_MASK` [11:8]; `USE_RAST_STREAM_MASK` [31] |
| 0x28B98 | VGT_STRMOUT_BUFFER_CONFIG | `STREAM_0_BUFFER_EN` [3:0]; `STREAM_1_BUFFER_EN` [7:4]; `STREAM_2_BUFFER_EN` [11:8]; `STREAM_3_BUFFER_EN` [15:12] |
| 0x28B9C | VGT_DMA_EVENT_INITIATOR | `EVENT_TYPE` [5:0] (VGT_EVENT_TYPE); `ADDRESS_HI` [26:10]; `EXTENDED_EVENT` [27] |
| 0x28BD4 | PA_SC_CENTROID_PRIORITY_0 | `DISTANCE_0` [3:0]; `DISTANCE_1` [7:4]; `DISTANCE_2` [11:8]; `DISTANCE_3` [15:12]; `DISTANCE_4` [19:16]; `DISTANCE_5` [23:20]; `DISTANCE_6` [27:24]; `DISTANCE_7` [31:28] |
| 0x28BD8 | PA_SC_CENTROID_PRIORITY_1 | `DISTANCE_8` [3:0]; `DISTANCE_9` [7:4]; `DISTANCE_10` [11:8]; `DISTANCE_11` [15:12]; `DISTANCE_12` [19:16]; `DISTANCE_13` [23:20]; `DISTANCE_14` [27:24]; `DISTANCE_15` [31:28] |
| 0x28BDC | PA_SC_LINE_CNTL | `EXPAND_LINE_WIDTH` [9]; `LAST_PIXEL` [10]; `PERPENDICULAR_ENDCAP_ENA` [11]; `DX10_DIAMOND_TEST_ENA` [12]; `EXTRA_DX_DY_PRECISION` [13] |
| 0x28BE0 | PA_SC_AA_CONFIG | `MSAA_NUM_SAMPLES` [2:0]; `AA_MASK_CENTROID_DTMN` [4]; `MAX_SAMPLE_DIST` [16:13]; `MSAA_EXPOSED_SAMPLES` [22:20]; `DETAIL_TO_EXPOSED_MODE` [25:24]; `COVERAGE_TO_SHADER_SELECT` [27:26] (CovToShaderSel) |
| 0x28BE4 | PA_SU_VTX_CNTL | `PIX_CENTER` [0]; `ROUND_MODE` [2:1] (PA_SU_VTX_CNTL__ROUND_MODE); `QUANT_MODE` [5:3] (QUANT_MODE) |
| 0x28BE8 | PA_CL_GB_VERT_CLIP_ADJ | (whole register, no named fields) |
| 0x28BEC | PA_CL_GB_VERT_DISC_ADJ | (whole register, no named fields) |
| 0x28BF0 | PA_CL_GB_HORZ_CLIP_ADJ | (whole register, no named fields) |
| 0x28BF4 | PA_CL_GB_HORZ_DISC_ADJ | (whole register, no named fields) |
| 0x28BF8 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0 | `S0_X` [3:0]; `S0_Y` [7:4]; `S1_X` [11:8]; `S1_Y` [15:12]; `S2_X` [19:16]; `S2_Y` [23:20]; `S3_X` [27:24]; `S3_Y` [31:28] |
| 0x28BFC | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_1 | `S4_X` [3:0]; `S4_Y` [7:4]; `S5_X` [11:8]; `S5_Y` [15:12]; `S6_X` [19:16]; `S6_Y` [23:20]; `S7_X` [27:24]; `S7_Y` [31:28] |
| 0x28C00 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_2 | `S8_X` [3:0]; `S8_Y` [7:4]; `S9_X` [11:8]; `S9_Y` [15:12]; `S10_X` [19:16]; `S10_Y` [23:20]; `S11_X` [27:24]; `S11_Y` [31:28] |
| 0x28C04 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_3 | `S12_X` [3:0]; `S12_Y` [7:4]; `S13_X` [11:8]; `S13_Y` [15:12]; `S14_X` [19:16]; `S14_Y` [23:20]; `S15_X` [27:24]; `S15_Y` [31:28] |
| 0x28C08 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y0_0 | `S0_X` [3:0]; `S0_Y` [7:4]; `S1_X` [11:8]; `S1_Y` [15:12]; `S2_X` [19:16]; `S2_Y` [23:20]; `S3_X` [27:24]; `S3_Y` [31:28] |
| 0x28C0C | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y0_1 | `S4_X` [3:0]; `S4_Y` [7:4]; `S5_X` [11:8]; `S5_Y` [15:12]; `S6_X` [19:16]; `S6_Y` [23:20]; `S7_X` [27:24]; `S7_Y` [31:28] |
| 0x28C10 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y0_2 | `S8_X` [3:0]; `S8_Y` [7:4]; `S9_X` [11:8]; `S9_Y` [15:12]; `S10_X` [19:16]; `S10_Y` [23:20]; `S11_X` [27:24]; `S11_Y` [31:28] |
| 0x28C14 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y0_3 | `S12_X` [3:0]; `S12_Y` [7:4]; `S13_X` [11:8]; `S13_Y` [15:12]; `S14_X` [19:16]; `S14_Y` [23:20]; `S15_X` [27:24]; `S15_Y` [31:28] |
| 0x28C18 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y1_0 | `S0_X` [3:0]; `S0_Y` [7:4]; `S1_X` [11:8]; `S1_Y` [15:12]; `S2_X` [19:16]; `S2_Y` [23:20]; `S3_X` [27:24]; `S3_Y` [31:28] |
| 0x28C1C | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y1_1 | `S4_X` [3:0]; `S4_Y` [7:4]; `S5_X` [11:8]; `S5_Y` [15:12]; `S6_X` [19:16]; `S6_Y` [23:20]; `S7_X` [27:24]; `S7_Y` [31:28] |
| 0x28C20 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y1_2 | `S8_X` [3:0]; `S8_Y` [7:4]; `S9_X` [11:8]; `S9_Y` [15:12]; `S10_X` [19:16]; `S10_Y` [23:20]; `S11_X` [27:24]; `S11_Y` [31:28] |
| 0x28C24 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y1_3 | `S12_X` [3:0]; `S12_Y` [7:4]; `S13_X` [11:8]; `S13_Y` [15:12]; `S14_X` [19:16]; `S14_Y` [23:20]; `S15_X` [27:24]; `S15_Y` [31:28] |
| 0x28C28 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_0 | `S0_X` [3:0]; `S0_Y` [7:4]; `S1_X` [11:8]; `S1_Y` [15:12]; `S2_X` [19:16]; `S2_Y` [23:20]; `S3_X` [27:24]; `S3_Y` [31:28] |
| 0x28C2C | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_1 | `S4_X` [3:0]; `S4_Y` [7:4]; `S5_X` [11:8]; `S5_Y` [15:12]; `S6_X` [19:16]; `S6_Y` [23:20]; `S7_X` [27:24]; `S7_Y` [31:28] |
| 0x28C30 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_2 | `S8_X` [3:0]; `S8_Y` [7:4]; `S9_X` [11:8]; `S9_Y` [15:12]; `S10_X` [19:16]; `S10_Y` [23:20]; `S11_X` [27:24]; `S11_Y` [31:28] |
| 0x28C34 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_3 | `S12_X` [3:0]; `S12_Y` [7:4]; `S13_X` [11:8]; `S13_Y` [15:12]; `S14_X` [19:16]; `S14_Y` [23:20]; `S15_X` [27:24]; `S15_Y` [31:28] |
| 0x28C38 | PA_SC_AA_MASK_X0Y0_X1Y0 | `AA_MASK_X0Y0` [15:0]; `AA_MASK_X1Y0` [31:16] |
| 0x28C3C | PA_SC_AA_MASK_X0Y1_X1Y1 | `AA_MASK_X0Y1` [15:0]; `AA_MASK_X1Y1` [31:16] |
| 0x28C40 | PA_SC_SHADER_CONTROL | `REALIGN_DQUADS_AFTER_N_WAVES` [1:0]; `LOAD_COLLISION_WAVEID` [2]; `LOAD_INTRAWAVE_COLLISION` [3] |
| 0x28C44 | PA_SC_BINNER_CNTL_0 | `BINNING_MODE` [1:0] (BinningMode); `BIN_SIZE_X` [2]; `BIN_SIZE_Y` [3]; `BIN_SIZE_X_EXTEND` [6:4] (BinSizeExtend); `BIN_SIZE_Y_EXTEND` [9:7] (BinSizeExtend); `CONTEXT_STATES_PER_BIN` [12:10]; `PERSISTENT_STATES_PER_BIN` [17:13]; `DISABLE_START_OF_PRIM` [18]; `FPOVS_PER_BATCH` [26:19]; `OPTIMAL_BIN_SELECTION` [27]; `FLUSH_ON_BINNING_TRANSITION` [28] |
| 0x28C48 | PA_SC_BINNER_CNTL_1 | `MAX_ALLOC_COUNT` [15:0]; `MAX_PRIM_PER_BATCH` [31:16] |
| 0x28C4C | PA_SC_CONSERVATIVE_RASTERIZATION_CNTL | `OVER_RAST_ENABLE` [0]; `OVER_RAST_SAMPLE_SELECT` [4:1]; `UNDER_RAST_ENABLE` [5]; `UNDER_RAST_SAMPLE_SELECT` [9:6]; `PBB_UNCERTAINTY_REGION_ENABLE` [10]; `ZMM_TRI_EXTENT` [11]; `ZMM_TRI_OFFSET` [12]; `OVERRIDE_OVER_RAST_INNER_TO_NORMAL` [13]; `OVERRIDE_UNDER_RAST_INNER_TO_NORMAL` [14]; `DEGENERATE_OVERRIDE_INNER_TO_NORMAL_DISABLE` [15]; `UNCERTAINTY_REGION_MODE` [17:16] (ScUncertaintyRegionMode); `OUTER_UNCERTAINTY_EDGERULE_OVERRIDE` [18]; `INNER_UNCERTAINTY_EDGERULE_OVERRIDE` [19]; `NULL_SQUAD_AA_MASK_ENABLE` [20]; `COVERAGE_AA_MASK_ENABLE` [21]; `PREZ_AA_MASK_ENABLE` [22]; `POSTZ_AA_MASK_ENABLE` [23]; `CENTROID_SAMPLE_OVERRIDE` [24] |
| 0x28C50 | PA_SC_NGG_MODE_CNTL | `MAX_DEALLOCS_IN_WAVE` [10:0] |
| 0x28C58 | VGT_VERTEX_REUSE_BLOCK_CNTL | `VTX_REUSE_DEPTH` [7:0] |
| 0x28C5C | VGT_OUT_DEALLOC_CNTL | `DEALLOC_DIST` [6:0] |
| 0x28C60 | CB_COLOR0_BASE | (whole register, no named fields) |
| 0x28C64 | CB_COLOR0_BASE_EXT | `BASE_256B` [7:0] |
| 0x28C68 | CB_COLOR0_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28C6C | CB_COLOR0_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `MIP_LEVEL` [27:24] |
| 0x28C70 | CB_COLOR0_INFO | `ENDIAN` [1:0] (SurfaceEndian); `FORMAT` [6:2] (ColorFormat); `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `FAST_CLEAR` [13]; `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt); `FMASK_COMPRESSION_DISABLE` [26]; `FMASK_COMPRESS_1FRAG_ONLY` [27]; `DCC_ENABLE` [28]; `CMASK_ADDR_TYPE` [30:29] (CmaskAddr) |
| 0x28C74 | CB_COLOR0_ATTRIB | `MIP0_DEPTH` [10:0]; `META_LINEAR` [11]; `NUM_SAMPLES` [14:12]; `NUM_FRAGMENTS` [16:15]; `FORCE_DST_ALPHA_1` [17]; `COLOR_SW_MODE` [22:18]; `FMASK_SW_MODE` [27:23]; `RESOURCE_TYPE` [29:28]; `RB_ALIGNED` [30]; `PIPE_ALIGNED` [31] |
| 0x28C78 | CB_COLOR0_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19] |
| 0x28C7C | CB_COLOR0_CMASK | (whole register, no named fields) |
| 0x28C80 | CB_COLOR0_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28C84 | CB_COLOR0_FMASK | (whole register, no named fields) |
| 0x28C88 | CB_COLOR0_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28C8C | CB_COLOR0_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28C90 | CB_COLOR0_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28C94 | CB_COLOR0_DCC_BASE | (whole register, no named fields) |
| 0x28C98 | CB_COLOR0_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28C9C | CB_COLOR1_BASE | (whole register, no named fields) |
| 0x28CA0 | CB_COLOR1_BASE_EXT | `BASE_256B` [7:0] |
| 0x28CA4 | CB_COLOR1_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28CA8 | CB_COLOR1_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `MIP_LEVEL` [27:24] |
| 0x28CAC | CB_COLOR1_INFO | `ENDIAN` [1:0] (SurfaceEndian); `FORMAT` [6:2] (ColorFormat); `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `FAST_CLEAR` [13]; `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt); `FMASK_COMPRESSION_DISABLE` [26]; `FMASK_COMPRESS_1FRAG_ONLY` [27]; `DCC_ENABLE` [28]; `CMASK_ADDR_TYPE` [30:29] (CmaskAddr) |
| 0x28CB0 | CB_COLOR1_ATTRIB | `MIP0_DEPTH` [10:0]; `META_LINEAR` [11]; `NUM_SAMPLES` [14:12]; `NUM_FRAGMENTS` [16:15]; `FORCE_DST_ALPHA_1` [17]; `COLOR_SW_MODE` [22:18]; `FMASK_SW_MODE` [27:23]; `RESOURCE_TYPE` [29:28]; `RB_ALIGNED` [30]; `PIPE_ALIGNED` [31] |
| 0x28CB4 | CB_COLOR1_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19] |
| 0x28CB8 | CB_COLOR1_CMASK | (whole register, no named fields) |
| 0x28CBC | CB_COLOR1_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28CC0 | CB_COLOR1_FMASK | (whole register, no named fields) |
| 0x28CC4 | CB_COLOR1_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28CC8 | CB_COLOR1_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28CCC | CB_COLOR1_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28CD0 | CB_COLOR1_DCC_BASE | (whole register, no named fields) |
| 0x28CD4 | CB_COLOR1_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28CD8 | CB_COLOR2_BASE | (whole register, no named fields) |
| 0x28CDC | CB_COLOR2_BASE_EXT | `BASE_256B` [7:0] |
| 0x28CE0 | CB_COLOR2_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28CE4 | CB_COLOR2_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `MIP_LEVEL` [27:24] |
| 0x28CE8 | CB_COLOR2_INFO | `ENDIAN` [1:0] (SurfaceEndian); `FORMAT` [6:2] (ColorFormat); `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `FAST_CLEAR` [13]; `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt); `FMASK_COMPRESSION_DISABLE` [26]; `FMASK_COMPRESS_1FRAG_ONLY` [27]; `DCC_ENABLE` [28]; `CMASK_ADDR_TYPE` [30:29] (CmaskAddr) |
| 0x28CEC | CB_COLOR2_ATTRIB | `MIP0_DEPTH` [10:0]; `META_LINEAR` [11]; `NUM_SAMPLES` [14:12]; `NUM_FRAGMENTS` [16:15]; `FORCE_DST_ALPHA_1` [17]; `COLOR_SW_MODE` [22:18]; `FMASK_SW_MODE` [27:23]; `RESOURCE_TYPE` [29:28]; `RB_ALIGNED` [30]; `PIPE_ALIGNED` [31] |
| 0x28CF0 | CB_COLOR2_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19] |
| 0x28CF4 | CB_COLOR2_CMASK | (whole register, no named fields) |
| 0x28CF8 | CB_COLOR2_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28CFC | CB_COLOR2_FMASK | (whole register, no named fields) |
| 0x28D00 | CB_COLOR2_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D04 | CB_COLOR2_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28D08 | CB_COLOR2_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28D0C | CB_COLOR2_DCC_BASE | (whole register, no named fields) |
| 0x28D10 | CB_COLOR2_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D14 | CB_COLOR3_BASE | (whole register, no named fields) |
| 0x28D18 | CB_COLOR3_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D1C | CB_COLOR3_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28D20 | CB_COLOR3_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `MIP_LEVEL` [27:24] |
| 0x28D24 | CB_COLOR3_INFO | `ENDIAN` [1:0] (SurfaceEndian); `FORMAT` [6:2] (ColorFormat); `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `FAST_CLEAR` [13]; `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt); `FMASK_COMPRESSION_DISABLE` [26]; `FMASK_COMPRESS_1FRAG_ONLY` [27]; `DCC_ENABLE` [28]; `CMASK_ADDR_TYPE` [30:29] (CmaskAddr) |
| 0x28D28 | CB_COLOR3_ATTRIB | `MIP0_DEPTH` [10:0]; `META_LINEAR` [11]; `NUM_SAMPLES` [14:12]; `NUM_FRAGMENTS` [16:15]; `FORCE_DST_ALPHA_1` [17]; `COLOR_SW_MODE` [22:18]; `FMASK_SW_MODE` [27:23]; `RESOURCE_TYPE` [29:28]; `RB_ALIGNED` [30]; `PIPE_ALIGNED` [31] |
| 0x28D2C | CB_COLOR3_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19] |
| 0x28D30 | CB_COLOR3_CMASK | (whole register, no named fields) |
| 0x28D34 | CB_COLOR3_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D38 | CB_COLOR3_FMASK | (whole register, no named fields) |
| 0x28D3C | CB_COLOR3_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D40 | CB_COLOR3_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28D44 | CB_COLOR3_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28D48 | CB_COLOR3_DCC_BASE | (whole register, no named fields) |
| 0x28D4C | CB_COLOR3_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D50 | CB_COLOR4_BASE | (whole register, no named fields) |
| 0x28D54 | CB_COLOR4_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D58 | CB_COLOR4_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28D5C | CB_COLOR4_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `MIP_LEVEL` [27:24] |
| 0x28D60 | CB_COLOR4_INFO | `ENDIAN` [1:0] (SurfaceEndian); `FORMAT` [6:2] (ColorFormat); `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `FAST_CLEAR` [13]; `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt); `FMASK_COMPRESSION_DISABLE` [26]; `FMASK_COMPRESS_1FRAG_ONLY` [27]; `DCC_ENABLE` [28]; `CMASK_ADDR_TYPE` [30:29] (CmaskAddr) |
| 0x28D64 | CB_COLOR4_ATTRIB | `MIP0_DEPTH` [10:0]; `META_LINEAR` [11]; `NUM_SAMPLES` [14:12]; `NUM_FRAGMENTS` [16:15]; `FORCE_DST_ALPHA_1` [17]; `COLOR_SW_MODE` [22:18]; `FMASK_SW_MODE` [27:23]; `RESOURCE_TYPE` [29:28]; `RB_ALIGNED` [30]; `PIPE_ALIGNED` [31] |
| 0x28D68 | CB_COLOR4_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19] |
| 0x28D6C | CB_COLOR4_CMASK | (whole register, no named fields) |
| 0x28D70 | CB_COLOR4_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D74 | CB_COLOR4_FMASK | (whole register, no named fields) |
| 0x28D78 | CB_COLOR4_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D7C | CB_COLOR4_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28D80 | CB_COLOR4_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28D84 | CB_COLOR4_DCC_BASE | (whole register, no named fields) |
| 0x28D88 | CB_COLOR4_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D8C | CB_COLOR5_BASE | (whole register, no named fields) |
| 0x28D90 | CB_COLOR5_BASE_EXT | `BASE_256B` [7:0] |
| 0x28D94 | CB_COLOR5_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28D98 | CB_COLOR5_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `MIP_LEVEL` [27:24] |
| 0x28D9C | CB_COLOR5_INFO | `ENDIAN` [1:0] (SurfaceEndian); `FORMAT` [6:2] (ColorFormat); `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `FAST_CLEAR` [13]; `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt); `FMASK_COMPRESSION_DISABLE` [26]; `FMASK_COMPRESS_1FRAG_ONLY` [27]; `DCC_ENABLE` [28]; `CMASK_ADDR_TYPE` [30:29] (CmaskAddr) |
| 0x28DA0 | CB_COLOR5_ATTRIB | `MIP0_DEPTH` [10:0]; `META_LINEAR` [11]; `NUM_SAMPLES` [14:12]; `NUM_FRAGMENTS` [16:15]; `FORCE_DST_ALPHA_1` [17]; `COLOR_SW_MODE` [22:18]; `FMASK_SW_MODE` [27:23]; `RESOURCE_TYPE` [29:28]; `RB_ALIGNED` [30]; `PIPE_ALIGNED` [31] |
| 0x28DA4 | CB_COLOR5_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19] |
| 0x28DA8 | CB_COLOR5_CMASK | (whole register, no named fields) |
| 0x28DAC | CB_COLOR5_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28DB0 | CB_COLOR5_FMASK | (whole register, no named fields) |
| 0x28DB4 | CB_COLOR5_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28DB8 | CB_COLOR5_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28DBC | CB_COLOR5_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28DC0 | CB_COLOR5_DCC_BASE | (whole register, no named fields) |
| 0x28DC4 | CB_COLOR5_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28DC8 | CB_COLOR6_BASE | (whole register, no named fields) |
| 0x28DCC | CB_COLOR6_BASE_EXT | `BASE_256B` [7:0] |
| 0x28DD0 | CB_COLOR6_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28DD4 | CB_COLOR6_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `MIP_LEVEL` [27:24] |
| 0x28DD8 | CB_COLOR6_INFO | `ENDIAN` [1:0] (SurfaceEndian); `FORMAT` [6:2] (ColorFormat); `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `FAST_CLEAR` [13]; `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt); `FMASK_COMPRESSION_DISABLE` [26]; `FMASK_COMPRESS_1FRAG_ONLY` [27]; `DCC_ENABLE` [28]; `CMASK_ADDR_TYPE` [30:29] (CmaskAddr) |
| 0x28DDC | CB_COLOR6_ATTRIB | `MIP0_DEPTH` [10:0]; `META_LINEAR` [11]; `NUM_SAMPLES` [14:12]; `NUM_FRAGMENTS` [16:15]; `FORCE_DST_ALPHA_1` [17]; `COLOR_SW_MODE` [22:18]; `FMASK_SW_MODE` [27:23]; `RESOURCE_TYPE` [29:28]; `RB_ALIGNED` [30]; `PIPE_ALIGNED` [31] |
| 0x28DE0 | CB_COLOR6_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19] |
| 0x28DE4 | CB_COLOR6_CMASK | (whole register, no named fields) |
| 0x28DE8 | CB_COLOR6_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28DEC | CB_COLOR6_FMASK | (whole register, no named fields) |
| 0x28DF0 | CB_COLOR6_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28DF4 | CB_COLOR6_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28DF8 | CB_COLOR6_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28DFC | CB_COLOR6_DCC_BASE | (whole register, no named fields) |
| 0x28E00 | CB_COLOR6_DCC_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E04 | CB_COLOR7_BASE | (whole register, no named fields) |
| 0x28E08 | CB_COLOR7_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E0C | CB_COLOR7_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28E10 | CB_COLOR7_VIEW | `SLICE_START` [10:0]; `SLICE_MAX` [23:13]; `MIP_LEVEL` [27:24] |
| 0x28E14 | CB_COLOR7_INFO | `ENDIAN` [1:0] (SurfaceEndian); `FORMAT` [6:2] (ColorFormat); `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `FAST_CLEAR` [13]; `COMPRESSION` [14]; `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt); `FMASK_COMPRESSION_DISABLE` [26]; `FMASK_COMPRESS_1FRAG_ONLY` [27]; `DCC_ENABLE` [28]; `CMASK_ADDR_TYPE` [30:29] (CmaskAddr) |
| 0x28E18 | CB_COLOR7_ATTRIB | `MIP0_DEPTH` [10:0]; `META_LINEAR` [11]; `NUM_SAMPLES` [14:12]; `NUM_FRAGMENTS` [16:15]; `FORCE_DST_ALPHA_1` [17]; `COLOR_SW_MODE` [22:18]; `FMASK_SW_MODE` [27:23]; `RESOURCE_TYPE` [29:28]; `RB_ALIGNED` [30]; `PIPE_ALIGNED` [31] |
| 0x28E1C | CB_COLOR7_DCC_CONTROL | `OVERWRITE_COMBINER_DISABLE` [0]; `KEY_CLEAR_ENABLE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `LOSSY_RGB_PRECISION` [13:10]; `LOSSY_ALPHA_PRECISION` [17:14]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19] |
| 0x28E20 | CB_COLOR7_CMASK | (whole register, no named fields) |
| 0x28E24 | CB_COLOR7_CMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E28 | CB_COLOR7_FMASK | (whole register, no named fields) |
| 0x28E2C | CB_COLOR7_FMASK_BASE_EXT | `BASE_256B` [7:0] |
| 0x28E30 | CB_COLOR7_CLEAR_WORD0 | (whole register, no named fields) |
| 0x28E34 | CB_COLOR7_CLEAR_WORD1 | (whole register, no named fields) |
| 0x28E38 | CB_COLOR7_DCC_BASE | (whole register, no named fields) |
| 0x28E3C | CB_COLOR7_DCC_BASE_EXT | `BASE_256B` [7:0] |

## User-config registers (0x30000-0x3FFFF, SET_UCONFIG_REG)

| Offset | Register | Fields |
|---|---|---|
| 0x30000 | CP_EOP_DONE_ADDR_LO | `ADDR_LO` [31:2] |
| 0x30004 | CP_EOP_DONE_ADDR_HI | `ADDR_HI` [15:0] |
| 0x30008 | CP_EOP_DONE_DATA_LO | (whole register, no named fields) |
| 0x3000C | CP_EOP_DONE_DATA_HI | (whole register, no named fields) |
| 0x30010 | CP_EOP_LAST_FENCE_LO | (whole register, no named fields) |
| 0x30014 | CP_EOP_LAST_FENCE_HI | (whole register, no named fields) |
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
| 0x30060 | CP_PIPE_STATS_ADDR_LO | `PIPE_STATS_ADDR_LO` [31:2] |
| 0x30064 | CP_PIPE_STATS_ADDR_HI | `PIPE_STATS_ADDR_HI` [15:0] |
| 0x30068 | CP_VGT_IAVERT_COUNT_LO | (whole register, no named fields) |
| 0x3006C | CP_VGT_IAVERT_COUNT_HI | (whole register, no named fields) |
| 0x30070 | CP_VGT_IAPRIM_COUNT_LO | (whole register, no named fields) |
| 0x30074 | CP_VGT_IAPRIM_COUNT_HI | (whole register, no named fields) |
| 0x30078 | CP_VGT_GSPRIM_COUNT_LO | (whole register, no named fields) |
| 0x3007C | CP_VGT_GSPRIM_COUNT_HI | (whole register, no named fields) |
| 0x30080 | CP_VGT_VSINVOC_COUNT_LO | (whole register, no named fields) |
| 0x30084 | CP_VGT_VSINVOC_COUNT_HI | (whole register, no named fields) |
| 0x30088 | CP_VGT_GSINVOC_COUNT_LO | (whole register, no named fields) |
| 0x3008C | CP_VGT_GSINVOC_COUNT_HI | (whole register, no named fields) |
| 0x30090 | CP_VGT_HSINVOC_COUNT_LO | (whole register, no named fields) |
| 0x30094 | CP_VGT_HSINVOC_COUNT_HI | (whole register, no named fields) |
| 0x30098 | CP_VGT_DSINVOC_COUNT_LO | (whole register, no named fields) |
| 0x3009C | CP_VGT_DSINVOC_COUNT_HI | (whole register, no named fields) |
| 0x300A0 | CP_PA_CINVOC_COUNT_LO | (whole register, no named fields) |
| 0x300A4 | CP_PA_CINVOC_COUNT_HI | (whole register, no named fields) |
| 0x300A8 | CP_PA_CPRIM_COUNT_LO | (whole register, no named fields) |
| 0x300AC | CP_PA_CPRIM_COUNT_HI | (whole register, no named fields) |
| 0x300B0 | CP_SC_PSINVOC_COUNT0_LO | (whole register, no named fields) |
| 0x300B4 | CP_SC_PSINVOC_COUNT0_HI | (whole register, no named fields) |
| 0x300B8 | CP_SC_PSINVOC_COUNT1_LO | (whole register, no named fields) |
| 0x300BC | CP_SC_PSINVOC_COUNT1_HI | (whole register, no named fields) |
| 0x300C0 | CP_VGT_CSINVOC_COUNT_LO | (whole register, no named fields) |
| 0x300C4 | CP_VGT_CSINVOC_COUNT_HI | (whole register, no named fields) |
| 0x300F4 | CP_PIPE_STATS_CONTROL | `CACHE_POLICY` [25] |
| 0x300F8 | CP_STREAM_OUT_CONTROL | `CACHE_POLICY` [25] |
| 0x300FC | CP_STRMOUT_CNTL | `OFFSET_UPDATE_DONE` [0] |
| 0x30100 | SCRATCH_REG0 | (whole register, no named fields) |
| 0x30104 | SCRATCH_REG1 | (whole register, no named fields) |
| 0x30108 | SCRATCH_REG2 | (whole register, no named fields) |
| 0x3010C | SCRATCH_REG3 | (whole register, no named fields) |
| 0x30110 | SCRATCH_REG4 | (whole register, no named fields) |
| 0x30114 | SCRATCH_REG5 | (whole register, no named fields) |
| 0x30118 | SCRATCH_REG6 | (whole register, no named fields) |
| 0x3011C | SCRATCH_REG7 | (whole register, no named fields) |
| 0x30130 | CP_APPEND_DATA_HI | (whole register, no named fields) |
| 0x30134 | CP_APPEND_LAST_CS_FENCE_HI | (whole register, no named fields) |
| 0x30138 | CP_APPEND_LAST_PS_FENCE_HI | (whole register, no named fields) |
| 0x30140 | SCRATCH_UMSK | `OBSOLETE_UMSK` [7:0]; `OBSOLETE_SWAP` [17:16] |
| 0x30144 | SCRATCH_ADDR | (whole register, no named fields) |
| 0x30148 | CP_PFP_ATOMIC_PREOP_LO | (whole register, no named fields) |
| 0x3014C | CP_PFP_ATOMIC_PREOP_HI | (whole register, no named fields) |
| 0x30150 | CP_PFP_GDS_ATOMIC0_PREOP_LO | (whole register, no named fields) |
| 0x30154 | CP_PFP_GDS_ATOMIC0_PREOP_HI | (whole register, no named fields) |
| 0x30158 | CP_PFP_GDS_ATOMIC1_PREOP_LO | (whole register, no named fields) |
| 0x3015C | CP_PFP_GDS_ATOMIC1_PREOP_HI | (whole register, no named fields) |
| 0x30160 | CP_APPEND_ADDR_LO | `MEM_ADDR_LO` [31:2] |
| 0x30164 | CP_APPEND_ADDR_HI | `MEM_ADDR_HI` [15:0]; `CS_PS_SEL` [16]; `CACHE_POLICY` [25]; `COMMAND` [31:29] |
| 0x30168 | CP_APPEND_DATA_LO | (whole register, no named fields) |
| 0x3016C | CP_APPEND_LAST_CS_FENCE_LO | (whole register, no named fields) |
| 0x30170 | CP_APPEND_LAST_PS_FENCE_LO | (whole register, no named fields) |
| 0x30174 | CP_ATOMIC_PREOP_LO | (whole register, no named fields) |
| 0x30178 | CP_ATOMIC_PREOP_HI | (whole register, no named fields) |
| 0x3017C | CP_GDS_ATOMIC0_PREOP_LO | (whole register, no named fields) |
| 0x30180 | CP_GDS_ATOMIC0_PREOP_HI | (whole register, no named fields) |
| 0x30184 | CP_GDS_ATOMIC1_PREOP_LO | (whole register, no named fields) |
| 0x30188 | CP_GDS_ATOMIC1_PREOP_HI | (whole register, no named fields) |
| 0x301A4 | CP_ME_MC_WADDR_LO | `ME_MC_WADDR_LO` [31:2] |
| 0x301A8 | CP_ME_MC_WADDR_HI | `ME_MC_WADDR_HI` [15:0]; `CACHE_POLICY` [22] |
| 0x301AC | CP_ME_MC_WDATA_LO | (whole register, no named fields) |
| 0x301B0 | CP_ME_MC_WDATA_HI | (whole register, no named fields) |
| 0x301B4 | CP_ME_MC_RADDR_LO | `ME_MC_RADDR_LO` [31:2] |
| 0x301B8 | CP_ME_MC_RADDR_HI | `ME_MC_RADDR_HI` [15:0]; `CACHE_POLICY` [22] |
| 0x301BC | CP_SEM_WAIT_TIMER | (whole register, no named fields) |
| 0x301C0 | CP_SIG_SEM_ADDR_LO | `SEM_ADDR_SWAP` [1:0]; `SEM_ADDR_LO` [31:3] |
| 0x301C4 | CP_SIG_SEM_ADDR_HI | `SEM_ADDR_HI` [15:0]; `SEM_USE_MAILBOX` [16]; `SEM_SIGNAL_TYPE` [20]; `SEM_CLIENT_CODE` [25:24]; `SEM_SELECT` [31:29] |
| 0x301D0 | CP_WAIT_REG_MEM_TIMEOUT | (whole register, no named fields) |
| 0x301D4 | CP_WAIT_SEM_ADDR_LO | `SEM_ADDR_SWAP` [1:0]; `SEM_ADDR_LO` [31:3] |
| 0x301D8 | CP_WAIT_SEM_ADDR_HI | `SEM_ADDR_HI` [15:0]; `SEM_USE_MAILBOX` [16]; `SEM_SIGNAL_TYPE` [20]; `SEM_CLIENT_CODE` [25:24]; `SEM_SELECT` [31:29] |
| 0x301DC | CP_DMA_PFP_CONTROL | `MEMLOG_CLEAR` [10]; `SRC_CACHE_POLICY` [13]; `DST_SELECT` [21:20]; `DST_CACHE_POLICY` [25]; `SRC_SELECT` [30:29] |
| 0x301E0 | CP_DMA_ME_CONTROL | `MEMLOG_CLEAR` [10]; `SRC_CACHE_POLICY` [13]; `DST_SELECT` [21:20]; `DST_CACHE_POLICY` [25]; `SRC_SELECT` [30:29] |
| 0x301E4 | CP_COHER_BASE_HI | `COHER_BASE_HI_256B` [7:0] |
| 0x301EC | CP_COHER_START_DELAY | `START_DELAY_COUNT` [5:0] |
| 0x301F0 | CP_COHER_CNTL | `TC_NC_ACTION_ENA` [3]; `TC_WC_ACTION_ENA` [4]; `TC_INV_METADATA_ACTION_ENA` [5]; `TCL1_VOL_ACTION_ENA` [15]; `TC_WB_ACTION_ENA` [18]; `TCL1_ACTION_ENA` [22]; `TC_ACTION_ENA` [23]; `CB_ACTION_ENA` [25]; `DB_ACTION_ENA` [26]; `SH_KCACHE_ACTION_ENA` [27]; `SH_KCACHE_VOL_ACTION_ENA` [28]; `SH_ICACHE_ACTION_ENA` [29]; `SH_KCACHE_WB_ACTION_ENA` [30] |
| 0x301F4 | CP_COHER_SIZE | (whole register, no named fields) |
| 0x301F8 | CP_COHER_BASE | (whole register, no named fields) |
| 0x301FC | CP_COHER_STATUS | `MEID` [25:24]; `STATUS` [31] |
| 0x30200 | CP_DMA_ME_SRC_ADDR | (whole register, no named fields) |
| 0x30204 | CP_DMA_ME_SRC_ADDR_HI | `SRC_ADDR_HI` [15:0] |
| 0x30208 | CP_DMA_ME_DST_ADDR | (whole register, no named fields) |
| 0x3020C | CP_DMA_ME_DST_ADDR_HI | `DST_ADDR_HI` [15:0] |
| 0x30210 | CP_DMA_ME_COMMAND | `BYTE_COUNT` [25:0]; `SAS` [26]; `DAS` [27]; `SAIC` [28]; `DAIC` [29]; `RAW_WAIT` [30]; `DIS_WC` [31] |
| 0x30214 | CP_DMA_PFP_SRC_ADDR | (whole register, no named fields) |
| 0x30218 | CP_DMA_PFP_SRC_ADDR_HI | `SRC_ADDR_HI` [15:0] |
| 0x3021C | CP_DMA_PFP_DST_ADDR | (whole register, no named fields) |
| 0x30220 | CP_DMA_PFP_DST_ADDR_HI | `DST_ADDR_HI` [15:0] |
| 0x30224 | CP_DMA_PFP_COMMAND | `BYTE_COUNT` [25:0]; `SAS` [26]; `DAS` [27]; `SAIC` [28]; `DAIC` [29]; `RAW_WAIT` [30]; `DIS_WC` [31] |
| 0x30228 | CP_DMA_CNTL | `UTCL1_FAULT_CONTROL` [0]; `MIN_AVAILSZ` [5:4]; `BUFFER_DEPTH` [19:16]; `PIO_FIFO_EMPTY` [28]; `PIO_FIFO_FULL` [29]; `PIO_COUNT` [31:30] |
| 0x3022C | CP_DMA_READ_TAGS | `DMA_READ_TAG` [25:0]; `DMA_READ_TAG_VALID` [28] |
| 0x30230 | CP_COHER_SIZE_HI | `COHER_SIZE_HI_256B` [7:0] |
| 0x30234 | CP_PFP_IB_CONTROL | `IB_EN` [7:0] |
| 0x30238 | CP_PFP_LOAD_CONTROL | `CONFIG_REG_EN` [0]; `CNTX_REG_EN` [1]; `SH_GFX_REG_EN` [16]; `SH_CS_REG_EN` [24] |
| 0x3023C | CP_SCRATCH_INDEX | `SCRATCH_INDEX` [7:0] |
| 0x30240 | CP_SCRATCH_DATA | (whole register, no named fields) |
| 0x30244 | CP_RB_OFFSET | `RB_OFFSET` [19:0] |
| 0x30248 | CP_IB1_OFFSET | `IB1_OFFSET` [19:0] |
| 0x3024C | CP_IB2_OFFSET | `IB2_OFFSET` [19:0] |
| 0x30250 | CP_IB1_PREAMBLE_BEGIN | `IB1_PREAMBLE_BEGIN` [19:0] |
| 0x30254 | CP_IB1_PREAMBLE_END | `IB1_PREAMBLE_END` [19:0] |
| 0x30258 | CP_IB2_PREAMBLE_BEGIN | `IB2_PREAMBLE_BEGIN` [19:0] |
| 0x3025C | CP_IB2_PREAMBLE_END | `IB2_PREAMBLE_END` [19:0] |
| 0x30260 | CP_CE_IB1_OFFSET | `IB1_OFFSET` [19:0] |
| 0x30264 | CP_CE_IB2_OFFSET | `IB2_OFFSET` [19:0] |
| 0x30268 | CP_CE_COUNTER | (whole register, no named fields) |
| 0x3026C | CP_CE_RB_OFFSET | `RB_OFFSET` [19:0] |
| 0x302F4 | CP_CE_INIT_CMD_BUFSZ | `INIT_CMD_REQSZ` [11:0] |
| 0x302F8 | CP_CE_IB1_CMD_BUFSZ | `IB1_CMD_REQSZ` [19:0] |
| 0x302FC | CP_CE_IB2_CMD_BUFSZ | `IB2_CMD_REQSZ` [19:0] |
| 0x30300 | CP_IB1_CMD_BUFSZ | `IB1_CMD_REQSZ` [19:0] |
| 0x30304 | CP_IB2_CMD_BUFSZ | `IB2_CMD_REQSZ` [19:0] |
| 0x30308 | CP_ST_CMD_BUFSZ | `ST_CMD_REQSZ` [19:0] |
| 0x3030C | CP_CE_INIT_BASE_LO | `INIT_BASE_LO` [31:5] |
| 0x30310 | CP_CE_INIT_BASE_HI | `INIT_BASE_HI` [15:0] |
| 0x30314 | CP_CE_INIT_BUFSZ | `INIT_BUFSZ` [11:0] |
| 0x30318 | CP_CE_IB1_BASE_LO | `IB1_BASE_LO` [31:2] |
| 0x3031C | CP_CE_IB1_BASE_HI | `IB1_BASE_HI` [15:0] |
| 0x30320 | CP_CE_IB1_BUFSZ | `IB1_BUFSZ` [19:0] |
| 0x30324 | CP_CE_IB2_BASE_LO | `IB2_BASE_LO` [31:2] |
| 0x30328 | CP_CE_IB2_BASE_HI | `IB2_BASE_HI` [15:0] |
| 0x3032C | CP_CE_IB2_BUFSZ | `IB2_BUFSZ` [19:0] |
| 0x30330 | CP_IB1_BASE_LO | `IB1_BASE_LO` [31:2] |
| 0x30334 | CP_IB1_BASE_HI | `IB1_BASE_HI` [15:0] |
| 0x30338 | CP_IB1_BUFSZ | `IB1_BUFSZ` [19:0] |
| 0x3033C | CP_IB2_BASE_LO | `IB2_BASE_LO` [31:2] |
| 0x30340 | CP_IB2_BASE_HI | `IB2_BASE_HI` [15:0] |
| 0x30344 | CP_IB2_BUFSZ | `IB2_BUFSZ` [19:0] |
| 0x30348 | CP_ST_BASE_LO | `ST_BASE_LO` [31:2] |
| 0x3034C | CP_ST_BASE_HI | `ST_BASE_HI` [15:0] |
| 0x30350 | CP_ST_BUFSZ | `ST_BUFSZ` [19:0] |
| 0x30354 | CP_EOP_DONE_EVENT_CNTL | `WBINV_TC_OP` [6:0]; `WBINV_ACTION_ENA` [17:12]; `CACHE_POLICY` [25]; `EXECUTE` [28] |
| 0x30358 | CP_EOP_DONE_DATA_CNTL | `DST_SEL` [17:16]; `INT_SEL` [26:24]; `DATA_SEL` [31:29] |
| 0x3035C | CP_EOP_DONE_CNTX_ID | (whole register, no named fields) |
| 0x303B0 | CP_PFP_COMPLETION_STATUS | `STATUS` [1:0] |
| 0x303B4 | CP_CE_COMPLETION_STATUS | `STATUS` [1:0] |
| 0x303B8 | CP_PRED_NOT_VISIBLE | `NOT_VISIBLE` [0] |
| 0x303C0 | CP_PFP_METADATA_BASE_ADDR | (whole register, no named fields) |
| 0x303C4 | CP_PFP_METADATA_BASE_ADDR_HI | `ADDR_HI` [15:0] |
| 0x303C8 | CP_CE_METADATA_BASE_ADDR | (whole register, no named fields) |
| 0x303CC | CP_CE_METADATA_BASE_ADDR_HI | `ADDR_HI` [15:0] |
| 0x303D0 | CP_DRAW_INDX_INDR_ADDR | (whole register, no named fields) |
| 0x303D4 | CP_DRAW_INDX_INDR_ADDR_HI | `ADDR_HI` [15:0] |
| 0x303D8 | CP_DISPATCH_INDR_ADDR | (whole register, no named fields) |
| 0x303DC | CP_DISPATCH_INDR_ADDR_HI | `ADDR_HI` [15:0] |
| 0x303E0 | CP_INDEX_BASE_ADDR | (whole register, no named fields) |
| 0x303E4 | CP_INDEX_BASE_ADDR_HI | `ADDR_HI` [15:0] |
| 0x303E8 | CP_INDEX_TYPE | `INDEX_TYPE` [1:0] (VGT_INDEX_TYPE_MODE) |
| 0x303EC | CP_GDS_BKUP_ADDR | (whole register, no named fields) |
| 0x303F0 | CP_GDS_BKUP_ADDR_HI | `ADDR_HI` [15:0] |
| 0x303F4 | CP_SAMPLE_STATUS | `Z_PASS_ACITVE` [0]; `STREAMOUT_ACTIVE` [1]; `PIPELINE_ACTIVE` [2]; `STIPPLE_ACTIVE` [3]; `VGT_BUFFERS_ACTIVE` [4]; `SCREEN_EXT_ACTIVE` [5]; `DRAW_INDIRECT_ACTIVE` [6]; `DISP_INDIRECT_ACTIVE` [7] |
| 0x303F8 | CP_ME_COHER_CNTL | `DEST_BASE_0_ENA` [0]; `DEST_BASE_1_ENA` [1]; `CB0_DEST_BASE_ENA` [6]; `CB1_DEST_BASE_ENA` [7]; `CB2_DEST_BASE_ENA` [8]; `CB3_DEST_BASE_ENA` [9]; `CB4_DEST_BASE_ENA` [10]; `CB5_DEST_BASE_ENA` [11]; `CB6_DEST_BASE_ENA` [12]; `CB7_DEST_BASE_ENA` [13]; `DB_DEST_BASE_ENA` [14]; `DEST_BASE_2_ENA` [19]; `DEST_BASE_3_ENA` [21] |
| 0x303FC | CP_ME_COHER_SIZE | (whole register, no named fields) |
| 0x30400 | CP_ME_COHER_SIZE_HI | `COHER_SIZE_HI_256B` [7:0] |
| 0x30404 | CP_ME_COHER_BASE | (whole register, no named fields) |
| 0x30408 | CP_ME_COHER_BASE_HI | `COHER_BASE_HI_256B` [7:0] |
| 0x3040C | CP_ME_COHER_STATUS | `MATCHING_GFX_CNTX` [7:0]; `STATUS` [31] |
| 0x30500 | RLC_GPM_PERF_COUNT_0 | `FEATURE_SEL` [3:0]; `SE_INDEX` [7:4]; `SH_INDEX` [11:8]; `CU_INDEX` [15:12]; `EVENT_SEL` [17:16]; `UNUSED` [19:18]; `ENABLE` [20]; `RESERVED` [31:21] |
| 0x30504 | RLC_GPM_PERF_COUNT_1 | `FEATURE_SEL` [3:0]; `SE_INDEX` [7:4]; `SH_INDEX` [11:8]; `CU_INDEX` [15:12]; `EVENT_SEL` [17:16]; `UNUSED` [19:18]; `ENABLE` [20]; `RESERVED` [31:21] |
| 0x30800 | GRBM_GFX_INDEX | `INSTANCE_INDEX` [7:0]; `SH_INDEX` [15:8]; `SE_INDEX` [23:16]; `SH_BROADCAST_WRITES` [29]; `INSTANCE_BROADCAST_WRITES` [30]; `SE_BROADCAST_WRITES` [31] |
| 0x30904 | VGT_GSVS_RING_SIZE | (whole register, no named fields) |
| 0x30908 | VGT_PRIMITIVE_TYPE | `PRIM_TYPE` [5:0] (VGT_DI_PRIM_TYPE) |
| 0x3090C | VGT_INDEX_TYPE | `INDEX_TYPE` [1:0] (VGT_INDEX_TYPE_MODE); `PRIMGEN_EN` [8] |
| 0x30910 | VGT_STRMOUT_BUFFER_FILLED_SIZE_0 | (whole register, no named fields) |
| 0x30914 | VGT_STRMOUT_BUFFER_FILLED_SIZE_1 | (whole register, no named fields) |
| 0x30918 | VGT_STRMOUT_BUFFER_FILLED_SIZE_2 | (whole register, no named fields) |
| 0x3091C | VGT_STRMOUT_BUFFER_FILLED_SIZE_3 | (whole register, no named fields) |
| 0x30920 | VGT_MAX_VTX_INDX | (whole register, no named fields) |
| 0x30924 | VGT_MIN_VTX_INDX | (whole register, no named fields) |
| 0x30928 | VGT_INDX_OFFSET | (whole register, no named fields) |
| 0x3092C | VGT_MULTI_PRIM_IB_RESET_EN | `RESET_EN` [0]; `MATCH_ALL_BITS` [1] |
| 0x30930 | VGT_NUM_INDICES | (whole register, no named fields) |
| 0x30934 | VGT_NUM_INSTANCES | (whole register, no named fields) |
| 0x30938 | VGT_TF_RING_SIZE | `SIZE` [15:0] |
| 0x3093C | VGT_HS_OFFCHIP_PARAM | `OFFCHIP_BUFFERING` [8:0]; `OFFCHIP_GRANULARITY` [10:9] (VGT_HS_OFFCHIP_PARAM__OFFCHIP_GRANULARITY) |
| 0x30940 | VGT_TF_MEMORY_BASE | (whole register, no named fields) |
| 0x30944 | VGT_TF_MEMORY_BASE_HI | `BASE_HI` [7:0] |
| 0x30948 | WD_POS_BUF_BASE | (whole register, no named fields) |
| 0x3094C | WD_POS_BUF_BASE_HI | `BASE_HI` [7:0] |
| 0x30950 | WD_CNTL_SB_BUF_BASE | (whole register, no named fields) |
| 0x30954 | WD_CNTL_SB_BUF_BASE_HI | `BASE_HI` [7:0] |
| 0x30958 | WD_INDEX_BUF_BASE | (whole register, no named fields) |
| 0x3095C | WD_INDEX_BUF_BASE_HI | `BASE_HI` [7:0] |
| 0x30960 | IA_MULTI_VGT_PARAM | `PRIMGROUP_SIZE` [15:0]; `PARTIAL_VS_WAVE_ON` [16]; `SWITCH_ON_EOP` [17]; `PARTIAL_ES_WAVE_ON` [18]; `SWITCH_ON_EOI` [19]; `WD_SWITCH_ON_EOP` [20]; `EN_INST_OPT_BASIC` [21]; `EN_INST_OPT_ADV` [22]; `HW_USE_ONLY` [23] |
| 0x30968 | VGT_INSTANCE_BASE_ID | (whole register, no named fields) |
| 0x30A00 | PA_SU_LINE_STIPPLE_VALUE | `LINE_STIPPLE_VALUE` [23:0] |
| 0x30A04 | PA_SC_LINE_STIPPLE_STATE | `CURRENT_PTR` [3:0]; `CURRENT_COUNT` [15:8] |
| 0x30A10 | PA_SC_SCREEN_EXTENT_MIN_0 | `X` [15:0]; `Y` [31:16] |
| 0x30A14 | PA_SC_SCREEN_EXTENT_MAX_0 | `X` [15:0]; `Y` [31:16] |
| 0x30A18 | PA_SC_SCREEN_EXTENT_MIN_1 | `X` [15:0]; `Y` [31:16] |
| 0x30A2C | PA_SC_SCREEN_EXTENT_MAX_1 | `X` [15:0]; `Y` [31:16] |
| 0x30A80 | PA_SC_P3D_TRAP_SCREEN_HV_EN | `ENABLE_HV_PRE_SHADER` [0]; `FORCE_PRE_SHADER_ALL_PIXELS` [1] |
| 0x30A84 | PA_SC_P3D_TRAP_SCREEN_H | `X_COORD` [13:0] |
| 0x30A88 | PA_SC_P3D_TRAP_SCREEN_V | `Y_COORD` [13:0] |
| 0x30A8C | PA_SC_P3D_TRAP_SCREEN_OCCURRENCE | `COUNT` [15:0] |
| 0x30A90 | PA_SC_P3D_TRAP_SCREEN_COUNT | `COUNT` [15:0] |
| 0x30AA0 | PA_SC_HP3D_TRAP_SCREEN_HV_EN | `ENABLE_HV_PRE_SHADER` [0]; `FORCE_PRE_SHADER_ALL_PIXELS` [1] |
| 0x30AA4 | PA_SC_HP3D_TRAP_SCREEN_H | `X_COORD` [13:0] |
| 0x30AA8 | PA_SC_HP3D_TRAP_SCREEN_V | `Y_COORD` [13:0] |
| 0x30AAC | PA_SC_HP3D_TRAP_SCREEN_OCCURRENCE | `COUNT` [15:0] |
| 0x30AB0 | PA_SC_HP3D_TRAP_SCREEN_COUNT | `COUNT` [15:0] |
| 0x30AC0 | PA_SC_TRAP_SCREEN_HV_EN | `ENABLE_HV_PRE_SHADER` [0]; `FORCE_PRE_SHADER_ALL_PIXELS` [1] |
| 0x30AC4 | PA_SC_TRAP_SCREEN_H | `X_COORD` [13:0] |
| 0x30AC8 | PA_SC_TRAP_SCREEN_V | `Y_COORD` [13:0] |
| 0x30ACC | PA_SC_TRAP_SCREEN_OCCURRENCE | `COUNT` [15:0] |
| 0x30AD0 | PA_SC_TRAP_SCREEN_COUNT | `COUNT` [15:0] |
| 0x30AD4 | PA_STATE_STEREO_X | (whole register, no named fields) |
| 0x30CC0 | SQ_THREAD_TRACE_BASE | (whole register, no named fields) |
| 0x30CC4 | SQ_THREAD_TRACE_SIZE | `SIZE` [21:0] |
| 0x30CC8 | SQ_THREAD_TRACE_MASK | `CU_SEL` [4:0]; `SH_SEL` [5]; `REG_STALL_EN` [7]; `SIMD_EN` [11:8]; `VM_ID_MASK` [13:12]; `SPI_STALL_EN` [14]; `SQ_STALL_EN` [15] |
| 0x30CCC | SQ_THREAD_TRACE_TOKEN_MASK | `TOKEN_MASK` [15:0]; `REG_MASK` [23:16]; `REG_DROP_ON_STALL` [24] |
| 0x30CD0 | SQ_THREAD_TRACE_PERF_MASK | `SH0_MASK` [15:0]; `SH1_MASK` [31:16] |
| 0x30CD4 | SQ_THREAD_TRACE_CTRL | `RESET_BUFFER` [31] |
| 0x30CD8 | SQ_THREAD_TRACE_MODE | `MASK_PS` [2:0]; `MASK_VS` [5:3]; `MASK_GS` [8:6]; `MASK_ES` [11:9]; `MASK_HS` [14:12]; `MASK_LS` [17:15]; `MASK_CS` [20:18]; `MODE` [22:21]; `CAPTURE_MODE` [24:23]; `AUTOFLUSH_EN` [25]; `TC_PERF_EN` [26]; `ISSUE_MASK` [28:27]; `TEST_MODE` [29]; `INTERRUPT_EN` [30]; `WRAP` [31] |
| 0x30CDC | SQ_THREAD_TRACE_BASE2 | `ADDR_HI` [3:0] |
| 0x30CE0 | SQ_THREAD_TRACE_TOKEN_MASK2 | (whole register, no named fields) |
| 0x30CE4 | SQ_THREAD_TRACE_WPTR | `WPTR` [29:0]; `READ_OFFSET` [31:30] |
| 0x30CE8 | SQ_THREAD_TRACE_STATUS | `FINISH_PENDING` [9:0]; `FINISH_DONE` [25:16]; `UTC_ERROR` [28]; `NEW_BUF` [29]; `BUSY` [30]; `FULL` [31] |
| 0x30CEC | SQ_THREAD_TRACE_HIWATER | `HIWATER` [2:0] |
| 0x30CF0 | SQ_THREAD_TRACE_CNTR | (whole register, no named fields) |
| 0x30D00 | SQ_THREAD_TRACE_USERDATA_0 | (whole register, no named fields) |
| 0x30D04 | SQ_THREAD_TRACE_USERDATA_1 | (whole register, no named fields) |
| 0x30D08 | SQ_THREAD_TRACE_USERDATA_2 | (whole register, no named fields) |
| 0x30D0C | SQ_THREAD_TRACE_USERDATA_3 | (whole register, no named fields) |
| 0x30D20 | SQC_CACHES | `TARGET_INST` [0]; `TARGET_DATA` [1]; `INVALIDATE` [2]; `WRITEBACK` [3]; `VOL` [4]; `COMPLETE` [16] |
| 0x30D24 | SQC_WRITEBACK | `DWB` [0]; `DIRTY` [1] |
| 0x30E00 | TA_CS_BC_BASE_ADDR | (whole register, no named fields) |
| 0x30E04 | TA_CS_BC_BASE_ADDR_HI | `ADDRESS` [7:0] |
| 0x30F00 | DB_OCCLUSION_COUNT0_LOW | (whole register, no named fields) |
| 0x30F04 | DB_OCCLUSION_COUNT0_HI | `COUNT_HI` [30:0] |
| 0x30F08 | DB_OCCLUSION_COUNT1_LOW | (whole register, no named fields) |
| 0x30F0C | DB_OCCLUSION_COUNT1_HI | `COUNT_HI` [30:0] |
| 0x30F10 | DB_OCCLUSION_COUNT2_LOW | (whole register, no named fields) |
| 0x30F14 | DB_OCCLUSION_COUNT2_HI | `COUNT_HI` [30:0] |
| 0x30F18 | DB_OCCLUSION_COUNT3_LOW | (whole register, no named fields) |
| 0x30F1C | DB_OCCLUSION_COUNT3_HI | `COUNT_HI` [30:0] |
| 0x30FF8 | DB_ZPASS_COUNT_LOW | (whole register, no named fields) |
| 0x30FFC | DB_ZPASS_COUNT_HI | `COUNT_HI` [30:0] |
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
| 0x3106C | GDS_GWS_RESOURCE | `FLAG` [0]; `COUNTER` [12:1]; `TYPE` [13]; `DED` [14]; `RELEASE_ALL` [15]; `HEAD_QUEUE` [27:16]; `HEAD_VALID` [28]; `HEAD_FLAG` [29]; `HALTED` [30]; `UNUSED1` [31] |
| 0x31070 | GDS_GWS_RESOURCE_CNT | `RESOURCE_CNT` [15:0]; `UNUSED` [31:16] |
| 0x31074 | GDS_OA_CNTL | `INDEX` [3:0]; `UNUSED` [31:4] |
| 0x31078 | GDS_OA_COUNTER | (whole register, no named fields) |
| 0x3107C | GDS_OA_ADDRESS | `DS_ADDRESS` [15:0]; `CRAWLER` [19:16]; `CRAWLER_TYPE` [21:20]; `UNUSED` [29:22]; `NO_ALLOC` [30]; `ENABLE` [31] |
| 0x31080 | GDS_OA_INCDEC | `VALUE` [30:0]; `INCDEC` [31] |
| 0x31084 | GDS_OA_RING_SIZE | (whole register, no named fields) |
| 0x31100 | SPI_CONFIG_CNTL | `GPR_WRITE_PRIORITY` [20:0]; `EXP_PRIORITY_ORDER` [23:21]; `ENABLE_SQG_TOP_EVENTS` [24]; `ENABLE_SQG_BOP_EVENTS` [25]; `RSRC_MGMT_RESET` [26]; `TTRACE_STALL_ALL` [27]; `ALLOC_ARB_LRU_ENA` [28]; `EXP_ARB_LRU_ENA` [29]; `PS_PKR_PRIORITY_CNTL` [31:30] |
| 0x31104 | SPI_CONFIG_CNTL_1 | `VTX_DONE_DELAY` [3:0]; `INTERP_ONE_PRIM_PER_ROW` [4]; `BATON_RESET_DISABLE` [5]; `PC_LIMIT_ENABLE` [6]; `PC_LIMIT_STRICT` [7]; `CRC_SIMD_ID_WADDR_DISABLE` [8]; `LBPW_CU_CHK_MODE` [9]; `LBPW_CU_CHK_CNT` [13:10]; `CSC_PWR_SAVE_DISABLE` [14]; `CSG_PWR_SAVE_DISABLE` [15]; `PC_LIMIT_SIZE` [31:16] |
| 0x31108 | SPI_CONFIG_CNTL_2 | `CONTEXT_SAVE_WAIT_GDS_REQUEST_CYCLE_OVHD` [3:0]; `CONTEXT_SAVE_WAIT_GDS_GRANT_CYCLE_OVHD` [7:4] |
| 0x3110C | SPI_WAVE_LIMIT_CNTL | `PS_WAVE_GRAN` [1:0]; `VS_WAVE_GRAN` [3:2]; `GS_WAVE_GRAN` [5:4]; `HS_WAVE_GRAN` [7:6] |
| 0x34000 | CPG_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34004 | CPG_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34008 | CPG_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x3400C | CPG_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34010 | CPC_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34014 | CPC_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34018 | CPC_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x3401C | CPC_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34020 | CPF_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34024 | CPF_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34028 | CPF_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x3402C | CPF_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34030 | CPF_LATENCY_STATS_DATA | (whole register, no named fields) |
| 0x34034 | CPG_LATENCY_STATS_DATA | (whole register, no named fields) |
| 0x34038 | CPC_LATENCY_STATS_DATA | (whole register, no named fields) |
| 0x34100 | GRBM_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34104 | GRBM_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x3410C | GRBM_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34110 | GRBM_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34114 | GRBM_SE0_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x34118 | GRBM_SE0_PERFCOUNTER_HI | (whole register, no named fields) |
| 0x3411C | GRBM_SE1_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x34120 | GRBM_SE1_PERFCOUNTER_HI | (whole register, no named fields) |
| 0x34124 | GRBM_SE2_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x34128 | GRBM_SE2_PERFCOUNTER_HI | (whole register, no named fields) |
| 0x3412C | GRBM_SE3_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x34130 | GRBM_SE3_PERFCOUNTER_HI | (whole register, no named fields) |
| 0x34200 | WD_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34204 | WD_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34208 | WD_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3420C | WD_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34210 | WD_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34214 | WD_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34218 | WD_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3421C | WD_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34220 | IA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34224 | IA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34228 | IA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3422C | IA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34230 | IA_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34234 | IA_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34238 | IA_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3423C | IA_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34240 | VGT_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34244 | VGT_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34248 | VGT_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3424C | VGT_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34250 | VGT_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34254 | VGT_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34258 | VGT_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3425C | VGT_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34400 | PA_SU_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34404 | PA_SU_PERFCOUNTER0_HI | `PERFCOUNTER_HI` [15:0] |
| 0x34408 | PA_SU_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3440C | PA_SU_PERFCOUNTER1_HI | `PERFCOUNTER_HI` [15:0] |
| 0x34410 | PA_SU_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34414 | PA_SU_PERFCOUNTER2_HI | `PERFCOUNTER_HI` [15:0] |
| 0x34418 | PA_SU_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3441C | PA_SU_PERFCOUNTER3_HI | `PERFCOUNTER_HI` [15:0] |
| 0x34500 | PA_SC_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34504 | PA_SC_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34508 | PA_SC_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3450C | PA_SC_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34510 | PA_SC_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34514 | PA_SC_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34518 | PA_SC_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3451C | PA_SC_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34520 | PA_SC_PERFCOUNTER4_LO | (whole register, no named fields) |
| 0x34524 | PA_SC_PERFCOUNTER4_HI | (whole register, no named fields) |
| 0x34528 | PA_SC_PERFCOUNTER5_LO | (whole register, no named fields) |
| 0x3452C | PA_SC_PERFCOUNTER5_HI | (whole register, no named fields) |
| 0x34530 | PA_SC_PERFCOUNTER6_LO | (whole register, no named fields) |
| 0x34534 | PA_SC_PERFCOUNTER6_HI | (whole register, no named fields) |
| 0x34538 | PA_SC_PERFCOUNTER7_LO | (whole register, no named fields) |
| 0x3453C | PA_SC_PERFCOUNTER7_HI | (whole register, no named fields) |
| 0x34600 | SPI_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34604 | SPI_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34608 | SPI_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x3460C | SPI_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34610 | SPI_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34614 | SPI_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34618 | SPI_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x3461C | SPI_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34620 | SPI_PERFCOUNTER4_HI | (whole register, no named fields) |
| 0x34624 | SPI_PERFCOUNTER4_LO | (whole register, no named fields) |
| 0x34628 | SPI_PERFCOUNTER5_HI | (whole register, no named fields) |
| 0x3462C | SPI_PERFCOUNTER5_LO | (whole register, no named fields) |
| 0x34700 | SQ_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34704 | SQ_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34708 | SQ_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3470C | SQ_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34710 | SQ_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34714 | SQ_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34718 | SQ_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3471C | SQ_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34720 | SQ_PERFCOUNTER4_LO | (whole register, no named fields) |
| 0x34724 | SQ_PERFCOUNTER4_HI | (whole register, no named fields) |
| 0x34728 | SQ_PERFCOUNTER5_LO | (whole register, no named fields) |
| 0x3472C | SQ_PERFCOUNTER5_HI | (whole register, no named fields) |
| 0x34730 | SQ_PERFCOUNTER6_LO | (whole register, no named fields) |
| 0x34734 | SQ_PERFCOUNTER6_HI | (whole register, no named fields) |
| 0x34738 | SQ_PERFCOUNTER7_LO | (whole register, no named fields) |
| 0x3473C | SQ_PERFCOUNTER7_HI | (whole register, no named fields) |
| 0x34740 | SQ_PERFCOUNTER8_LO | (whole register, no named fields) |
| 0x34744 | SQ_PERFCOUNTER8_HI | (whole register, no named fields) |
| 0x34748 | SQ_PERFCOUNTER9_LO | (whole register, no named fields) |
| 0x3474C | SQ_PERFCOUNTER9_HI | (whole register, no named fields) |
| 0x34750 | SQ_PERFCOUNTER10_LO | (whole register, no named fields) |
| 0x34754 | SQ_PERFCOUNTER10_HI | (whole register, no named fields) |
| 0x34758 | SQ_PERFCOUNTER11_LO | (whole register, no named fields) |
| 0x3475C | SQ_PERFCOUNTER11_HI | (whole register, no named fields) |
| 0x34760 | SQ_PERFCOUNTER12_LO | (whole register, no named fields) |
| 0x34764 | SQ_PERFCOUNTER12_HI | (whole register, no named fields) |
| 0x34768 | SQ_PERFCOUNTER13_LO | (whole register, no named fields) |
| 0x3476C | SQ_PERFCOUNTER13_HI | (whole register, no named fields) |
| 0x34770 | SQ_PERFCOUNTER14_LO | (whole register, no named fields) |
| 0x34774 | SQ_PERFCOUNTER14_HI | (whole register, no named fields) |
| 0x34778 | SQ_PERFCOUNTER15_LO | (whole register, no named fields) |
| 0x3477C | SQ_PERFCOUNTER15_HI | (whole register, no named fields) |
| 0x34900 | SX_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34904 | SX_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34908 | SX_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3490C | SX_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34910 | SX_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34914 | SX_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34918 | SX_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3491C | SX_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34A00 | GDS_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34A04 | GDS_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34A08 | GDS_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34A0C | GDS_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34A10 | GDS_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34A14 | GDS_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34A18 | GDS_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34A1C | GDS_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34B00 | TA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34B04 | TA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34B08 | TA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34B0C | TA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34C00 | TD_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34C04 | TD_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34C08 | TD_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34C0C | TD_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34D00 | TCP_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34D04 | TCP_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34D08 | TCP_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34D0C | TCP_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34D10 | TCP_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34D14 | TCP_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34D18 | TCP_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34D1C | TCP_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34E00 | TCC_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34E04 | TCC_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34E08 | TCC_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34E0C | TCC_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34E10 | TCC_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34E14 | TCC_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34E18 | TCC_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34E1C | TCC_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34E40 | TCA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34E44 | TCA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34E48 | TCA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34E4C | TCA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34E50 | TCA_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34E54 | TCA_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34E58 | TCA_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34E5C | TCA_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35018 | CB_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x3501C | CB_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35020 | CB_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x35024 | CB_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35028 | CB_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x3502C | CB_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35030 | CB_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x35034 | CB_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35100 | DB_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35104 | DB_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35108 | DB_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3510C | DB_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35110 | DB_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35114 | DB_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35118 | DB_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3511C | DB_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35200 | RLC_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35204 | RLC_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35208 | RLC_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3520C | RLC_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35300 | RMI_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35304 | RMI_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35308 | RMI_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3530C | RMI_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35310 | RMI_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35314 | RMI_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35318 | RMI_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3531C | RMI_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35400 | ATC_L2_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x35404 | ATC_L2_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x35420 | MC_VM_L2_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x35424 | MC_VM_L2_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x36000 | CPG_PERFCOUNTER1_SELECT | `CNTR_SEL0` [9:0]; `CNTR_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x36004 | CPG_PERFCOUNTER0_SELECT1 | `CNTR_SEL2` [9:0]; `CNTR_SEL3` [19:10]; `CNTR_MODE3` [27:24]; `CNTR_MODE2` [31:28] |
| 0x36008 | CPG_PERFCOUNTER0_SELECT | `CNTR_SEL0` [9:0]; `CNTR_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x3600C | CPC_PERFCOUNTER1_SELECT | `CNTR_SEL0` [9:0]; `CNTR_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x36010 | CPC_PERFCOUNTER0_SELECT1 | `CNTR_SEL2` [9:0]; `CNTR_SEL3` [19:10]; `CNTR_MODE3` [27:24]; `CNTR_MODE2` [31:28] |
| 0x36014 | CPF_PERFCOUNTER1_SELECT | `CNTR_SEL0` [9:0]; `CNTR_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x36018 | CPF_PERFCOUNTER0_SELECT1 | `CNTR_SEL2` [9:0]; `CNTR_SEL3` [19:10]; `CNTR_MODE3` [27:24]; `CNTR_MODE2` [31:28] |
| 0x3601C | CPF_PERFCOUNTER0_SELECT | `CNTR_SEL0` [9:0]; `CNTR_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x36020 | CP_PERFMON_CNTL | `PERFMON_STATE` [3:0] (CP_PERFMON_STATE); `SPM_PERFMON_STATE` [7:4] (SPM_PERFMON_STATE); `PERFMON_ENABLE_MODE` [9:8] (CP_PERFMON_ENABLE_MODE); `PERFMON_SAMPLE_ENABLE` [10] |
| 0x36024 | CPC_PERFCOUNTER0_SELECT | `CNTR_SEL0` [9:0]; `CNTR_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x36028 | CPF_TC_PERF_COUNTER_WINDOW_SELECT | `INDEX` [2:0]; `ALWAYS` [30]; `ENABLE` [31] |
| 0x3602C | CPG_TC_PERF_COUNTER_WINDOW_SELECT | `INDEX` [4:0]; `ALWAYS` [30]; `ENABLE` [31] |
| 0x36030 | CPF_LATENCY_STATS_SELECT | `INDEX` [3:0]; `CLEAR` [30]; `ENABLE` [31] |
| 0x36034 | CPG_LATENCY_STATS_SELECT | `INDEX` [4:0]; `CLEAR` [30]; `ENABLE` [31] |
| 0x36038 | CPC_LATENCY_STATS_SELECT | `INDEX` [2:0]; `CLEAR` [30]; `ENABLE` [31] |
| 0x36040 | CP_DRAW_OBJECT | (whole register, no named fields) |
| 0x36044 | CP_DRAW_OBJECT_COUNTER | `COUNT` [15:0] |
| 0x36048 | CP_DRAW_WINDOW_MASK_HI | (whole register, no named fields) |
| 0x3604C | CP_DRAW_WINDOW_HI | (whole register, no named fields) |
| 0x36050 | CP_DRAW_WINDOW_LO | `MIN` [15:0]; `MAX` [31:16] |
| 0x36054 | CP_DRAW_WINDOW_CNTL | `DISABLE_DRAW_WINDOW_LO_MAX` [0]; `DISABLE_DRAW_WINDOW_LO_MIN` [1]; `DISABLE_DRAW_WINDOW_HI` [2]; `MODE` [8] |
| 0x36100 | GRBM_PERFCOUNTER0_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `VGT_BUSY_USER_DEFINED_MASK` [12]; `TA_BUSY_USER_DEFINED_MASK` [13]; `SX_BUSY_USER_DEFINED_MASK` [14]; `SPI_BUSY_USER_DEFINED_MASK` [16]; `SC_BUSY_USER_DEFINED_MASK` [17]; `PA_BUSY_USER_DEFINED_MASK` [18]; `GRBM_BUSY_USER_DEFINED_MASK` [19]; `DB_BUSY_USER_DEFINED_MASK` [20]; `CB_BUSY_USER_DEFINED_MASK` [21]; `CP_BUSY_USER_DEFINED_MASK` [22]; `IA_BUSY_USER_DEFINED_MASK` [23]; `GDS_BUSY_USER_DEFINED_MASK` [24]; `BCI_BUSY_USER_DEFINED_MASK` [25]; `RLC_BUSY_USER_DEFINED_MASK` [26]; `TC_BUSY_USER_DEFINED_MASK` [27]; `WD_BUSY_USER_DEFINED_MASK` [28]; `UTCL2_BUSY_USER_DEFINED_MASK` [29]; `EA_BUSY_USER_DEFINED_MASK` [30]; `RMI_BUSY_USER_DEFINED_MASK` [31] |
| 0x36104 | GRBM_PERFCOUNTER1_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `VGT_BUSY_USER_DEFINED_MASK` [12]; `TA_BUSY_USER_DEFINED_MASK` [13]; `SX_BUSY_USER_DEFINED_MASK` [14]; `SPI_BUSY_USER_DEFINED_MASK` [16]; `SC_BUSY_USER_DEFINED_MASK` [17]; `PA_BUSY_USER_DEFINED_MASK` [18]; `GRBM_BUSY_USER_DEFINED_MASK` [19]; `DB_BUSY_USER_DEFINED_MASK` [20]; `CB_BUSY_USER_DEFINED_MASK` [21]; `CP_BUSY_USER_DEFINED_MASK` [22]; `IA_BUSY_USER_DEFINED_MASK` [23]; `GDS_BUSY_USER_DEFINED_MASK` [24]; `BCI_BUSY_USER_DEFINED_MASK` [25]; `RLC_BUSY_USER_DEFINED_MASK` [26]; `TC_BUSY_USER_DEFINED_MASK` [27]; `WD_BUSY_USER_DEFINED_MASK` [28]; `UTCL2_BUSY_USER_DEFINED_MASK` [29]; `EA_BUSY_USER_DEFINED_MASK` [30]; `RMI_BUSY_USER_DEFINED_MASK` [31] |
| 0x36108 | GRBM_SE0_PERFCOUNTER_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `TA_BUSY_USER_DEFINED_MASK` [12]; `SX_BUSY_USER_DEFINED_MASK` [13]; `SPI_BUSY_USER_DEFINED_MASK` [15]; `SC_BUSY_USER_DEFINED_MASK` [16]; `DB_BUSY_USER_DEFINED_MASK` [17]; `CB_BUSY_USER_DEFINED_MASK` [18]; `VGT_BUSY_USER_DEFINED_MASK` [19]; `PA_BUSY_USER_DEFINED_MASK` [20]; `BCI_BUSY_USER_DEFINED_MASK` [21]; `RMI_BUSY_USER_DEFINED_MASK` [22] |
| 0x3610C | GRBM_SE1_PERFCOUNTER_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `TA_BUSY_USER_DEFINED_MASK` [12]; `SX_BUSY_USER_DEFINED_MASK` [13]; `SPI_BUSY_USER_DEFINED_MASK` [15]; `SC_BUSY_USER_DEFINED_MASK` [16]; `DB_BUSY_USER_DEFINED_MASK` [17]; `CB_BUSY_USER_DEFINED_MASK` [18]; `VGT_BUSY_USER_DEFINED_MASK` [19]; `PA_BUSY_USER_DEFINED_MASK` [20]; `BCI_BUSY_USER_DEFINED_MASK` [21]; `RMI_BUSY_USER_DEFINED_MASK` [22] |
| 0x36110 | GRBM_SE2_PERFCOUNTER_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `TA_BUSY_USER_DEFINED_MASK` [12]; `SX_BUSY_USER_DEFINED_MASK` [13]; `SPI_BUSY_USER_DEFINED_MASK` [15]; `SC_BUSY_USER_DEFINED_MASK` [16]; `DB_BUSY_USER_DEFINED_MASK` [17]; `CB_BUSY_USER_DEFINED_MASK` [18]; `VGT_BUSY_USER_DEFINED_MASK` [19]; `PA_BUSY_USER_DEFINED_MASK` [20]; `BCI_BUSY_USER_DEFINED_MASK` [21]; `RMI_BUSY_USER_DEFINED_MASK` [22] |
| 0x36114 | GRBM_SE3_PERFCOUNTER_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `TA_BUSY_USER_DEFINED_MASK` [12]; `SX_BUSY_USER_DEFINED_MASK` [13]; `SPI_BUSY_USER_DEFINED_MASK` [15]; `SC_BUSY_USER_DEFINED_MASK` [16]; `DB_BUSY_USER_DEFINED_MASK` [17]; `CB_BUSY_USER_DEFINED_MASK` [18]; `VGT_BUSY_USER_DEFINED_MASK` [19]; `PA_BUSY_USER_DEFINED_MASK` [20]; `BCI_BUSY_USER_DEFINED_MASK` [21]; `RMI_BUSY_USER_DEFINED_MASK` [22] |
| 0x36200 | WD_PERFCOUNTER0_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x36204 | WD_PERFCOUNTER1_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x36208 | WD_PERFCOUNTER2_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x3620C | WD_PERFCOUNTER3_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x36210 | IA_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36214 | IA_PERFCOUNTER1_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x36218 | IA_PERFCOUNTER2_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x3621C | IA_PERFCOUNTER3_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x36220 | IA_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36230 | VGT_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36234 | VGT_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36238 | VGT_PERFCOUNTER2_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x3623C | VGT_PERFCOUNTER3_SELECT | `PERF_SEL` [7:0]; `PERF_MODE` [31:28] |
| 0x36240 | VGT_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36244 | VGT_PERFCOUNTER1_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36250 | VGT_PERFCOUNTER_SEID_MASK | `PERF_SEID_IGNORE_MASK` [7:0] |
| 0x36400 | PA_SU_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36404 | PA_SU_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36408 | PA_SU_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x3640C | PA_SU_PERFCOUNTER1_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36410 | PA_SU_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36414 | PA_SU_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36500 | PA_SC_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36504 | PA_SC_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36508 | PA_SC_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0] |
| 0x3650C | PA_SC_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0] |
| 0x36510 | PA_SC_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0] |
| 0x36514 | PA_SC_PERFCOUNTER4_SELECT | `PERF_SEL` [9:0] |
| 0x36518 | PA_SC_PERFCOUNTER5_SELECT | `PERF_SEL` [9:0] |
| 0x3651C | PA_SC_PERFCOUNTER6_SELECT | `PERF_SEL` [9:0] |
| 0x36520 | PA_SC_PERFCOUNTER7_SELECT | `PERF_SEL` [9:0] |
| 0x36600 | SPI_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36604 | SPI_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36608 | SPI_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x3660C | SPI_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36610 | SPI_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36614 | SPI_PERFCOUNTER1_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36618 | SPI_PERFCOUNTER2_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x3661C | SPI_PERFCOUNTER3_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36620 | SPI_PERFCOUNTER4_SELECT | `PERF_SEL` [7:0] |
| 0x36624 | SPI_PERFCOUNTER5_SELECT | `PERF_SEL` [7:0] |
| 0x36628 | SPI_PERFCOUNTER_BINS | `BIN0_MIN` [3:0]; `BIN0_MAX` [7:4]; `BIN1_MIN` [11:8]; `BIN1_MAX` [15:12]; `BIN2_MIN` [19:16]; `BIN2_MAX` [23:20]; `BIN3_MIN` [27:24]; `BIN3_MAX` [31:28] |
| 0x36700 | SQ_PERFCOUNTER0_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36704 | SQ_PERFCOUNTER1_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36708 | SQ_PERFCOUNTER2_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x3670C | SQ_PERFCOUNTER3_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36710 | SQ_PERFCOUNTER4_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36714 | SQ_PERFCOUNTER5_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36718 | SQ_PERFCOUNTER6_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x3671C | SQ_PERFCOUNTER7_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36720 | SQ_PERFCOUNTER8_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36724 | SQ_PERFCOUNTER9_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36728 | SQ_PERFCOUNTER10_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x3672C | SQ_PERFCOUNTER11_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36730 | SQ_PERFCOUNTER12_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36734 | SQ_PERFCOUNTER13_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36738 | SQ_PERFCOUNTER14_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x3673C | SQ_PERFCOUNTER15_SELECT | `PERF_SEL` [8:0]; `SQC_BANK_MASK` [15:12]; `SQC_CLIENT_MASK` [19:16]; `SPM_MODE` [23:20]; `SIMD_MASK` [27:24]; `PERF_MODE` [31:28] |
| 0x36780 | SQ_PERFCOUNTER_CTRL | `PS_EN` [0]; `VS_EN` [1] (VGT_STAGES_VS_EN); `GS_EN` [2] (VGT_STAGES_GS_EN); `ES_EN` [3] (VGT_STAGES_ES_EN); `HS_EN` [4] (VGT_STAGES_HS_EN); `LS_EN` [5] (VGT_STAGES_LS_EN); `CS_EN` [6]; `CNTR_RATE` [12:8]; `DISABLE_FLUSH` [13] |
| 0x36784 | SQ_PERFCOUNTER_MASK | `SH0_MASK` [15:0]; `SH1_MASK` [31:16] |
| 0x36788 | SQ_PERFCOUNTER_CTRL2 | `FORCE_EN` [0] |
| 0x36900 | SX_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36904 | SX_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36908 | SX_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x3690C | SX_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36910 | SX_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36914 | SX_PERFCOUNTER1_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36A00 | GDS_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36A04 | GDS_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36A08 | GDS_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36A0C | GDS_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36A10 | GDS_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36B00 | TA_PERFCOUNTER0_SELECT | `PERF_SEL` [7:0]; `PERF_SEL1` [17:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36B04 | TA_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [7:0]; `PERF_SEL3` [17:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36B08 | TA_PERFCOUNTER1_SELECT | `PERF_SEL` [7:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36C00 | TD_PERFCOUNTER0_SELECT | `PERF_SEL` [7:0]; `PERF_SEL1` [17:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36C04 | TD_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [7:0]; `PERF_SEL3` [17:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36C08 | TD_PERFCOUNTER1_SELECT | `PERF_SEL` [7:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36D00 | TCP_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36D04 | TCP_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36D08 | TCP_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36D0C | TCP_PERFCOUNTER1_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x36D10 | TCP_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36D14 | TCP_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36E00 | TCC_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36E04 | TCC_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE2` [27:24]; `PERF_MODE3` [31:28] |
| 0x36E08 | TCC_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36E0C | TCC_PERFCOUNTER1_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE2` [27:24]; `PERF_MODE3` [31:28] |
| 0x36E10 | TCC_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36E14 | TCC_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36E40 | TCA_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36E44 | TCA_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE2` [27:24]; `PERF_MODE3` [31:28] |
| 0x36E48 | TCA_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36E4C | TCA_PERFCOUNTER1_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE2` [27:24]; `PERF_MODE3` [31:28] |
| 0x36E50 | TCA_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x36E54 | TCA_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x37000 | CB_PERFCOUNTER_FILTER | `OP_FILTER_ENABLE` [0]; `OP_FILTER_SEL` [3:1] (CBPerfOpFilterSel); `FORMAT_FILTER_ENABLE` [4]; `FORMAT_FILTER_SEL` [9:5]; `CLEAR_FILTER_ENABLE` [10]; `CLEAR_FILTER_SEL` [11] (CBPerfClearFilterSel); `MRT_FILTER_ENABLE` [12]; `MRT_FILTER_SEL` [15:13]; `NUM_SAMPLES_FILTER_ENABLE` [17]; `NUM_SAMPLES_FILTER_SEL` [20:18]; `NUM_FRAGMENTS_FILTER_ENABLE` [21]; `NUM_FRAGMENTS_FILTER_SEL` [23:22] |
| 0x37004 | CB_PERFCOUNTER0_SELECT | `PERF_SEL` [8:0]; `PERF_SEL1` [18:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x37008 | CB_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [8:0]; `PERF_SEL3` [18:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x3700C | CB_PERFCOUNTER1_SELECT | `PERF_SEL` [8:0]; `PERF_MODE` [31:28] |
| 0x37010 | CB_PERFCOUNTER2_SELECT | `PERF_SEL` [8:0]; `PERF_MODE` [31:28] |
| 0x37014 | CB_PERFCOUNTER3_SELECT | `PERF_SEL` [8:0]; `PERF_MODE` [31:28] |
| 0x37100 | DB_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x37104 | DB_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x37108 | DB_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x3710C | DB_PERFCOUNTER1_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x37110 | DB_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x37118 | DB_PERFCOUNTER3_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x37200 | RLC_SPM_PERFMON_CNTL | `RESERVED1` [11:0]; `PERFMON_RING_MODE` [13:12]; `RESERVED` [15:14]; `PERFMON_SAMPLE_INTERVAL` [31:16] |
| 0x37204 | RLC_SPM_PERFMON_RING_BASE_LO | (whole register, no named fields) |
| 0x37208 | RLC_SPM_PERFMON_RING_BASE_HI | `RING_BASE_HI` [15:0]; `RESERVED` [31:16] |
| 0x3720C | RLC_SPM_PERFMON_RING_SIZE | (whole register, no named fields) |
| 0x37210 | RLC_SPM_PERFMON_SEGMENT_SIZE | `PERFMON_SEGMENT_SIZE` [7:0]; `RESERVED1` [10:8]; `GLOBAL_NUM_LINE` [15:11]; `SE0_NUM_LINE` [20:16]; `SE1_NUM_LINE` [25:21]; `SE2_NUM_LINE` [30:26]; `RESERVED` [31] |
| 0x37214 | RLC_SPM_SE_MUXSEL_ADDR | (whole register, no named fields) |
| 0x37218 | RLC_SPM_SE_MUXSEL_DATA | (whole register, no named fields) |
| 0x3721C | RLC_SPM_CPG_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37220 | RLC_SPM_CPC_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37224 | RLC_SPM_CPF_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37228 | RLC_SPM_CB_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x3722C | RLC_SPM_DB_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37230 | RLC_SPM_PA_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37234 | RLC_SPM_GDS_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37238 | RLC_SPM_IA_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37240 | RLC_SPM_SC_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37244 | RLC_SPM_TCC_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37248 | RLC_SPM_TCA_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x3724C | RLC_SPM_TCP_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37250 | RLC_SPM_TA_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37254 | RLC_SPM_TD_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37258 | RLC_SPM_VGT_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x3725C | RLC_SPM_SPI_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37260 | RLC_SPM_SQG_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37268 | RLC_SPM_SX_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x3726C | RLC_SPM_GLOBAL_MUXSEL_ADDR | (whole register, no named fields) |
| 0x37270 | RLC_SPM_GLOBAL_MUXSEL_DATA | (whole register, no named fields) |
| 0x37274 | RLC_SPM_RING_RDPTR | (whole register, no named fields) |
| 0x37278 | RLC_SPM_SEGMENT_THRESHOLD | (whole register, no named fields) |
| 0x3728C | RLC_SPM_RMI_PERFMON_SAMPLE_DELAY | `PERFMON_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x37290 | RLC_SPM_PERFMON_SAMPLE_DELAY_MAX | `PERFMON_MAX_SAMPLE_DELAY` [7:0]; `RESERVED` [31:8] |
| 0x372F8 | RLC_PERFMON_CLK_CNTL_UCODE | `PERFMON_CLOCK_STATE` [0] |
| 0x372FC | RLC_PERFMON_CLK_CNTL | `PERFMON_CLOCK_STATE` [0] |
| 0x37300 | RLC_PERFMON_CNTL | `PERFMON_STATE` [2:0] (CP_PERFMON_STATE); `PERFMON_SAMPLE_ENABLE` [10] |
| 0x37304 | RLC_PERFCOUNTER0_SELECT | `PERFCOUNTER_SELECT` [7:0] |
| 0x37308 | RLC_PERFCOUNTER1_SELECT | `PERFCOUNTER_SELECT` [7:0] |
| 0x3730C | RLC_GPU_IOV_PERF_CNT_CNTL | `ENABLE` [0]; `MODE_SELECT` [1]; `RESET` [2]; `RESERVED` [31:3] |
| 0x37310 | RLC_GPU_IOV_PERF_CNT_WR_ADDR | `VFID` [3:0]; `CNT_ID` [5:4]; `RESERVED` [31:6] |
| 0x37314 | RLC_GPU_IOV_PERF_CNT_WR_DATA | `DATA` [3:0] |
| 0x37318 | RLC_GPU_IOV_PERF_CNT_RD_ADDR | `VFID` [3:0]; `CNT_ID` [5:4]; `RESERVED` [31:6] |
| 0x3731C | RLC_GPU_IOV_PERF_CNT_RD_DATA | `DATA` [3:0] |
| 0x37400 | RMI_PERFCOUNTER0_SELECT | `PERF_SEL` [8:0]; `PERF_SEL1` [18:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x37404 | RMI_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [8:0]; `PERF_SEL3` [18:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x37408 | RMI_PERFCOUNTER1_SELECT | `PERF_SEL` [8:0]; `PERF_MODE` [31:28] |
| 0x3740C | RMI_PERFCOUNTER2_SELECT | `PERF_SEL` [8:0]; `PERF_SEL1` [18:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x37410 | RMI_PERFCOUNTER2_SELECT1 | `PERF_SEL2` [8:0]; `PERF_SEL3` [18:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x37414 | RMI_PERFCOUNTER3_SELECT | `PERF_SEL` [8:0]; `PERF_MODE` [31:28] |
| 0x37418 | RMI_PERF_COUNTER_CNTL | `TRANS_BASED_PERF_EN_SEL` [1:0]; `EVENT_BASED_PERF_EN_SEL` [3:2]; `TC_PERF_EN_SEL` [5:4]; `PERF_EVENT_WINDOW_MASK0` [7:6]; `PERF_EVENT_WINDOW_MASK1` [9:8]; `PERF_COUNTER_CID` [13:10]; `PERF_COUNTER_VMID` [18:14]; `PERF_COUNTER_BURST_LENGTH_THRESHOLD` [24:19]; `PERF_SOFT_RESET` [25]; `PERF_CNTR_SPM_SEL` [26] |
| 0x37500 | ATC_L2_PERFCOUNTER0_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37504 | ATC_L2_PERFCOUNTER1_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37508 | ATC_L2_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `START_TRIGGER` [15:8]; `STOP_TRIGGER` [23:16]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |
| 0x37530 | MC_VM_L2_PERFCOUNTER0_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37534 | MC_VM_L2_PERFCOUNTER1_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37538 | MC_VM_L2_PERFCOUNTER2_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x3753C | MC_VM_L2_PERFCOUNTER3_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37540 | MC_VM_L2_PERFCOUNTER4_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37544 | MC_VM_L2_PERFCOUNTER5_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37548 | MC_VM_L2_PERFCOUNTER6_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x3754C | MC_VM_L2_PERFCOUNTER7_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37550 | MC_VM_L2_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `START_TRIGGER` [15:8]; `STOP_TRIGGER` [23:16]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |

## GC 9.4.3 (gfx940) registers that differ from gfx9

`gfx940.json` describes 394 registers. The 33 listed here are new on GC 9.4.3 or have a different offset or field
layout; every other register in that file is identical to the gfx9 entry above.

| Offset | Register | Kind | Fields |
|---|---|---|---|
| 0x00028 | SQ_WAVE_VALID_AND_IDLE | new | (whole register, no named fields) |
| 0x00048 | SQ_WAVE_STATUS | changed | `SCC` [0]; `SPI_PRIO` [2:1]; `USER_PRIO` [4:3]; `PRIV` [5]; `TRAP_EN` [6]; `TTRACE_EN` [7]; `EXPORT_RDY` [8]; `EXECZ` [9]; `VCCZ` [10]; `IN_TG` [11]; `IN_BARRIER` [12]; `HALT` [13]; `TRAP` [14]; `TTRACE_CU_EN` [15]; `VALID` [16]; `ECC_ERR` [17]; `SKIP_EXPORT` [18]; `PERF_EN` [19]; `COND_DBG_USER` [20]; `COND_DBG_SYS` [21]; `ALLOW_REPLAY` [22]; `FATAL_HALT` [23]; `MUST_EXPORT` [27]; `SCRATCH_EN` [28]; `IDLE` [31] |
| 0x0004C | SQ_WAVE_TRAPSTS | changed | `EXCP` [8:0] (EXCP_EN); `SAVECTX` [10]; `ILLEGAL_INST` [11]; `EXCP_HI` [14:12]; `EXCP_CYCLE` [21:16]; `HOST_TRAP` [22]; `WAVE_END` [24]; `TRAP_AFTER_INST` [25]; `PERF_SNAPSHOT` [26]; `XNACK_ERROR` [28]; `DP_RATE` [31:29] |
| 0x00050 | SQ_WAVE_HW_ID | changed | `WAVE_ID` [3:0]; `SIMD_ID` [5:4]; `PIPE_ID` [7:6]; `CU_ID` [11:8]; `SH_ID` [12]; `SE_ID` [15:13]; `TG_ID` [19:16]; `VM_ID` [23:20]; `QUEUE_ID` [26:24]; `STATE_ID` [29:27]; `ME_ID` [31:30] |
| 0x00054 | SQ_WAVE_GPR_ALLOC | changed | `VGPR_BASE` [5:0]; `VGPR_SIZE` [11:6]; `ACCV_OFFSET` [17:12]; `SGPR_BASE` [23:18]; `SGPR_SIZE` [27:24] |
| 0x08008 | GRBM_STATUS2 | changed | `ME0PIPE1_CMDFIFO_AVAIL` [3:0]; `ME0PIPE1_CF_RQ_PENDING` [4]; `ME0PIPE1_PF_RQ_PENDING` [5]; `ME1PIPE0_RQ_PENDING` [6]; `ME1PIPE1_RQ_PENDING` [7]; `ME1PIPE2_RQ_PENDING` [8]; `ME1PIPE3_RQ_PENDING` [9]; `ME2PIPE0_RQ_PENDING` [10]; `ME2PIPE1_RQ_PENDING` [11]; `ME2PIPE2_RQ_PENDING` [12]; `ME2PIPE3_RQ_PENDING` [13]; `RLC_RQ_PENDING` [14]; `UTCL2_BUSY` [15]; `EA_BUSY` [16]; `RMI_BUSY` [17]; `UTCL2_RQ_PENDING` [18]; `CPF_RQ_PENDING` [19]; `EA_LINK_BUSY` [20]; `CANE_BUSY` [21]; `CANE_LINK_BUSY` [22]; `RLC_BUSY` [24]; `TC_BUSY` [25]; `TCC_CC_RESIDENT` [26]; `CPF_BUSY` [28]; `CPC_BUSY` [29]; `CPG_BUSY` [30]; `CPAXI_BUSY` [31] |
| 0x08200 | CP_CPC_DEBUG_CNTL | new | `DEBUG_INDX` [6:0]; `DEBUG_BUS_DC_GD_SEL` [10:8]; `DEBUG_BUS_SELECT_BITS` [21:16]; `DEBUG_BUS_FLOP_EN` [31] |
| 0x08208 | CP_CPF_DEBUG_CNTL | new | `DEBUG_INDX` [6:0]; `DEBUG_BUS_SELECT_BITS` [21:16]; `DEBUG_BUS_FLOP_EN` [31] |
| 0x08230 | CP_CPC_PRIV_VIOLATION_ADDR | new | `PRIV_VIOLATION_STATUS` [0]; `PRIV_VIOLATION_OP` [1]; `PRIV_VIOLATION_ADDR` [19:2]; `PRIV_VIOLATION_APERTURE_ID` [31:20] |
| 0x08240 | CP_CPC_SCRATCH_INDEX | changed | `SCRATCH_INDEX` [9:0] |
| 0x08CC0 | SQ_THREAD_TRACE_BASE | changed | (whole register, no named fields) |
| 0x08CC4 | SQ_THREAD_TRACE_SIZE | changed | `SIZE` [21:0] |
| 0x08CC8 | SQ_THREAD_TRACE_MASK | changed | `CU_SEL` [4:0]; `SH_SEL` [5]; `REG_STALL_EN` [7]; `SIMD_EN` [11:8]; `VM_ID_MASK` [13:12]; `SPI_STALL_EN` [14]; `SQ_STALL_EN` [15] |
| 0x08CCC | SQ_THREAD_TRACE_TOKEN_MASK | changed | `TOKEN_MASK` [15:0]; `REG_MASK` [23:16]; `REG_DROP_ON_STALL` [24] |
| 0x08CD0 | SQ_THREAD_TRACE_PERF_MASK | changed | `SH0_MASK` [15:0]; `SH1_MASK` [31:16] |
| 0x08CD4 | SQ_THREAD_TRACE_CTRL | changed | `RESET_BUFFER` [31] |
| 0x08CD8 | SQ_THREAD_TRACE_MODE | changed | `MASK_PS` [2:0]; `MASK_VS` [5:3]; `MASK_GS` [8:6]; `MASK_ES` [11:9]; `MASK_HS` [14:12]; `MASK_LS` [17:15]; `MASK_CS` [20:18]; `MODE` [22:21]; `CAPTURE_MODE` [24:23]; `AUTOFLUSH_EN` [25]; `TC_PERF_EN` [26]; `ISSUE_MASK` [28:27]; `TEST_MODE` [29]; `INTERRUPT_EN` [30]; `WRAP` [31] |
| 0x08CDC | SQ_THREAD_TRACE_BASE2 | changed | `ADDR_HI` [3:0] |
| 0x08CE0 | SQ_THREAD_TRACE_TOKEN_MASK2 | changed | (whole register, no named fields) |
| 0x08CE4 | SQ_THREAD_TRACE_WPTR | changed | `WPTR` [29:0]; `READ_OFFSET` [31:30] |
| 0x08CE8 | SQ_THREAD_TRACE_STATUS | changed | `FINISH_PENDING` [9:0]; `FINISH_DONE` [25:16]; `UTC_ERROR` [28]; `NEW_BUF` [29]; `BUSY` [30]; `FULL` [31] |
| 0x08CEC | SQ_THREAD_TRACE_HIWATER | changed | `HIWATER` [2:0] |
| 0x08CF0 | SQ_THREAD_TRACE_CNTR | changed | (whole register, no named fields) |
| 0x08D00 | SQ_THREAD_TRACE_USERDATA_0 | changed | (whole register, no named fields) |
| 0x08D04 | SQ_THREAD_TRACE_USERDATA_1 | changed | (whole register, no named fields) |
| 0x08D08 | SQ_THREAD_TRACE_USERDATA_2 | changed | (whole register, no named fields) |
| 0x08D0C | SQ_THREAD_TRACE_USERDATA_3 | changed | (whole register, no named fields) |
| 0x08F14 | SQ_IMG_RSRC_WORD1 | changed | `BASE_ADDRESS_HI` [7:0]; `MIN_LOD` [19:8]; `DATA_FORMAT` [25:20] (IMG_DATA_FORMAT); `NUM_FORMAT` [29:26] (IMG_NUM_FORMAT); `NV` [30]; `META_DIRECT` [31] |
| 0x09100 | SPI_CONFIG_CNTL | changed | `GPR_WRITE_PRIORITY` [20:0]; `EXP_PRIORITY_ORDER` [23:21]; `ENABLE_SQG_TOP_EVENTS` [24]; `ENABLE_SQG_BOP_EVENTS` [25]; `RSRC_MGMT_RESET` [26]; `TTRACE_STALL_ALL` [27]; `ALLOC_ARB_LRU_ENA` [28]; `EXP_ARB_LRU_ENA` [29]; `PS_PKR_PRIORITY_CNTL` [31:30] |
| 0x0B87C | COMPUTE_MISC_RESERVED | changed | `SEND_SEID` [1:0]; `WAVE_ID_BASE` [16:5] |
| 0x0B89C | COMPUTE_TG_CHUNK_SIZE | new | `TG_CHUNK_SIZE` [15:0] |
| 0x0B8B0 | COMPUTE_SHADER_CHKSUM | changed | (whole register, no named fields) |
| 0x0B8B4 | COMPUTE_PGM_RSRC3 | new | `ACCUM_OFFSET` [5:0]; `TRAP_ON_START` [10]; `TRAP_ON_END` [11]; `TG_SPLIT` [16] |

## Enumerations

Values are decimal. An enumeration with the same name in gfx940 that differs is listed separately with the suffix "(gfx940)".

| Enumeration | Values |
|---|---|
| ArrayMode | ARRAY_LINEAR_GENERAL=0, ARRAY_LINEAR_ALIGNED=1, ARRAY_1D_TILED_THIN1=2, ARRAY_1D_TILED_THICK=3, ARRAY_2D_TILED_THIN1=4, ARRAY_PRT_TILED_THIN1=5, ARRAY_PRT_2D_TILED_THIN1=6, ARRAY_2D_TILED_THICK=7, ARRAY_2D_TILED_XTHICK=8, ARRAY_PRT_TILED_THICK=9, ARRAY_PRT_2D_TILED_THICK=10, ARRAY_PRT_3D_TILED_THIN1=11, ARRAY_3D_TILED_THIN1=12, ARRAY_3D_TILED_THICK=13, ARRAY_3D_TILED_XTHICK=14, ARRAY_PRT_3D_TILED_THICK=15 |
| BUF_DATA_FORMAT | BUF_DATA_FORMAT_INVALID=0, BUF_DATA_FORMAT_8=1, BUF_DATA_FORMAT_16=2, BUF_DATA_FORMAT_8_8=3, BUF_DATA_FORMAT_32=4, BUF_DATA_FORMAT_16_16=5, BUF_DATA_FORMAT_10_11_11=6, BUF_DATA_FORMAT_11_11_10=7, BUF_DATA_FORMAT_10_10_10_2=8, BUF_DATA_FORMAT_2_10_10_10=9, BUF_DATA_FORMAT_8_8_8_8=10, BUF_DATA_FORMAT_32_32=11, BUF_DATA_FORMAT_16_16_16_16=12, BUF_DATA_FORMAT_32_32_32=13, BUF_DATA_FORMAT_32_32_32_32=14, BUF_DATA_FORMAT_RESERVED_15=15 |
| BUF_NUM_FORMAT | BUF_NUM_FORMAT_UNORM=0, BUF_NUM_FORMAT_SNORM=1, BUF_NUM_FORMAT_USCALED=2, BUF_NUM_FORMAT_SSCALED=3, BUF_NUM_FORMAT_UINT=4, BUF_NUM_FORMAT_SINT=5, BUF_NUM_FORMAT_UNORM_UINT=6, BUF_NUM_FORMAT_FLOAT=7 |
| BankHeight | ADDR_SURF_BANK_HEIGHT_1=0, ADDR_SURF_BANK_HEIGHT_2=1, ADDR_SURF_BANK_HEIGHT_4=2, ADDR_SURF_BANK_HEIGHT_8=3 |
| BankWidth | ADDR_SURF_BANK_WIDTH_1=0, ADDR_SURF_BANK_WIDTH_2=1, ADDR_SURF_BANK_WIDTH_4=2, ADDR_SURF_BANK_WIDTH_8=3 |
| BinSizeExtend | BIN_SIZE_32_PIXELS=0, BIN_SIZE_64_PIXELS=1, BIN_SIZE_128_PIXELS=2, BIN_SIZE_256_PIXELS=3, BIN_SIZE_512_PIXELS=4 |
| BinningMode | BINNING_ALLOWED=0, FORCE_BINNING_ON=1, DISABLE_BINNING_USE_NEW_SC=2, DISABLE_BINNING_USE_LEGACY_SC=3 |
| BlendOp | BLEND_ZERO=0, BLEND_ONE=1, BLEND_SRC_COLOR=2, BLEND_ONE_MINUS_SRC_COLOR=3, BLEND_SRC_ALPHA=4, BLEND_ONE_MINUS_SRC_ALPHA=5, BLEND_DST_ALPHA=6, BLEND_ONE_MINUS_DST_ALPHA=7, BLEND_DST_COLOR=8, BLEND_ONE_MINUS_DST_COLOR=9, BLEND_SRC_ALPHA_SATURATE=10, BLEND_BOTH_SRC_ALPHA=11, BLEND_BOTH_INV_SRC_ALPHA=12, BLEND_CONSTANT_COLOR=13, BLEND_ONE_MINUS_CONSTANT_COLOR=14, BLEND_SRC1_COLOR=15, BLEND_INV_SRC1_COLOR=16, BLEND_SRC1_ALPHA=17, BLEND_INV_SRC1_ALPHA=18, BLEND_CONSTANT_ALPHA=19, BLEND_ONE_MINUS_CONSTANT_ALPHA=20 |
| BlendOpt | FORCE_OPT_AUTO=0, FORCE_OPT_DISABLE=1, FORCE_OPT_ENABLE_IF_SRC_A_0=2, FORCE_OPT_ENABLE_IF_SRC_RGB_0=3, FORCE_OPT_ENABLE_IF_SRC_ARGB_0=4, FORCE_OPT_ENABLE_IF_SRC_A_1=5, FORCE_OPT_ENABLE_IF_SRC_RGB_1=6, FORCE_OPT_ENABLE_IF_SRC_ARGB_1=7 |
| CBMode | CB_DISABLE=0, CB_NORMAL=1, CB_ELIMINATE_FAST_CLEAR=2, CB_RESOLVE=3, CB_DECOMPRESS=4, CB_FMASK_DECOMPRESS=5, CB_DCC_DECOMPRESS=6 |
| CBPerfClearFilterSel | CB_PERF_CLEAR_FILTER_SEL_NONCLEAR=0, CB_PERF_CLEAR_FILTER_SEL_CLEAR=1 |
| CBPerfOpFilterSel | CB_PERF_OP_FILTER_SEL_WRITE_ONLY=0, CB_PERF_OP_FILTER_SEL_NEEDS_DESTINATION=1, CB_PERF_OP_FILTER_SEL_RESOLVE=2, CB_PERF_OP_FILTER_SEL_DECOMPRESS=3, CB_PERF_OP_FILTER_SEL_FMASK_DECOMPRESS=4, CB_PERF_OP_FILTER_SEL_ELIMINATE_FAST_CLEAR=5 |
| CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE | MAX_BLOCK_SIZE_64B=0, MAX_BLOCK_SIZE_128B=1, MAX_BLOCK_SIZE_256B=2 |
| CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE | MIN_BLOCK_SIZE_32B=0, MIN_BLOCK_SIZE_64B=1 |
| CLIP_RULE | OUT=1, IN_0=2, IN_1=4, IN_10=8, IN_2=16, IN_20=32, IN_21=64, IN_210=128, IN_3=256, IN_30=512, IN_31=1024, IN_310=2048, IN_32=4096, IN_320=8192, IN_321=16384, IN_3210=32768 |
| CP_PERFMON_ENABLE_MODE | CP_PERFMON_ENABLE_MODE_ALWAYS_COUNT=0, CP_PERFMON_ENABLE_MODE_RESERVED_1=1, CP_PERFMON_ENABLE_MODE_COUNT_CONTEXT_TRUE=2, CP_PERFMON_ENABLE_MODE_COUNT_CONTEXT_FALSE=3 |
| CP_PERFMON_STATE | CP_PERFMON_STATE_DISABLE_AND_RESET=0, CP_PERFMON_STATE_START_COUNTING=1, CP_PERFMON_STATE_STOP_COUNTING=2, CP_PERFMON_STATE_RESERVED_3=3, CP_PERFMON_STATE_DISABLE_AND_RESET_PHANTOM=4, CP_PERFMON_STATE_COUNT_AND_DUMP_PHANTOM=5 |
| CmaskAddr | CMASK_ADDR_TILED=0, CMASK_ADDR_LINEAR=1, CMASK_ADDR_COMPATIBLE=2 |
| ColorFormat | COLOR_INVALID=0, COLOR_8=1, COLOR_16=2, COLOR_8_8=3, COLOR_32=4, COLOR_16_16=5, COLOR_10_11_11=6, COLOR_11_11_10=7, COLOR_10_10_10_2=8, COLOR_2_10_10_10=9, COLOR_8_8_8_8=10, COLOR_32_32=11, COLOR_16_16_16_16=12, COLOR_RESERVED_13=13, COLOR_32_32_32_32=14, COLOR_RESERVED_15=15, COLOR_5_6_5=16, COLOR_1_5_5_5=17, COLOR_5_5_5_1=18, COLOR_4_4_4_4=19, COLOR_8_24=20, COLOR_24_8=21, COLOR_X24_8_32_FLOAT=22, COLOR_RESERVED_23=23, COLOR_RESERVED_24=24, COLOR_RESERVED_25=25, COLOR_RESERVED_26=26, COLOR_RESERVED_27=27, COLOR_RESERVED_28=28, COLOR_RESERVED_29=29, COLOR_RESERVED_30=30, COLOR_2_10_10_10_6E4=31 |
| CombFunc | COMB_DST_PLUS_SRC=0, COMB_SRC_MINUS_DST=1, COMB_MIN_DST_SRC=2, COMB_MAX_DST_SRC=3, COMB_DST_MINUS_SRC=4 |
| CompareFrag | FRAG_NEVER=0, FRAG_LESS=1, FRAG_EQUAL=2, FRAG_LEQUAL=3, FRAG_GREATER=4, FRAG_NOTEQUAL=5, FRAG_GEQUAL=6, FRAG_ALWAYS=7 |
| ConservativeZExport | EXPORT_ANY_Z=0, EXPORT_LESS_THAN_Z=1, EXPORT_GREATER_THAN_Z=2, EXPORT_RESERVED=3 |
| CovToShaderSel | INPUT_COVERAGE=0, INPUT_INNER_COVERAGE=1, INPUT_DEPTH_COVERAGE=2, RAW=3 |
| DB_DFSM_CONTROL__PUNCHOUT_MODE | AUTO=0, FORCE_ON=1, FORCE_OFF=2, RESERVED=3 |
| DbPRTFaultBehavior | FAULT_ZERO=0, FAULT_ONE=1, FAULT_FAIL=2, FAULT_PASS=3 |
| DbPSLControl | PSLC_AUTO=0, PSLC_ON_HANG_ONLY=1, PSLC_ASAP=2, PSLC_COUNTDOWN=3 |
| EXCP_EN | INVALID=1, INPUT_DENORMAL=2, DIVIDE_BY_ZERO=4, OVERFLOW=8, UNDERFLOW=16, INEXACT=32, INT_DIVIDE_BY_ZERO=64, ADDRESS_WATCH=128, MEMORY_VIOLATION=256 |
| FLOAT_MODE | FP_32_ROUND_TOWARDS_ZERO=3, FP_16_64_ROUND_TOWARDS_ZERO=12, FP_32_DENORMS=48, FP_16_64_DENORMS=192 |
| ForceControl | FORCE_OFF=0, FORCE_ENABLE=1, FORCE_DISABLE=2, FORCE_RESERVED=3 |
| IMG_DATA_FORMAT | IMG_DATA_FORMAT_INVALID=0, IMG_DATA_FORMAT_8=1, IMG_DATA_FORMAT_16=2, IMG_DATA_FORMAT_8_8=3, IMG_DATA_FORMAT_32=4, IMG_DATA_FORMAT_16_16=5, IMG_DATA_FORMAT_10_11_11=6, IMG_DATA_FORMAT_11_11_10=7, IMG_DATA_FORMAT_10_10_10_2=8, IMG_DATA_FORMAT_2_10_10_10=9, IMG_DATA_FORMAT_8_8_8_8=10, IMG_DATA_FORMAT_32_32=11, IMG_DATA_FORMAT_16_16_16_16=12, IMG_DATA_FORMAT_32_32_32=13, IMG_DATA_FORMAT_32_32_32_32=14, IMG_DATA_FORMAT_RESERVED_15=15, IMG_DATA_FORMAT_5_6_5=16, IMG_DATA_FORMAT_1_5_5_5=17, IMG_DATA_FORMAT_5_5_5_1=18, IMG_DATA_FORMAT_4_4_4_4=19, IMG_DATA_FORMAT_8_24=20, IMG_DATA_FORMAT_24_8=21, IMG_DATA_FORMAT_X24_8_32=22, IMG_DATA_FORMAT_8_AS_8_8_8_8=23, IMG_DATA_FORMAT_ETC2_RGB=24, IMG_DATA_FORMAT_ETC2_RGBA=25, IMG_DATA_FORMAT_ETC2_R=26, IMG_DATA_FORMAT_ETC2_RG=27, IMG_DATA_FORMAT_ETC2_RGBA1=28, IMG_DATA_FORMAT_RESERVED_29=29, IMG_DATA_FORMAT_RESERVED_30=30, IMG_DATA_FORMAT_6E4=31, IMG_DATA_FORMAT_GB_GR=32, IMG_DATA_FORMAT_BG_RG=33, IMG_DATA_FORMAT_5_9_9_9=34, IMG_DATA_FORMAT_BC1=35, IMG_DATA_FORMAT_BC2=36, IMG_DATA_FORMAT_BC3=37, IMG_DATA_FORMAT_BC4=38, IMG_DATA_FORMAT_BC5=39, IMG_DATA_FORMAT_BC6=40, IMG_DATA_FORMAT_BC7=41, IMG_DATA_FORMAT_16_AS_32_32=42, IMG_DATA_FORMAT_16_AS_16_16_16_16=43, IMG_DATA_FORMAT_16_AS_32_32_32_32=44, IMG_DATA_FORMAT_FMASK=45, IMG_DATA_FORMAT_ASTC_2D_LDR=46, IMG_DATA_FORMAT_ASTC_2D_HDR=47, IMG_DATA_FORMAT_ASTC_2D_LDR_SRGB=48, IMG_DATA_FORMAT_ASTC_3D_LDR=49, IMG_DATA_FORMAT_ASTC_3D_HDR=50, IMG_DATA_FORMAT_ASTC_3D_LDR_SRGB=51, IMG_DATA_FORMAT_N_IN_16=52, IMG_DATA_FORMAT_N_IN_16_16=53, IMG_DATA_FORMAT_N_IN_16_16_16_16=54, IMG_DATA_FORMAT_N_IN_16_AS_16_16_16_16=55, IMG_DATA_FORMAT_RESERVED_56=56, IMG_DATA_FORMAT_4_4=57, IMG_DATA_FORMAT_6_5_5=58, IMG_DATA_FORMAT_RESERVED_59=59, IMG_DATA_FORMAT_RESERVED_60=60, IMG_DATA_FORMAT_8_AS_32=61, IMG_DATA_FORMAT_8_AS_32_32=62, IMG_DATA_FORMAT_32_AS_32_32_32_32=63 |
| IMG_DATA_FORMAT_STENCIL | IMG_DATA_FORMAT_S8_16=59, IMG_DATA_FORMAT_S8_32=60 |
| IMG_NUM_FORMAT | IMG_NUM_FORMAT_UNORM=0, IMG_NUM_FORMAT_SNORM=1, IMG_NUM_FORMAT_USCALED=2, IMG_NUM_FORMAT_SSCALED=3, IMG_NUM_FORMAT_UINT=4, IMG_NUM_FORMAT_SINT=5, IMG_NUM_FORMAT_UNORM_UINT=6, IMG_NUM_FORMAT_FLOAT=7, IMG_NUM_FORMAT_RESERVED_8=8, IMG_NUM_FORMAT_SRGB=9, IMG_NUM_FORMAT_RESERVED_10=10, IMG_NUM_FORMAT_RESERVED_11=11, IMG_NUM_FORMAT_RESERVED_12=12, IMG_NUM_FORMAT_RESERVED_13=13, IMG_NUM_FORMAT_RESERVED_14=14, IMG_NUM_FORMAT_RESERVED_15=15 |
| IMG_NUM_FORMAT_FMASK | IMG_NUM_FORMAT_FMASK_8_2_1=0, IMG_NUM_FORMAT_FMASK_8_4_1=1, IMG_NUM_FORMAT_FMASK_8_8_1=2, IMG_NUM_FORMAT_FMASK_8_2_2=3, IMG_NUM_FORMAT_FMASK_8_4_2=4, IMG_NUM_FORMAT_FMASK_8_4_4=5, IMG_NUM_FORMAT_FMASK_16_16_1=6, IMG_NUM_FORMAT_FMASK_16_8_2=7, IMG_NUM_FORMAT_FMASK_32_16_2=8, IMG_NUM_FORMAT_FMASK_32_8_4=9, IMG_NUM_FORMAT_FMASK_32_8_8=10, IMG_NUM_FORMAT_FMASK_64_16_4=11, IMG_NUM_FORMAT_FMASK_64_16_8=12, IMG_NUM_FORMAT_FMASK_RESERVED_13=13, IMG_NUM_FORMAT_FMASK_RESERVED_14=14, IMG_NUM_FORMAT_FMASK_RESERVED_15=15 |
| MacroTileAspect | ADDR_SURF_MACRO_ASPECT_1=0, ADDR_SURF_MACRO_ASPECT_2=1, ADDR_SURF_MACRO_ASPECT_4=2, ADDR_SURF_MACRO_ASPECT_8=3 |
| MicroTileMode | ADDR_SURF_DISPLAY_MICRO_TILING=0, ADDR_SURF_THIN_MICRO_TILING=1, ADDR_SURF_DEPTH_MICRO_TILING=2, ADDR_SURF_ROTATED_MICRO_TILING=3, ADDR_SURF_THICK_MICRO_TILING=4 |
| NumBanks | ADDR_SURF_2_BANK=0, ADDR_SURF_4_BANK=1, ADDR_SURF_8_BANK=2, ADDR_SURF_16_BANK=3 |
| PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE | X_DRAW_POINTS=0, X_DRAW_LINES=1, X_DRAW_TRIANGLES=2 |
| PA_SU_SC_MODE_CNTL__POLY_MODE | X_DISABLE_POLY_MODE=0, X_DUAL_MODE=1 |
| PA_SU_VTX_CNTL__ROUND_MODE | X_TRUNCATE=0, X_ROUND=1, X_ROUND_TO_EVEN=2, X_ROUND_TO_ODD=3 |
| PipeConfig | ADDR_SURF_P2=0, ADDR_SURF_P2_RESERVED0=1, ADDR_SURF_P2_RESERVED1=2, ADDR_SURF_P2_RESERVED2=3, ADDR_SURF_P4_8x16=4, ADDR_SURF_P4_16x16=5, ADDR_SURF_P4_16x32=6, ADDR_SURF_P4_32x32=7, ADDR_SURF_P8_16x16_8x16=8, ADDR_SURF_P8_16x32_8x16=9, ADDR_SURF_P8_32x32_8x16=10, ADDR_SURF_P8_16x32_16x16=11, ADDR_SURF_P8_32x32_16x16=12, ADDR_SURF_P8_32x32_16x32=13, ADDR_SURF_P8_32x64_32x32=14, ADDR_SURF_P8_RESERVED0=15, ADDR_SURF_P16_32x32_8x16=16, ADDR_SURF_P16_32x32_16x16=17 |
| PkrMap | RASTER_CONFIG_PKR_MAP_0=0, RASTER_CONFIG_PKR_MAP_1=1, RASTER_CONFIG_PKR_MAP_2=2, RASTER_CONFIG_PKR_MAP_3=3 |
| PkrXsel | RASTER_CONFIG_PKR_XSEL_0=0, RASTER_CONFIG_PKR_XSEL_1=1, RASTER_CONFIG_PKR_XSEL_2=2, RASTER_CONFIG_PKR_XSEL_3=3 |
| PkrXsel2 | RASTER_CONFIG_PKR_XSEL2_0=0, RASTER_CONFIG_PKR_XSEL2_1=1, RASTER_CONFIG_PKR_XSEL2_2=2, RASTER_CONFIG_PKR_XSEL2_3=3 |
| PkrYsel | RASTER_CONFIG_PKR_YSEL_0=0, RASTER_CONFIG_PKR_YSEL_1=1, RASTER_CONFIG_PKR_YSEL_2=2, RASTER_CONFIG_PKR_YSEL_3=3 |
| QUANT_MODE | X_16_8_FIXED_POINT_1_16TH=0, X_16_8_FIXED_POINT_1_8TH=1, X_16_8_FIXED_POINT_1_4TH=2, X_16_8_FIXED_POINT_1_2=3, X_16_8_FIXED_POINT_1=4, X_16_8_FIXED_POINT_1_256TH=5, X_14_10_FIXED_POINT_1_1024TH=6, X_12_12_FIXED_POINT_1_4096TH=7 |
| ROP3 | ROP3_CLEAR=0, X_0X05=5, X_0X0A=10, X_0X0F=15, ROP3_NOR=17, ROP3_AND_INVERTED=34, ROP3_COPY_INVERTED=51, ROP3_AND_REVERSE=68, X_0X50=80, ROP3_INVERT=85, X_0X5A=90, X_0X5F=95, ROP3_XOR=102, ROP3_NAND=119, ROP3_AND=136, ROP3_EQUIVALENT=153, X_0XA0=160, X_0XA5=165, ROP3_NO_OP=170, X_0XAF=175, ROP3_OR_INVERTED=187, ROP3_COPY=204, ROP3_OR_REVERSE=221, ROP3_OR=238, X_0XF0=240, X_0XF5=245, X_0XFA=250, ROP3_SET=255 |
| RbMap | RASTER_CONFIG_RB_MAP_0=0, RASTER_CONFIG_RB_MAP_1=1, RASTER_CONFIG_RB_MAP_2=2, RASTER_CONFIG_RB_MAP_3=3 |
| RbXsel | RASTER_CONFIG_RB_XSEL_0=0, RASTER_CONFIG_RB_XSEL_1=1 |
| RbXsel2 | RASTER_CONFIG_RB_XSEL2_0=0, RASTER_CONFIG_RB_XSEL2_1=1, RASTER_CONFIG_RB_XSEL2_2=2, RASTER_CONFIG_RB_XSEL2_3=3 |
| RbYsel | RASTER_CONFIG_RB_YSEL_0=0, RASTER_CONFIG_RB_YSEL_1=1 |
| SPI_PNT_SPRITE_OVERRIDE | SPI_PNT_SPRITE_SEL_0=0, SPI_PNT_SPRITE_SEL_1=1, SPI_PNT_SPRITE_SEL_S=2, SPI_PNT_SPRITE_SEL_T=3, SPI_PNT_SPRITE_SEL_NONE=4 |
| SPI_SHADER_EX_FORMAT | SPI_SHADER_ZERO=0, SPI_SHADER_32_R=1, SPI_SHADER_32_GR=2, SPI_SHADER_32_AR=3, SPI_SHADER_FP16_ABGR=4, SPI_SHADER_UNORM16_ABGR=5, SPI_SHADER_SNORM16_ABGR=6, SPI_SHADER_UINT16_ABGR=7, SPI_SHADER_SINT16_ABGR=8, SPI_SHADER_32_ABGR=9 |
| SPI_SHADER_FORMAT | SPI_SHADER_NONE=0, SPI_SHADER_1COMP=1, SPI_SHADER_2COMP=2, SPI_SHADER_4COMPRESS=3, SPI_SHADER_4COMP=4 |
| SPM_PERFMON_STATE | STRM_PERFMON_STATE_DISABLE_AND_RESET=0, STRM_PERFMON_STATE_START_COUNTING=1, STRM_PERFMON_STATE_STOP_COUNTING=2, STRM_PERFMON_STATE_RESERVED_3=3, STRM_PERFMON_STATE_DISABLE_AND_RESET_PHANTOM=4, STRM_PERFMON_STATE_COUNT_AND_DUMP_PHANTOM=5 |
| SQ_IMG_FILTER_TYPE | SQ_IMG_FILTER_MODE_BLEND=0, SQ_IMG_FILTER_MODE_MIN=1, SQ_IMG_FILTER_MODE_MAX=2 |
| SQ_IMG_RSRC_WORD4__BC_SWIZZLE | BC_SWIZZLE_XYZW=0, BC_SWIZZLE_XWYZ=1, BC_SWIZZLE_WZYX=2, BC_SWIZZLE_WXYZ=3, BC_SWIZZLE_ZYXW=4, BC_SWIZZLE_YXWZ=5 |
| SQ_RSRC_BUF_TYPE | SQ_RSRC_BUF=0, SQ_RSRC_BUF_RSVD_1=1, SQ_RSRC_BUF_RSVD_2=2, SQ_RSRC_BUF_RSVD_3=3 |
| SQ_RSRC_IMG_TYPE | SQ_RSRC_IMG_RSVD_0=0, SQ_RSRC_IMG_RSVD_1=1, SQ_RSRC_IMG_RSVD_2=2, SQ_RSRC_IMG_RSVD_3=3, SQ_RSRC_IMG_RSVD_4=4, SQ_RSRC_IMG_RSVD_5=5, SQ_RSRC_IMG_RSVD_6=6, SQ_RSRC_IMG_RSVD_7=7, SQ_RSRC_IMG_1D=8, SQ_RSRC_IMG_2D=9, SQ_RSRC_IMG_3D=10, SQ_RSRC_IMG_CUBE=11, SQ_RSRC_IMG_1D_ARRAY=12, SQ_RSRC_IMG_2D_ARRAY=13, SQ_RSRC_IMG_2D_MSAA=14, SQ_RSRC_IMG_2D_MSAA_ARRAY=15 |
| SQ_SEL_XYZW01 | SQ_SEL_0=0, SQ_SEL_1=1, SQ_SEL_RESERVED_0=2, SQ_SEL_RESERVED_1=3, SQ_SEL_X=4, SQ_SEL_Y=5, SQ_SEL_Z=6, SQ_SEL_W=7 |
| SQ_TEX_BORDER_COLOR | SQ_TEX_BORDER_COLOR_TRANS_BLACK=0, SQ_TEX_BORDER_COLOR_OPAQUE_BLACK=1, SQ_TEX_BORDER_COLOR_OPAQUE_WHITE=2, SQ_TEX_BORDER_COLOR_REGISTER=3 |
| SQ_TEX_CLAMP | SQ_TEX_WRAP=0, SQ_TEX_MIRROR=1, SQ_TEX_CLAMP_LAST_TEXEL=2, SQ_TEX_MIRROR_ONCE_LAST_TEXEL=3, SQ_TEX_CLAMP_HALF_BORDER=4, SQ_TEX_MIRROR_ONCE_HALF_BORDER=5, SQ_TEX_CLAMP_BORDER=6, SQ_TEX_MIRROR_ONCE_BORDER=7 |
| SQ_TEX_DEPTH_COMPARE | SQ_TEX_DEPTH_COMPARE_NEVER=0, SQ_TEX_DEPTH_COMPARE_LESS=1, SQ_TEX_DEPTH_COMPARE_EQUAL=2, SQ_TEX_DEPTH_COMPARE_LESSEQUAL=3, SQ_TEX_DEPTH_COMPARE_GREATER=4, SQ_TEX_DEPTH_COMPARE_NOTEQUAL=5, SQ_TEX_DEPTH_COMPARE_GREATEREQUAL=6, SQ_TEX_DEPTH_COMPARE_ALWAYS=7 |
| SQ_TEX_MIP_FILTER | SQ_TEX_MIP_FILTER_NONE=0, SQ_TEX_MIP_FILTER_POINT=1, SQ_TEX_MIP_FILTER_LINEAR=2, SQ_TEX_MIP_FILTER_POINT_ANISO_ADJ=3 |
| SQ_TEX_XY_FILTER | SQ_TEX_XY_FILTER_POINT=0, SQ_TEX_XY_FILTER_BILINEAR=1, SQ_TEX_XY_FILTER_ANISO_POINT=2, SQ_TEX_XY_FILTER_ANISO_BILINEAR=3 |
| SQ_TEX_Z_FILTER | SQ_TEX_Z_FILTER_NONE=0, SQ_TEX_Z_FILTER_POINT=1, SQ_TEX_Z_FILTER_LINEAR=2 |
| SX_BLEND_OPT | BLEND_OPT_PRESERVE_NONE_IGNORE_ALL=0, BLEND_OPT_PRESERVE_ALL_IGNORE_NONE=1, BLEND_OPT_PRESERVE_C1_IGNORE_C0=2, BLEND_OPT_PRESERVE_C0_IGNORE_C1=3, BLEND_OPT_PRESERVE_A1_IGNORE_A0=4, BLEND_OPT_PRESERVE_A0_IGNORE_A1=5, BLEND_OPT_PRESERVE_NONE_IGNORE_A0=6, BLEND_OPT_PRESERVE_NONE_IGNORE_NONE=7 |
| SX_BLEND_OPT_EPSILON__MRT0_EPSILON | EXACT=0, 10BIT_FORMAT_0_5=2, 10BIT_FORMAT_0_75=3, 8BIT_FORMAT_0_5=6, 8BIT_FORMAT_0_75=7, 6BIT_FORMAT_0_5=10, 6BIT_FORMAT_0_75=11, 5BIT_FORMAT_0_5=12, 5BIT_FORMAT_0_75=13, 4BIT_FORMAT_0_5=14, 4BIT_FORMAT_0_75=15 |
| SX_DOWNCONVERT_FORMAT | SX_RT_EXPORT_NO_CONVERSION=0, SX_RT_EXPORT_32_R=1, SX_RT_EXPORT_32_A=2, SX_RT_EXPORT_10_11_11=3, SX_RT_EXPORT_2_10_10_10=4, SX_RT_EXPORT_8_8_8_8=5, SX_RT_EXPORT_5_6_5=6, SX_RT_EXPORT_1_5_5_5=7, SX_RT_EXPORT_4_4_4_4=8, SX_RT_EXPORT_16_16_GR=9, SX_RT_EXPORT_16_16_AR=10 |
| SX_OPT_COMB_FCN | OPT_COMB_NONE=0, OPT_COMB_ADD=1, OPT_COMB_SUBTRACT=2, OPT_COMB_MIN=3, OPT_COMB_MAX=4, OPT_COMB_REVSUBTRACT=5, OPT_COMB_BLEND_DISABLED=6, OPT_COMB_SAFE_ADD=7 |
| ScMap | RASTER_CONFIG_SC_MAP_0=0, RASTER_CONFIG_SC_MAP_1=1, RASTER_CONFIG_SC_MAP_2=2, RASTER_CONFIG_SC_MAP_3=3 |
| ScUncertaintyRegionMode | SC_HALF_LSB=0, SC_LSB_ONE_SIDED=1, SC_LSB_TWO_SIDED=2 |
| ScXsel | RASTER_CONFIG_SC_XSEL_8_WIDE_TILE=0, RASTER_CONFIG_SC_XSEL_16_WIDE_TILE=1, RASTER_CONFIG_SC_XSEL_32_WIDE_TILE=2, RASTER_CONFIG_SC_XSEL_64_WIDE_TILE=3 |
| ScYsel | RASTER_CONFIG_SC_YSEL_8_WIDE_TILE=0, RASTER_CONFIG_SC_YSEL_16_WIDE_TILE=1, RASTER_CONFIG_SC_YSEL_32_WIDE_TILE=2, RASTER_CONFIG_SC_YSEL_64_WIDE_TILE=3 |
| SeMap | RASTER_CONFIG_SE_MAP_0=0, RASTER_CONFIG_SE_MAP_1=1, RASTER_CONFIG_SE_MAP_2=2, RASTER_CONFIG_SE_MAP_3=3 |
| SePairMap | RASTER_CONFIG_SE_PAIR_MAP_0=0, RASTER_CONFIG_SE_PAIR_MAP_1=1, RASTER_CONFIG_SE_PAIR_MAP_2=2, RASTER_CONFIG_SE_PAIR_MAP_3=3 |
| SePairXsel | RASTER_CONFIG_SE_PAIR_XSEL_8_WIDE_TILE=0, RASTER_CONFIG_SE_PAIR_XSEL_16_WIDE_TILE=1, RASTER_CONFIG_SE_PAIR_XSEL_32_WIDE_TILE=2, RASTER_CONFIG_SE_PAIR_XSEL_64_WIDE_TILE=3, RASTER_CONFIG_SE_PAIR_XSEL_128_WIDE_TILE=4 |
| SePairYsel | RASTER_CONFIG_SE_PAIR_YSEL_8_WIDE_TILE=0, RASTER_CONFIG_SE_PAIR_YSEL_16_WIDE_TILE=1, RASTER_CONFIG_SE_PAIR_YSEL_32_WIDE_TILE=2, RASTER_CONFIG_SE_PAIR_YSEL_64_WIDE_TILE=3, RASTER_CONFIG_SE_PAIR_YSEL_128_WIDE_TILE=4 |
| SeXsel | RASTER_CONFIG_SE_XSEL_8_WIDE_TILE=0, RASTER_CONFIG_SE_XSEL_16_WIDE_TILE=1, RASTER_CONFIG_SE_XSEL_32_WIDE_TILE=2, RASTER_CONFIG_SE_XSEL_64_WIDE_TILE=3, RASTER_CONFIG_SE_XSEL_128_WIDE_TILE=4 |
| SeYsel | RASTER_CONFIG_SE_YSEL_8_WIDE_TILE=0, RASTER_CONFIG_SE_YSEL_16_WIDE_TILE=1, RASTER_CONFIG_SE_YSEL_32_WIDE_TILE=2, RASTER_CONFIG_SE_YSEL_64_WIDE_TILE=3, RASTER_CONFIG_SE_YSEL_128_WIDE_TILE=4 |
| StencilFormat | STENCIL_INVALID=0, STENCIL_8=1 |
| StencilOp | STENCIL_KEEP=0, STENCIL_ZERO=1, STENCIL_ONES=2, STENCIL_REPLACE_TEST=3, STENCIL_REPLACE_OP=4, STENCIL_ADD_CLAMP=5, STENCIL_SUB_CLAMP=6, STENCIL_INVERT=7, STENCIL_ADD_WRAP=8, STENCIL_SUB_WRAP=9, STENCIL_AND=10, STENCIL_OR=11, STENCIL_XOR=12, STENCIL_NAND=13, STENCIL_NOR=14, STENCIL_XNOR=15 |
| SurfaceEndian | ENDIAN_NONE=0, ENDIAN_8IN16=1, ENDIAN_8IN32=2, ENDIAN_8IN64=3 |
| SurfaceNumber | NUMBER_UNORM=0, NUMBER_SNORM=1, NUMBER_USCALED=2, NUMBER_SSCALED=3, NUMBER_UINT=4, NUMBER_SINT=5, NUMBER_SRGB=6, NUMBER_FLOAT=7 |
| SurfaceSwap | SWAP_STD=0, SWAP_ALT=1, SWAP_STD_REV=2, SWAP_ALT_REV=3 |
| TileSplit | ADDR_SURF_TILE_SPLIT_64B=0, ADDR_SURF_TILE_SPLIT_128B=1, ADDR_SURF_TILE_SPLIT_256B=2, ADDR_SURF_TILE_SPLIT_512B=3, ADDR_SURF_TILE_SPLIT_1KB=4, ADDR_SURF_TILE_SPLIT_2KB=5, ADDR_SURF_TILE_SPLIT_4KB=6 |
| VGT_DIST_MODE | NO_DIST=0, PATCHES=1, DONUTS=2, TRAPEZOIDS=3 |
| VGT_DI_MAJOR_MODE_SELECT | DI_MAJOR_MODE_0=0, DI_MAJOR_MODE_1=1 |
| VGT_DI_PRIM_TYPE | DI_PT_NONE=0, DI_PT_POINTLIST=1, DI_PT_LINELIST=2, DI_PT_LINESTRIP=3, DI_PT_TRILIST=4, DI_PT_TRIFAN=5, DI_PT_TRISTRIP=6, DI_PT_2D_RECTANGLE=7, DI_PT_UNUSED_1=8, DI_PT_PATCH=9, DI_PT_LINELIST_ADJ=10, DI_PT_LINESTRIP_ADJ=11, DI_PT_TRILIST_ADJ=12, DI_PT_TRISTRIP_ADJ=13, DI_PT_UNUSED_3=14, DI_PT_UNUSED_4=15, DI_PT_TRI_WITH_WFLAGS=16, DI_PT_RECTLIST=17, DI_PT_LINELOOP=18, DI_PT_QUADLIST=19, DI_PT_QUADSTRIP=20, DI_PT_POLYGON=21 |
| VGT_DI_SOURCE_SELECT | DI_SRC_SEL_DMA=0, DI_SRC_SEL_IMMEDIATE=1, DI_SRC_SEL_AUTO_INDEX=2, DI_SRC_SEL_RESERVED=3 |
| VGT_DMA_BUF_TYPE | VGT_DMA_BUF_MEM=0, VGT_DMA_BUF_RING=1, VGT_DMA_BUF_SETUP=2, VGT_DMA_PTR_UPDATE=3 |
| VGT_DMA_SWAP_MODE | VGT_DMA_SWAP_NONE=0, VGT_DMA_SWAP_16_BIT=1, VGT_DMA_SWAP_32_BIT=2, VGT_DMA_SWAP_WORD=3 |
| VGT_EVENT_TYPE | Reserved_0x00=0, SAMPLE_STREAMOUTSTATS1=1, SAMPLE_STREAMOUTSTATS2=2, SAMPLE_STREAMOUTSTATS3=3, CACHE_FLUSH_TS=4, CONTEXT_DONE=5, CACHE_FLUSH=6, CS_PARTIAL_FLUSH=7, VGT_STREAMOUT_SYNC=8, Reserved_0x09=9, VGT_STREAMOUT_RESET=10, END_OF_PIPE_INCR_DE=11, END_OF_PIPE_IB_END=12, RST_PIX_CNT=13, BREAK_BATCH=14, VS_PARTIAL_FLUSH=15, PS_PARTIAL_FLUSH=16, FLUSH_HS_OUTPUT=17, FLUSH_DFSM=18, RESET_TO_LOWEST_VGT=19, CACHE_FLUSH_AND_INV_TS_EVENT=20, ZPASS_DONE=21, CACHE_FLUSH_AND_INV_EVENT=22, PERFCOUNTER_START=23, PERFCOUNTER_STOP=24, PIPELINESTAT_START=25, PIPELINESTAT_STOP=26, PERFCOUNTER_SAMPLE=27, Available_0x1c=28, Available_0x1d=29, SAMPLE_PIPELINESTAT=30, SO_VGTSTREAMOUT_FLUSH=31, SAMPLE_STREAMOUTSTATS=32, RESET_VTX_CNT=33, BLOCK_CONTEXT_DONE=34, CS_CONTEXT_DONE=35, VGT_FLUSH=36, TGID_ROLLOVER=37, SQ_NON_EVENT=38, SC_SEND_DB_VPZ=39, BOTTOM_OF_PIPE_TS=40, FLUSH_SX_TS=41, DB_CACHE_FLUSH_AND_INV=42, FLUSH_AND_INV_DB_DATA_TS=43, FLUSH_AND_INV_DB_META=44, FLUSH_AND_INV_CB_DATA_TS=45, FLUSH_AND_INV_CB_META=46, CS_DONE=47, PS_DONE=48, FLUSH_AND_INV_CB_PIXEL_DATA=49, SX_CB_RAT_ACK_REQUEST=50, THREAD_TRACE_START=51, THREAD_TRACE_STOP=52, THREAD_TRACE_MARKER=53, THREAD_TRACE_FLUSH=54, THREAD_TRACE_FINISH=55, PIXEL_PIPE_STAT_CONTROL=56, PIXEL_PIPE_STAT_DUMP=57, PIXEL_PIPE_STAT_RESET=58, CONTEXT_SUSPEND=59, OFFCHIP_HS_DEALLOC=60, ENABLE_NGG_PIPELINE=61, ENABLE_LEGACY_PIPELINE=62, Reserved_0x3f=63 |
| VGT_GS_CUT_MODE | GS_CUT_1024=0, GS_CUT_512=1, GS_CUT_256=2, GS_CUT_128=3 |
| VGT_GS_MODE_TYPE | GS_OFF=0, GS_SCENARIO_A=1, GS_SCENARIO_B=2, GS_SCENARIO_G=3, GS_SCENARIO_C=4, SPRITE_EN=5 |
| VGT_GS_OUTPRIM_TYPE | POINTLIST=0, LINESTRIP=1, TRISTRIP=2, RECTLIST=3 |
| VGT_HS_OFFCHIP_PARAM__OFFCHIP_GRANULARITY | X_8K_DWORDS=0, X_4K_DWORDS=1, X_2K_DWORDS=2, X_1K_DWORDS=3 |
| VGT_INDEX_TYPE_MODE | VGT_INDEX_16=0, VGT_INDEX_32=1, VGT_INDEX_8=2 |
| VGT_RDREQ_POLICY | VGT_POLICY_LRU=0, VGT_POLICY_STREAM=1 |
| VGT_STAGES_ES_EN | ES_STAGE_OFF=0, ES_STAGE_DS=1, ES_STAGE_REAL=2, RESERVED_ES=3 |
| VGT_STAGES_GS_EN | GS_STAGE_OFF=0, GS_STAGE_ON=1 |
| VGT_STAGES_HS_EN | HS_STAGE_OFF=0, HS_STAGE_ON=1 |
| VGT_STAGES_LS_EN | LS_STAGE_OFF=0, LS_STAGE_ON=1, CS_STAGE_ON=2, RESERVED_LS=3 |
| VGT_STAGES_VS_EN | VS_STAGE_REAL=0, VS_STAGE_DS=1, VS_STAGE_COPY_SHADER=2, RESERVED_VS=3 |
| VGT_TESS_PARTITION | PART_INTEGER=0, PART_POW2=1, PART_FRAC_ODD=2, PART_FRAC_EVEN=3 |
| VGT_TESS_TOPOLOGY | OUTPUT_POINT=0, OUTPUT_LINE=1, OUTPUT_TRIANGLE_CW=2, OUTPUT_TRIANGLE_CCW=3 |
| VGT_TESS_TYPE | TESS_ISOLINE=0, TESS_TRIANGLE=1, TESS_QUAD=2 |
| ZFormat | Z_INVALID=0, Z_16=1, Z_24=2, Z_32_FLOAT=3 |
| ZLimitSumm | FORCE_SUMM_OFF=0, FORCE_SUMM_MINZ=1, FORCE_SUMM_MAXZ=2, FORCE_SUMM_BOTH=3 |
| ZOrder | LATE_Z=0, EARLY_Z_THEN_LATE_Z=1, RE_Z=2, EARLY_Z_THEN_RE_Z=3 |
