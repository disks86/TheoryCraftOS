# Navi 3x (GFX11 / GFX11.5) register table: graphics core, from the Mesa register database

Companion to [Navi3x.md](Navi3x.md). Generated from `mesa/src/amd/registers/gfx11.json`, `gfx115.json` and `gfx11-rsrc.json`
(Mesa commit 3a97c266) by a script; do not edit by hand. Every register the database lists for chip class `gfx11`
(Navi 31/32/33, Phoenix, Phoenix 2, Hawk Point) is in the main tables; the last sections list what differs for chip class `gfx115`
(Strix Point, Strix Halo, Krackan Point and later GFX11.5 parts).

- **Offset** is the byte address in the register BAR (the kernel headers use dword indices: byte address / 4).
- In a PM4 `SET_*_REG` packet the register is addressed as `(offset - range base) / 4`; the range bases are 0x8000 (config),
  0xB000 (SH), 0x28000 (context) and 0x30000 (user config).
- Fields are written `NAME [high:low]`; a name in parentheses after a field is the enumeration listed under
  [Enumerations](#enumerations). All registers are 32 bits wide. Bits not listed are reserved.
- A row whose field column says "same fields as X" shares the layout of register X.

## Privileged and system registers (below 0x8000)

| Offset | Register | Fields |
|---|---|---|
| 0x00028 | SQ_WAVE_ACTIVE | `WAVE_SLOT` [19:0] |
| 0x0002C | SQ_WAVE_VALID_AND_IDLE | same fields as SQ_WAVE_ACTIVE |
| 0x00404 | SQ_WAVE_MODE | `FP_ROUND` [3:0]; `FP_DENORM` [7:4]; `DX10_CLAMP` [8]; `IEEE` [9]; `LOD_CLAMPED` [10]; `TRAP_AFTER_INST_EN` [11]; `EXCP_EN` [20:12] (EXCP_EN); `WAVE_END` [21]; `FP16_OVFL` [23]; `DISABLE_PERF` [27] |
| 0x00408 | SQ_WAVE_STATUS | `SCC` [0]; `SPI_PRIO` [2:1]; `USER_PRIO` [4:3]; `PRIV` [5]; `TRAP_EN` [6]; `TTRACE_EN` [7]; `EXPORT_RDY` [8]; `EXECZ` [9]; `VCCZ` [10]; `IN_TG` [11]; `IN_BARRIER` [12]; `HALT` [13]; `TRAP` [14]; `TTRACE_SIMD_EN` [15]; `VALID` [16]; `ECC_ERR` [17]; `SKIP_EXPORT` [18]; `PERF_EN` [19]; `OREO_CONFLICT` [22]; `FATAL_HALT` [23]; `NO_VGPRS` [24]; `LDS_PARAM_READY` [25]; `MUST_GS_ALLOC` [26]; `MUST_EXPORT` [27]; `IDLE` [28]; `SCRATCH_EN` [29] |
| 0x0040C | SQ_WAVE_TRAPSTS | `EXCP` [8:0] (EXCP_EN); `SAVECTX` [10]; `ILLEGAL_INST` [11]; `EXCP_HI` [14:12]; `BUFFER_OOB` [15]; `HOST_TRAP` [16]; `WAVESTART` [17]; `WAVE_END` [18]; `PERF_SNAPSHOT` [19]; `TRAP_AFTER_INST` [20]; `UTC_ERROR` [28] |
| 0x00414 | SQ_WAVE_GPR_ALLOC | `VGPR_BASE` [8:0]; `VGPR_SIZE` [19:12] |
| 0x00418 | SQ_WAVE_LDS_ALLOC | `LDS_BASE` [8:0]; `LDS_SIZE` [20:12]; `VGPR_SHARED_SIZE` [27:24] |
| 0x0041C | SQ_WAVE_IB_STS | `EXP_CNT` [2:0]; `LGKM_CNT` [9:4]; `VM_CNT` [15:10]; `VS_CNT` [31:26] |
| 0x00420 | SQ_WAVE_PC_LO | (whole register, no named fields) |
| 0x00424 | SQ_WAVE_PC_HI | `PC_HI` [15:0] |
| 0x00434 | SQ_WAVE_IB_DBG1 | `WAVE_IDLE` [24]; `MISC_CNT` [31:25] |
| 0x00438 | SQ_WAVE_FLUSH_IB | (whole register, no named fields) |
| 0x00450 | SQ_WAVE_FLAT_SCRATCH_LO | (whole register, no named fields) |
| 0x00454 | SQ_WAVE_FLAT_SCRATCH_HI | (whole register, no named fields) |
| 0x0045C | SQ_WAVE_HW_ID1 | `WAVE_ID` [4:0]; `SIMD_ID` [9:8]; `WGP_ID` [13:10]; `SA_ID` [16]; `SE_ID` [20:18]; `DP_RATE` [31:29] |
| 0x00460 | SQ_WAVE_HW_ID2 | `QUEUE_ID` [3:0]; `PIPE_ID` [5:4]; `ME_ID` [9:8]; `STATE_ID` [14:12]; `WG_ID` [20:16]; `VM_ID` [27:24] |
| 0x00464 | SQ_WAVE_POPS_PACKER | `POPS_EN` [0]; `POPS_PACKER_ID` [2:1] |
| 0x00468 | SQ_WAVE_SCHED_MODE | `DEP_MODE` [1:0] |
| 0x00470 | SQ_WAVE_IB_STS2 | `INST_PREFETCH` [1:0]; `MEM_ORDER` [9:8]; `FWD_PROGRESS` [10]; `WAVE64` [11] |
| 0x00474 | SQ_WAVE_SHADER_CYCLES | `CYCLES` [19:0] |
| 0x009B0 | SQ_WAVE_TTMP0 | (whole register, no named fields) |
| 0x009B4 | SQ_WAVE_TTMP1 | (whole register, no named fields) |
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
| 0x009F4 | SQ_WAVE_M0 | (whole register, no named fields) |
| 0x009F8 | SQ_WAVE_EXEC_LO | (whole register, no named fields) |
| 0x009FC | SQ_WAVE_EXEC_HI | (whole register, no named fields) |

## Config registers (0x8000-0xAFFF, SET_CONFIG_REG)

| Offset | Register | Fields |
|---|---|---|
| 0x08008 | GRBM_STATUS2 | `ME0PIPE1_CMDFIFO_AVAIL` [3:0]; `ME0PIPE1_CF_RQ_PENDING` [4]; `ME0PIPE1_PF_RQ_PENDING` [5]; `ME1PIPE0_RQ_PENDING` [6]; `ME1PIPE1_RQ_PENDING` [7]; `ME1PIPE2_RQ_PENDING` [8]; `ME1PIPE3_RQ_PENDING` [9]; `RLC_RQ_PENDING` [14]; `UTCL2_BUSY` [15]; `EA_BUSY` [16]; `RMI_BUSY` [17]; `UTCL2_RQ_PENDING` [18]; `SDMA_SCH_RQ_PENDING` [19]; `EA_LINK_BUSY` [20]; `SDMA_BUSY` [21]; `SDMA0_RQ_PENDING` [22]; `SDMA1_RQ_PENDING` [23]; `RLC_BUSY` [26]; `TCP_BUSY` [27]; `CPF_BUSY` [28]; `CPC_BUSY` [29]; `CPG_BUSY` [30] |
| 0x08010 | GRBM_STATUS | `ME0PIPE0_CMDFIFO_AVAIL` [3:0]; `SDMA_RQ_PENDING` [6]; `ME0PIPE0_CF_RQ_PENDING` [7]; `ME0PIPE0_PF_RQ_PENDING` [8]; `GDS_DMA_RQ_PENDING` [9]; `DB_CLEAN` [12]; `CB_CLEAN` [13]; `TA_BUSY` [14]; `GDS_BUSY` [15]; `GE_BUSY_NO_DMA` [16]; `SX_BUSY` [20]; `GE_BUSY` [21]; `SPI_BUSY` [22]; `BCI_BUSY` [23]; `SC_BUSY` [24]; `PA_BUSY` [25]; `DB_BUSY` [26]; `ANY_ACTIVE` [27]; `CP_COHERENCY_BUSY` [28]; `CP_BUSY` [29]; `CB_BUSY` [30]; `GUI_ACTIVE` [31] |
| 0x08014 | GRBM_STATUS_SE0 | `DB_CLEAN` [1]; `CB_CLEAN` [2]; `UTCL1_BUSY` [3]; `TCP_BUSY` [4]; `GL1CC_BUSY` [5]; `GL1H_BUSY` [6]; `PC_BUSY` [7]; `SEDC_BUSY` [8]; `RMI_BUSY` [21]; `BCI_BUSY` [22]; `PA_BUSY` [24]; `TA_BUSY` [25]; `SX_BUSY` [26]; `SPI_BUSY` [27]; `SC_BUSY` [29]; `DB_BUSY` [30]; `CB_BUSY` [31] |
| 0x08018 | GRBM_STATUS_SE1 | same fields as GRBM_STATUS_SE0 |
| 0x0801C | GRBM_STATUS3 | `GRBM_RLC_INTR_CREDIT_PENDING` [5]; `GRBM_CPF_INTR_CREDIT_PENDING` [7]; `MESPIPE0_RQ_PENDING` [8]; `MESPIPE1_RQ_PENDING` [9]; `PH_BUSY` [13]; `CH_BUSY` [14]; `GL2CC_BUSY` [15]; `GL1CC_BUSY` [16]; `SEDC_BUSY` [25]; `PC_BUSY` [26]; `GL1H_BUSY` [27]; `GUS_LINK_BUSY` [28]; `GUS_BUSY` [29]; `UTCL1_BUSY` [30]; `PMM_BUSY` [31] |
| 0x08038 | GRBM_STATUS_SE2 | same fields as GRBM_STATUS_SE0 |
| 0x0803C | GRBM_STATUS_SE3 | same fields as GRBM_STATUS_SE0 |
| 0x08040 | GRBM_STATUS_SE4 | same fields as GRBM_STATUS_SE0 |
| 0x08044 | GRBM_STATUS_SE5 | same fields as GRBM_STATUS_SE0 |
| 0x08200 | CP_CPC_DEBUG_CNTL | `DEBUG_INDX` [6:0] |
| 0x08204 | CP_CPC_DEBUG_DATA | (whole register, no named fields) |
| 0x08210 | CP_CPC_STATUS | `MEC1_BUSY` [0]; `MEC2_BUSY` [1]; `DC0_BUSY` [2]; `DC1_BUSY` [3]; `RCIU1_BUSY` [4]; `RCIU2_BUSY` [5]; `ROQ1_BUSY` [6]; `ROQ2_BUSY` [7]; `TCIU_BUSY` [10]; `SCRATCH_RAM_BUSY` [11]; `QU_BUSY` [12]; `UTCL2IU_BUSY` [13]; `SAVE_RESTORE_BUSY` [14]; `GCRIU_BUSY` [15]; `MES_BUSY` [16]; `MES_SCRATCH_RAM_BUSY` [17]; `RCIU3_BUSY` [18]; `MES_INSTRUCTION_CACHE_BUSY` [19]; `MES_DATA_CACHE_BUSY` [20]; `MEC_DATA_CACHE_BUSY` [21]; `CPG_CPC_BUSY` [29]; `CPF_CPC_BUSY` [30]; `CPC_BUSY` [31] |
| 0x08214 | CP_CPC_BUSY_STAT | `MEC1_LOAD_BUSY` [0]; `MEC1_SEMAPHORE_BUSY` [1]; `MEC1_MUTEX_BUSY` [2]; `MEC1_MESSAGE_BUSY` [3]; `MEC1_EOP_QUEUE_BUSY` [4]; `MEC1_IQ_QUEUE_BUSY` [5]; `MEC1_IB_QUEUE_BUSY` [6]; `MEC1_TC_BUSY` [7]; `MEC1_DMA_BUSY` [8]; `MEC1_PARTIAL_FLUSH_BUSY` [9]; `MEC1_PIPE0_BUSY` [10]; `MEC1_PIPE1_BUSY` [11]; `MEC1_PIPE2_BUSY` [12]; `MEC1_PIPE3_BUSY` [13]; `MEC2_LOAD_BUSY` [16]; `MEC2_SEMAPHORE_BUSY` [17]; `MEC2_MUTEX_BUSY` [18]; `MEC2_MESSAGE_BUSY` [19]; `MEC2_EOP_QUEUE_BUSY` [20]; `MEC2_IQ_QUEUE_BUSY` [21]; `MEC2_IB_QUEUE_BUSY` [22]; `MEC2_TC_BUSY` [23]; `MEC2_DMA_BUSY` [24]; `MEC2_PARTIAL_FLUSH_BUSY` [25]; `MEC2_PIPE0_BUSY` [26]; `MEC2_PIPE1_BUSY` [27]; `MEC2_PIPE2_BUSY` [28]; `MEC2_PIPE3_BUSY` [29] |
| 0x08218 | CP_CPC_STALLED_STAT1 | `RCIU_TX_FREE_STALL` [3]; `RCIU_PRIV_VIOLATION` [4]; `TCIU_TX_FREE_STALL` [6]; `TCIU_WAITING_ON_TAGS` [7]; `MEC1_DECODING_PACKET` [8]; `MEC1_WAIT_ON_RCIU` [9]; `MEC1_WAIT_ON_RCIU_READ` [10]; `MEC1_WAIT_ON_ROQ_DATA` [13]; `MEC2_DECODING_PACKET` [16]; `MEC2_WAIT_ON_RCIU` [17]; `MEC2_WAIT_ON_RCIU_READ` [18]; `MEC2_WAIT_ON_ROQ_DATA` [21]; `UTCL2IU_WAITING_ON_FREE` [22]; `UTCL2IU_WAITING_ON_TAGS` [23]; `UTCL1_WAITING_ON_TRANS` [24]; `GCRIU_WAITING_ON_FREE` [25] |
| 0x0821C | CP_CPF_STATUS | `POST_WPTR_GFX_BUSY` [0]; `CSF_BUSY` [1]; `ROQ_ALIGN_BUSY` [4]; `ROQ_RING_BUSY` [5]; `ROQ_INDIRECT1_BUSY` [6]; `ROQ_INDIRECT2_BUSY` [7]; `ROQ_STATE_BUSY` [8]; `ROQ_CE_RING_BUSY` [9]; `ROQ_CE_INDIRECT1_BUSY` [10]; `ROQ_CE_INDIRECT2_BUSY` [11]; `SEMAPHORE_BUSY` [12]; `INTERRUPT_BUSY` [13]; `TCIU_BUSY` [14]; `HQD_BUSY` [15]; `PRT_BUSY` [16]; `UTCL2IU_BUSY` [17]; `RCIU_BUSY` [18]; `RCIU_GFX_BUSY` [19]; `RCIU_CMP_BUSY` [20]; `ROQ_DATA_BUSY` [21]; `ROQ_CE_DATA_BUSY` [22]; `GCRIU_BUSY` [23]; `MES_HQD_BUSY` [24]; `CPF_GFX_BUSY` [26]; `CPF_CMP_BUSY` [27]; `GRBM_CPF_STAT_BUSY` [29:28]; `CPC_CPF_BUSY` [30]; `CPF_BUSY` [31] |
| 0x08220 | CP_CPF_BUSY_STAT | `REG_BUS_FIFO_BUSY` [0]; `CSF_RING_BUSY` [1]; `CSF_INDIRECT1_BUSY` [2]; `CSF_INDIRECT2_BUSY` [3]; `CSF_STATE_BUSY` [4]; `CSF_CE_INDR1_BUSY` [5]; `CSF_CE_INDR2_BUSY` [6]; `CSF_ARBITER_BUSY` [7]; `CSF_INPUT_BUSY` [8]; `CSF_DATA_BUSY` [9]; `CSF_CE_DATA_BUSY` [10]; `HPD_PROCESSING_EOP_BUSY` [11]; `HQD_DISPATCH_BUSY` [12]; `HQD_IQ_TIMER_BUSY` [13]; `HQD_DMA_OFFLOAD_BUSY` [14]; `HQD_WAIT_SEMAPHORE_BUSY` [15]; `HQD_SIGNAL_SEMAPHORE_BUSY` [16]; `HQD_MESSAGE_BUSY` [17]; `HQD_PQ_FETCHER_BUSY` [18]; `HQD_IB_FETCHER_BUSY` [19]; `HQD_IQ_FETCHER_BUSY` [20]; `HQD_EOP_FETCHER_BUSY` [21]; `HQD_CONSUMED_RPTR_BUSY` [22]; `HQD_FETCHER_ARB_BUSY` [23]; `HQD_ROQ_ALIGN_BUSY` [24]; `HQD_ROQ_EOP_BUSY` [25]; `HQD_ROQ_IQ_BUSY` [26]; `HQD_ROQ_PQ_BUSY` [27]; `HQD_ROQ_IB_BUSY` [28]; `HQD_WPTR_POLL_BUSY` [29]; `HQD_PQ_BUSY` [30]; `HQD_IB_BUSY` [31] |
| 0x08224 | CP_CPF_STALLED_STAT1 | `RING_FETCHING_DATA` [0]; `INDR1_FETCHING_DATA` [1]; `INDR2_FETCHING_DATA` [2]; `STATE_FETCHING_DATA` [3]; `TCIU_WAITING_ON_FREE` [5]; `TCIU_WAITING_ON_TAGS` [6]; `UTCL2IU_WAITING_ON_FREE` [7]; `UTCL2IU_WAITING_ON_TAGS` [8]; `GFX_UTCL1_WAITING_ON_TRANS` [9]; `CMP_UTCL1_WAITING_ON_TRANS` [10]; `RCIU_WAITING_ON_FREE` [11]; `DATA_FETCHING_DATA` [12]; `GCRIU_WAIT_ON_FREE` [13] |
| 0x08228 | CP_CPC_BUSY_STAT2 | `MES_LOAD_BUSY` [0]; `MES_MUTEX_BUSY` [2]; `MES_MESSAGE_BUSY` [3]; `MES_TC_BUSY` [7]; `MES_DMA_BUSY` [8]; `MES_PIPE0_BUSY` [10]; `MES_PIPE1_BUSY` [11]; `MES_PIPE2_BUSY` [12]; `MES_PIPE3_BUSY` [13] |
| 0x0822C | CP_CPC_GRBM_FREE_COUNT | `FREE_COUNT` [5:0] |
| 0x08230 | CP_CPC_PRIV_VIOLATION_ADDR | `PRIV_VIOLATION_ADDR` [17:0] |
| 0x08240 | CP_CPC_SCRATCH_INDEX | `SCRATCH_INDEX` [8:0]; `SCRATCH_INDEX_64BIT_MODE` [31] |
| 0x08244 | CP_CPC_SCRATCH_DATA | (whole register, no named fields) |
| 0x08248 | CP_CPF_GRBM_FREE_COUNT | `FREE_COUNT` [2:0] |
| 0x0824C | CP_CPF_BUSY_STAT2 | `CP_SDMA_CPG_BUSY` [0]; `CP_SDMA_CPC_BUSY` [1]; `MES_HQD_DISPATCH_BUSY` [12]; `MES_HQD_DMA_OFFLOAD_BUSY` [14]; `MES_HQD_MESSAGE_BUSY` [17]; `MES_HQD_PQ_FETCHER_BUSY` [18]; `MES_HQD_CONSUMED_RPTR_BUSY` [22]; `MES_HQD_FETCHER_ARB_BUSY` [23]; `MES_HQD_ROQ_ALIGN_BUSY` [24]; `MES_HQD_ROQ_PQ_BUSY` [27]; `MES_HQD_PQ_BUSY` [30] |
| 0x0829C | CP_CPC_HALT_HYST_COUNT | `COUNT` [3:0] |
| 0x098F8 | GB_ADDR_CONFIG | `NUM_PIPES` [2:0]; `PIPE_INTERLEAVE_SIZE` [5:3]; `MAX_COMPRESSED_FRAGS` [7:6]; `NUM_PKRS` [10:8]; `NUM_SHADER_ENGINES` [20:19]; `NUM_RB_PER_SE` [27:26] |
| 0x0A0A0 | GCVM_L2_PROTECTION_FAULT_STATUS | `MORE_FAULTS` [0]; `WALKER_ERROR` [3:1]; `PERMISSION_FAULTS` [7:4]; `MAPPING_ERROR` [8]; `CID` [17:9]; `RW` [18]; `ATOMIC` [19]; `VMID` [23:20]; `VF` [24]; `VFID` [28:25]; `PRT` [29] |

## SH (persistent shader) registers (0xB000-0xBFFF, SET_SH_REG)

| Offset | Register | Fields |
|---|---|---|
| 0x0B004 | SPI_SHADER_PGM_RSRC4_PS | `CU_EN` [15:0]; `INST_PREF_SIZE` [21:16]; `TRAP_ON_START` [29]; `TRAP_ON_END` [30]; `IMAGE_OP` [31] |
| 0x0B018 | SPI_SHADER_PGM_CHKSUM_PS | (whole register, no named fields) |
| 0x0B01C | SPI_SHADER_PGM_RSRC3_PS | `CU_EN` [15:0]; `WAVE_LIMIT` [21:16]; `LDS_GROUP_SIZE` [23:22] |
| 0x0B020 | SPI_SHADER_PGM_LO_PS | (whole register, no named fields) |
| 0x0B024 | SPI_SHADER_PGM_HI_PS | `MEM_BASE` [7:0] |
| 0x0B028 | SPI_SHADER_PGM_RSRC1_PS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `IEEE_MODE` [23]; `CU_GROUP_DISABLE` [24]; `MEM_ORDERED` [25]; `FWD_PROGRESS` [26]; `LOAD_PROVOKING_VTX` [27]; `FP16_OVFL` [29] |
| 0x0B02C | SPI_SHADER_PGM_RSRC2_PS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `WAVE_CNT_EN` [7]; `EXTRA_LDS_SIZE` [15:8]; `EXCP_EN` [24:16] (EXCP_EN); `LOAD_COLLISION_WAVEID` [25]; `LOAD_INTRAWAVE_COLLISION` [26]; `USER_SGPR_MSB` [27]; `SHARED_VGPR_CNT` [31:28] |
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
| 0x0B0C0 | SPI_SHADER_REQ_CTRL_PS | `SOFT_GROUPING_EN` [0]; `NUMBER_OF_REQUESTS_PER_CU` [4:1]; `SOFT_GROUPING_ALLOCATION_TIMEOUT` [8:5]; `HARD_LOCK_HYSTERESIS` [9]; `HARD_LOCK_LOW_THRESHOLD` [14:10]; `PRODUCER_REQUEST_LOCKOUT` [15]; `GLOBAL_SCANNING_EN` [16]; `ALLOCATION_RATE_THROTTLING_THRESHOLD` [19:17] |
| 0x0B0C8 | SPI_SHADER_USER_ACCUM_PS_0 | `CONTRIBUTION` [6:0] |
| 0x0B0CC | SPI_SHADER_USER_ACCUM_PS_1 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B0D0 | SPI_SHADER_USER_ACCUM_PS_2 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B0D4 | SPI_SHADER_USER_ACCUM_PS_3 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B200 | SPI_SHADER_PGM_CHKSUM_GS | (whole register, no named fields) |
| 0x0B204 | SPI_SHADER_PGM_RSRC4_GS | `CU_EN` [0]; `RESERVED` [13:1]; `PH_THROTTLE_EN` [14]; `SPI_THROTTLE_EN` [15]; `SPI_SHADER_LATE_ALLOC_GS` [22:16]; `INST_PREF_SIZE` [28:23]; `TRAP_ON_START` [29]; `TRAP_ON_END` [30]; `IMAGE_OP` [31] |
| 0x0B208 | SPI_SHADER_USER_DATA_ADDR_LO_GS | (whole register, no named fields) |
| 0x0B20C | SPI_SHADER_USER_DATA_ADDR_HI_GS | (whole register, no named fields) |
| 0x0B210 | SPI_SHADER_PGM_LO_ES_GS | (whole register, no named fields) |
| 0x0B214 | SPI_SHADER_PGM_HI_ES_GS | same fields as SPI_SHADER_PGM_HI_PS |
| 0x0B21C | SPI_SHADER_PGM_RSRC3_GS | `CU_EN` [15:0]; `WAVE_LIMIT` [21:16]; `LOCK_LOW_THRESHOLD` [25:22]; `GROUP_FIFO_DEPTH` [31:26] |
| 0x0B220 | SPI_SHADER_PGM_LO_GS | (whole register, no named fields) |
| 0x0B224 | SPI_SHADER_PGM_HI_GS | (whole register, no named fields) |
| 0x0B228 | SPI_SHADER_PGM_RSRC1_GS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `IEEE_MODE` [23]; `CU_GROUP_ENABLE` [24]; `MEM_ORDERED` [25]; `FWD_PROGRESS` [26]; `WGP_MODE` [27]; `GS_VGPR_COMP_CNT` [30:29]; `FP16_OVFL` [31] |
| 0x0B22C | SPI_SHADER_PGM_RSRC2_GS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `EXCP_EN` [15:7] (EXCP_EN); `ES_VGPR_COMP_CNT` [17:16]; `OC_LDS_EN` [18]; `LDS_SIZE` [26:19]; `USER_SGPR_MSB` [27]; `SHARED_VGPR_CNT` [31:28] |
| 0x0B230 | SPI_SHADER_USER_DATA_GS_0 | (whole register, no named fields) |
| 0x0B234 | SPI_SHADER_USER_DATA_GS_1 | (whole register, no named fields) |
| 0x0B238 | SPI_SHADER_USER_DATA_GS_2 | (whole register, no named fields) |
| 0x0B23C | SPI_SHADER_USER_DATA_GS_3 | (whole register, no named fields) |
| 0x0B240 | SPI_SHADER_USER_DATA_GS_4 | (whole register, no named fields) |
| 0x0B244 | SPI_SHADER_USER_DATA_GS_5 | (whole register, no named fields) |
| 0x0B248 | SPI_SHADER_USER_DATA_GS_6 | (whole register, no named fields) |
| 0x0B24C | SPI_SHADER_USER_DATA_GS_7 | (whole register, no named fields) |
| 0x0B250 | SPI_SHADER_USER_DATA_GS_8 | (whole register, no named fields) |
| 0x0B254 | SPI_SHADER_USER_DATA_GS_9 | (whole register, no named fields) |
| 0x0B258 | SPI_SHADER_USER_DATA_GS_10 | (whole register, no named fields) |
| 0x0B25C | SPI_SHADER_USER_DATA_GS_11 | (whole register, no named fields) |
| 0x0B260 | SPI_SHADER_USER_DATA_GS_12 | (whole register, no named fields) |
| 0x0B264 | SPI_SHADER_USER_DATA_GS_13 | (whole register, no named fields) |
| 0x0B268 | SPI_SHADER_USER_DATA_GS_14 | (whole register, no named fields) |
| 0x0B26C | SPI_SHADER_USER_DATA_GS_15 | (whole register, no named fields) |
| 0x0B270 | SPI_SHADER_USER_DATA_GS_16 | (whole register, no named fields) |
| 0x0B274 | SPI_SHADER_USER_DATA_GS_17 | (whole register, no named fields) |
| 0x0B278 | SPI_SHADER_USER_DATA_GS_18 | (whole register, no named fields) |
| 0x0B27C | SPI_SHADER_USER_DATA_GS_19 | (whole register, no named fields) |
| 0x0B280 | SPI_SHADER_USER_DATA_GS_20 | (whole register, no named fields) |
| 0x0B284 | SPI_SHADER_USER_DATA_GS_21 | (whole register, no named fields) |
| 0x0B288 | SPI_SHADER_USER_DATA_GS_22 | (whole register, no named fields) |
| 0x0B28C | SPI_SHADER_USER_DATA_GS_23 | (whole register, no named fields) |
| 0x0B290 | SPI_SHADER_USER_DATA_GS_24 | (whole register, no named fields) |
| 0x0B294 | SPI_SHADER_USER_DATA_GS_25 | (whole register, no named fields) |
| 0x0B298 | SPI_SHADER_USER_DATA_GS_26 | (whole register, no named fields) |
| 0x0B29C | SPI_SHADER_USER_DATA_GS_27 | (whole register, no named fields) |
| 0x0B2A0 | SPI_SHADER_USER_DATA_GS_28 | (whole register, no named fields) |
| 0x0B2A4 | SPI_SHADER_USER_DATA_GS_29 | (whole register, no named fields) |
| 0x0B2A8 | SPI_SHADER_USER_DATA_GS_30 | (whole register, no named fields) |
| 0x0B2AC | SPI_SHADER_USER_DATA_GS_31 | (whole register, no named fields) |
| 0x0B2B0 | SPI_SHADER_GS_MESHLET_DIM | `MESHLET_NUM_THREAD_X` [7:0]; `MESHLET_NUM_THREAD_Y` [15:8]; `MESHLET_NUM_THREAD_Z` [23:16]; `MESHLET_THREADGROUP_SIZE` [31:24] |
| 0x0B2B4 | SPI_SHADER_GS_MESHLET_EXP_ALLOC | `MAX_EXP_VERTS` [8:0]; `MAX_EXP_PRIMS` [17:9] |
| 0x0B2C0 | SPI_SHADER_REQ_CTRL_ESGS | same fields as SPI_SHADER_REQ_CTRL_PS |
| 0x0B2C8 | SPI_SHADER_USER_ACCUM_ESGS_0 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B2CC | SPI_SHADER_USER_ACCUM_ESGS_1 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B2D0 | SPI_SHADER_USER_ACCUM_ESGS_2 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B2D4 | SPI_SHADER_USER_ACCUM_ESGS_3 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B320 | SPI_SHADER_PGM_LO_ES | (whole register, no named fields) |
| 0x0B324 | SPI_SHADER_PGM_HI_ES | same fields as SPI_SHADER_PGM_HI_PS |
| 0x0B400 | SPI_SHADER_PGM_CHKSUM_HS | (whole register, no named fields) |
| 0x0B404 | SPI_SHADER_PGM_RSRC4_HS | same fields as SPI_SHADER_PGM_RSRC4_PS |
| 0x0B408 | SPI_SHADER_USER_DATA_ADDR_LO_HS | (whole register, no named fields) |
| 0x0B40C | SPI_SHADER_USER_DATA_ADDR_HI_HS | (whole register, no named fields) |
| 0x0B410 | SPI_SHADER_PGM_LO_LS_HS | (whole register, no named fields) |
| 0x0B414 | SPI_SHADER_PGM_HI_LS_HS | same fields as SPI_SHADER_PGM_HI_PS |
| 0x0B41C | SPI_SHADER_PGM_RSRC3_HS | `WAVE_LIMIT` [5:0]; `LOCK_LOW_THRESHOLD` [9:6]; `GROUP_FIFO_DEPTH` [15:10]; `CU_EN` [31:16] |
| 0x0B420 | SPI_SHADER_PGM_LO_HS | (whole register, no named fields) |
| 0x0B424 | SPI_SHADER_PGM_HI_HS | (whole register, no named fields) |
| 0x0B428 | SPI_SHADER_PGM_RSRC1_HS | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `IEEE_MODE` [23]; `MEM_ORDERED` [24]; `FWD_PROGRESS` [25]; `WGP_MODE` [26]; `LS_VGPR_COMP_CNT` [29:28]; `FP16_OVFL` [30] |
| 0x0B42C | SPI_SHADER_PGM_RSRC2_HS | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `OC_LDS_EN` [7]; `TG_SIZE_EN` [8]; `EXCP_EN` [17:9] (EXCP_EN); `LDS_SIZE` [26:18]; `USER_SGPR_MSB` [27]; `SHARED_VGPR_CNT` [31:28] |
| 0x0B430 | SPI_SHADER_USER_DATA_HS_0 | (whole register, no named fields) |
| 0x0B434 | SPI_SHADER_USER_DATA_HS_1 | (whole register, no named fields) |
| 0x0B438 | SPI_SHADER_USER_DATA_HS_2 | (whole register, no named fields) |
| 0x0B43C | SPI_SHADER_USER_DATA_HS_3 | (whole register, no named fields) |
| 0x0B440 | SPI_SHADER_USER_DATA_HS_4 | (whole register, no named fields) |
| 0x0B444 | SPI_SHADER_USER_DATA_HS_5 | (whole register, no named fields) |
| 0x0B448 | SPI_SHADER_USER_DATA_HS_6 | (whole register, no named fields) |
| 0x0B44C | SPI_SHADER_USER_DATA_HS_7 | (whole register, no named fields) |
| 0x0B450 | SPI_SHADER_USER_DATA_HS_8 | (whole register, no named fields) |
| 0x0B454 | SPI_SHADER_USER_DATA_HS_9 | (whole register, no named fields) |
| 0x0B458 | SPI_SHADER_USER_DATA_HS_10 | (whole register, no named fields) |
| 0x0B45C | SPI_SHADER_USER_DATA_HS_11 | (whole register, no named fields) |
| 0x0B460 | SPI_SHADER_USER_DATA_HS_12 | (whole register, no named fields) |
| 0x0B464 | SPI_SHADER_USER_DATA_HS_13 | (whole register, no named fields) |
| 0x0B468 | SPI_SHADER_USER_DATA_HS_14 | (whole register, no named fields) |
| 0x0B46C | SPI_SHADER_USER_DATA_HS_15 | (whole register, no named fields) |
| 0x0B470 | SPI_SHADER_USER_DATA_HS_16 | (whole register, no named fields) |
| 0x0B474 | SPI_SHADER_USER_DATA_HS_17 | (whole register, no named fields) |
| 0x0B478 | SPI_SHADER_USER_DATA_HS_18 | (whole register, no named fields) |
| 0x0B47C | SPI_SHADER_USER_DATA_HS_19 | (whole register, no named fields) |
| 0x0B480 | SPI_SHADER_USER_DATA_HS_20 | (whole register, no named fields) |
| 0x0B484 | SPI_SHADER_USER_DATA_HS_21 | (whole register, no named fields) |
| 0x0B488 | SPI_SHADER_USER_DATA_HS_22 | (whole register, no named fields) |
| 0x0B48C | SPI_SHADER_USER_DATA_HS_23 | (whole register, no named fields) |
| 0x0B490 | SPI_SHADER_USER_DATA_HS_24 | (whole register, no named fields) |
| 0x0B494 | SPI_SHADER_USER_DATA_HS_25 | (whole register, no named fields) |
| 0x0B498 | SPI_SHADER_USER_DATA_HS_26 | (whole register, no named fields) |
| 0x0B49C | SPI_SHADER_USER_DATA_HS_27 | (whole register, no named fields) |
| 0x0B4A0 | SPI_SHADER_USER_DATA_HS_28 | (whole register, no named fields) |
| 0x0B4A4 | SPI_SHADER_USER_DATA_HS_29 | (whole register, no named fields) |
| 0x0B4A8 | SPI_SHADER_USER_DATA_HS_30 | (whole register, no named fields) |
| 0x0B4AC | SPI_SHADER_USER_DATA_HS_31 | (whole register, no named fields) |
| 0x0B4C0 | SPI_SHADER_REQ_CTRL_LSHS | same fields as SPI_SHADER_REQ_CTRL_PS |
| 0x0B4C8 | SPI_SHADER_USER_ACCUM_LSHS_0 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B4CC | SPI_SHADER_USER_ACCUM_LSHS_1 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B4D0 | SPI_SHADER_USER_ACCUM_LSHS_2 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B4D4 | SPI_SHADER_USER_ACCUM_LSHS_3 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B520 | SPI_SHADER_PGM_LO_LS | (whole register, no named fields) |
| 0x0B524 | SPI_SHADER_PGM_HI_LS | same fields as SPI_SHADER_PGM_HI_PS |
| 0x0B800 | COMPUTE_DISPATCH_INITIATOR | `COMPUTE_SHADER_EN` [0]; `PARTIAL_TG_EN` [1]; `FORCE_START_AT_000` [2]; `ORDERED_APPEND_ENBL` [3]; `ORDERED_APPEND_MODE` [4]; `USE_THREAD_DIMENSIONS` [5]; `ORDER_MODE` [6]; `SCALAR_L1_INV_VOL` [10]; `VECTOR_L1_INV_VOL` [11]; `RESERVED` [12]; `TUNNEL_ENABLE` [13]; `RESTORE` [14]; `CS_W32_EN` [15]; `AMP_SHADER_EN` [16]; `DISABLE_DISP_PREMPT_EN` [17] |
| 0x0B804 | COMPUTE_DIM_X | (whole register, no named fields) |
| 0x0B808 | COMPUTE_DIM_Y | (whole register, no named fields) |
| 0x0B80C | COMPUTE_DIM_Z | (whole register, no named fields) |
| 0x0B810 | COMPUTE_START_X | (whole register, no named fields) |
| 0x0B814 | COMPUTE_START_Y | (whole register, no named fields) |
| 0x0B818 | COMPUTE_START_Z | (whole register, no named fields) |
| 0x0B81C | COMPUTE_NUM_THREAD_X | `NUM_THREAD_FULL` [15:0]; `NUM_THREAD_PARTIAL` [31:16] |
| 0x0B820 | COMPUTE_NUM_THREAD_Y | same fields as COMPUTE_NUM_THREAD_X |
| 0x0B824 | COMPUTE_NUM_THREAD_Z | same fields as COMPUTE_NUM_THREAD_X |
| 0x0B828 | COMPUTE_PIPELINESTAT_ENABLE | `PIPELINESTAT_ENABLE` [0] |
| 0x0B82C | COMPUTE_PERFCOUNT_ENABLE | `PERFCOUNT_ENABLE` [0] |
| 0x0B830 | COMPUTE_PGM_LO | (whole register, no named fields) |
| 0x0B834 | COMPUTE_PGM_HI | `DATA` [7:0] |
| 0x0B838 | COMPUTE_DISPATCH_PKT_ADDR_LO | (whole register, no named fields) |
| 0x0B83C | COMPUTE_DISPATCH_PKT_ADDR_HI | same fields as COMPUTE_PGM_HI |
| 0x0B840 | COMPUTE_DISPATCH_SCRATCH_BASE_LO | (whole register, no named fields) |
| 0x0B844 | COMPUTE_DISPATCH_SCRATCH_BASE_HI | same fields as COMPUTE_PGM_HI |
| 0x0B848 | COMPUTE_PGM_RSRC1 | `VGPRS` [5:0]; `SGPRS` [9:6]; `PRIORITY` [11:10]; `FLOAT_MODE` [19:12] (FLOAT_MODE); `PRIV` [20]; `DX10_CLAMP` [21]; `IEEE_MODE` [23]; `BULKY` [24]; `FP16_OVFL` [26]; `WGP_MODE` [29]; `MEM_ORDERED` [30]; `FWD_PROGRESS` [31] |
| 0x0B84C | COMPUTE_PGM_RSRC2 | `SCRATCH_EN` [0]; `USER_SGPR` [5:1]; `TRAP_PRESENT` [6]; `TGID_X_EN` [7]; `TGID_Y_EN` [8]; `TGID_Z_EN` [9]; `TG_SIZE_EN` [10]; `TIDIG_COMP_CNT` [12:11]; `EXCP_EN_MSB` [14:13]; `LDS_SIZE` [23:15]; `EXCP_EN` [30:24] (EXCP_EN) |
| 0x0B850 | COMPUTE_VMID | `DATA` [3:0] |
| 0x0B854 | COMPUTE_RESOURCE_LIMITS | `WAVES_PER_SH` [9:0]; `TG_PER_CU` [15:12]; `LOCK_THRESHOLD` [21:16]; `SIMD_DEST_CNTL` [22]; `FORCE_SIMD_DIST` [23]; `CU_GROUP_COUNT` [26:24] |
| 0x0B858 | COMPUTE_DESTINATION_EN_SE0 | (whole register, no named fields) |
| 0x0B85C | COMPUTE_DESTINATION_EN_SE1 | (whole register, no named fields) |
| 0x0B860 | COMPUTE_TMPRING_SIZE | `WAVES` [11:0]; `WAVESIZE` [26:12] |
| 0x0B864 | COMPUTE_DESTINATION_EN_SE2 | (whole register, no named fields) |
| 0x0B868 | COMPUTE_DESTINATION_EN_SE3 | (whole register, no named fields) |
| 0x0B86C | COMPUTE_RESTART_X | (whole register, no named fields) |
| 0x0B870 | COMPUTE_RESTART_Y | (whole register, no named fields) |
| 0x0B874 | COMPUTE_RESTART_Z | (whole register, no named fields) |
| 0x0B878 | COMPUTE_THREAD_TRACE_ENABLE | `THREAD_TRACE_ENABLE` [0] |
| 0x0B87C | COMPUTE_MISC_RESERVED | `SEND_SEID` [2:0]; `RESERVED3` [3]; `RESERVED4` [4]; `WAVE_ID_BASE` [16:5] |
| 0x0B880 | COMPUTE_DISPATCH_ID | (whole register, no named fields) |
| 0x0B884 | COMPUTE_THREADGROUP_ID | (whole register, no named fields) |
| 0x0B888 | COMPUTE_REQ_CTRL | `SOFT_GROUPING_EN` [0]; `NUMBER_OF_REQUESTS_PER_CU` [4:1]; `SOFT_GROUPING_ALLOCATION_TIMEOUT` [8:5]; `HARD_LOCK_HYSTERESIS` [9]; `HARD_LOCK_LOW_THRESHOLD` [14:10]; `PRODUCER_REQUEST_LOCKOUT` [15]; `GLOBAL_SCANNING_EN` [16]; `ALLOCATION_RATE_THROTTLING_THRESHOLD` [19:17]; `DEDICATED_PREALLOCATION_BUFFER_LIMIT` [26:20] |
| 0x0B890 | COMPUTE_USER_ACCUM_0 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B894 | COMPUTE_USER_ACCUM_1 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B898 | COMPUTE_USER_ACCUM_2 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B89C | COMPUTE_USER_ACCUM_3 | same fields as SPI_SHADER_USER_ACCUM_PS_0 |
| 0x0B8A0 | COMPUTE_PGM_RSRC3 | `SHARED_VGPR_CNT` [3:0]; `INST_PREF_SIZE` [9:4]; `TRAP_ON_START` [10]; `TRAP_ON_END` [11]; `IMAGE_OP` [31] |
| 0x0B8A4 | COMPUTE_DDID_INDEX | `INDEX` [10:0] |
| 0x0B8A8 | COMPUTE_SHADER_CHKSUM | (whole register, no named fields) |
| 0x0B8AC | COMPUTE_STATIC_THREAD_MGMT_SE4 | `SA0_CU_EN` [15:0]; `SA1_CU_EN` [31:16] |
| 0x0B8B0 | COMPUTE_STATIC_THREAD_MGMT_SE5 | same fields as COMPUTE_STATIC_THREAD_MGMT_SE4 |
| 0x0B8B4 | COMPUTE_STATIC_THREAD_MGMT_SE6 | same fields as COMPUTE_STATIC_THREAD_MGMT_SE4 |
| 0x0B8B8 | COMPUTE_STATIC_THREAD_MGMT_SE7 | same fields as COMPUTE_STATIC_THREAD_MGMT_SE4 |
| 0x0B8BC | COMPUTE_DISPATCH_INTERLEAVE | `INTERLEAVE` [9:0] |
| 0x0B8C0 | COMPUTE_RELAUNCH | `PAYLOAD` [29:0]; `IS_EVENT` [30]; `IS_STATE` [31] |
| 0x0B8C4 | COMPUTE_WAVE_RESTORE_ADDR_LO | (whole register, no named fields) |
| 0x0B8C8 | COMPUTE_WAVE_RESTORE_ADDR_HI | `ADDR` [15:0] |
| 0x0B8CC | COMPUTE_RELAUNCH2 | same fields as COMPUTE_RELAUNCH |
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
| 0x0B9F4 | COMPUTE_DISPATCH_TUNNEL | `OFF_DELAY` [9:0]; `IMMEDIATE` [10] |
| 0x0B9F8 | COMPUTE_DISPATCH_END | (whole register, no named fields) |
| 0x0B9FC | COMPUTE_NOWHERE | (whole register, no named fields) |

## Context registers (0x28000-0x2FFFF, SET_CONTEXT_REG)

| Offset | Register | Fields |
|---|---|---|
| 0x28000 | DB_RENDER_CONTROL | `DEPTH_CLEAR_ENABLE` [0]; `STENCIL_CLEAR_ENABLE` [1]; `DEPTH_COPY` [2]; `STENCIL_COPY` [3]; `RESUMMARIZE_ENABLE` [4]; `STENCIL_COMPRESS_DISABLE` [5]; `DEPTH_COMPRESS_DISABLE` [6]; `COPY_CENTROID` [7]; `COPY_SAMPLE` [11:8]; `DECOMPRESS_ENABLE` [12]; `PS_INVOKE_DISABLE` [14]; `OREO_MODE` [17:16] (OreoMode); `FORCE_OREO_MODE` [18]; `FORCE_EXPORT_ORDER` [19]; `MAX_ALLOWED_TILES_IN_WAVE` [23:20] |
| 0x28004 | DB_COUNT_CONTROL | `PERFECT_ZPASS_COUNTS` [1]; `DISABLE_CONSERVATIVE_ZPASS_COUNTS` [2]; `ENHANCED_CONSERVATIVE_ZPASS_COUNTS` [3]; `SAMPLE_RATE` [6:4]; `ZPASS_ENABLE` [11:8]; `ZFAIL_ENABLE` [15:12]; `SFAIL_ENABLE` [19:16]; `DBFAIL_ENABLE` [23:20]; `SLICE_EVEN_ENABLE` [27:24]; `SLICE_ODD_ENABLE` [31:28] |
| 0x28008 | DB_DEPTH_VIEW | `SLICE_START` [10:0]; `SLICE_START_HI` [12:11]; `SLICE_MAX` [23:13]; `Z_READ_ONLY` [24]; `STENCIL_READ_ONLY` [25]; `MIPID` [29:26]; `SLICE_MAX_HI` [31:30] |
| 0x2800C | DB_RENDER_OVERRIDE | `FORCE_HIZ_ENABLE` [1:0] (ForceControl); `FORCE_HIS_ENABLE0` [3:2] (ForceControl); `FORCE_HIS_ENABLE1` [5:4] (ForceControl); `FORCE_SHADER_Z_ORDER` [6]; `FAST_Z_DISABLE` [7]; `FAST_STENCIL_DISABLE` [8]; `NOOP_CULL_DISABLE` [9]; `FORCE_COLOR_KILL` [10]; `FORCE_Z_READ` [11]; `FORCE_STENCIL_READ` [12]; `FORCE_FULL_Z_RANGE` [14:13] (ForceControl); `DISABLE_VIEWPORT_CLAMP` [16]; `IGNORE_SC_ZRANGE` [17]; `DISABLE_FULLY_COVERED` [18]; `FORCE_Z_LIMIT_SUMM` [20:19] (ZLimitSumm); `MAX_TILES_IN_DTT` [25:21]; `DISABLE_TILE_RATE_TILES` [26]; `FORCE_Z_DIRTY` [27]; `FORCE_STENCIL_DIRTY` [28]; `FORCE_Z_VALID` [29]; `FORCE_STENCIL_VALID` [30]; `PRESERVE_COMPRESSION` [31] |
| 0x28010 | DB_RENDER_OVERRIDE2 | `PARTIAL_SQUAD_LAUNCH_CONTROL` [1:0] (DbPSLControl); `PARTIAL_SQUAD_LAUNCH_COUNTDOWN` [4:2]; `DISABLE_ZMASK_EXPCLEAR_OPTIMIZATION` [5]; `DISABLE_SMEM_EXPCLEAR_OPTIMIZATION` [6]; `DISABLE_COLOR_ON_VALIDATION` [7]; `DECOMPRESS_Z_ON_FLUSH` [8]; `DISABLE_REG_SNOOP` [9]; `DEPTH_BOUNDS_HIER_DEPTH_DISABLE` [10]; `SEPARATE_HIZS_FUNC_ENABLE` [11]; `HIZ_ZFUNC` [14:12] (CompareFrag); `HIS_SFUNC_FF` [17:15]; `HIS_SFUNC_BF` [20:18]; `PRESERVE_ZRANGE` [21]; `PRESERVE_SRESULTS` [22]; `DISABLE_FAST_PASS` [23]; `ALLOW_PARTIAL_RES_HIER_KILL` [25]; `CENTROID_COMPUTATION_MODE` [28:27]; `DISABLE_NOZ` [29] |
| 0x28014 | DB_HTILE_DATA_BASE | (whole register, no named fields) |
| 0x2801C | DB_DEPTH_SIZE_XY | `X_MAX` [13:0]; `Y_MAX` [29:16] |
| 0x28020 | DB_DEPTH_BOUNDS_MIN | (whole register, no named fields) |
| 0x28024 | DB_DEPTH_BOUNDS_MAX | (whole register, no named fields) |
| 0x28028 | DB_STENCIL_CLEAR | `CLEAR` [7:0] |
| 0x2802C | DB_DEPTH_CLEAR | (whole register, no named fields) |
| 0x28030 | PA_SC_SCREEN_SCISSOR_TL | `TL_X` [15:0]; `TL_Y` [31:16] |
| 0x28034 | PA_SC_SCREEN_SCISSOR_BR | `BR_X` [15:0]; `BR_Y` [31:16] |
| 0x2803C | DB_RESERVED_REG_2 | `FIELD_1` [3:0]; `FIELD_2` [7:4]; `FIELD_3` [12:8]; `FIELD_4` [14:13]; `FIELD_5` [16:15]; `FIELD_6` [18:17]; `FIELD_7` [20:19]; `FIELD_8` [31:28] |
| 0x28040 | DB_Z_INFO | `FORMAT` [1:0] (ZFormat); `NUM_SAMPLES` [3:2]; `SW_MODE` [8:4]; `FAULT_BEHAVIOR` [10:9] (DbPRTFaultBehavior); `ITERATE_FLUSH` [11]; `PARTIALLY_RESIDENT` [12]; `RESERVED_FIELD_1` [15:13]; `MAXMIP` [19:16]; `ITERATE_256` [20]; `DECOMPRESS_ON_N_ZPLANES` [26:23]; `ALLOW_EXPCLEAR` [27]; `READ_SIZE` [28]; `TILE_SURFACE_ENABLE` [29]; `ZRANGE_PRECISION` [31] |
| 0x28044 | DB_STENCIL_INFO | `FORMAT` [0] (StencilFormat); `SW_MODE` [8:4]; `FAULT_BEHAVIOR` [10:9] (DbPRTFaultBehavior); `ITERATE_FLUSH` [11]; `PARTIALLY_RESIDENT` [12]; `RESERVED_FIELD_1` [15:13]; `ITERATE_256` [20]; `ALLOW_EXPCLEAR` [27]; `TILE_STENCIL_DISABLE` [29] |
| 0x28048 | DB_Z_READ_BASE | (whole register, no named fields) |
| 0x2804C | DB_STENCIL_READ_BASE | (whole register, no named fields) |
| 0x28050 | DB_Z_WRITE_BASE | (whole register, no named fields) |
| 0x28054 | DB_STENCIL_WRITE_BASE | (whole register, no named fields) |
| 0x28058 | DB_RESERVED_REG_1 | `FIELD_1` [10:0]; `FIELD_2` [21:11] |
| 0x2805C | DB_RESERVED_REG_3 | `FIELD_1` [21:0] |
| 0x28068 | DB_Z_READ_BASE_HI | `BASE_HI` [7:0] |
| 0x2806C | DB_STENCIL_READ_BASE_HI | same fields as DB_Z_READ_BASE_HI |
| 0x28070 | DB_Z_WRITE_BASE_HI | same fields as DB_Z_READ_BASE_HI |
| 0x28074 | DB_STENCIL_WRITE_BASE_HI | same fields as DB_Z_READ_BASE_HI |
| 0x28078 | DB_HTILE_DATA_BASE_HI | same fields as DB_Z_READ_BASE_HI |
| 0x2807C | DB_RMI_L2_CACHE_CONTROL | `Z_WR_POLICY` [1:0] (WritePolicy); `S_WR_POLICY` [3:2] (WritePolicy); `HTILE_WR_POLICY` [5:4] (WritePolicy); `ZPCPSD_WR_POLICY` [7:6] (WritePolicy); `Z_RD_POLICY` [17:16] (ReadPolicy); `S_RD_POLICY` [19:18] (ReadPolicy); `HTILE_RD_POLICY` [21:20] (ReadPolicy); `Z_BIG_PAGE` [24]; `S_BIG_PAGE` [25]; `Z_NOALLOC` [26]; `S_NOALLOC` [27]; `HTILE_NOALLOC` [28]; `ZPCPSD_NOALLOC` [29] |
| 0x28080 | TA_BC_BASE_ADDR | (whole register, no named fields) |
| 0x28084 | TA_BC_BASE_ADDR_HI | `ADDRESS` [7:0] |
| 0x281E8 | COHER_DEST_BASE_HI_0 | `DEST_BASE_HI_256B` [7:0] |
| 0x281EC | COHER_DEST_BASE_HI_1 | same fields as COHER_DEST_BASE_HI_0 |
| 0x281F0 | COHER_DEST_BASE_HI_2 | same fields as COHER_DEST_BASE_HI_0 |
| 0x281F4 | COHER_DEST_BASE_HI_3 | same fields as COHER_DEST_BASE_HI_0 |
| 0x281F8 | COHER_DEST_BASE_2 | (whole register, no named fields) |
| 0x281FC | COHER_DEST_BASE_3 | (whole register, no named fields) |
| 0x28200 | PA_SC_WINDOW_OFFSET | `WINDOW_X_OFFSET` [15:0]; `WINDOW_Y_OFFSET` [31:16] |
| 0x28204 | PA_SC_WINDOW_SCISSOR_TL | `TL_X` [14:0]; `TL_Y` [30:16]; `WINDOW_OFFSET_DISABLE` [31] |
| 0x28208 | PA_SC_WINDOW_SCISSOR_BR | `BR_X` [14:0]; `BR_Y` [30:16] |
| 0x2820C | PA_SC_CLIPRECT_RULE | `CLIP_RULE` [15:0] (CLIP_RULE) |
| 0x28210 | PA_SC_CLIPRECT_0_TL | `TL_X` [14:0]; `TL_Y` [30:16] |
| 0x28214 | PA_SC_CLIPRECT_0_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28218 | PA_SC_CLIPRECT_1_TL | same fields as PA_SC_CLIPRECT_0_TL |
| 0x2821C | PA_SC_CLIPRECT_1_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28220 | PA_SC_CLIPRECT_2_TL | same fields as PA_SC_CLIPRECT_0_TL |
| 0x28224 | PA_SC_CLIPRECT_2_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28228 | PA_SC_CLIPRECT_3_TL | same fields as PA_SC_CLIPRECT_0_TL |
| 0x2822C | PA_SC_CLIPRECT_3_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28230 | PA_SC_EDGERULE | `ER_TRI` [3:0]; `ER_POINT` [7:4]; `ER_RECT` [11:8]; `ER_LINE_LR` [17:12]; `ER_LINE_RL` [23:18]; `ER_LINE_TB` [27:24]; `ER_LINE_BT` [31:28] |
| 0x28234 | PA_SU_HARDWARE_SCREEN_OFFSET | `HW_SCREEN_OFFSET_X` [8:0]; `HW_SCREEN_OFFSET_Y` [24:16] |
| 0x28238 | CB_TARGET_MASK | `TARGET0_ENABLE` [3:0]; `TARGET1_ENABLE` [7:4]; `TARGET2_ENABLE` [11:8]; `TARGET3_ENABLE` [15:12]; `TARGET4_ENABLE` [19:16]; `TARGET5_ENABLE` [23:20]; `TARGET6_ENABLE` [27:24]; `TARGET7_ENABLE` [31:28] |
| 0x2823C | CB_SHADER_MASK | `OUTPUT0_ENABLE` [3:0]; `OUTPUT1_ENABLE` [7:4]; `OUTPUT2_ENABLE` [11:8]; `OUTPUT3_ENABLE` [15:12]; `OUTPUT4_ENABLE` [19:16]; `OUTPUT5_ENABLE` [23:20]; `OUTPUT6_ENABLE` [27:24]; `OUTPUT7_ENABLE` [31:28] |
| 0x28240 | PA_SC_GENERIC_SCISSOR_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x28244 | PA_SC_GENERIC_SCISSOR_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28248 | COHER_DEST_BASE_0 | (whole register, no named fields) |
| 0x2824C | COHER_DEST_BASE_1 | (whole register, no named fields) |
| 0x28250 | PA_SC_VPORT_SCISSOR_0_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x28254 | PA_SC_VPORT_SCISSOR_0_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28258 | PA_SC_VPORT_SCISSOR_1_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x2825C | PA_SC_VPORT_SCISSOR_1_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28260 | PA_SC_VPORT_SCISSOR_2_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x28264 | PA_SC_VPORT_SCISSOR_2_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28268 | PA_SC_VPORT_SCISSOR_3_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x2826C | PA_SC_VPORT_SCISSOR_3_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28270 | PA_SC_VPORT_SCISSOR_4_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x28274 | PA_SC_VPORT_SCISSOR_4_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28278 | PA_SC_VPORT_SCISSOR_5_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x2827C | PA_SC_VPORT_SCISSOR_5_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28280 | PA_SC_VPORT_SCISSOR_6_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x28284 | PA_SC_VPORT_SCISSOR_6_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28288 | PA_SC_VPORT_SCISSOR_7_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x2828C | PA_SC_VPORT_SCISSOR_7_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28290 | PA_SC_VPORT_SCISSOR_8_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x28294 | PA_SC_VPORT_SCISSOR_8_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x28298 | PA_SC_VPORT_SCISSOR_9_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x2829C | PA_SC_VPORT_SCISSOR_9_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x282A0 | PA_SC_VPORT_SCISSOR_10_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x282A4 | PA_SC_VPORT_SCISSOR_10_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x282A8 | PA_SC_VPORT_SCISSOR_11_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x282AC | PA_SC_VPORT_SCISSOR_11_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x282B0 | PA_SC_VPORT_SCISSOR_12_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x282B4 | PA_SC_VPORT_SCISSOR_12_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x282B8 | PA_SC_VPORT_SCISSOR_13_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x282BC | PA_SC_VPORT_SCISSOR_13_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x282C0 | PA_SC_VPORT_SCISSOR_14_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x282C4 | PA_SC_VPORT_SCISSOR_14_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
| 0x282C8 | PA_SC_VPORT_SCISSOR_15_TL | same fields as PA_SC_WINDOW_SCISSOR_TL |
| 0x282CC | PA_SC_VPORT_SCISSOR_15_BR | same fields as PA_SC_WINDOW_SCISSOR_BR |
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
| 0x28350 | PA_SC_RASTER_CONFIG | `RB_MAP_PKR0` [1:0] (RbMap); `RB_MAP_PKR1` [3:2] (RbMap); `RB_XSEL2` [5:4] (RbXsel2); `RB_XSEL` [6] (RbXsel); `RB_YSEL` [7] (RbYsel); `PKR_MAP` [9:8] (PkrMap); `PKR_XSEL` [11:10] (PkrXsel); `PKR_YSEL` [13:12] (PkrYsel); `PKR_XSEL2` [15:14] (PkrXsel2); `SC_MAP` [17:16] (ScMap); `SC_XSEL` [19:18] (ScXsel); `SC_YSEL` [21:20] (ScYsel); `SE_MAP` [25:24] (SeMap); `SE_XSEL` [27:26] (SeXsel); `SE_YSEL` [29:28] (SeYsel) |
| 0x28354 | PA_SC_RASTER_CONFIG_1 | `SE_PAIR_MAP` [1:0] (SePairMap); `SE_PAIR_XSEL` [3:2] (SePairXsel); `SE_PAIR_YSEL` [5:4] (SePairYsel) |
| 0x28358 | PA_SC_SCREEN_EXTENT_CONTROL | `SLICE_EVEN_ENABLE` [1:0]; `SLICE_ODD_ENABLE` [3:2] |
| 0x2835C | PA_SC_TILE_STEERING_OVERRIDE | `ENABLE` [0]; `NUM_SC` [13:12]; `NUM_RB_PER_SC` [17:16]; `NUM_PACKER_PER_SC` [21:20] |
| 0x28360 | CP_PERFMON_CNTX_CNTL | `PERFMON_ENABLE` [31] |
| 0x28364 | CP_PIPEID | `PIPE_ID` [1:0] |
| 0x28368 | CP_VMID | `VMID` [3:0] |
| 0x2836C | CONTEXT_RESERVED_REG0 | (whole register, no named fields) |
| 0x28370 | CONTEXT_RESERVED_REG1 | (whole register, no named fields) |
| 0x283D0 | PA_SC_VRS_OVERRIDE_CNTL | `VRS_OVERRIDE_RATE_COMBINER_MODE` [2:0] (VRSCombinerModeSC); `VRS_RATE` [7:4] (VRSrate); `VRS_SURFACE_ENABLE` [12]; `RATE_HINT_WRITE_BACK_ENABLE` [13]; `VRS_FEEDBACK_RATE_OVERRIDE` [14] |
| 0x283D4 | PA_SC_VRS_RATE_FEEDBACK_BASE | (whole register, no named fields) |
| 0x283D8 | PA_SC_VRS_RATE_FEEDBACK_BASE_EXT | `BASE_256B` [7:0] |
| 0x283DC | PA_SC_VRS_RATE_FEEDBACK_SIZE_XY | `X_MAX` [10:0]; `Y_MAX` [26:16] |
| 0x283E4 | PA_SC_VRS_RATE_CACHE_CNTL | `BIG_PAGE_RD` [0]; `BIG_PAGE_WR` [1]; `L1_RD_POLICY` [3:2]; `L2_RD_POLICY` [5:4]; `L2_WR_POLICY` [7:6]; `LLC_RD_NOALLOC` [8]; `LLC_WR_NOALLOC` [9]; `NOFILL_RD` [10]; `NOFILL_WR` [11]; `PERF_CNTR_EN_RD` [12]; `PERF_CNTR_EN_WR` [13] |
| 0x283F0 | PA_SC_VRS_RATE_BASE | (whole register, no named fields) |
| 0x283F4 | PA_SC_VRS_RATE_BASE_EXT | `BASE_256B` [7:0]; `TB_SYNC_SIM_ID` [31:28] |
| 0x283F8 | PA_SC_VRS_RATE_SIZE_XY | same fields as PA_SC_VRS_RATE_FEEDBACK_SIZE_XY |
| 0x2840C | VGT_MULTI_PRIM_IB_RESET_INDX | (whole register, no named fields) |
| 0x28410 | CB_RMI_GL2_CACHE_CONTROL | `DCC_WR_POLICY` [1:0] (WritePolicy); `COLOR_WR_POLICY` [3:2] (WritePolicy); `DCC_RD_POLICY` [21:20] (ReadPolicy); `COLOR_RD_POLICY` [23:22] (ReadPolicy); `DCC_L3_BYPASS` [26]; `COLOR_L3_BYPASS` [27]; `COLOR_BIG_PAGE` [31] |
| 0x28414 | CB_BLEND_RED | (whole register, no named fields) |
| 0x28418 | CB_BLEND_GREEN | (whole register, no named fields) |
| 0x2841C | CB_BLEND_BLUE | (whole register, no named fields) |
| 0x28420 | CB_BLEND_ALPHA | (whole register, no named fields) |
| 0x28424 | CB_FDCC_CONTROL | `SAMPLE_MASK_TRACKER_DISABLE` [0]; `SAMPLE_MASK_TRACKER_WATERMARK` [6:2]; `DISABLE_CONSTANT_ENCODE_AC01` [8]; `DISABLE_CONSTANT_ENCODE_SINGLE` [9]; `DISABLE_CONSTANT_ENCODE_REG` [10]; `DISABLE_ELIMFC_SKIP_OF_AC01` [12]; `DISABLE_ELIMFC_SKIP_OF_SINGLE` [13]; `ENABLE_ELIMFC_SKIP_OF_REG` [14] |
| 0x28428 | CB_COVERAGE_OUT_CONTROL | `COVERAGE_OUT_ENABLE` [0]; `COVERAGE_OUT_MRT` [3:1]; `COVERAGE_OUT_CHANNEL` [5:4]; `COVERAGE_OUT_SAMPLES` [11:8] |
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
| 0x28620 | PA_RATE_CNTL | `VERTEX_RATE` [3:0]; `PRIM_RATE` [7:4] |
| 0x28644 | SPI_PS_INPUT_CNTL_0 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `ROTATE_PC_PTR` [11]; `PRIM_ATTR` [12]; `PT_SPRITE_TEX` [17]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `PT_SPRITE_TEX_ATTR1` [23]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28648 | SPI_PS_INPUT_CNTL_1 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x2864C | SPI_PS_INPUT_CNTL_2 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28650 | SPI_PS_INPUT_CNTL_3 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28654 | SPI_PS_INPUT_CNTL_4 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28658 | SPI_PS_INPUT_CNTL_5 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x2865C | SPI_PS_INPUT_CNTL_6 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28660 | SPI_PS_INPUT_CNTL_7 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28664 | SPI_PS_INPUT_CNTL_8 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28668 | SPI_PS_INPUT_CNTL_9 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x2866C | SPI_PS_INPUT_CNTL_10 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28670 | SPI_PS_INPUT_CNTL_11 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28674 | SPI_PS_INPUT_CNTL_12 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28678 | SPI_PS_INPUT_CNTL_13 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x2867C | SPI_PS_INPUT_CNTL_14 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28680 | SPI_PS_INPUT_CNTL_15 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28684 | SPI_PS_INPUT_CNTL_16 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28688 | SPI_PS_INPUT_CNTL_17 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x2868C | SPI_PS_INPUT_CNTL_18 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28690 | SPI_PS_INPUT_CNTL_19 | same fields as SPI_PS_INPUT_CNTL_0 |
| 0x28694 | SPI_PS_INPUT_CNTL_20 | `OFFSET` [5:0]; `DEFAULT_VAL` [9:8]; `FLAT_SHADE` [10]; `ROTATE_PC_PTR` [11]; `PRIM_ATTR` [12]; `DUP` [18]; `FP16_INTERP_MODE` [19]; `USE_DEFAULT_ATTR1` [20]; `DEFAULT_VAL_ATTR1` [22:21]; `ATTR0_VALID` [24]; `ATTR1_VALID` [25] |
| 0x28698 | SPI_PS_INPUT_CNTL_21 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x2869C | SPI_PS_INPUT_CNTL_22 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286A0 | SPI_PS_INPUT_CNTL_23 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286A4 | SPI_PS_INPUT_CNTL_24 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286A8 | SPI_PS_INPUT_CNTL_25 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286AC | SPI_PS_INPUT_CNTL_26 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286B0 | SPI_PS_INPUT_CNTL_27 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286B4 | SPI_PS_INPUT_CNTL_28 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286B8 | SPI_PS_INPUT_CNTL_29 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286BC | SPI_PS_INPUT_CNTL_30 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286C0 | SPI_PS_INPUT_CNTL_31 | same fields as SPI_PS_INPUT_CNTL_20 |
| 0x286C4 | SPI_VS_OUT_CONFIG | `VS_EXPORT_COUNT` [5:1]; `NO_PC_EXPORT` [7]; `PRIM_EXPORT_COUNT` [12:8] |
| 0x286CC | SPI_PS_INPUT_ENA | `PERSP_SAMPLE_ENA` [0]; `PERSP_CENTER_ENA` [1]; `PERSP_CENTROID_ENA` [2]; `PERSP_PULL_MODEL_ENA` [3]; `LINEAR_SAMPLE_ENA` [4]; `LINEAR_CENTER_ENA` [5]; `LINEAR_CENTROID_ENA` [6]; `LINE_STIPPLE_TEX_ENA` [7]; `POS_X_FLOAT_ENA` [8]; `POS_Y_FLOAT_ENA` [9]; `POS_Z_FLOAT_ENA` [10]; `POS_W_FLOAT_ENA` [11]; `FRONT_FACE_ENA` [12]; `ANCILLARY_ENA` [13]; `SAMPLE_COVERAGE_ENA` [14]; `POS_FIXED_PT_ENA` [15] |
| 0x286D0 | SPI_PS_INPUT_ADDR | same fields as SPI_PS_INPUT_ENA |
| 0x286D4 | SPI_INTERP_CONTROL_0 | `FLAT_SHADE_ENA` [0]; `PNT_SPRITE_ENA` [1]; `PNT_SPRITE_OVRD_X` [4:2] (SPI_PNT_SPRITE_OVERRIDE); `PNT_SPRITE_OVRD_Y` [7:5] (SPI_PNT_SPRITE_OVERRIDE); `PNT_SPRITE_OVRD_Z` [10:8] (SPI_PNT_SPRITE_OVERRIDE); `PNT_SPRITE_OVRD_W` [13:11] (SPI_PNT_SPRITE_OVERRIDE); `PNT_SPRITE_TOP_1` [14] |
| 0x286D8 | SPI_PS_IN_CONTROL | `NUM_INTERP` [5:0]; `PARAM_GEN` [6]; `OFFCHIP_PARAM_EN` [7]; `LATE_PC_DEALLOC` [8]; `NUM_PRIM_INTERP` [13:9]; `BC_OPTIMIZE_DISABLE` [14]; `PS_W32_EN` [15] |
| 0x286E0 | SPI_BARYC_CNTL | `PERSP_CENTER_CNTL` [0]; `PERSP_CENTROID_CNTL` [4]; `LINEAR_CENTER_CNTL` [8]; `LINEAR_CENTROID_CNTL` [12]; `POS_FLOAT_LOCATION` [17:16]; `POS_FLOAT_ULC` [20]; `FRONT_FACE_ALL_BITS` [24] |
| 0x286E8 | SPI_TMPRING_SIZE | `WAVES` [11:0]; `WAVESIZE` [26:12] |
| 0x286EC | SPI_GFX_SCRATCH_BASE_LO | (whole register, no named fields) |
| 0x286F0 | SPI_GFX_SCRATCH_BASE_HI | `DATA` [7:0] |
| 0x28708 | SPI_SHADER_IDX_FORMAT | `IDX0_EXPORT_FORMAT` [3:0] (SPI_SHADER_FORMAT) |
| 0x2870C | SPI_SHADER_POS_FORMAT | `POS0_EXPORT_FORMAT` [3:0] (SPI_SHADER_FORMAT); `POS1_EXPORT_FORMAT` [7:4] (SPI_SHADER_FORMAT); `POS2_EXPORT_FORMAT` [11:8] (SPI_SHADER_FORMAT); `POS3_EXPORT_FORMAT` [15:12] (SPI_SHADER_FORMAT); `POS4_EXPORT_FORMAT` [19:16] (SPI_SHADER_FORMAT) |
| 0x28710 | SPI_SHADER_Z_FORMAT | `Z_EXPORT_FORMAT` [3:0] (SPI_SHADER_EX_FORMAT) |
| 0x28714 | SPI_SHADER_COL_FORMAT | `COL0_EXPORT_FORMAT` [3:0] (SPI_SHADER_EX_FORMAT); `COL1_EXPORT_FORMAT` [7:4] (SPI_SHADER_EX_FORMAT); `COL2_EXPORT_FORMAT` [11:8] (SPI_SHADER_EX_FORMAT); `COL3_EXPORT_FORMAT` [15:12] (SPI_SHADER_EX_FORMAT); `COL4_EXPORT_FORMAT` [19:16] (SPI_SHADER_EX_FORMAT); `COL5_EXPORT_FORMAT` [23:20] (SPI_SHADER_EX_FORMAT); `COL6_EXPORT_FORMAT` [27:24] (SPI_SHADER_EX_FORMAT); `COL7_EXPORT_FORMAT` [31:28] (SPI_SHADER_EX_FORMAT) |
| 0x28750 | SX_PS_DOWNCONVERT_CONTROL | `MRT0_FMT_MAPPING_DISABLE` [0]; `MRT1_FMT_MAPPING_DISABLE` [1]; `MRT2_FMT_MAPPING_DISABLE` [2]; `MRT3_FMT_MAPPING_DISABLE` [3]; `MRT4_FMT_MAPPING_DISABLE` [4]; `MRT5_FMT_MAPPING_DISABLE` [5]; `MRT6_FMT_MAPPING_DISABLE` [6]; `MRT7_FMT_MAPPING_DISABLE` [7] |
| 0x28754 | SX_PS_DOWNCONVERT | `MRT0` [3:0] (SX_DOWNCONVERT_FORMAT); `MRT1` [7:4] (SX_DOWNCONVERT_FORMAT); `MRT2` [11:8] (SX_DOWNCONVERT_FORMAT); `MRT3` [15:12] (SX_DOWNCONVERT_FORMAT); `MRT4` [19:16] (SX_DOWNCONVERT_FORMAT); `MRT5` [23:20] (SX_DOWNCONVERT_FORMAT); `MRT6` [27:24] (SX_DOWNCONVERT_FORMAT); `MRT7` [31:28] (SX_DOWNCONVERT_FORMAT) |
| 0x28758 | SX_BLEND_OPT_EPSILON | `MRT0_EPSILON` [3:0] (SX_BLEND_OPT_EPSILON__MRT0_EPSILON); `MRT1_EPSILON` [7:4]; `MRT2_EPSILON` [11:8]; `MRT3_EPSILON` [15:12]; `MRT4_EPSILON` [19:16]; `MRT5_EPSILON` [23:20]; `MRT6_EPSILON` [27:24]; `MRT7_EPSILON` [31:28] |
| 0x2875C | SX_BLEND_OPT_CONTROL | `MRT0_COLOR_OPT_DISABLE` [0]; `MRT0_ALPHA_OPT_DISABLE` [1]; `MRT1_COLOR_OPT_DISABLE` [4]; `MRT1_ALPHA_OPT_DISABLE` [5]; `MRT2_COLOR_OPT_DISABLE` [8]; `MRT2_ALPHA_OPT_DISABLE` [9]; `MRT3_COLOR_OPT_DISABLE` [12]; `MRT3_ALPHA_OPT_DISABLE` [13]; `MRT4_COLOR_OPT_DISABLE` [16]; `MRT4_ALPHA_OPT_DISABLE` [17]; `MRT5_COLOR_OPT_DISABLE` [20]; `MRT5_ALPHA_OPT_DISABLE` [21]; `MRT6_COLOR_OPT_DISABLE` [24]; `MRT6_ALPHA_OPT_DISABLE` [25]; `MRT7_COLOR_OPT_DISABLE` [28]; `MRT7_ALPHA_OPT_DISABLE` [29]; `PIXEN_ZERO_OPT_DISABLE` [31] |
| 0x28760 | SX_MRT0_BLEND_OPT | `COLOR_SRC_OPT` [2:0] (SX_BLEND_OPT); `COLOR_DST_OPT` [6:4] (SX_BLEND_OPT); `COLOR_COMB_FCN` [10:8] (SX_OPT_COMB_FCN); `ALPHA_SRC_OPT` [18:16] (SX_BLEND_OPT); `ALPHA_DST_OPT` [22:20] (SX_BLEND_OPT); `ALPHA_COMB_FCN` [26:24] (SX_OPT_COMB_FCN) |
| 0x28764 | SX_MRT1_BLEND_OPT | same fields as SX_MRT0_BLEND_OPT |
| 0x28768 | SX_MRT2_BLEND_OPT | same fields as SX_MRT0_BLEND_OPT |
| 0x2876C | SX_MRT3_BLEND_OPT | same fields as SX_MRT0_BLEND_OPT |
| 0x28770 | SX_MRT4_BLEND_OPT | same fields as SX_MRT0_BLEND_OPT |
| 0x28774 | SX_MRT5_BLEND_OPT | same fields as SX_MRT0_BLEND_OPT |
| 0x28778 | SX_MRT6_BLEND_OPT | same fields as SX_MRT0_BLEND_OPT |
| 0x2877C | SX_MRT7_BLEND_OPT | same fields as SX_MRT0_BLEND_OPT |
| 0x28780 | CB_BLEND0_CONTROL | `COLOR_SRCBLEND` [4:0] (BlendOp); `COLOR_COMB_FCN` [7:5] (CombFunc); `COLOR_DESTBLEND` [12:8] (BlendOp); `ALPHA_SRCBLEND` [20:16] (BlendOp); `ALPHA_COMB_FCN` [23:21] (CombFunc); `ALPHA_DESTBLEND` [28:24] (BlendOp); `SEPARATE_ALPHA_BLEND` [29]; `ENABLE` [30]; `DISABLE_ROP3` [31] |
| 0x28784 | CB_BLEND1_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x28788 | CB_BLEND2_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x2878C | CB_BLEND3_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x28790 | CB_BLEND4_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x28794 | CB_BLEND5_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x28798 | CB_BLEND6_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x2879C | CB_BLEND7_CONTROL | same fields as CB_BLEND0_CONTROL |
| 0x287D0 | GFX_COPY_STATE | `SRC_STATE_ID` [2:0] |
| 0x287D4 | PA_CL_POINT_X_RAD | (whole register, no named fields) |
| 0x287D8 | PA_CL_POINT_Y_RAD | (whole register, no named fields) |
| 0x287DC | PA_CL_POINT_SIZE | (whole register, no named fields) |
| 0x287E0 | PA_CL_POINT_CULL_RAD | (whole register, no named fields) |
| 0x287E4 | VGT_DMA_BASE_HI | `BASE_ADDR` [15:0] |
| 0x287E8 | VGT_DMA_BASE | (whole register, no named fields) |
| 0x287F0 | VGT_DRAW_INITIATOR | `SOURCE_SELECT` [1:0] (VGT_DI_SOURCE_SELECT); `MAJOR_MODE` [3:2] (VGT_DI_MAJOR_MODE_SELECT); `SPRITE_EN_R6XX` [4]; `NOT_EOP` [5]; `USE_OPAQUE` [6]; `REG_RT_INDEX` [31:29] |
| 0x287F8 | VGT_EVENT_ADDRESS_REG | `ADDRESS_LOW` [27:0] |
| 0x287FC | GE_MAX_OUTPUT_PER_SUBGROUP | `MAX_VERTS_PER_SUBGROUP` [9:0] |
| 0x28800 | DB_DEPTH_CONTROL | `STENCIL_ENABLE` [0]; `Z_ENABLE` [1]; `Z_WRITE_ENABLE` [2]; `DEPTH_BOUNDS_ENABLE` [3]; `ZFUNC` [6:4] (CompareFrag); `BACKFACE_ENABLE` [7]; `STENCILFUNC` [10:8] (CompareFrag); `STENCILFUNC_BF` [22:20] (CompareFrag); `ENABLE_COLOR_WRITES_ON_DEPTH_FAIL` [30]; `DISABLE_COLOR_WRITES_ON_DEPTH_PASS` [31] |
| 0x28804 | DB_EQAA | `MAX_ANCHOR_SAMPLES` [2:0]; `PS_ITER_SAMPLES` [6:4]; `MASK_EXPORT_NUM_SAMPLES` [10:8]; `ALPHA_TO_MASK_NUM_SAMPLES` [14:12]; `HIGH_QUALITY_INTERSECTIONS` [16]; `INCOHERENT_EQAA_READS` [17]; `INTERPOLATE_COMP_Z` [18]; `INTERPOLATE_SRC_Z` [19]; `STATIC_ANCHOR_ASSOCIATIONS` [20]; `ALPHA_TO_MASK_EQAA_DISABLE` [21]; `OVERRASTERIZATION_AMOUNT` [26:24]; `ENABLE_POSTZ_OVERRASTERIZATION` [27] |
| 0x28808 | CB_COLOR_CONTROL | `DISABLE_DUAL_QUAD` [0]; `ENABLE_1FRAG_PS_INVOKE` [1]; `DEGAMMA_ENABLE` [3]; `MODE` [6:4] (CBMode); `ROP3` [23:16] (ROP3) |
| 0x2880C | DB_SHADER_CONTROL | `Z_EXPORT_ENABLE` [0]; `STENCIL_TEST_VAL_EXPORT_ENABLE` [1]; `STENCIL_OP_VAL_EXPORT_ENABLE` [2]; `Z_ORDER` [5:4] (ZOrder); `KILL_ENABLE` [6]; `COVERAGE_TO_MASK_ENABLE` [7]; `MASK_EXPORT_ENABLE` [8]; `EXEC_ON_HIER_FAIL` [9]; `EXEC_ON_NOOP` [10]; `ALPHA_TO_MASK_DISABLE` [11]; `DEPTH_BEFORE_SHADER` [12]; `CONSERVATIVE_Z_EXPORT` [14:13] (ConservativeZExport); `DUAL_QUAD_DISABLE` [15]; `PRIMITIVE_ORDERED_PIXEL_SHADER` [16]; `PRE_SHADER_DEPTH_COVERAGE_ENABLE` [23]; `OREO_BLEND_ENABLE` [24]; `OVERRIDE_INTRINSIC_RATE_ENABLE` [25]; `OVERRIDE_INTRINSIC_RATE` [28:26] |
| 0x28810 | PA_CL_CLIP_CNTL | `UCP_ENA_0` [0]; `UCP_ENA_1` [1]; `UCP_ENA_2` [2]; `UCP_ENA_3` [3]; `UCP_ENA_4` [4]; `UCP_ENA_5` [5]; `PS_UCP_Y_SCALE_NEG` [13]; `PS_UCP_MODE` [15:14]; `CLIP_DISABLE` [16]; `UCP_CULL_ONLY_ENA` [17]; `BOUNDARY_EDGE_FLAG_ENA` [18]; `DX_CLIP_SPACE_DEF` [19]; `DIS_CLIP_ERR_DETECT` [20]; `VTX_KILL_OR` [21]; `DX_RASTERIZATION_KILL` [22]; `DX_LINEAR_ATTR_CLIP_ENA` [24]; `VTE_VPORT_PROVOKE_DISABLE` [25]; `ZCLIP_NEAR_DISABLE` [26]; `ZCLIP_FAR_DISABLE` [27]; `ZCLIP_PROG_NEAR_ENA` [28] |
| 0x28814 | PA_SU_SC_MODE_CNTL | `CULL_FRONT` [0]; `CULL_BACK` [1]; `FACE` [2]; `POLY_MODE` [4:3] (PA_SU_SC_MODE_CNTL__POLY_MODE); `POLYMODE_FRONT_PTYPE` [7:5] (PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE); `POLYMODE_BACK_PTYPE` [10:8] (PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE); `POLY_OFFSET_FRONT_ENABLE` [11]; `POLY_OFFSET_BACK_ENABLE` [12]; `POLY_OFFSET_PARA_ENABLE` [13]; `VTX_WINDOW_OFFSET_ENABLE` [16]; `PROVOKING_VTX_LAST` [19]; `PERSP_CORR_DIS` [20]; `MULTI_PRIM_IB_ENA` [21]; `RIGHT_TRIANGLE_ALTERNATE_GRADIENT_REF` [22]; `NEW_QUAD_DECOMPOSITION` [23]; `KEEP_TOGETHER_ENABLE` [24] |
| 0x28818 | PA_CL_VTE_CNTL | `VPORT_X_SCALE_ENA` [0]; `VPORT_X_OFFSET_ENA` [1]; `VPORT_Y_SCALE_ENA` [2]; `VPORT_Y_OFFSET_ENA` [3]; `VPORT_Z_SCALE_ENA` [4]; `VPORT_Z_OFFSET_ENA` [5]; `VTX_XY_FMT` [8]; `VTX_Z_FMT` [9]; `VTX_W0_FMT` [10]; `PERFCOUNTER_REF` [11] |
| 0x2881C | PA_CL_VS_OUT_CNTL | `CLIP_DIST_ENA_0` [0]; `CLIP_DIST_ENA_1` [1]; `CLIP_DIST_ENA_2` [2]; `CLIP_DIST_ENA_3` [3]; `CLIP_DIST_ENA_4` [4]; `CLIP_DIST_ENA_5` [5]; `CLIP_DIST_ENA_6` [6]; `CLIP_DIST_ENA_7` [7]; `CULL_DIST_ENA_0` [8]; `CULL_DIST_ENA_1` [9]; `CULL_DIST_ENA_2` [10]; `CULL_DIST_ENA_3` [11]; `CULL_DIST_ENA_4` [12]; `CULL_DIST_ENA_5` [13]; `CULL_DIST_ENA_6` [14]; `CULL_DIST_ENA_7` [15]; `USE_VTX_POINT_SIZE` [16]; `USE_VTX_EDGE_FLAG` [17]; `USE_VTX_RENDER_TARGET_INDX` [18]; `USE_VTX_VIEWPORT_INDX` [19]; `USE_VTX_KILL_FLAG` [20]; `VS_OUT_MISC_VEC_ENA` [21]; `VS_OUT_CCDIST0_VEC_ENA` [22]; `VS_OUT_CCDIST1_VEC_ENA` [23]; `VS_OUT_MISC_SIDE_BUS_ENA` [24]; `USE_VTX_LINE_WIDTH` [27]; `USE_VTX_VRS_RATE` [28]; `BYPASS_VTX_RATE_COMBINER` [29]; `BYPASS_PRIM_RATE_COMBINER` [30] |
| 0x28820 | PA_CL_NANINF_CNTL | `VTE_XY_INF_DISCARD` [0]; `VTE_Z_INF_DISCARD` [1]; `VTE_W_INF_DISCARD` [2]; `VTE_0XNANINF_IS_0` [3]; `VTE_XY_NAN_RETAIN` [4]; `VTE_Z_NAN_RETAIN` [5]; `VTE_W_NAN_RETAIN` [6]; `VTE_W_RECIP_NAN_IS_0` [7]; `VS_XY_NAN_TO_INF` [8]; `VS_XY_INF_RETAIN` [9]; `VS_Z_NAN_TO_INF` [10]; `VS_Z_INF_RETAIN` [11]; `VS_W_NAN_TO_INF` [12]; `VS_W_INF_RETAIN` [13]; `VS_CLIP_DIST_INF_DISCARD` [14]; `VTE_NO_OUTPUT_NEG_0` [20] |
| 0x28824 | PA_SU_LINE_STIPPLE_CNTL | `LINE_STIPPLE_RESET` [1:0]; `EXPAND_FULL_LENGTH` [2]; `FRACTIONAL_ACCUM` [3] |
| 0x28828 | PA_SU_LINE_STIPPLE_SCALE | (whole register, no named fields) |
| 0x2882C | PA_SU_PRIM_FILTER_CNTL | `TRIANGLE_FILTER_DISABLE` [0]; `LINE_FILTER_DISABLE` [1]; `POINT_FILTER_DISABLE` [2]; `RECTANGLE_FILTER_DISABLE` [3]; `TRIANGLE_EXPAND_ENA` [4]; `LINE_EXPAND_ENA` [5]; `POINT_EXPAND_ENA` [6]; `RECTANGLE_EXPAND_ENA` [7]; `PRIM_EXPAND_CONSTANT` [15:8]; `XMAX_RIGHT_EXCLUSION` [30]; `YMAX_BOTTOM_EXCLUSION` [31] |
| 0x28830 | PA_SU_SMALL_PRIM_FILTER_CNTL | `SMALL_PRIM_FILTER_ENABLE` [0]; `TRIANGLE_FILTER_DISABLE` [1]; `LINE_FILTER_DISABLE` [2]; `POINT_FILTER_DISABLE` [3]; `RECTANGLE_FILTER_DISABLE` [4] |
| 0x28838 | PA_CL_NGG_CNTL | `VERTEX_REUSE_OFF` [0]; `INDEX_BUF_EDGE_FLAG_ENA` [1]; `VERTEX_REUSE_DEPTH` [9:2] |
| 0x2883C | PA_SU_OVER_RASTERIZATION_CNTL | `DISCARD_0_AREA_TRIANGLES` [0]; `DISCARD_0_AREA_LINES` [1]; `DISCARD_0_AREA_POINTS` [2]; `DISCARD_0_AREA_RECTANGLES` [3]; `USE_PROVOKING_ZW` [4] |
| 0x28840 | PA_STEREO_CNTL | `STEREO_MODE` [4:1]; `RT_SLICE_MODE` [7:5]; `RT_SLICE_OFFSET` [11:8]; `VP_ID_MODE` [18:16]; `VP_ID_OFFSET` [22:19] |
| 0x28844 | PA_STATE_STEREO_X | (whole register, no named fields) |
| 0x28848 | PA_CL_VRS_CNTL | `VERTEX_RATE_COMBINER_MODE` [2:0] (VRSCombinerModeSC); `PRIMITIVE_RATE_COMBINER_MODE` [5:3] (VRSCombinerModeSC); `HTILE_RATE_COMBINER_MODE` [8:6] (VRSCombinerModeSC); `SAMPLE_ITER_COMBINER_MODE` [11:9] (VRSCombinerModeSC); `EXPOSE_VRS_PIXELS_MASK` [13]; `CMASK_RATE_HINT_FORCE_ZERO` [14] |
| 0x28A00 | PA_SU_POINT_SIZE | `HEIGHT` [15:0]; `WIDTH` [31:16] |
| 0x28A04 | PA_SU_POINT_MINMAX | `MIN_SIZE` [15:0]; `MAX_SIZE` [31:16] |
| 0x28A08 | PA_SU_LINE_CNTL | `WIDTH` [15:0] |
| 0x28A0C | PA_SC_LINE_STIPPLE | `LINE_PATTERN` [15:0]; `REPEAT_COUNT` [23:16]; `PATTERN_BIT_ORDER` [28]; `AUTO_RESET_CNTL` [30:29] |
| 0x28A18 | VGT_HOS_MAX_TESS_LEVEL | (whole register, no named fields) |
| 0x28A1C | VGT_HOS_MIN_TESS_LEVEL | (whole register, no named fields) |
| 0x28A48 | PA_SC_MODE_CNTL_0 | `MSAA_ENABLE` [0]; `VPORT_SCISSOR_ENABLE` [1]; `LINE_STIPPLE_ENABLE` [2]; `SEND_UNLIT_STILES_TO_PKR` [3]; `ALTERNATE_RBS_PER_TILE` [5]; `COARSE_TILE_STARTS_ON_EVEN_RB` [6] |
| 0x28A4C | PA_SC_MODE_CNTL_1 | `WALK_SIZE` [0]; `WALK_ALIGNMENT` [1]; `WALK_ALIGN8_PRIM_FITS_ST` [2]; `WALK_FENCE_ENABLE` [3]; `WALK_FENCE_SIZE` [6:4]; `SUPERTILE_WALK_ORDER_ENABLE` [7]; `TILE_WALK_ORDER_ENABLE` [8]; `TILE_COVER_DISABLE` [9]; `TILE_COVER_NO_SCISSOR` [10]; `ZMM_LINE_EXTENT` [11]; `ZMM_LINE_OFFSET` [12]; `ZMM_RECT_EXTENT` [13]; `KILL_PIX_POST_HI_Z` [14]; `KILL_PIX_POST_DETAIL_MASK` [15]; `PS_ITER_SAMPLE` [16]; `MULTI_SHADER_ENGINE_PRIM_DISCARD_ENABLE` [17]; `MULTI_GPU_SUPERTILE_ENABLE` [18]; `GPU_ID_OVERRIDE_ENABLE` [19]; `GPU_ID_OVERRIDE` [23:20]; `MULTI_GPU_PRIM_DISCARD_ENABLE` [24]; `FORCE_EOV_CNTDWN_ENABLE` [25]; `FORCE_EOV_REZ_ENABLE` [26]; `OUT_OF_ORDER_PRIMITIVE_ENABLE` [27]; `OUT_OF_ORDER_WATER_MARK` [30:28] |
| 0x28A50 | VGT_ENHANCE | (whole register, no named fields) |
| 0x28A70 | IA_ENHANCE | (whole register, no named fields) |
| 0x28A74 | VGT_DMA_SIZE | (whole register, no named fields) |
| 0x28A78 | VGT_DMA_MAX_SIZE | (whole register, no named fields) |
| 0x28A7C | VGT_DMA_INDEX_TYPE | `INDEX_TYPE` [1:0] (VGT_INDEX_TYPE_MODE); `SWAP_MODE` [3:2] (VGT_DMA_SWAP_MODE); `BUF_TYPE` [5:4] (VGT_DMA_BUF_TYPE); `RDREQ_POLICY` [7:6] (VGT_RDREQ_POLICY); `ATC` [8]; `NOT_EOP` [9]; `REQ_PATH` [10]; `MTYPE` [13:11]; `DISABLE_INSTANCE_PACKING` [14] |
| 0x28A80 | WD_ENHANCE | (whole register, no named fields) |
| 0x28A84 | VGT_PRIMITIVEID_EN | `PRIMITIVEID_EN` [0]; `DISABLE_RESET_ON_EOI` [1]; `NGG_DISABLE_PROVOK_REUSE` [2] |
| 0x28A88 | VGT_DMA_NUM_INSTANCES | (whole register, no named fields) |
| 0x28A8C | VGT_PRIMITIVEID_RESET | (whole register, no named fields) |
| 0x28A90 | VGT_EVENT_INITIATOR | `EVENT_TYPE` [5:0] (VGT_EVENT_TYPE); `ADDRESS_HI` [26:10]; `EXTENDED_EVENT` [27] |
| 0x28A98 | VGT_DRAW_PAYLOAD_CNTL | `EN_REG_RT_INDEX` [1]; `EN_PRIM_PAYLOAD` [3]; `EN_DRAW_VP` [4]; `EN_VRS_RATE` [6] |
| 0x28AAC | VGT_ESGS_RING_ITEMSIZE | `ITEMSIZE` [14:0] |
| 0x28AB4 | VGT_REUSE_OFF | `REUSE_OFF` [0] |
| 0x28ABC | DB_HTILE_SURFACE | `RESERVED_FIELD_1` [0]; `FULL_CACHE` [1]; `RESERVED_FIELD_2` [2]; `RESERVED_FIELD_3` [3]; `RESERVED_FIELD_4` [9:4]; `RESERVED_FIELD_5` [15:10]; `DST_OUTSIDE_ZERO_TO_ONE` [16]; `RESERVED_FIELD_6` [17]; `PIPE_ALIGNED` [18] |
| 0x28AC0 | DB_SRESULTS_COMPARE_STATE0 | `COMPAREFUNC0` [2:0] (CompareFrag); `COMPAREVALUE0` [11:4]; `COMPAREMASK0` [19:12]; `ENABLE0` [24] |
| 0x28AC4 | DB_SRESULTS_COMPARE_STATE1 | `COMPAREFUNC1` [2:0] (CompareFrag); `COMPAREVALUE1` [11:4]; `COMPAREMASK1` [19:12]; `ENABLE1` [24] |
| 0x28AC8 | DB_PRELOAD_CONTROL | `START_X` [7:0]; `START_Y` [15:8]; `MAX_X` [23:16]; `MAX_Y` [31:24] |
| 0x28B28 | VGT_STRMOUT_DRAW_OPAQUE_OFFSET | (whole register, no named fields) |
| 0x28B2C | VGT_STRMOUT_DRAW_OPAQUE_BUFFER_FILLED_SIZE | (whole register, no named fields) |
| 0x28B30 | VGT_STRMOUT_DRAW_OPAQUE_VERTEX_STRIDE | `VERTEX_STRIDE` [8:0] |
| 0x28B38 | VGT_GS_MAX_VERT_OUT | `MAX_VERT_OUT` [10:0] |
| 0x28B4C | GE_NGG_SUBGRP_CNTL | `PRIM_AMP_FACTOR` [8:0]; `THDS_PER_SUBGRP` [17:9] |
| 0x28B50 | VGT_TESS_DISTRIBUTION | `ACCUM_ISOLINE` [7:0]; `ACCUM_TRI` [15:8]; `ACCUM_QUAD` [23:16]; `DONUT_SPLIT` [28:24]; `TRAP_SPLIT` [31:29] |
| 0x28B54 | VGT_SHADER_STAGES_EN | `LS_EN` [1:0] (VGT_STAGES_LS_EN); `HS_EN` [2] (VGT_STAGES_HS_EN); `ES_EN` [4:3] (VGT_STAGES_ES_EN); `GS_EN` [5] (VGT_STAGES_GS_EN); `VS_EN` [7:6] (VGT_STAGES_VS_EN); `DYNAMIC_HS` [8]; `VS_WAVE_ID_EN` [12]; `PRIMGEN_EN` [13]; `ORDERED_ID_MODE` [14]; `MAX_PRIMGRP_IN_WAVE` [18:15]; `GS_FAST_LAUNCH` [20:19]; `HS_W32_EN` [21]; `GS_W32_EN` [22]; `VS_W32_EN` [23]; `NGG_WAVE_ID_EN` [24]; `PRIMGEN_PASSTHRU_EN` [25]; `PRIMGEN_PASSTHRU_NO_MSG` [26] |
| 0x28B58 | VGT_LS_HS_CONFIG | `NUM_PATCHES` [7:0]; `HS_NUM_INPUT_CP` [13:8]; `HS_NUM_OUTPUT_CP` [19:14] |
| 0x28B6C | VGT_TF_PARAM | `TYPE` [1:0] (VGT_TESS_TYPE); `PARTITIONING` [4:2] (VGT_TESS_PARTITION); `TOPOLOGY` [7:5] (VGT_TESS_TOPOLOGY); `NOT_USED` [9]; `NUM_DS_WAVES_PER_SIMD` [13:10]; `DISABLE_DONUTS` [14]; `RDREQ_POLICY` [16:15] (VGT_RDREQ_POLICY); `DISTRIBUTION_MODE` [18:17] (VGT_DIST_MODE); `DETECT_ONE` [19] (VGT_DETECT_ONE); `DETECT_ZERO` [20] (VGT_DETECT_ZERO); `MTYPE` [25:23] |
| 0x28B70 | DB_ALPHA_TO_MASK | `ALPHA_TO_MASK_ENABLE` [0]; `ALPHA_TO_MASK_OFFSET0` [9:8]; `ALPHA_TO_MASK_OFFSET1` [11:10]; `ALPHA_TO_MASK_OFFSET2` [13:12]; `ALPHA_TO_MASK_OFFSET3` [15:14]; `OFFSET_ROUND` [16] |
| 0x28B78 | PA_SU_POLY_OFFSET_DB_FMT_CNTL | `POLY_OFFSET_NEG_NUM_DB_BITS` [7:0]; `POLY_OFFSET_DB_IS_FLOAT_FMT` [8] |
| 0x28B7C | PA_SU_POLY_OFFSET_CLAMP | (whole register, no named fields) |
| 0x28B80 | PA_SU_POLY_OFFSET_FRONT_SCALE | (whole register, no named fields) |
| 0x28B84 | PA_SU_POLY_OFFSET_FRONT_OFFSET | (whole register, no named fields) |
| 0x28B88 | PA_SU_POLY_OFFSET_BACK_SCALE | (whole register, no named fields) |
| 0x28B8C | PA_SU_POLY_OFFSET_BACK_OFFSET | (whole register, no named fields) |
| 0x28B90 | VGT_GS_INSTANCE_CNT | `ENABLE` [0]; `CNT` [8:2]; `EN_MAX_VERT_OUT_PER_GS_INSTANCE` [31] |
| 0x28BD4 | PA_SC_CENTROID_PRIORITY_0 | `DISTANCE_0` [3:0]; `DISTANCE_1` [7:4]; `DISTANCE_2` [11:8]; `DISTANCE_3` [15:12]; `DISTANCE_4` [19:16]; `DISTANCE_5` [23:20]; `DISTANCE_6` [27:24]; `DISTANCE_7` [31:28] |
| 0x28BD8 | PA_SC_CENTROID_PRIORITY_1 | `DISTANCE_8` [3:0]; `DISTANCE_9` [7:4]; `DISTANCE_10` [11:8]; `DISTANCE_11` [15:12]; `DISTANCE_12` [19:16]; `DISTANCE_13` [23:20]; `DISTANCE_14` [27:24]; `DISTANCE_15` [31:28] |
| 0x28BDC | PA_SC_LINE_CNTL | `EXPAND_LINE_WIDTH` [9]; `LAST_PIXEL` [10]; `PERPENDICULAR_ENDCAP_ENA` [11]; `DX10_DIAMOND_TEST_ENA` [12]; `EXTRA_DX_DY_PRECISION` [13] |
| 0x28BE0 | PA_SC_AA_CONFIG | `MSAA_NUM_SAMPLES` [2:0]; `AA_MASK_CENTROID_DTMN` [4]; `MAX_SAMPLE_DIST` [16:13]; `MSAA_EXPOSED_SAMPLES` [22:20]; `DETAIL_TO_EXPOSED_MODE` [25:24]; `COVERAGE_TO_SHADER_SELECT` [27:26] (CovToShaderSel); `SAMPLE_COVERAGE_ENCODING` [28]; `COVERED_CENTROID_IS_CENTER` [29] |
| 0x28BE4 | PA_SU_VTX_CNTL | `PIX_CENTER` [0]; `ROUND_MODE` [2:1] (PA_SU_VTX_CNTL__ROUND_MODE); `QUANT_MODE` [5:3] (QUANT_MODE) |
| 0x28BE8 | PA_CL_GB_VERT_CLIP_ADJ | (whole register, no named fields) |
| 0x28BEC | PA_CL_GB_VERT_DISC_ADJ | (whole register, no named fields) |
| 0x28BF0 | PA_CL_GB_HORZ_CLIP_ADJ | (whole register, no named fields) |
| 0x28BF4 | PA_CL_GB_HORZ_DISC_ADJ | (whole register, no named fields) |
| 0x28BF8 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0 | `S0_X` [3:0]; `S0_Y` [7:4]; `S1_X` [11:8]; `S1_Y` [15:12]; `S2_X` [19:16]; `S2_Y` [23:20]; `S3_X` [27:24]; `S3_Y` [31:28] |
| 0x28BFC | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_1 | `S4_X` [3:0]; `S4_Y` [7:4]; `S5_X` [11:8]; `S5_Y` [15:12]; `S6_X` [19:16]; `S6_Y` [23:20]; `S7_X` [27:24]; `S7_Y` [31:28] |
| 0x28C00 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_2 | `S8_X` [3:0]; `S8_Y` [7:4]; `S9_X` [11:8]; `S9_Y` [15:12]; `S10_X` [19:16]; `S10_Y` [23:20]; `S11_X` [27:24]; `S11_Y` [31:28] |
| 0x28C04 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_3 | `S12_X` [3:0]; `S12_Y` [7:4]; `S13_X` [11:8]; `S13_Y` [15:12]; `S14_X` [19:16]; `S14_Y` [23:20]; `S15_X` [27:24]; `S15_Y` [31:28] |
| 0x28C08 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y0_0 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0 |
| 0x28C0C | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y0_1 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_1 |
| 0x28C10 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y0_2 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_2 |
| 0x28C14 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y0_3 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_3 |
| 0x28C18 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y1_0 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0 |
| 0x28C1C | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y1_1 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_1 |
| 0x28C20 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y1_2 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_2 |
| 0x28C24 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y1_3 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_3 |
| 0x28C28 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_0 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_0 |
| 0x28C2C | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_1 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_1 |
| 0x28C30 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_2 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_2 |
| 0x28C34 | PA_SC_AA_SAMPLE_LOCS_PIXEL_X1Y1_3 | same fields as PA_SC_AA_SAMPLE_LOCS_PIXEL_X0Y0_3 |
| 0x28C38 | PA_SC_AA_MASK_X0Y0_X1Y0 | `AA_MASK_X0Y0` [15:0]; `AA_MASK_X1Y0` [31:16] |
| 0x28C3C | PA_SC_AA_MASK_X0Y1_X1Y1 | `AA_MASK_X0Y1` [15:0]; `AA_MASK_X1Y1` [31:16] |
| 0x28C40 | PA_SC_SHADER_CONTROL | `REALIGN_DQUADS_AFTER_N_WAVES` [1:0]; `LOAD_COLLISION_WAVEID` [2]; `LOAD_INTRAWAVE_COLLISION` [3]; `WAVE_BREAK_REGION_SIZE` [6:5]; `DISABLE_OREO_CONFLICT_QUAD` [7] |
| 0x28C44 | PA_SC_BINNER_CNTL_0 | `BINNING_MODE` [1:0] (BinningMode); `BIN_SIZE_X` [2]; `BIN_SIZE_Y` [3]; `BIN_SIZE_X_EXTEND` [6:4] (BinSizeExtend); `BIN_SIZE_Y_EXTEND` [9:7] (BinSizeExtend); `CONTEXT_STATES_PER_BIN` [12:10]; `PERSISTENT_STATES_PER_BIN` [17:13]; `DISABLE_START_OF_PRIM` [18]; `FPOVS_PER_BATCH` [26:19]; `OPTIMAL_BIN_SELECTION` [27]; `FLUSH_ON_BINNING_TRANSITION` [28]; `BIN_MAPPING_MODE` [30:29] (BinMapMode) |
| 0x28C48 | PA_SC_BINNER_CNTL_1 | `MAX_ALLOC_COUNT` [15:0]; `MAX_PRIM_PER_BATCH` [31:16] |
| 0x28C4C | PA_SC_CONSERVATIVE_RASTERIZATION_CNTL | `OVER_RAST_ENABLE` [0]; `OVER_RAST_SAMPLE_SELECT` [4:1]; `UNDER_RAST_ENABLE` [5]; `UNDER_RAST_SAMPLE_SELECT` [9:6]; `PBB_UNCERTAINTY_REGION_ENABLE` [10]; `ZMM_TRI_EXTENT` [11]; `ZMM_TRI_OFFSET` [12]; `OVERRIDE_OVER_RAST_INNER_TO_NORMAL` [13]; `OVERRIDE_UNDER_RAST_INNER_TO_NORMAL` [14]; `DEGENERATE_OVERRIDE_INNER_TO_NORMAL_DISABLE` [15]; `UNCERTAINTY_REGION_MODE` [17:16] (ScUncertaintyRegionMode); `OUTER_UNCERTAINTY_EDGERULE_OVERRIDE` [18]; `INNER_UNCERTAINTY_EDGERULE_OVERRIDE` [19]; `NULL_SQUAD_AA_MASK_ENABLE` [20]; `COVERAGE_AA_MASK_ENABLE` [21]; `PREZ_AA_MASK_ENABLE` [22]; `POSTZ_AA_MASK_ENABLE` [23]; `CENTROID_SAMPLE_OVERRIDE` [24]; `UNCERTAINTY_REGION_MULT` [26:25]; `UNCERTAINTY_REGION_PBB_MULT` [28:27] |
| 0x28C50 | PA_SC_NGG_MODE_CNTL | `MAX_DEALLOCS_IN_WAVE` [10:0]; `DISABLE_FPOG_AND_DEALLOC_CONFLICT` [12]; `DISABLE_MAX_DEALLOC` [13]; `DISABLE_MAX_ATTRIBUTES` [14]; `MAX_FPOVS_IN_WAVE` [23:16]; `MAX_ATTRIBUTES_IN_WAVE` [31:24] |
| 0x28C54 | PA_SC_BINNER_CNTL_2 | `BIN_SIZE_X_MULT_BY_1P5X` [0]; `BIN_SIZE_Y_MULT_BY_1P5X` [1]; `ENABLE_LIGHT_VOLUME_RENDERING_OPTIMIZATION` [2]; `DUAL_LIGHT_SHAFT_IN_DRAW` [3]; `LIGHT_SHAFT_DRAW_CALL_LIMIT` [6:4]; `CONTEXT_DONE_EVENTS_PER_BIN` [10:7]; `ZPP_ENABLED` [11]; `ZPP_OPTIMIZATION_ENABLED` [12]; `ZPP_AREA_THRESHOLD` [20:13]; `DISABLE_NOPCEXPORT_BREAKBATCH_CONDITION` [21] |
| 0x28C60 | CB_COLOR0_BASE | (whole register, no named fields) |
| 0x28C6C | CB_COLOR0_VIEW | `SLICE_START` [12:0]; `SLICE_MAX` [25:13]; `MIP_LEVEL` [29:26] |
| 0x28C70 | CB_COLOR0_INFO | `FORMAT` [4:0] (ColorFormat); `LINEAR_GENERAL` [7]; `NUMBER_TYPE` [10:8] (SurfaceNumber); `COMP_SWAP` [12:11] (SurfaceSwap); `BLEND_CLAMP` [15]; `BLEND_BYPASS` [16]; `SIMPLE_FLOAT` [17]; `ROUND_MODE` [18]; `BLEND_OPT_DONT_RD_DST` [22:20] (BlendOpt); `BLEND_OPT_DISCARD_PIXEL` [25:23] (BlendOpt) |
| 0x28C74 | CB_COLOR0_ATTRIB | `NUM_FRAGMENTS` [1:0]; `FORCE_DST_ALPHA_1` [2]; `DISABLE_FMASK_NOALLOC_OPT` [3]; `LIMIT_COLOR_FETCH_TO_256B_MAX` [4]; `FORCE_LIMIT_COLOR_SECTOR_TO_256B_MAX` [5] |
| 0x28C78 | CB_COLOR0_FDCC_CONTROL | `SAMPLE_MASK_TRACKER_DISABLE` [0]; `SAMPLE_MASK_TRACKER_FEA_FORCE` [1]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [3:2] (CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE); `MIN_COMPRESSED_BLOCK_SIZE` [4] (CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE); `MAX_COMPRESSED_BLOCK_SIZE` [6:5]; `COLOR_TRANSFORM` [8:7]; `INDEPENDENT_64B_BLOCKS` [9]; `INDEPENDENT_128B_BLOCKS` [10]; `DISABLE_CONSTANT_ENCODE_REG` [18]; `ENABLE_CONSTANT_ENCODE_REG_WRITE` [19]; `SKIP_LOW_COMP_RATIO` [21]; `FDCC_ENABLE` [22]; `DCC_COMPRESS_DISABLE` [23]; `FRAGMENT_COMPRESS_DISABLE` [24]; `DISABLE_OVERRIDE_INCONSISTENT_KEYS` [25]; `ENABLE_MAX_COMP_FRAG_OVERRIDE` [26]; `MAX_COMP_FRAGS` [29:27] |
| 0x28C94 | CB_COLOR0_DCC_BASE | (whole register, no named fields) |
| 0x28C9C | CB_COLOR1_BASE | (whole register, no named fields) |
| 0x28CA8 | CB_COLOR1_VIEW | same fields as CB_COLOR0_VIEW |
| 0x28CAC | CB_COLOR1_INFO | same fields as CB_COLOR0_INFO |
| 0x28CB0 | CB_COLOR1_ATTRIB | same fields as CB_COLOR0_ATTRIB |
| 0x28CB4 | CB_COLOR1_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28CD0 | CB_COLOR1_DCC_BASE | (whole register, no named fields) |
| 0x28CD8 | CB_COLOR2_BASE | (whole register, no named fields) |
| 0x28CE4 | CB_COLOR2_VIEW | same fields as CB_COLOR0_VIEW |
| 0x28CE8 | CB_COLOR2_INFO | same fields as CB_COLOR0_INFO |
| 0x28CEC | CB_COLOR2_ATTRIB | same fields as CB_COLOR0_ATTRIB |
| 0x28CF0 | CB_COLOR2_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28D0C | CB_COLOR2_DCC_BASE | (whole register, no named fields) |
| 0x28D14 | CB_COLOR3_BASE | (whole register, no named fields) |
| 0x28D20 | CB_COLOR3_VIEW | same fields as CB_COLOR0_VIEW |
| 0x28D24 | CB_COLOR3_INFO | same fields as CB_COLOR0_INFO |
| 0x28D28 | CB_COLOR3_ATTRIB | same fields as CB_COLOR0_ATTRIB |
| 0x28D2C | CB_COLOR3_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28D48 | CB_COLOR3_DCC_BASE | (whole register, no named fields) |
| 0x28D50 | CB_COLOR4_BASE | (whole register, no named fields) |
| 0x28D5C | CB_COLOR4_VIEW | same fields as CB_COLOR0_VIEW |
| 0x28D60 | CB_COLOR4_INFO | same fields as CB_COLOR0_INFO |
| 0x28D64 | CB_COLOR4_ATTRIB | same fields as CB_COLOR0_ATTRIB |
| 0x28D68 | CB_COLOR4_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28D84 | CB_COLOR4_DCC_BASE | (whole register, no named fields) |
| 0x28D8C | CB_COLOR5_BASE | (whole register, no named fields) |
| 0x28D98 | CB_COLOR5_VIEW | same fields as CB_COLOR0_VIEW |
| 0x28D9C | CB_COLOR5_INFO | same fields as CB_COLOR0_INFO |
| 0x28DA0 | CB_COLOR5_ATTRIB | same fields as CB_COLOR0_ATTRIB |
| 0x28DA4 | CB_COLOR5_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28DC0 | CB_COLOR5_DCC_BASE | (whole register, no named fields) |
| 0x28DC8 | CB_COLOR6_BASE | (whole register, no named fields) |
| 0x28DD4 | CB_COLOR6_VIEW | same fields as CB_COLOR0_VIEW |
| 0x28DD8 | CB_COLOR6_INFO | same fields as CB_COLOR0_INFO |
| 0x28DDC | CB_COLOR6_ATTRIB | same fields as CB_COLOR0_ATTRIB |
| 0x28DE0 | CB_COLOR6_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28DFC | CB_COLOR6_DCC_BASE | (whole register, no named fields) |
| 0x28E04 | CB_COLOR7_BASE | (whole register, no named fields) |
| 0x28E10 | CB_COLOR7_VIEW | same fields as CB_COLOR0_VIEW |
| 0x28E14 | CB_COLOR7_INFO | same fields as CB_COLOR0_INFO |
| 0x28E18 | CB_COLOR7_ATTRIB | same fields as CB_COLOR0_ATTRIB |
| 0x28E1C | CB_COLOR7_FDCC_CONTROL | same fields as CB_COLOR0_FDCC_CONTROL |
| 0x28E38 | CB_COLOR7_DCC_BASE | (whole register, no named fields) |
| 0x28E40 | CB_COLOR0_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28E44 | CB_COLOR1_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28E48 | CB_COLOR2_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28E4C | CB_COLOR3_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28E50 | CB_COLOR4_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28E54 | CB_COLOR5_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28E58 | CB_COLOR6_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28E5C | CB_COLOR7_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EA0 | CB_COLOR0_DCC_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EA4 | CB_COLOR1_DCC_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EA8 | CB_COLOR2_DCC_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EAC | CB_COLOR3_DCC_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EB0 | CB_COLOR4_DCC_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EB4 | CB_COLOR5_DCC_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EB8 | CB_COLOR6_DCC_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EBC | CB_COLOR7_DCC_BASE_EXT | same fields as PA_SC_VRS_RATE_FEEDBACK_BASE_EXT |
| 0x28EC0 | CB_COLOR0_ATTRIB2 | `MIP0_HEIGHT` [13:0]; `MIP0_WIDTH` [27:14]; `MAX_MIP` [31:28] |
| 0x28EC4 | CB_COLOR1_ATTRIB2 | same fields as CB_COLOR0_ATTRIB2 |
| 0x28EC8 | CB_COLOR2_ATTRIB2 | same fields as CB_COLOR0_ATTRIB2 |
| 0x28ECC | CB_COLOR3_ATTRIB2 | same fields as CB_COLOR0_ATTRIB2 |
| 0x28ED0 | CB_COLOR4_ATTRIB2 | same fields as CB_COLOR0_ATTRIB2 |
| 0x28ED4 | CB_COLOR5_ATTRIB2 | same fields as CB_COLOR0_ATTRIB2 |
| 0x28ED8 | CB_COLOR6_ATTRIB2 | same fields as CB_COLOR0_ATTRIB2 |
| 0x28EDC | CB_COLOR7_ATTRIB2 | same fields as CB_COLOR0_ATTRIB2 |
| 0x28EE0 | CB_COLOR0_ATTRIB3 | `MIP0_DEPTH` [12:0]; `META_LINEAR` [13]; `COLOR_SW_MODE` [18:14]; `RESOURCE_TYPE` [25:24]; `DCC_PIPE_ALIGNED` [30] |
| 0x28EE4 | CB_COLOR1_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28EE8 | CB_COLOR2_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28EEC | CB_COLOR3_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28EF0 | CB_COLOR4_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28EF4 | CB_COLOR5_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28EF8 | CB_COLOR6_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |
| 0x28EFC | CB_COLOR7_ATTRIB3 | same fields as CB_COLOR0_ATTRIB3 |

## User-config registers (0x30000-0x3FFFF, SET_UCONFIG_REG)

| Offset | Register | Fields |
|---|---|---|
| 0x30000 | CP_EOP_DONE_ADDR_LO | `ADDR_LO` [31:2] |
| 0x30004 | CP_EOP_DONE_ADDR_HI | `ADDR_HI` [15:0] |
| 0x30008 | CP_EOP_DONE_DATA_LO | (whole register, no named fields) |
| 0x3000C | CP_EOP_DONE_DATA_HI | (whole register, no named fields) |
| 0x30010 | CP_EOP_LAST_FENCE_LO | (whole register, no named fields) |
| 0x30014 | CP_EOP_LAST_FENCE_HI | (whole register, no named fields) |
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
| 0x300C8 | CP_VGT_ASINVOC_COUNT_LO | (whole register, no named fields) |
| 0x300CC | CP_VGT_ASINVOC_COUNT_HI | (whole register, no named fields) |
| 0x300F4 | CP_PIPE_STATS_CONTROL | `CACHE_POLICY` [26:25] |
| 0x30100 | SCRATCH_REG0 | (whole register, no named fields) |
| 0x30104 | SCRATCH_REG1 | (whole register, no named fields) |
| 0x30108 | SCRATCH_REG2 | (whole register, no named fields) |
| 0x3010C | SCRATCH_REG3 | (whole register, no named fields) |
| 0x30110 | SCRATCH_REG4 | (whole register, no named fields) |
| 0x30114 | SCRATCH_REG5 | (whole register, no named fields) |
| 0x30118 | SCRATCH_REG6 | (whole register, no named fields) |
| 0x3011C | SCRATCH_REG7 | (whole register, no named fields) |
| 0x30120 | SCRATCH_REG_ATOMIC | `IMMED` [23:0]; `ID` [26:24]; `reserved27` [27]; `OP` [30:28]; `reserved31` [31] |
| 0x3012C | CP_APPEND_DDID_CNT | `DATA` [7:0] |
| 0x30130 | CP_APPEND_DATA_HI | (whole register, no named fields) |
| 0x30134 | CP_APPEND_LAST_CS_FENCE_HI | (whole register, no named fields) |
| 0x30138 | CP_APPEND_LAST_PS_FENCE_HI | (whole register, no named fields) |
| 0x30148 | CP_PFP_ATOMIC_PREOP_LO | (whole register, no named fields) |
| 0x3014C | CP_PFP_ATOMIC_PREOP_HI | (whole register, no named fields) |
| 0x30150 | CP_PFP_GDS_ATOMIC0_PREOP_LO | (whole register, no named fields) |
| 0x30154 | CP_PFP_GDS_ATOMIC0_PREOP_HI | (whole register, no named fields) |
| 0x30158 | CP_PFP_GDS_ATOMIC1_PREOP_LO | (whole register, no named fields) |
| 0x3015C | CP_PFP_GDS_ATOMIC1_PREOP_HI | (whole register, no named fields) |
| 0x30160 | CP_APPEND_ADDR_LO | `MEM_ADDR_LO` [31:2] |
| 0x30164 | CP_APPEND_ADDR_HI | `MEM_ADDR_HI` [15:0]; `CS_PS_SEL` [17:16]; `FENCE_SIZE` [18]; `PWS_ENABLE` [19]; `CACHE_POLICY` [26:25]; `COMMAND` [31:29] |
| 0x30168 | CP_APPEND_DATA | (whole register, no named fields) |
| 0x3016C | CP_APPEND_LAST_CS_FENCE | (whole register, no named fields) |
| 0x30170 | CP_APPEND_LAST_PS_FENCE | (whole register, no named fields) |
| 0x30174 | CP_ATOMIC_PREOP_LO | (whole register, no named fields) |
| 0x30178 | CP_ATOMIC_PREOP_HI | (whole register, no named fields) |
| 0x3017C | CP_GDS_ATOMIC0_PREOP_LO | (whole register, no named fields) |
| 0x30180 | CP_GDS_ATOMIC0_PREOP_HI | (whole register, no named fields) |
| 0x30184 | CP_GDS_ATOMIC1_PREOP_LO | (whole register, no named fields) |
| 0x30188 | CP_GDS_ATOMIC1_PREOP_HI | (whole register, no named fields) |
| 0x301A4 | CP_ME_MC_WADDR_LO | `ME_MC_WADDR_LO` [31:2] |
| 0x301A8 | CP_ME_MC_WADDR_HI | `ME_MC_WADDR_HI` [15:0]; `WRITE_CONFIRM` [17]; `WRITE64` [18]; `CACHE_POLICY` [23:22]; `VMID` [27:24]; `RINGID` [29:28]; `PRIVILEGE` [31] |
| 0x301AC | CP_ME_MC_WDATA_LO | (whole register, no named fields) |
| 0x301B0 | CP_ME_MC_WDATA_HI | (whole register, no named fields) |
| 0x301B4 | CP_ME_MC_RADDR_LO | `ME_MC_RADDR_LO` [31:2] |
| 0x301B8 | CP_ME_MC_RADDR_HI | `ME_MC_RADDR_HI` [15:0]; `SIZE` [19:16]; `CACHE_POLICY` [23:22]; `VMID` [27:24]; `PRIVILEGE` [31] |
| 0x301BC | CP_SEM_WAIT_TIMER | (whole register, no named fields) |
| 0x301C0 | CP_SIG_SEM_ADDR_LO | `SEM_PRIV` [0]; `SEM_ADDR_LO` [31:3] |
| 0x301C4 | CP_SIG_SEM_ADDR_HI | `SEM_ADDR_HI` [15:0]; `SEM_USE_MAILBOX` [16]; `SEM_SIGNAL_TYPE` [20]; `SEM_CLIENT_CODE` [25:24]; `SEM_SELECT` [31:29] |
| 0x301D0 | CP_WAIT_REG_MEM_TIMEOUT | (whole register, no named fields) |
| 0x301D4 | CP_WAIT_SEM_ADDR_LO | same fields as CP_SIG_SEM_ADDR_LO |
| 0x301D8 | CP_WAIT_SEM_ADDR_HI | same fields as CP_SIG_SEM_ADDR_HI |
| 0x301DC | CP_DMA_PFP_CONTROL | `VMID` [3:0]; `TMZ` [4]; `MEMLOG_CLEAR` [10]; `SRC_CACHE_POLICY` [14:13]; `SRC_VOLATLE` [15]; `DST_SELECT` [21:20]; `DST_CACHE_POLICY` [26:25]; `DST_VOLATLE` [27]; `SRC_SELECT` [30:29] |
| 0x301E0 | CP_DMA_ME_CONTROL | same fields as CP_DMA_PFP_CONTROL |
| 0x30200 | CP_DMA_ME_SRC_ADDR | (whole register, no named fields) |
| 0x30204 | CP_DMA_ME_SRC_ADDR_HI | `SRC_ADDR_HI` [15:0] |
| 0x30208 | CP_DMA_ME_DST_ADDR | (whole register, no named fields) |
| 0x3020C | CP_DMA_ME_DST_ADDR_HI | `DST_ADDR_HI` [15:0] |
| 0x30210 | CP_DMA_ME_COMMAND | `BYTE_COUNT` [25:0]; `SAS` [26]; `DAS` [27]; `SAIC` [28]; `DAIC` [29]; `RAW_WAIT` [30]; `DIS_WC` [31] |
| 0x30214 | CP_DMA_PFP_SRC_ADDR | (whole register, no named fields) |
| 0x30218 | CP_DMA_PFP_SRC_ADDR_HI | same fields as CP_DMA_ME_SRC_ADDR_HI |
| 0x3021C | CP_DMA_PFP_DST_ADDR | (whole register, no named fields) |
| 0x30220 | CP_DMA_PFP_DST_ADDR_HI | same fields as CP_DMA_ME_DST_ADDR_HI |
| 0x30224 | CP_DMA_PFP_COMMAND | same fields as CP_DMA_ME_COMMAND |
| 0x30228 | CP_DMA_CNTL | `UTCL1_FAULT_CONTROL` [0]; `WATCH_CONTROL` [1]; `MIN_AVAILSZ` [5:4]; `BUFFER_DEPTH` [24:16]; `PIO_FIFO_EMPTY` [28]; `PIO_FIFO_FULL` [29]; `PIO_COUNT` [31:30] |
| 0x3022C | CP_DMA_READ_TAGS | `DMA_READ_TAG` [25:0]; `DMA_READ_TAG_VALID` [28] |
| 0x30234 | CP_PFP_IB_CONTROL | `IB_EN` [7:0] |
| 0x30238 | CP_PFP_LOAD_CONTROL | `CONFIG_REG_EN` [0]; `CNTX_REG_EN` [1]; `UCONFIG_REG_EN` [15]; `SH_GFX_REG_EN` [16]; `SH_CS_REG_EN` [24]; `LOAD_ORDINAL` [31] |
| 0x3023C | CP_SCRATCH_INDEX | `SCRATCH_INDEX` [8:0]; `SCRATCH_INDEX_64BIT_MODE` [31] |
| 0x30240 | CP_SCRATCH_DATA | (whole register, no named fields) |
| 0x30244 | CP_RB_OFFSET | `RB_OFFSET` [19:0] |
| 0x3024C | CP_IB2_OFFSET | `IB2_OFFSET` [19:0] |
| 0x30258 | CP_IB2_PREAMBLE_BEGIN | `IB2_PREAMBLE_BEGIN` [19:0] |
| 0x3025C | CP_IB2_PREAMBLE_END | `IB2_PREAMBLE_END` [19:0] |
| 0x30270 | CP_DMA_ME_CMD_ADDR_LO | `RSVD` [1:0]; `ADDR_LO` [31:2] |
| 0x30274 | CP_DMA_ME_CMD_ADDR_HI | `ADDR_HI` [15:0]; `RSVD` [31:16] |
| 0x30278 | CP_DMA_PFP_CMD_ADDR_LO | same fields as CP_DMA_ME_CMD_ADDR_LO |
| 0x3027C | CP_DMA_PFP_CMD_ADDR_HI | same fields as CP_DMA_ME_CMD_ADDR_HI |
| 0x30280 | CP_APPEND_CMD_ADDR_LO | same fields as CP_DMA_ME_CMD_ADDR_LO |
| 0x30284 | CP_APPEND_CMD_ADDR_HI | same fields as CP_DMA_ME_CMD_ADDR_HI |
| 0x30288 | UCONFIG_RESERVED_REG0 | (whole register, no named fields) |
| 0x3028C | UCONFIG_RESERVED_REG1 | (whole register, no named fields) |
| 0x30290 | CP_PA_MSPRIM_COUNT_LO | (whole register, no named fields) |
| 0x30294 | CP_PA_MSPRIM_COUNT_HI | (whole register, no named fields) |
| 0x30298 | CP_GE_MSINVOC_COUNT_LO | (whole register, no named fields) |
| 0x3029C | CP_GE_MSINVOC_COUNT_HI | (whole register, no named fields) |
| 0x30304 | CP_IB2_CMD_BUFSZ | `IB2_CMD_REQSZ` [19:0] |
| 0x30308 | CP_ST_CMD_BUFSZ | `ST_CMD_REQSZ` [19:0] |
| 0x3033C | CP_IB2_BASE_LO | `IB2_BASE_LO` [31:2] |
| 0x30340 | CP_IB2_BASE_HI | `IB2_BASE_HI` [15:0] |
| 0x30344 | CP_IB2_BUFSZ | `IB2_BUFSZ` [19:0] |
| 0x30348 | CP_ST_BASE_LO | `ST_BASE_LO` [31:2] |
| 0x3034C | CP_ST_BASE_HI | `ST_BASE_HI` [15:0] |
| 0x30350 | CP_ST_BUFSZ | `ST_BUFSZ` [19:0] |
| 0x30354 | CP_EOP_DONE_EVENT_CNTL | `GCR_CNTL` [24:12]; `CACHE_POLICY` [26:25]; `EOP_VOLATILE` [27]; `EXECUTE` [28]; `GLK_INV` [30]; `PWS_ENABLE` [31] |
| 0x30358 | CP_EOP_DONE_DATA_CNTL | `DST_SEL` [17:16]; `SEMAPHORE_SIGNAL_TYPE` [19]; `ACTION_PIPE_ID` [21:20]; `ACTION_ID` [23:22]; `INT_SEL` [26:24]; `DATA_SEL` [31:29] |
| 0x3035C | CP_EOP_DONE_CNTX_ID | (whole register, no named fields) |
| 0x30360 | CP_DB_BASE_LO | `DB_BASE_LO` [31:2] |
| 0x30364 | CP_DB_BASE_HI | `DB_BASE_HI` [15:0] |
| 0x30368 | CP_DB_BUFSZ | `DB_BUFSZ` [19:0] |
| 0x3036C | CP_DB_CMD_BUFSZ | `DB_CMD_REQSZ` [19:0] |
| 0x303B0 | CP_PFP_COMPLETION_STATUS | `STATUS` [1:0] |
| 0x303B8 | CP_PRED_NOT_VISIBLE | `NOT_VISIBLE` [0] |
| 0x303C0 | CP_PFP_METADATA_BASE_ADDR | (whole register, no named fields) |
| 0x303C4 | CP_PFP_METADATA_BASE_ADDR_HI | same fields as CP_EOP_DONE_ADDR_HI |
| 0x303D0 | CP_DRAW_INDX_INDR_ADDR | (whole register, no named fields) |
| 0x303D4 | CP_DRAW_INDX_INDR_ADDR_HI | same fields as CP_EOP_DONE_ADDR_HI |
| 0x303D8 | CP_DISPATCH_INDR_ADDR | (whole register, no named fields) |
| 0x303DC | CP_DISPATCH_INDR_ADDR_HI | same fields as CP_EOP_DONE_ADDR_HI |
| 0x303E0 | CP_INDEX_BASE_ADDR | (whole register, no named fields) |
| 0x303E4 | CP_INDEX_BASE_ADDR_HI | same fields as CP_EOP_DONE_ADDR_HI |
| 0x303E8 | CP_INDEX_TYPE | `INDEX_TYPE` [1:0] (VGT_INDEX_TYPE_MODE) |
| 0x303EC | CP_GDS_BKUP_ADDR | (whole register, no named fields) |
| 0x303F0 | CP_GDS_BKUP_ADDR_HI | same fields as CP_EOP_DONE_ADDR_HI |
| 0x303F4 | CP_SAMPLE_STATUS | `Z_PASS_ACITVE` [0]; `STREAMOUT_ACTIVE` [1]; `PIPELINE_ACTIVE` [2]; `STIPPLE_ACTIVE` [3]; `VGT_BUFFERS_ACTIVE` [4]; `SCREEN_EXT_ACTIVE` [5]; `DRAW_INDIRECT_ACTIVE` [6]; `DISP_INDIRECT_ACTIVE` [7] |
| 0x303F8 | CP_ME_COHER_CNTL | `DEST_BASE_0_ENA` [0]; `DEST_BASE_1_ENA` [1]; `CB0_DEST_BASE_ENA` [6]; `CB1_DEST_BASE_ENA` [7]; `CB2_DEST_BASE_ENA` [8]; `CB3_DEST_BASE_ENA` [9]; `CB4_DEST_BASE_ENA` [10]; `CB5_DEST_BASE_ENA` [11]; `CB6_DEST_BASE_ENA` [12]; `CB7_DEST_BASE_ENA` [13]; `DB_DEST_BASE_ENA` [14]; `DEST_BASE_2_ENA` [19]; `DEST_BASE_3_ENA` [21] |
| 0x303FC | CP_ME_COHER_SIZE | (whole register, no named fields) |
| 0x30400 | CP_ME_COHER_SIZE_HI | `COHER_SIZE_HI_256B` [7:0] |
| 0x30404 | CP_ME_COHER_BASE | (whole register, no named fields) |
| 0x30408 | CP_ME_COHER_BASE_HI | `COHER_BASE_HI_256B` [7:0] |
| 0x3040C | CP_ME_COHER_STATUS | `MATCHING_GFX_CNTX` [7:0]; `STATUS` [31] |
| 0x30500 | RLC_GPM_PERF_COUNT_0 | `FEATURE_SEL` [3:0]; `SE_INDEX` [7:4]; `SA_INDEX` [11:8]; `WGP_INDEX` [15:12]; `EVENT_SEL` [17:16]; `UNUSED` [19:18]; `ENABLE` [20]; `RESERVED` [31:21] |
| 0x30504 | RLC_GPM_PERF_COUNT_1 | same fields as RLC_GPM_PERF_COUNT_0 |
| 0x30800 | GRBM_GFX_INDEX | `INSTANCE_INDEX` [7:0]; `SA_INDEX` [15:8]; `SE_INDEX` [23:16]; `SA_BROADCAST_WRITES` [29]; `INSTANCE_BROADCAST_WRITES` [30]; `SE_BROADCAST_WRITES` [31] |
| 0x30908 | VGT_PRIMITIVE_TYPE | `PRIM_TYPE` [5:0] (VGT_DI_PRIM_TYPE) |
| 0x3090C | VGT_INDEX_TYPE | `INDEX_TYPE` [1:0] (VGT_INDEX_TYPE_MODE); `DISABLE_INSTANCE_PACKING` [14] |
| 0x30924 | GE_MIN_VTX_INDX | (whole register, no named fields) |
| 0x30928 | GE_INDX_OFFSET | (whole register, no named fields) |
| 0x3092C | GE_MULTI_PRIM_IB_RESET_EN | `RESET_EN` [0]; `MATCH_ALL_BITS` [1]; `DISABLE_FOR_AUTO_INDEX` [2] |
| 0x30930 | VGT_NUM_INDICES | (whole register, no named fields) |
| 0x30934 | VGT_NUM_INSTANCES | (whole register, no named fields) |
| 0x30938 | VGT_TF_RING_SIZE | `SIZE` [16:0] |
| 0x3093C | VGT_HS_OFFCHIP_PARAM | `OFFCHIP_BUFFERING` [9:0]; `OFFCHIP_GRANULARITY` [11:10] (VGT_HS_OFFCHIP_PARAM__OFFCHIP_GRANULARITY) |
| 0x30940 | VGT_TF_MEMORY_BASE | (whole register, no named fields) |
| 0x30964 | GE_MAX_VTX_INDX | (whole register, no named fields) |
| 0x30968 | VGT_INSTANCE_BASE_ID | (whole register, no named fields) |
| 0x3096C | GE_CNTL | `PRIMS_PER_SUBGRP` [8:0]; `VERTS_PER_SUBGRP` [17:9]; `BREAK_SUBGRP_AT_EOI` [18]; `PACKET_TO_ONE_PA` [19]; `BREAK_PRIMGRP_AT_EOI` [20]; `PRIM_GRP_SIZE` [29:21]; `GCR_DISABLE` [30]; `DIS_PG_SIZE_ADJUST_FOR_STRIP` [31] |
| 0x30970 | GE_USER_VGPR1 | (whole register, no named fields) |
| 0x30974 | GE_USER_VGPR2 | (whole register, no named fields) |
| 0x30978 | GE_USER_VGPR3 | (whole register, no named fields) |
| 0x3097C | GE_STEREO_CNTL | `RT_SLICE` [2:0]; `VIEWPORT` [6:3]; `EN_STEREO` [8] |
| 0x30980 | GE_PC_ALLOC | `OVERSUB_EN` [0]; `NUM_PC_LINES` [10:1] |
| 0x30984 | VGT_TF_MEMORY_BASE_HI | `BASE_HI` [7:0] |
| 0x30988 | GE_USER_VGPR_EN | `EN_USER_VGPR1` [0]; `EN_USER_VGPR2` [1]; `EN_USER_VGPR3` [2] |
| 0x30990 | GE_GS_FAST_LAUNCH_WG_DIM | `GS_FL_DIM_X` [15:0]; `GS_FL_DIM_Y` [31:16] |
| 0x30994 | GE_GS_FAST_LAUNCH_WG_DIM_1 | `GS_FL_DIM_Z` [15:0] |
| 0x30998 | VGT_GS_OUT_PRIM_TYPE | `OUTPRIM_TYPE` [5:0] (VGT_GS_OUTPRIM_TYPE) |
| 0x30A00 | PA_SU_LINE_STIPPLE_VALUE | `LINE_STIPPLE_VALUE` [23:0] |
| 0x30A04 | PA_SC_LINE_STIPPLE_STATE | `CURRENT_PTR` [3:0]; `CURRENT_COUNT` [15:8] |
| 0x30A10 | PA_SC_SCREEN_EXTENT_MIN_0 | `X` [15:0]; `Y` [31:16] |
| 0x30A14 | PA_SC_SCREEN_EXTENT_MAX_0 | same fields as PA_SC_SCREEN_EXTENT_MIN_0 |
| 0x30A18 | PA_SC_SCREEN_EXTENT_MIN_1 | same fields as PA_SC_SCREEN_EXTENT_MIN_0 |
| 0x30A2C | PA_SC_SCREEN_EXTENT_MAX_1 | same fields as PA_SC_SCREEN_EXTENT_MIN_0 |
| 0x30A80 | PA_SC_P3D_TRAP_SCREEN_HV_EN | `ENABLE_HV_PRE_SHADER` [0]; `FORCE_PRE_SHADER_ALL_PIXELS` [1] |
| 0x30A84 | PA_SC_P3D_TRAP_SCREEN_H | `X_COORD` [13:0] |
| 0x30A88 | PA_SC_P3D_TRAP_SCREEN_V | `Y_COORD` [13:0] |
| 0x30A8C | PA_SC_P3D_TRAP_SCREEN_OCCURRENCE | `COUNT` [15:0] |
| 0x30A90 | PA_SC_P3D_TRAP_SCREEN_COUNT | same fields as PA_SC_P3D_TRAP_SCREEN_OCCURRENCE |
| 0x30AA0 | PA_SC_HP3D_TRAP_SCREEN_HV_EN | same fields as PA_SC_P3D_TRAP_SCREEN_HV_EN |
| 0x30AA4 | PA_SC_HP3D_TRAP_SCREEN_H | same fields as PA_SC_P3D_TRAP_SCREEN_H |
| 0x30AA8 | PA_SC_HP3D_TRAP_SCREEN_V | same fields as PA_SC_P3D_TRAP_SCREEN_V |
| 0x30AAC | PA_SC_HP3D_TRAP_SCREEN_OCCURRENCE | same fields as PA_SC_P3D_TRAP_SCREEN_OCCURRENCE |
| 0x30AB0 | PA_SC_HP3D_TRAP_SCREEN_COUNT | same fields as PA_SC_P3D_TRAP_SCREEN_OCCURRENCE |
| 0x30AC0 | PA_SC_TRAP_SCREEN_HV_EN | same fields as PA_SC_P3D_TRAP_SCREEN_HV_EN |
| 0x30AC4 | PA_SC_TRAP_SCREEN_H | same fields as PA_SC_P3D_TRAP_SCREEN_H |
| 0x30AC8 | PA_SC_TRAP_SCREEN_V | same fields as PA_SC_P3D_TRAP_SCREEN_V |
| 0x30ACC | PA_SC_TRAP_SCREEN_OCCURRENCE | same fields as PA_SC_P3D_TRAP_SCREEN_OCCURRENCE |
| 0x30AD0 | PA_SC_TRAP_SCREEN_COUNT | same fields as PA_SC_P3D_TRAP_SCREEN_OCCURRENCE |
| 0x30D00 | SQ_THREAD_TRACE_USERDATA_0 | (whole register, no named fields) |
| 0x30D04 | SQ_THREAD_TRACE_USERDATA_1 | (whole register, no named fields) |
| 0x30D08 | SQ_THREAD_TRACE_USERDATA_2 | (whole register, no named fields) |
| 0x30D0C | SQ_THREAD_TRACE_USERDATA_3 | (whole register, no named fields) |
| 0x30D10 | SQ_THREAD_TRACE_USERDATA_4 | (whole register, no named fields) |
| 0x30D14 | SQ_THREAD_TRACE_USERDATA_5 | (whole register, no named fields) |
| 0x30D18 | SQ_THREAD_TRACE_USERDATA_6 | (whole register, no named fields) |
| 0x30D1C | SQ_THREAD_TRACE_USERDATA_7 | (whole register, no named fields) |
| 0x30D20 | SQC_CACHES | `TARGET_INST` [0]; `TARGET_DATA` [1]; `INVALIDATE` [2]; `COMPLETE` [16] |
| 0x30E00 | TA_CS_BC_BASE_ADDR | (whole register, no named fields) |
| 0x30E04 | TA_CS_BC_BASE_ADDR_HI | `ADDRESS` [7:0] |
| 0x30F00 | DB_OCCLUSION_COUNT0_LOW | (whole register, no named fields) |
| 0x30F04 | DB_OCCLUSION_COUNT0_HI | `COUNT_HI` [30:0] |
| 0x30F08 | DB_OCCLUSION_COUNT1_LOW | (whole register, no named fields) |
| 0x30F0C | DB_OCCLUSION_COUNT1_HI | same fields as DB_OCCLUSION_COUNT0_HI |
| 0x30F10 | DB_OCCLUSION_COUNT2_LOW | (whole register, no named fields) |
| 0x30F14 | DB_OCCLUSION_COUNT2_HI | same fields as DB_OCCLUSION_COUNT0_HI |
| 0x30F18 | DB_OCCLUSION_COUNT3_LOW | (whole register, no named fields) |
| 0x30F1C | DB_OCCLUSION_COUNT3_HI | same fields as DB_OCCLUSION_COUNT0_HI |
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
| 0x31030 | GDS_ATOM_BASE | `BASE` [11:0]; `UNUSED` [31:12] |
| 0x31034 | GDS_ATOM_SIZE | `SIZE` [12:0]; `UNUSED` [31:13] |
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
| 0x3106C | GDS_GWS_RESOURCE | `FLAG` [0]; `COUNTER` [12:1]; `TYPE` [13]; `DED` [14]; `RELEASE_ALL` [15]; `HEAD_QUEUE` [28:16]; `HEAD_VALID` [29]; `HEAD_FLAG` [30]; `HALTED` [31] |
| 0x31070 | GDS_GWS_RESOURCE_CNT | `RESOURCE_CNT` [15:0]; `UNUSED` [31:16] |
| 0x31074 | GDS_OA_CNTL | `INDEX` [3:0]; `UNUSED` [31:4] |
| 0x31078 | GDS_OA_COUNTER | (whole register, no named fields) |
| 0x3107C | GDS_OA_ADDRESS | `DS_ADDRESS` [15:0]; `CRAWLER_TYPE` [19:16]; `CRAWLER` [23:20]; `UNUSED` [29:24]; `NO_ALLOC` [30]; `ENABLE` [31] |
| 0x31080 | GDS_OA_INCDEC | `VALUE` [30:0]; `INCDEC` [31] |
| 0x31084 | GDS_OA_RING_SIZE | (whole register, no named fields) |
| 0x31088 | GDS_STRMOUT_DWORDS_WRITTEN_0 | (whole register, no named fields) |
| 0x3108C | GDS_STRMOUT_DWORDS_WRITTEN_1 | (whole register, no named fields) |
| 0x31090 | GDS_STRMOUT_DWORDS_WRITTEN_2 | (whole register, no named fields) |
| 0x31094 | GDS_STRMOUT_DWORDS_WRITTEN_3 | (whole register, no named fields) |
| 0x31098 | GDS_GS_0 | (whole register, no named fields) |
| 0x3109C | GDS_GS_1 | (whole register, no named fields) |
| 0x310A0 | GDS_GS_2 | (whole register, no named fields) |
| 0x310A4 | GDS_GS_3 | (whole register, no named fields) |
| 0x310A8 | GDS_STRMOUT_PRIMS_NEEDED_0_LO | (whole register, no named fields) |
| 0x310AC | GDS_STRMOUT_PRIMS_NEEDED_0_HI | (whole register, no named fields) |
| 0x310B0 | GDS_STRMOUT_PRIMS_WRITTEN_0_LO | (whole register, no named fields) |
| 0x310B4 | GDS_STRMOUT_PRIMS_WRITTEN_0_HI | (whole register, no named fields) |
| 0x310B8 | GDS_STRMOUT_PRIMS_NEEDED_1_LO | (whole register, no named fields) |
| 0x310BC | GDS_STRMOUT_PRIMS_NEEDED_1_HI | (whole register, no named fields) |
| 0x310C0 | GDS_STRMOUT_PRIMS_WRITTEN_1_LO | (whole register, no named fields) |
| 0x310C4 | GDS_STRMOUT_PRIMS_WRITTEN_1_HI | (whole register, no named fields) |
| 0x310C8 | GDS_STRMOUT_PRIMS_NEEDED_2_LO | (whole register, no named fields) |
| 0x310CC | GDS_STRMOUT_PRIMS_NEEDED_2_HI | (whole register, no named fields) |
| 0x310D0 | GDS_STRMOUT_PRIMS_WRITTEN_2_LO | (whole register, no named fields) |
| 0x310D4 | GDS_STRMOUT_PRIMS_WRITTEN_2_HI | (whole register, no named fields) |
| 0x310D8 | GDS_STRMOUT_PRIMS_NEEDED_3_LO | (whole register, no named fields) |
| 0x310DC | GDS_STRMOUT_PRIMS_NEEDED_3_HI | (whole register, no named fields) |
| 0x310E0 | GDS_STRMOUT_PRIMS_WRITTEN_3_LO | (whole register, no named fields) |
| 0x310E4 | GDS_STRMOUT_PRIMS_WRITTEN_3_HI | (whole register, no named fields) |
| 0x31100 | SPI_CONFIG_CNTL | `GPR_WRITE_PRIORITY` [20:0]; `EXP_PRIORITY_ORDER` [23:21]; `ENABLE_SQG_TOP_EVENTS` [24]; `ENABLE_SQG_BOP_EVENTS` [25]; `ALLOC_ARB_LRU_ENA` [28]; `EXP_ARB_LRU_ENA` [29]; `PS_PKR_PRIORITY_CNTL` [31:30] |
| 0x31104 | SPI_CONFIG_CNTL_1 | `VTX_DONE_DELAY` [3:0]; `INTERP_ONE_PRIM_PER_ROW` [4]; `PC_LIMIT_ENABLE` [6:5]; `PC_LIMIT_STRICT` [7]; `PS_GROUP_TIMEOUT_MODE` [8]; `OREO_EXPALLOC_STALL` [9]; `LBPW_CU_CHK_CNT` [13:10]; `CSC_PWR_SAVE_DISABLE` [14]; `CSG_PWR_SAVE_DISABLE` [15]; `MAX_VTX_SYNC_CNT` [20:16]; `EN_USER_ACCUM` [21]; `SA_SCREEN_MAP` [22]; `PS_GROUP_TIMEOUT` [31:23] |
| 0x31108 | SPI_CONFIG_CNTL_2 | `CONTEXT_SAVE_WAIT_GDS_REQUEST_CYCLE_OVHD` [3:0]; `CONTEXT_SAVE_WAIT_GDS_GRANT_CYCLE_OVHD` [7:4]; `PWS_CSG_WAIT_DISABLE` [8]; `PWS_HS_WAIT_DISABLE` [9]; `PWS_GS_WAIT_DISABLE` [10]; `PWS_PS_WAIT_DISABLE` [11]; `CSC_HALT_ACK_DELAY` [16:12] |
| 0x3110C | SPI_WAVE_LIMIT_CNTL | `PS_WAVE_GRAN` [1:0]; `GS_WAVE_GRAN` [5:4]; `HS_WAVE_GRAN` [7:6] |
| 0x31110 | SPI_GS_THROTTLE_CNTL1 | `PH_POLL_INTERVAL` [3:0]; `PH_THROTTLE_BASE` [7:4]; `PH_THROTTLE_STEP_SIZE` [11:8]; `SPI_VGPR_THRESHOLD` [15:12]; `SPI_LDS_THRESHOLD` [19:16]; `SPI_POLL_INTERVAL` [23:20]; `SPI_THROTTLE_BASE` [27:24]; `SPI_THROTTLE_STEP_SIZE` [31:28] |
| 0x31114 | SPI_GS_THROTTLE_CNTL2 | `SPI_THROTTLE_MODE` [1:0]; `GRP_LIFETIME_THRESHOLD` [5:2]; `GRP_LIFETIME_THRESHOLD_FACTOR` [7:6]; `GRP_LIFETIME_PENALTY1` [10:8]; `GRP_LIFETIME_PENALTY2` [13:11]; `PS_STALL_THRESHOLD` [15:14]; `PH_MODE` [16]; `RESERVED` [31:17] |
| 0x31118 | SPI_ATTRIBUTE_RING_BASE | (whole register, no named fields) |
| 0x3111C | SPI_ATTRIBUTE_RING_SIZE | `MEM_SIZE` [7:0]; `BIG_PAGE` [16]; `L1_POLICY` [18:17]; `L2_POLICY` [20:19]; `LLC_NOALLOC` [21]; `GL1_PERF_COUNTER_DISABLE` [22] |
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
| 0x34134 | GRBM_SE4_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x34138 | GRBM_SE4_PERFCOUNTER_HI | (whole register, no named fields) |
| 0x3413C | GRBM_SE5_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x34140 | GRBM_SE5_PERFCOUNTER_HI | (whole register, no named fields) |
| 0x34144 | GRBM_SE6_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x34148 | GRBM_SE6_PERFCOUNTER_HI | (whole register, no named fields) |
| 0x34290 | GE1_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34294 | GE1_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34298 | GE1_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3429C | GE1_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x342A0 | GE1_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x342A4 | GE1_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x342A8 | GE1_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x342AC | GE1_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x342B0 | GE2_DIST_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x342B4 | GE2_DIST_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x342B8 | GE2_DIST_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x342BC | GE2_DIST_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x342C0 | GE2_DIST_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x342C4 | GE2_DIST_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x342C8 | GE2_DIST_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x342CC | GE2_DIST_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x342D0 | GE2_SE_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x342D4 | GE2_SE_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x342D8 | GE2_SE_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x342DC | GE2_SE_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x342E0 | GE2_SE_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x342E4 | GE2_SE_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x342E8 | GE2_SE_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x342EC | GE2_SE_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34400 | PA_SU_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34404 | PA_SU_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34408 | PA_SU_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3440C | PA_SU_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34410 | PA_SU_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34414 | PA_SU_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34418 | PA_SU_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3441C | PA_SU_PERFCOUNTER3_HI | (whole register, no named fields) |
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
| 0x34630 | PC_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34634 | PC_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34638 | PC_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x3463C | PC_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34640 | PC_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34644 | PC_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34648 | PC_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x3464C | PC_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34700 | SQ_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34708 | SQ_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34710 | SQ_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34718 | SQ_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34720 | SQ_PERFCOUNTER4_LO | (whole register, no named fields) |
| 0x34728 | SQ_PERFCOUNTER5_LO | (whole register, no named fields) |
| 0x34730 | SQ_PERFCOUNTER6_LO | (whole register, no named fields) |
| 0x34738 | SQ_PERFCOUNTER7_LO | (whole register, no named fields) |
| 0x34790 | SQG_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34794 | SQG_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34798 | SQG_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3479C | SQG_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x347A0 | SQG_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x347A4 | SQG_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x347A8 | SQG_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x347AC | SQG_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x347B0 | SQG_PERFCOUNTER4_LO | (whole register, no named fields) |
| 0x347B4 | SQG_PERFCOUNTER4_HI | (whole register, no named fields) |
| 0x347B8 | SQG_PERFCOUNTER5_LO | (whole register, no named fields) |
| 0x347BC | SQG_PERFCOUNTER5_HI | (whole register, no named fields) |
| 0x347C0 | SQG_PERFCOUNTER6_LO | (whole register, no named fields) |
| 0x347C4 | SQG_PERFCOUNTER6_HI | (whole register, no named fields) |
| 0x347C8 | SQG_PERFCOUNTER7_LO | (whole register, no named fields) |
| 0x347CC | SQG_PERFCOUNTER7_HI | (whole register, no named fields) |
| 0x34900 | SX_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34904 | SX_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34908 | SX_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3490C | SX_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34910 | SX_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34914 | SX_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34918 | SX_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3491C | SX_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34980 | GCEA_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34984 | GCEA_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34988 | GCEA_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x3498C | GCEA_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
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
| 0x34D20 | TCP_PERFCOUNTER_FILTER | `BUFFER` [0]; `FLAT` [1]; `DIM` [4:2]; `DATA_FORMAT` [11:5]; `NUM_FORMAT` [16:13]; `SW_MODE` [21:17]; `NUM_SAMPLES` [23:22]; `OPCODE_TYPE` [26:24]; `SLC` [27]; `DLC` [28]; `GLC` [29]; `COMPRESSION_ENABLE` [30] |
| 0x34D24 | TCP_PERFCOUNTER_FILTER2 | `REQ_MODE` [2:0] |
| 0x34D28 | TCP_PERFCOUNTER_FILTER_EN | `BUFFER` [0]; `FLAT` [1]; `DIM` [2]; `DATA_FORMAT` [3]; `NUM_FORMAT` [4]; `SW_MODE` [5]; `NUM_SAMPLES` [6]; `OPCODE_TYPE` [7]; `SLC` [8]; `DLC` [9]; `GLC` [10]; `COMPRESSION_ENABLE` [11]; `REQ_MODE` [12] |
| 0x34E00 | GL2C_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34E04 | GL2C_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34E08 | GL2C_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34E0C | GL2C_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34E10 | GL2C_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34E14 | GL2C_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34E18 | GL2C_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34E1C | GL2C_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34E40 | GL2A_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34E44 | GL2A_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34E48 | GL2A_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34E4C | GL2A_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34E50 | GL2A_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34E54 | GL2A_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34E58 | GL2A_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34E5C | GL2A_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34E80 | GL1C_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34E84 | GL1C_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34E88 | GL1C_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34E8C | GL1C_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34E90 | GL1C_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34E94 | GL1C_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34E98 | GL1C_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34E9C | GL1C_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34F00 | CHC_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34F04 | CHC_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34F08 | CHC_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34F0C | CHC_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34F10 | CHC_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34F14 | CHC_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34F18 | CHC_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34F1C | CHC_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x34F20 | CHCG_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x34F24 | CHCG_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x34F28 | CHCG_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x34F2C | CHCG_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x34F30 | CHCG_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x34F34 | CHCG_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x34F38 | CHCG_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x34F3C | CHCG_PERFCOUNTER3_HI | (whole register, no named fields) |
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
| 0x35380 | GCVML2_PERFCOUNTER2_0_LO | (whole register, no named fields) |
| 0x35384 | GCVML2_PERFCOUNTER2_1_LO | (whole register, no named fields) |
| 0x35388 | GCVML2_PERFCOUNTER2_0_HI | (whole register, no named fields) |
| 0x3538C | GCVML2_PERFCOUNTER2_1_HI | (whole register, no named fields) |
| 0x35390 | GCMC_VM_L2_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x35394 | GCMC_VM_L2_PERFCOUNTER_HI | same fields as GCEA_PERFCOUNTER_HI |
| 0x35398 | GCUTCL2_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x3539C | GCUTCL2_PERFCOUNTER_HI | same fields as GCEA_PERFCOUNTER_HI |
| 0x35480 | GCR_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35484 | GCR_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35488 | GCR_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3548C | GCR_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35600 | PA_PH_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35604 | PA_PH_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35608 | PA_PH_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3560C | PA_PH_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35610 | PA_PH_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35614 | PA_PH_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35618 | PA_PH_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3561C | PA_PH_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35620 | PA_PH_PERFCOUNTER4_LO | (whole register, no named fields) |
| 0x35624 | PA_PH_PERFCOUNTER4_HI | (whole register, no named fields) |
| 0x35628 | PA_PH_PERFCOUNTER5_LO | (whole register, no named fields) |
| 0x3562C | PA_PH_PERFCOUNTER5_HI | (whole register, no named fields) |
| 0x35630 | PA_PH_PERFCOUNTER6_LO | (whole register, no named fields) |
| 0x35634 | PA_PH_PERFCOUNTER6_HI | (whole register, no named fields) |
| 0x35638 | PA_PH_PERFCOUNTER7_LO | (whole register, no named fields) |
| 0x3563C | PA_PH_PERFCOUNTER7_HI | (whole register, no named fields) |
| 0x35680 | UTCL1_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35684 | UTCL1_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35688 | UTCL1_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3568C | UTCL1_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35690 | UTCL1_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35694 | UTCL1_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35698 | UTCL1_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3569C | UTCL1_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35700 | GL1A_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35704 | GL1A_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35708 | GL1A_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3570C | GL1A_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35710 | GL1A_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35714 | GL1A_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35718 | GL1A_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3571C | GL1A_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35740 | GL1H_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35744 | GL1H_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35748 | GL1H_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3574C | GL1H_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35750 | GL1H_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35754 | GL1H_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35758 | GL1H_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3575C | GL1H_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35800 | CHA_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x35804 | CHA_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35808 | CHA_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x3580C | CHA_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x35810 | CHA_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35814 | CHA_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35818 | CHA_PERFCOUNTER3_LO | (whole register, no named fields) |
| 0x3581C | CHA_PERFCOUNTER3_HI | (whole register, no named fields) |
| 0x35900 | GUS_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x35904 | GUS_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x35908 | GUS_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x3590C | GUS_PERFCOUNTER_HI | same fields as GCEA_PERFCOUNTER_HI |
| 0x35980 | SDMA0_PERFCNT_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x35984 | SDMA0_PERFCNT_PERFCOUNTER_HI | same fields as GCEA_PERFCOUNTER_HI |
| 0x35988 | SDMA0_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x3598C | SDMA0_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x35990 | SDMA0_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x35994 | SDMA0_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x359B0 | SDMA1_PERFCNT_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x359B4 | SDMA1_PERFCNT_PERFCOUNTER_HI | same fields as GCEA_PERFCOUNTER_HI |
| 0x359B8 | SDMA1_PERFCOUNTER0_LO | (whole register, no named fields) |
| 0x359BC | SDMA1_PERFCOUNTER0_HI | (whole register, no named fields) |
| 0x359C0 | SDMA1_PERFCOUNTER1_LO | (whole register, no named fields) |
| 0x359C4 | SDMA1_PERFCOUNTER1_HI | (whole register, no named fields) |
| 0x36000 | CPG_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `SPM_MODE` [23:20]; `CNTR_MODE` [31:28] |
| 0x36004 | CPG_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `CNTR_MODE3` [27:24]; `CNTR_MODE2` [31:28] |
| 0x36008 | CPG_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `SPM_MODE` [23:20]; `CNTR_MODE1` [27:24]; `CNTR_MODE0` [31:28] |
| 0x3600C | CPC_PERFCOUNTER1_SELECT | same fields as CPG_PERFCOUNTER1_SELECT |
| 0x36010 | CPC_PERFCOUNTER0_SELECT1 | same fields as CPG_PERFCOUNTER0_SELECT1 |
| 0x36014 | CPF_PERFCOUNTER1_SELECT | same fields as CPG_PERFCOUNTER1_SELECT |
| 0x36018 | CPF_PERFCOUNTER0_SELECT1 | same fields as CPG_PERFCOUNTER0_SELECT1 |
| 0x3601C | CPF_PERFCOUNTER0_SELECT | same fields as CPG_PERFCOUNTER0_SELECT |
| 0x36020 | CP_PERFMON_CNTL | `PERFMON_STATE` [3:0] (CP_PERFMON_STATE); `SPM_PERFMON_STATE` [7:4] (SPM_PERFMON_STATE); `PERFMON_ENABLE_MODE` [9:8] (CP_PERFMON_ENABLE_MODE); `PERFMON_SAMPLE_ENABLE` [10] |
| 0x36024 | CPC_PERFCOUNTER0_SELECT | same fields as CPG_PERFCOUNTER0_SELECT |
| 0x36028 | CPF_TC_PERF_COUNTER_WINDOW_SELECT | `INDEX` [2:0]; `ALWAYS` [30]; `ENABLE` [31] |
| 0x3602C | CPG_TC_PERF_COUNTER_WINDOW_SELECT | `INDEX` [4:0]; `ALWAYS` [30]; `ENABLE` [31] |
| 0x36030 | CPF_LATENCY_STATS_SELECT | `INDEX` [3:0]; `CLEAR` [30]; `ENABLE` [31] |
| 0x36034 | CPG_LATENCY_STATS_SELECT | `INDEX` [4:0]; `CLEAR` [30]; `ENABLE` [31] |
| 0x36038 | CPC_LATENCY_STATS_SELECT | same fields as CPF_LATENCY_STATS_SELECT |
| 0x3603C | CPC_TC_PERF_COUNTER_WINDOW_SELECT | same fields as CPG_TC_PERF_COUNTER_WINDOW_SELECT |
| 0x36040 | CP_DRAW_OBJECT | (whole register, no named fields) |
| 0x36044 | CP_DRAW_OBJECT_COUNTER | same fields as PA_SC_P3D_TRAP_SCREEN_OCCURRENCE |
| 0x36048 | CP_DRAW_WINDOW_MASK_HI | (whole register, no named fields) |
| 0x3604C | CP_DRAW_WINDOW_HI | (whole register, no named fields) |
| 0x36050 | CP_DRAW_WINDOW_LO | `MIN` [15:0]; `MAX` [31:16] |
| 0x36054 | CP_DRAW_WINDOW_CNTL | `DISABLE_DRAW_WINDOW_LO_MAX` [0]; `DISABLE_DRAW_WINDOW_LO_MIN` [1]; `DISABLE_DRAW_WINDOW_HI` [2]; `MODE` [8] |
| 0x36100 | GRBM_PERFCOUNTER0_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `TA_BUSY_USER_DEFINED_MASK` [13]; `SX_BUSY_USER_DEFINED_MASK` [14]; `SPI_BUSY_USER_DEFINED_MASK` [16]; `SC_BUSY_USER_DEFINED_MASK` [17]; `PA_BUSY_USER_DEFINED_MASK` [18]; `GRBM_BUSY_USER_DEFINED_MASK` [19]; `DB_BUSY_USER_DEFINED_MASK` [20]; `CB_BUSY_USER_DEFINED_MASK` [21]; `CP_BUSY_USER_DEFINED_MASK` [22]; `GDS_BUSY_USER_DEFINED_MASK` [24]; `BCI_BUSY_USER_DEFINED_MASK` [25]; `RLC_BUSY_USER_DEFINED_MASK` [26]; `TCP_BUSY_USER_DEFINED_MASK` [27]; `GE_BUSY_USER_DEFINED_MASK` [28]; `UTCL2_BUSY_USER_DEFINED_MASK` [29]; `EA_BUSY_USER_DEFINED_MASK` [30]; `RMI_BUSY_USER_DEFINED_MASK` [31] |
| 0x36104 | GRBM_PERFCOUNTER1_SELECT | same fields as GRBM_PERFCOUNTER0_SELECT |
| 0x36108 | GRBM_SE0_PERFCOUNTER_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `TA_BUSY_USER_DEFINED_MASK` [12]; `SX_BUSY_USER_DEFINED_MASK` [13]; `SPI_BUSY_USER_DEFINED_MASK` [15]; `SC_BUSY_USER_DEFINED_MASK` [16]; `DB_BUSY_USER_DEFINED_MASK` [17]; `CB_BUSY_USER_DEFINED_MASK` [18]; `PA_BUSY_USER_DEFINED_MASK` [20]; `BCI_BUSY_USER_DEFINED_MASK` [21]; `RMI_BUSY_USER_DEFINED_MASK` [22]; `UTCL1_BUSY_USER_DEFINED_MASK` [23]; `TCP_BUSY_USER_DEFINED_MASK` [24]; `GL1CC_BUSY_USER_DEFINED_MASK` [25]; `GL1H_BUSY_USER_DEFINED_MASK` [26]; `PC_BUSY_USER_DEFINED_MASK` [27]; `SEDC_BUSY_USER_DEFINED_MASK` [28] |
| 0x3610C | GRBM_SE1_PERFCOUNTER_SELECT | same fields as GRBM_SE0_PERFCOUNTER_SELECT |
| 0x36110 | GRBM_SE2_PERFCOUNTER_SELECT | same fields as GRBM_SE0_PERFCOUNTER_SELECT |
| 0x36114 | GRBM_SE3_PERFCOUNTER_SELECT | same fields as GRBM_SE0_PERFCOUNTER_SELECT |
| 0x36118 | GRBM_SE4_PERFCOUNTER_SELECT | same fields as GRBM_SE0_PERFCOUNTER_SELECT |
| 0x3611C | GRBM_SE5_PERFCOUNTER_SELECT | same fields as GRBM_SE0_PERFCOUNTER_SELECT |
| 0x36120 | GRBM_SE6_PERFCOUNTER_SELECT | same fields as GRBM_SE0_PERFCOUNTER_SELECT |
| 0x36134 | GRBM_PERFCOUNTER0_SELECT_HI | `UTCL1_BUSY_USER_DEFINED_MASK` [1]; `GL2CC_BUSY_USER_DEFINED_MASK` [2]; `SDMA_BUSY_USER_DEFINED_MASK` [3]; `CH_BUSY_USER_DEFINED_MASK` [4]; `PH_BUSY_USER_DEFINED_MASK` [5]; `PMM_BUSY_USER_DEFINED_MASK` [6]; `GUS_BUSY_USER_DEFINED_MASK` [7]; `GL1CC_BUSY_USER_DEFINED_MASK` [8]; `GL1H_BUSY_USER_DEFINED_MASK` [9] |
| 0x36138 | GRBM_PERFCOUNTER1_SELECT_HI | same fields as GRBM_PERFCOUNTER0_SELECT_HI |
| 0x36290 | GE1_PERFCOUNTER0_SELECT | `PERF_SEL0` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE0` [31:28] |
| 0x36294 | GE1_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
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
| 0x36400 | PA_SU_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE` [31:28] |
| 0x36404 | PA_SU_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36408 | PA_SU_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3640C | PA_SU_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36410 | PA_SU_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36414 | PA_SU_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36418 | PA_SU_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3641C | PA_SU_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36500 | PA_SC_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36504 | PA_SC_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36508 | PA_SC_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0] |
| 0x3650C | PA_SC_PERFCOUNTER2_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x36510 | PA_SC_PERFCOUNTER3_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x36514 | PA_SC_PERFCOUNTER4_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x36518 | PA_SC_PERFCOUNTER5_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x3651C | PA_SC_PERFCOUNTER6_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x36520 | PA_SC_PERFCOUNTER7_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x36600 | SPI_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36604 | SPI_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36608 | SPI_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3660C | SPI_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36610 | SPI_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36614 | SPI_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36618 | SPI_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3661C | SPI_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36620 | SPI_PERFCOUNTER4_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x36624 | SPI_PERFCOUNTER5_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x36628 | SPI_PERFCOUNTER_BINS | `BIN0_MIN` [3:0]; `BIN0_MAX` [7:4]; `BIN1_MIN` [11:8]; `BIN1_MAX` [15:12]; `BIN2_MIN` [19:16]; `BIN2_MAX` [23:20]; `BIN3_MIN` [27:24]; `BIN3_MAX` [31:28] |
| 0x36630 | PC_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36634 | PC_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36638 | PC_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3663C | PC_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36640 | PC_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36644 | PC_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36648 | PC_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3664C | PC_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36700 | SQ_PERFCOUNTER0_SELECT | `PERF_SEL` [8:0]; `SPM_MODE` [23:20]; `PERF_MODE` [31:28] |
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
| 0x36740 | SQG_PERFCOUNTER0_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36744 | SQG_PERFCOUNTER1_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36748 | SQG_PERFCOUNTER2_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x3674C | SQG_PERFCOUNTER3_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36750 | SQG_PERFCOUNTER4_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36754 | SQG_PERFCOUNTER5_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36758 | SQG_PERFCOUNTER6_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x3675C | SQG_PERFCOUNTER7_SELECT | same fields as SQ_PERFCOUNTER0_SELECT |
| 0x36760 | SQG_PERFCOUNTER_CTRL | `PS_EN` [0]; `GS_EN` [2] (VGT_STAGES_GS_EN); `HS_EN` [4] (VGT_STAGES_HS_EN); `CS_EN` [6]; `DISABLE_ME0PIPE0_PERF` [14]; `DISABLE_ME0PIPE1_PERF` [15]; `DISABLE_ME1PIPE0_PERF` [16]; `DISABLE_ME1PIPE1_PERF` [17]; `DISABLE_ME1PIPE2_PERF` [18]; `DISABLE_ME1PIPE3_PERF` [19] |
| 0x36768 | SQG_PERFCOUNTER_CTRL2 | `FORCE_EN` [0]; `VMID_EN` [16:1] |
| 0x3676C | SQG_PERF_SAMPLE_FINISH | `STATUS` [6:0] |
| 0x36780 | SQ_PERFCOUNTER_CTRL | same fields as SQG_PERFCOUNTER_CTRL |
| 0x36788 | SQ_PERFCOUNTER_CTRL2 | same fields as SQG_PERFCOUNTER_CTRL2 |
| 0x367A0 | SQ_THREAD_TRACE_BUF0_BASE | (whole register, no named fields) |
| 0x367A4 | SQ_THREAD_TRACE_BUF0_SIZE | `BASE_HI` [3:0]; `SIZE` [29:8] |
| 0x367A8 | SQ_THREAD_TRACE_BUF1_BASE | (whole register, no named fields) |
| 0x367AC | SQ_THREAD_TRACE_BUF1_SIZE | same fields as SQ_THREAD_TRACE_BUF0_SIZE |
| 0x367B0 | SQ_THREAD_TRACE_CTRL | `MODE` [1:0]; `ALL_VMID` [2]; `GL1_PERF_EN` [3]; `INTERRUPT_EN` [4]; `DOUBLE_BUFFER` [5]; `HIWATER` [8:6]; `REG_AT_HWM` [10:9]; `SPI_STALL_EN` [11]; `SQ_STALL_EN` [12]; `UTIL_TIMER` [13]; `WAVESTART_MODE` [15:14]; `RT_FREQ` [17:16]; `SYNC_COUNT_MARKERS` [18]; `SYNC_COUNT_DRAWS` [19]; `LOWATER_OFFSET` [22:20]; `AUTO_FLUSH_PADDING_DIS` [28]; `AUTO_FLUSH_MODE` [29]; `DRAW_EVENT_EN` [31] |
| 0x367B4 | SQ_THREAD_TRACE_MASK | `SIMD_SEL` [1:0]; `WGP_SEL` [7:4]; `SA_SEL` [9]; `WTYPE_INCLUDE` [16:10]; `EXCLUDE_NONDETAIL_SHADERDATA` [17] |
| 0x367B8 | SQ_THREAD_TRACE_TOKEN_MASK | `TOKEN_EXCLUDE` [10:0] (ThreadTraceTokenExclude); `TTRACE_EXEC` [11]; `BOP_EVENTS_TOKEN_INCLUDE` [12]; `REG_INCLUDE` [23:16] (ThreadTraceRegInclude); `INST_EXCLUDE` [25:24]; `REG_EXCLUDE` [28:26]; `REG_DETAIL_ALL` [31] |
| 0x367BC | SQ_THREAD_TRACE_WPTR | `OFFSET` [28:0]; `BUFFER_ID` [31] |
| 0x367D0 | SQ_THREAD_TRACE_STATUS | `FINISH_PENDING` [11:0]; `FINISH_DONE` [23:12]; `WRITE_ERROR` [24]; `BUSY` [25]; `OWNER_VMID` [31:28] |
| 0x367D4 | SQ_THREAD_TRACE_STATUS2 | `BUF0_FULL` [0]; `BUF1_FULL` [1]; `PACKET_LOST_BUF_NO_LOCKDOWN` [4]; `BUF_ISSUE_STATUS` [12:8]; `BUF_ISSUE` [13]; `WRITE_BUF_FULL` [14] |
| 0x367D8 | SQ_THREAD_TRACE_GFX_DRAW_CNTR | (whole register, no named fields) |
| 0x367DC | SQ_THREAD_TRACE_GFX_MARKER_CNTR | (whole register, no named fields) |
| 0x367E0 | SQ_THREAD_TRACE_HP3D_DRAW_CNTR | (whole register, no named fields) |
| 0x367E4 | SQ_THREAD_TRACE_HP3D_MARKER_CNTR | (whole register, no named fields) |
| 0x367E8 | SQ_THREAD_TRACE_DROPPED_CNTR | (whole register, no named fields) |
| 0x36800 | GCEA_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36804 | GCEA_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36808 | GCEA_PERFCOUNTER2_MODE | `COMPARE_MODE0` [1:0]; `COMPARE_MODE1` [3:2]; `COMPARE_MODE2` [5:4]; `COMPARE_MODE3` [7:6]; `COMPARE_VALUE0` [11:8]; `COMPARE_VALUE1` [15:12]; `COMPARE_VALUE2` [19:16]; `COMPARE_VALUE3` [23:20] |
| 0x3680C | GCEA_PERFCOUNTER0_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x36810 | GCEA_PERFCOUNTER1_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x36814 | GCEA_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `START_TRIGGER` [15:8]; `STOP_TRIGGER` [23:16]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |
| 0x36900 | SX_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36904 | SX_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36908 | SX_PERFCOUNTER2_SELECT | `PERF_SEL` [9:0]; `CNTR_MODE` [23:20]; `PERF_MODE` [31:28] |
| 0x3690C | SX_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36910 | SX_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36914 | SX_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36A00 | GDS_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36A04 | GDS_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36A08 | GDS_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36A0C | GDS_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36A10 | GDS_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36A14 | GDS_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36A18 | GDS_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36A1C | GDS_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36B00 | TA_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36B04 | TA_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36B08 | TA_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36C00 | TD_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36C04 | TD_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36C08 | TD_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36D00 | TCP_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36D04 | TCP_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36D08 | TCP_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36D0C | TCP_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x36D10 | TCP_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36D14 | TCP_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36E00 | GL2C_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E04 | GL2C_PERFCOUNTER0_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE2` [27:24]; `PERF_MODE3` [31:28] |
| 0x36E08 | GL2C_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E0C | GL2C_PERFCOUNTER1_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E10 | GL2C_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36E14 | GL2C_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36E40 | GL2A_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E44 | GL2A_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E48 | GL2A_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E4C | GL2A_PERFCOUNTER1_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E50 | GL2A_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36E54 | GL2A_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36E80 | GL1C_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36E84 | GL1C_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36E88 | GL1C_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36E8C | GL1C_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36E90 | GL1C_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36F00 | CHC_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36F04 | CHC_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36F08 | CHC_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36F0C | CHC_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36F10 | CHC_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36F18 | CHCG_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x36F1C | CHCG_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x36F20 | CHCG_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36F24 | CHCG_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x36F28 | CHCG_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x37000 | CB_PERFCOUNTER_FILTER | `OP_FILTER_ENABLE` [0]; `OP_FILTER_SEL` [3:1] (CBPerfOpFilterSel); `FORMAT_FILTER_ENABLE` [4]; `FORMAT_FILTER_SEL` [9:5]; `CLEAR_FILTER_ENABLE` [10]; `CLEAR_FILTER_SEL` [11] (CBPerfClearFilterSel); `MRT_FILTER_ENABLE` [12]; `MRT_FILTER_SEL` [15:13]; `NUM_SAMPLES_FILTER_ENABLE` [17]; `NUM_SAMPLES_FILTER_SEL` [20:18]; `NUM_FRAGMENTS_FILTER_ENABLE` [21]; `NUM_FRAGMENTS_FILTER_SEL` [23:22] |
| 0x37004 | CB_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37008 | CB_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3700C | CB_PERFCOUNTER1_SELECT | `PERF_SEL` [9:0]; `PERF_MODE` [31:28] |
| 0x37010 | CB_PERFCOUNTER2_SELECT | same fields as CB_PERFCOUNTER1_SELECT |
| 0x37014 | CB_PERFCOUNTER3_SELECT | same fields as CB_PERFCOUNTER1_SELECT |
| 0x37100 | DB_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37104 | DB_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37108 | DB_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3710C | DB_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37110 | DB_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37118 | DB_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37200 | RLC_SPM_PERFMON_CNTL | `RESERVED1` [11:0]; `PERFMON_RING_MODE` [13:12]; `DISABLE_GFXCLOCK_COUNT` [14]; `RESERVED` [15]; `PERFMON_SAMPLE_INTERVAL` [31:16] |
| 0x37204 | RLC_SPM_PERFMON_RING_BASE_LO | (whole register, no named fields) |
| 0x37208 | RLC_SPM_PERFMON_RING_BASE_HI | `RING_BASE_HI` [15:0]; `RESERVED` [31:16] |
| 0x3720C | RLC_SPM_PERFMON_RING_SIZE | (whole register, no named fields) |
| 0x37210 | RLC_SPM_RING_WRPTR | `RESERVED` [4:0]; `PERFMON_RING_WRPTR` [31:5] |
| 0x37214 | RLC_SPM_RING_RDPTR | (whole register, no named fields) |
| 0x37218 | RLC_SPM_SEGMENT_THRESHOLD | `NUM_SEGMENT_THRESHOLD` [7:0]; `RESERVED` [31:8] |
| 0x3721C | RLC_SPM_PERFMON_SEGMENT_SIZE | `TOTAL_NUM_SEGMENT` [15:0]; `GLOBAL_NUM_SEGMENT` [23:16]; `SE_NUM_SEGMENT` [31:24] |
| 0x37220 | RLC_SPM_GLOBAL_MUXSEL_ADDR | `ADDR` [11:0] |
| 0x37224 | RLC_SPM_GLOBAL_MUXSEL_DATA | `SEL0` [15:0]; `SEL1` [31:16] |
| 0x37228 | RLC_SPM_SE_MUXSEL_ADDR | same fields as RLC_SPM_GLOBAL_MUXSEL_ADDR |
| 0x3722C | RLC_SPM_SE_MUXSEL_DATA | same fields as RLC_SPM_GLOBAL_MUXSEL_DATA |
| 0x37248 | RLC_SPM_ACCUM_DATARAM_ADDR | `addr` [6:0]; `RESERVED` [31:7] |
| 0x3724C | RLC_SPM_ACCUM_DATARAM_DATA | (whole register, no named fields) |
| 0x37250 | RLC_SPM_ACCUM_SWA_DATARAM_ADDR | same fields as RLC_SPM_ACCUM_DATARAM_ADDR |
| 0x37254 | RLC_SPM_ACCUM_SWA_DATARAM_DATA | (whole register, no named fields) |
| 0x37258 | RLC_SPM_ACCUM_CTRLRAM_ADDR | `addr` [10:0]; `RESERVED` [31:11] |
| 0x3725C | RLC_SPM_ACCUM_CTRLRAM_DATA | `data` [7:0]; `RESERVED` [31:8] |
| 0x37260 | RLC_SPM_ACCUM_CTRLRAM_ADDR_OFFSET | `global_offset` [7:0]; `spmwithaccum_se_offset` [15:8]; `spmwithaccum_global_offset` [23:16]; `RESERVED` [31:24] |
| 0x37264 | RLC_SPM_ACCUM_STATUS | `NumbSamplesCompleted` [7:0]; `AccumDone` [8]; `SpmDone` [9]; `AccumOverflow` [10]; `AccumArmed` [11]; `SequenceInProgress` [12]; `FinalSequenceInProgress` [13]; `AllFifosEmpty` [14]; `FSMIsIdle` [15]; `SwaAccumDone` [16]; `SwaSpmDone` [17]; `SwaAccumOverflow` [18]; `SwaAccumArmed` [19]; `AllSegsDone` [20]; `RearmSwaPending` [21]; `RearmSppPending` [22]; `MultiSampleAborted` [23]; `RESERVED` [31:24] |
| 0x37268 | RLC_SPM_ACCUM_CTRL | `StrobeResetPerfMonitors` [0]; `StrobeStartAccumulation` [1]; `StrobeRearmAccum` [2]; `StrobeResetSpmBlock` [3]; `StrobeStartSpm` [7:4]; `StrobeRearmSwaAccum` [8]; `StrobeStartSwa` [9]; `StrobePerfmonSampleWires` [10]; `RESERVED` [31:11] |
| 0x3726C | RLC_SPM_ACCUM_MODE | `EnableAccum` [0]; `EnableSpmWithAccumMode` [1]; `EnableSPPMode` [2]; `AutoResetPerfmonDisable` [3]; `AutoAccumEn` [5]; `SwaAutoAccumEn` [6]; `AutoSpmEn` [7]; `SwaAutoSpmEn` [8]; `Globals_LoadOverride` [9]; `Globals_SwaLoadOverride` [10]; `SE0_LoadOverride` [11]; `SE0_SwaLoadOverride` [12]; `SE1_LoadOverride` [13]; `SE1_SwaLoadOverride` [14]; `SE2_LoadOverride` [15]; `SE2_SwaLoadOverride` [16]; `SE3_LoadOverride` [17]; `SE3_SwaLoadOverride` [18]; `SE4_LoadOverride` [19]; `SE4_SwaLoadOverride` [20]; `SE5_LoadOverride` [21]; `SE5_SwaLoadOverride` [22] |
| 0x37270 | RLC_SPM_ACCUM_THRESHOLD | `Threshold` [15:0] |
| 0x37274 | RLC_SPM_ACCUM_SAMPLES_REQUESTED | `SamplesRequested` [7:0] |
| 0x37278 | RLC_SPM_ACCUM_DATARAM_WRCOUNT | `DataRamWrCount` [18:0]; `RESERVED` [31:19] |
| 0x3727C | RLC_SPM_ACCUM_DATARAM_32BITCNTRS_REGIONS | `spp_addr_region` [7:0]; `swa_addr_region` [15:8]; `RESERVED` [31:16] |
| 0x37288 | RLC_SPM_PAUSE | `PAUSE` [0]; `PAUSED` [1] |
| 0x3728C | RLC_SPM_STATUS | `CTL_BUSY` [0]; `RSPM_REG_BUSY` [1]; `SPM_RSPM_BUSY` [2]; `SPM_RSPM_IO_BUSY` [3]; `SE_RSPM_IO_BUSY` [11:4]; `ACCUM_BUSY` [15]; `FSM_MASTER_STATE` [19:16]; `FSM_MEMORY_STATE` [23:20]; `CTL_REQ_STATE` [25:24]; `CTL_RET_STATE` [26] |
| 0x37290 | RLC_SPM_GFXCLOCK_LOWCOUNT | (whole register, no named fields) |
| 0x37294 | RLC_SPM_GFXCLOCK_HIGHCOUNT | (whole register, no named fields) |
| 0x372B4 | RLC_SPM_MODE | `MODE` [0] |
| 0x372B8 | RLC_SPM_RSPM_REQ_DATA_LO | (whole register, no named fields) |
| 0x372BC | RLC_SPM_RSPM_REQ_DATA_HI | `DATA` [11:0] |
| 0x372C0 | RLC_SPM_RSPM_REQ_OP | `OP` [3:0] |
| 0x372C4 | RLC_SPM_RSPM_RET_DATA | (whole register, no named fields) |
| 0x372C8 | RLC_SPM_RSPM_RET_OP | `OP` [3:0]; `VALID` [8] |
| 0x372CC | RLC_SPM_SE_RSPM_REQ_DATA_LO | (whole register, no named fields) |
| 0x372D0 | RLC_SPM_SE_RSPM_REQ_DATA_HI | same fields as RLC_SPM_RSPM_REQ_DATA_HI |
| 0x372D4 | RLC_SPM_SE_RSPM_REQ_OP | same fields as RLC_SPM_RSPM_REQ_OP |
| 0x372D8 | RLC_SPM_SE_RSPM_RET_DATA | (whole register, no named fields) |
| 0x372DC | RLC_SPM_SE_RSPM_RET_OP | same fields as RLC_SPM_RSPM_RET_OP |
| 0x372E0 | RLC_SPM_RSPM_CMD | `CMD` [3:0] |
| 0x372E4 | RLC_SPM_RSPM_CMD_ACK | `SE0_ACK` [0]; `SE1_ACK` [1]; `SE2_ACK` [2]; `SE3_ACK` [3]; `SE4_ACK` [4]; `SE5_ACK` [5]; `SE6_ACK` [6]; `SE7_ACK` [7]; `SPM_ACK` [8] |
| 0x372FC | RLC_SPM_SPARE | (whole register, no named fields) |
| 0x37300 | RLC_PERFMON_CNTL | `PERFMON_STATE` [2:0] (CP_PERFMON_STATE); `PERFMON_SAMPLE_ENABLE` [10] |
| 0x37304 | RLC_PERFCOUNTER0_SELECT | `PERFCOUNTER_SELECT` [7:0] |
| 0x37308 | RLC_PERFCOUNTER1_SELECT | same fields as RLC_PERFCOUNTER0_SELECT |
| 0x3730C | RLC_GPU_IOV_PERF_CNT_CNTL | `ENABLE` [0]; `MODE_SELECT` [1]; `RESET` [2]; `RESERVED` [31:3] |
| 0x37310 | RLC_GPU_IOV_PERF_CNT_WR_ADDR | `VFID` [3:0]; `CNT_ID` [5:4]; `RESERVED` [31:6] |
| 0x37314 | RLC_GPU_IOV_PERF_CNT_WR_DATA | (whole register, no named fields) |
| 0x37318 | RLC_GPU_IOV_PERF_CNT_RD_ADDR | same fields as RLC_GPU_IOV_PERF_CNT_WR_ADDR |
| 0x3731C | RLC_GPU_IOV_PERF_CNT_RD_DATA | (whole register, no named fields) |
| 0x37400 | RMI_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37404 | RMI_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37408 | RMI_PERFCOUNTER1_SELECT | same fields as CB_PERFCOUNTER1_SELECT |
| 0x3740C | RMI_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37410 | RMI_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37414 | RMI_PERFCOUNTER3_SELECT | same fields as CB_PERFCOUNTER1_SELECT |
| 0x37418 | RMI_PERF_COUNTER_CNTL | `TRANS_BASED_PERF_EN_SEL` [1:0]; `EVENT_BASED_PERF_EN_SEL` [3:2]; `TC_PERF_EN_SEL` [5:4]; `PERF_EVENT_WINDOW_MASK0` [7:6]; `PERF_EVENT_WINDOW_MASK1` [9:8]; `PERF_COUNTER_CID` [13:10]; `PERF_COUNTER_VMID` [18:14]; `PERF_COUNTER_BURST_LENGTH_THRESHOLD` [24:19]; `PERF_SOFT_RESET` [25]; `PERF_CNTR_SPM_SEL` [26] |
| 0x37480 | GCVML2_PERFCOUNTER2_0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37484 | GCVML2_PERFCOUNTER2_1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37488 | GCVML2_PERFCOUNTER2_0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x3748C | GCVML2_PERFCOUNTER2_1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37490 | GCVML2_PERFCOUNTER2_0_MODE | same fields as GCEA_PERFCOUNTER2_MODE |
| 0x37494 | GCVML2_PERFCOUNTER2_1_MODE | same fields as GCEA_PERFCOUNTER2_MODE |
| 0x374C0 | GCMC_VM_L2_PERFCOUNTER0_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374C4 | GCMC_VM_L2_PERFCOUNTER1_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374C8 | GCMC_VM_L2_PERFCOUNTER2_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374CC | GCMC_VM_L2_PERFCOUNTER3_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374D0 | GCMC_VM_L2_PERFCOUNTER4_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374D4 | GCMC_VM_L2_PERFCOUNTER5_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374D8 | GCMC_VM_L2_PERFCOUNTER6_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374DC | GCMC_VM_L2_PERFCOUNTER7_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374E0 | GCMC_VM_L2_PERFCOUNTER_RSLT_CNTL | same fields as GCEA_PERFCOUNTER_RSLT_CNTL |
| 0x374E4 | GCUTCL2_PERFCOUNTER0_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374E8 | GCUTCL2_PERFCOUNTER1_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374EC | GCUTCL2_PERFCOUNTER2_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374F0 | GCUTCL2_PERFCOUNTER3_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x374F4 | GCUTCL2_PERFCOUNTER_RSLT_CNTL | same fields as GCEA_PERFCOUNTER_RSLT_CNTL |
| 0x37580 | GCR_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37584 | GCR_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37588 | GCR_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x37600 | PA_PH_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37604 | PA_PH_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37608 | PA_PH_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3760C | PA_PH_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37610 | PA_PH_PERFCOUNTER3_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37614 | PA_PH_PERFCOUNTER4_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x37618 | PA_PH_PERFCOUNTER5_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x3761C | PA_PH_PERFCOUNTER6_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x37620 | PA_PH_PERFCOUNTER7_SELECT | same fields as PA_SC_PERFCOUNTER1_SELECT |
| 0x37640 | PA_PH_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37644 | PA_PH_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37648 | PA_PH_PERFCOUNTER3_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37680 | UTCL1_PERFCOUNTER0_SELECT | `PERF_SEL` [9:0]; `COUNTER_MODE` [31:28] |
| 0x37684 | UTCL1_PERFCOUNTER1_SELECT | same fields as UTCL1_PERFCOUNTER0_SELECT |
| 0x37688 | UTCL1_PERFCOUNTER2_SELECT | same fields as UTCL1_PERFCOUNTER0_SELECT |
| 0x3768C | UTCL1_PERFCOUNTER3_SELECT | same fields as UTCL1_PERFCOUNTER0_SELECT |
| 0x37700 | GL1A_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37704 | GL1A_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37708 | GL1A_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x3770C | GL1A_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x37710 | GL1A_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x37740 | GL1H_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37744 | GL1H_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37748 | GL1H_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x3774C | GL1H_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x37750 | GL1H_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x37780 | CHA_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37784 | CHA_PERFCOUNTER0_SELECT1 | same fields as GL2C_PERFCOUNTER0_SELECT1 |
| 0x37788 | CHA_PERFCOUNTER1_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x3778C | CHA_PERFCOUNTER2_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x37790 | CHA_PERFCOUNTER3_SELECT | same fields as SX_PERFCOUNTER2_SELECT |
| 0x37800 | GUS_PERFCOUNTER2_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37804 | GUS_PERFCOUNTER2_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37808 | GUS_PERFCOUNTER2_MODE | same fields as GCEA_PERFCOUNTER2_MODE |
| 0x3780C | GUS_PERFCOUNTER0_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x37810 | GUS_PERFCOUNTER1_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x37814 | GUS_PERFCOUNTER_RSLT_CNTL | same fields as GCEA_PERFCOUNTER_RSLT_CNTL |
| 0x37880 | SDMA0_PERFCNT_PERFCOUNTER0_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x37884 | SDMA0_PERFCNT_PERFCOUNTER1_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x37888 | SDMA0_PERFCNT_PERFCOUNTER_RSLT_CNTL | same fields as GCEA_PERFCOUNTER_RSLT_CNTL |
| 0x3788C | SDMA0_PERFCNT_MISC_CNTL | `CMD_OP` [15:0] |
| 0x37890 | SDMA0_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x37894 | SDMA0_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x37898 | SDMA0_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x3789C | SDMA0_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x378B0 | SDMA1_PERFCNT_PERFCOUNTER0_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x378B4 | SDMA1_PERFCNT_PERFCOUNTER1_CFG | same fields as GCEA_PERFCOUNTER0_CFG |
| 0x378B8 | SDMA1_PERFCNT_PERFCOUNTER_RSLT_CNTL | same fields as GCEA_PERFCOUNTER_RSLT_CNTL |
| 0x378BC | SDMA1_PERFCNT_MISC_CNTL | same fields as SDMA0_PERFCNT_MISC_CNTL |
| 0x378C0 | SDMA1_PERFCOUNTER0_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x378C4 | SDMA1_PERFCOUNTER0_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |
| 0x378C8 | SDMA1_PERFCOUNTER1_SELECT | same fields as PA_SU_PERFCOUNTER0_SELECT |
| 0x378CC | SDMA1_PERFCOUNTER1_SELECT1 | same fields as GE1_PERFCOUNTER0_SELECT1 |

## Resource descriptor words (GFX11 and GFX11.5)

These are not MMIO registers: they are the 32-bit words of buffer, image and sampler descriptors that shaders load from memory.
The "offset" is the database key only (word index = (offset - 0x8F00) / 4 for buffers and images, (offset - 0x8F30) / 4 for samplers).

| Offset | Register | Fields |
|---|---|---|
| 0x08F00 | SQ_BUF_RSRC_WORD0 | (whole register, no named fields) |
| 0x08F04 | SQ_BUF_RSRC_WORD1 | `BASE_ADDRESS_HI` [15:0]; `STRIDE` [29:16]; `SWIZZLE_ENABLE` [31:30] |
| 0x08F08 | SQ_BUF_RSRC_WORD2 | (whole register, no named fields) |
| 0x08F0C | SQ_BUF_RSRC_WORD3 | `DST_SEL_X` [2:0]; `DST_SEL_Y` [5:3]; `DST_SEL_Z` [8:6]; `DST_SEL_W` [11:9]; `FORMAT` [17:12] (GFX11_FORMAT); `INDEX_STRIDE` [22:21]; `ADD_TID_ENABLE` [23]; `LLC_NOALLOC` [27:26]; `OOB_SELECT` [29:28] (SQ_BUF_RSRC_WORD3__OOB_SELECT); `TYPE` [31:30] |
| 0x08F30 | SQ_IMG_SAMP_WORD0 | `CLAMP_X` [2:0]; `CLAMP_Y` [5:3]; `CLAMP_Z` [8:6]; `MAX_ANISO_RATIO` [11:9]; `DEPTH_COMPARE_FUNC` [14:12]; `FORCE_UNNORMALIZED` [15]; `ANISO_THRESHOLD` [18:16]; `MC_COORD_TRUNC` [19]; `FORCE_DEGAMMA` [20]; `ANISO_BIAS` [26:21]; `TRUNC_COORD` [27]; `DISABLE_CUBE_WRAP` [28]; `FILTER_MODE` [30:29]; `SKIP_DEGAMMA` [31] |
| 0x08F34 | SQ_IMG_SAMP_WORD1 | `MIN_LOD` [11:0]; `MAX_LOD` [23:12]; `PERF_MIP` [27:24]; `PERF_Z` [31:28] |
| 0x08F38 | SQ_IMG_SAMP_WORD2 | `LOD_BIAS` [13:0]; `LOD_BIAS_SEC` [19:14]; `XY_MAG_FILTER` [21:20]; `XY_MIN_FILTER` [23:22]; `Z_FILTER` [25:24]; `MIP_FILTER` [27:26]; `ANISO_OVERRIDE` [29]; `BLEND_PRT` [30] |
| 0x08F3C | SQ_IMG_SAMP_WORD3 | `BORDER_COLOR_PTR` [29:18]; `BORDER_COLOR_TYPE` [31:30] |
| 0x0A000 | SQ_IMG_RSRC_WORD0 | (whole register, no named fields) |
| 0x0A004 | SQ_IMG_RSRC_WORD1 | `BASE_ADDRESS_HI` [7:0]; `LLC_NOALLOC` [14:13]; `BIG_PAGE` [15]; `MAX_MIP` [19:16]; `FORMAT` [27:20] (GFX11_FORMAT); `WIDTH_LO` [31:30] |
| 0x0A008 | SQ_IMG_RSRC_WORD2 | `WIDTH_HI` [11:0]; `HEIGHT` [27:14] |
| 0x0A00C | SQ_IMG_RSRC_WORD3 | `DST_SEL_X` [2:0]; `DST_SEL_Y` [5:3]; `DST_SEL_Z` [8:6]; `DST_SEL_W` [11:9]; `BASE_LEVEL` [15:12]; `LAST_LEVEL` [19:16]; `SW_MODE` [24:20]; `BC_SWIZZLE` [27:25] (SQ_IMG_RSRC_WORD3__BC_SWIZZLE); `TYPE` [31:28] |
| 0x0A010 | SQ_IMG_RSRC_WORD4 | `DEPTH` [12:0]; `PITCH_MSB` [13]; `BASE_ARRAY` [28:16] |
| 0x0A014 | SQ_IMG_RSRC_WORD5 | `ARRAY_PITCH` [3:0]; `MIN_LOD_WARN` [19:8]; `PERF_MOD` [22:20]; `CORNER_SAMPLES` [23]; `PRT_DEFAULT` [26]; `MIN_LOD_LO` [31:27] |
| 0x0A018 | SQ_IMG_RSRC_WORD6 | `MIN_LOD_HI` [6:0]; `ITERATE_256` [10]; `SAMPLE_PATTERN_OFFSET` [14:11]; `MAX_UNCOMPRESSED_BLOCK_SIZE` [16:15]; `MAX_COMPRESSED_BLOCK_SIZE` [18:17]; `META_PIPE_ALIGNED` [19]; `WRITE_COMPRESS_ENABLE` [20]; `COMPRESSION_EN` [21]; `ALPHA_IS_ON_MSB` [22]; `COLOR_TRANSFORM` [23]; `META_DATA_ADDRESS_LO` [31:24] |
| 0x0A01C | SQ_IMG_RSRC_WORD7 | (whole register, no named fields) |

## GFX11.5 differences: registers only in GFX11.5

| Offset | Register | Fields |
|---|---|---|
| 0x009B8 | SQ_WAVE_TTMP2 | (whole register, no named fields) |
| 0x0A0B0 | GCVM_L2_PROTECTION_FAULT_STATUS | `MORE_FAULTS` [0]; `WALKER_ERROR` [3:1]; `PERMISSION_FAULTS` [7:4]; `MAPPING_ERROR` [8]; `CID` [17:9]; `RW` [18]; `ATOMIC` [19]; `VMID` [23:20]; `VF` [24]; `VFID` [28:25]; `PRT` [29]; `FED` [30] |
| 0x28060 | DB_SPI_VRS_CENTER_LOCATION | `CENTER_X_OFFSET_1X1` [3:0]; `CENTER_Y_OFFSET_1X1` [7:4]; `CENTER_X_OFFSET_2X1` [11:8]; `CENTER_Y_OFFSET_2X1` [15:12]; `CENTER_X_OFFSET_1X2` [19:16]; `CENTER_Y_OFFSET_1X2` [23:20]; `CENTER_X_OFFSET_2X2` [27:24]; `CENTER_Y_OFFSET_2X2` [31:28] |
| 0x286DC | SPI_BARYC_SSAA_CNTL | `CENTER_SSAA_MODE` [0]; `CENTROID_SSAA_MODE` [1] |
| 0x28C58 | PA_SC_BINNER_OUTPUT_TIMEOUT_CNTL | `THRESHOLD` [15:0] |
| 0x30248 | CP_IB1_OFFSET | `IB1_OFFSET` [19:0] |
| 0x30250 | CP_IB1_PREAMBLE_BEGIN | `IB1_PREAMBLE_BEGIN` [19:0] |
| 0x30254 | CP_IB1_PREAMBLE_END | `IB1_PREAMBLE_END` [19:0] |
| 0x30300 | CP_IB1_CMD_BUFSZ | `IB1_CMD_REQSZ` [19:0] |
| 0x30330 | CP_IB1_BASE_LO | `IB1_BASE_LO` [31:2] |
| 0x30334 | CP_IB1_BASE_HI | `IB1_BASE_HI` [15:0] |
| 0x30338 | CP_IB1_BUFSZ | `IB1_BUFSZ` [19:0] |
| 0x3098C | GE_VRS_RATE | `RATE_X` [1:0]; `RATE_Y` [5:4] |
| 0x353D0 | GC_ATC_L2_PERFCOUNTER2_LO | (whole register, no named fields) |
| 0x353D4 | GC_ATC_L2_PERFCOUNTER2_HI | (whole register, no named fields) |
| 0x353E0 | GC_ATC_L2_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x353E4 | GC_ATC_L2_PERFCOUNTER_HI | `COUNTER_HI` [15:0]; `COMPARE_VALUE` [31:16] |
| 0x353E8 | GCL2TLB_PERFCOUNTER_LO | (whole register, no named fields) |
| 0x353EC | GCL2TLB_PERFCOUNTER_HI | same fields as GC_ATC_L2_PERFCOUNTER_HI |
| 0x37500 | GC_ATC_L2_PERFCOUNTER2_SELECT | `PERF_SEL0` [9:0]; `PERF_SEL1` [19:10]; `CNTR_MODE` [23:20]; `PERF_MODE1` [27:24]; `PERF_MODE0` [31:28] |
| 0x37504 | GC_ATC_L2_PERFCOUNTER2_SELECT1 | `PERF_SEL2` [9:0]; `PERF_SEL3` [19:10]; `PERF_MODE3` [27:24]; `PERF_MODE2` [31:28] |
| 0x37508 | GC_ATC_L2_PERFCOUNTER2_MODE | `COMPARE_MODE0` [1:0]; `COMPARE_MODE1` [3:2]; `COMPARE_MODE2` [5:4]; `COMPARE_MODE3` [7:6]; `COMPARE_VALUE0` [11:8]; `COMPARE_VALUE1` [15:12]; `COMPARE_VALUE2` [19:16]; `COMPARE_VALUE3` [23:20] |
| 0x37510 | GC_ATC_L2_PERFCOUNTER0_CFG | `PERF_SEL` [7:0]; `PERF_SEL_END` [15:8]; `PERF_MODE` [27:24]; `ENABLE` [28]; `CLEAR` [29] |
| 0x37514 | GC_ATC_L2_PERFCOUNTER1_CFG | same fields as GC_ATC_L2_PERFCOUNTER0_CFG |
| 0x37518 | GC_ATC_L2_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |
| 0x37528 | GCL2TLB_PERFCOUNTER0_CFG | same fields as GC_ATC_L2_PERFCOUNTER0_CFG |
| 0x3752C | GCL2TLB_PERFCOUNTER1_CFG | same fields as GC_ATC_L2_PERFCOUNTER0_CFG |
| 0x37530 | GCL2TLB_PERFCOUNTER2_CFG | same fields as GC_ATC_L2_PERFCOUNTER0_CFG |
| 0x37534 | GCL2TLB_PERFCOUNTER3_CFG | same fields as GC_ATC_L2_PERFCOUNTER0_CFG |
| 0x37538 | GCL2TLB_PERFCOUNTER_RSLT_CNTL | same fields as GC_ATC_L2_PERFCOUNTER_RSLT_CNTL |

## GFX11.5 differences: registers of GFX11 that GFX11.5 does not have

| Offset | Register |
|---|---|
| 0x08018 | GRBM_STATUS_SE1 |
| 0x08038 | GRBM_STATUS_SE2 |
| 0x0803C | GRBM_STATUS_SE3 |
| 0x08040 | GRBM_STATUS_SE4 |
| 0x08044 | GRBM_STATUS_SE5 |
| 0x08230 | CP_CPC_PRIV_VIOLATION_ADDR |
| 0x0A0A0 | GCVM_L2_PROTECTION_FAULT_STATUS |
| 0x34124 | GRBM_SE2_PERFCOUNTER_LO |
| 0x34128 | GRBM_SE2_PERFCOUNTER_HI |
| 0x3412C | GRBM_SE3_PERFCOUNTER_LO |
| 0x34130 | GRBM_SE3_PERFCOUNTER_HI |
| 0x34134 | GRBM_SE4_PERFCOUNTER_LO |
| 0x34138 | GRBM_SE4_PERFCOUNTER_HI |
| 0x3413C | GRBM_SE5_PERFCOUNTER_LO |
| 0x34140 | GRBM_SE5_PERFCOUNTER_HI |
| 0x34144 | GRBM_SE6_PERFCOUNTER_LO |
| 0x34148 | GRBM_SE6_PERFCOUNTER_HI |
| 0x34F20 | CHCG_PERFCOUNTER0_LO |
| 0x34F24 | CHCG_PERFCOUNTER0_HI |
| 0x34F28 | CHCG_PERFCOUNTER1_LO |
| 0x34F2C | CHCG_PERFCOUNTER1_HI |
| 0x34F30 | CHCG_PERFCOUNTER2_LO |
| 0x34F34 | CHCG_PERFCOUNTER2_HI |
| 0x34F38 | CHCG_PERFCOUNTER3_LO |
| 0x34F3C | CHCG_PERFCOUNTER3_HI |
| 0x35900 | GUS_PERFCOUNTER2_LO |
| 0x35904 | GUS_PERFCOUNTER2_HI |
| 0x35908 | GUS_PERFCOUNTER_LO |
| 0x3590C | GUS_PERFCOUNTER_HI |
| 0x359B0 | SDMA1_PERFCNT_PERFCOUNTER_LO |
| 0x359B4 | SDMA1_PERFCNT_PERFCOUNTER_HI |
| 0x359B8 | SDMA1_PERFCOUNTER0_LO |
| 0x359BC | SDMA1_PERFCOUNTER0_HI |
| 0x359C0 | SDMA1_PERFCOUNTER1_LO |
| 0x359C4 | SDMA1_PERFCOUNTER1_HI |
| 0x36110 | GRBM_SE2_PERFCOUNTER_SELECT |
| 0x36114 | GRBM_SE3_PERFCOUNTER_SELECT |
| 0x36118 | GRBM_SE4_PERFCOUNTER_SELECT |
| 0x3611C | GRBM_SE5_PERFCOUNTER_SELECT |
| 0x36120 | GRBM_SE6_PERFCOUNTER_SELECT |
| 0x36F18 | CHCG_PERFCOUNTER0_SELECT |
| 0x36F1C | CHCG_PERFCOUNTER0_SELECT1 |
| 0x36F20 | CHCG_PERFCOUNTER1_SELECT |
| 0x36F24 | CHCG_PERFCOUNTER2_SELECT |
| 0x36F28 | CHCG_PERFCOUNTER3_SELECT |
| 0x3730C | RLC_GPU_IOV_PERF_CNT_CNTL |
| 0x37310 | RLC_GPU_IOV_PERF_CNT_WR_ADDR |
| 0x37314 | RLC_GPU_IOV_PERF_CNT_WR_DATA |
| 0x37318 | RLC_GPU_IOV_PERF_CNT_RD_ADDR |
| 0x3731C | RLC_GPU_IOV_PERF_CNT_RD_DATA |
| 0x37800 | GUS_PERFCOUNTER2_SELECT |
| 0x37804 | GUS_PERFCOUNTER2_SELECT1 |
| 0x37808 | GUS_PERFCOUNTER2_MODE |
| 0x3780C | GUS_PERFCOUNTER0_CFG |
| 0x37810 | GUS_PERFCOUNTER1_CFG |
| 0x37814 | GUS_PERFCOUNTER_RSLT_CNTL |
| 0x378B0 | SDMA1_PERFCNT_PERFCOUNTER0_CFG |
| 0x378B4 | SDMA1_PERFCNT_PERFCOUNTER1_CFG |
| 0x378B8 | SDMA1_PERFCNT_PERFCOUNTER_RSLT_CNTL |
| 0x378BC | SDMA1_PERFCNT_MISC_CNTL |
| 0x378C0 | SDMA1_PERFCOUNTER0_SELECT |
| 0x378C4 | SDMA1_PERFCOUNTER0_SELECT1 |
| 0x378C8 | SDMA1_PERFCOUNTER1_SELECT |
| 0x378CC | SDMA1_PERFCOUNTER1_SELECT1 |

## GFX11.5 differences: registers whose fields differ

| Offset | Register | GFX11.5 fields |
|---|---|---|
| 0x08008 | GRBM_STATUS2 | `ME0PIPE1_CMDFIFO_AVAIL` [3:0]; `ME0PIPE1_CF_RQ_PENDING` [4]; `ME0PIPE1_PF_RQ_PENDING` [5]; `ME1PIPE0_RQ_PENDING` [6]; `ME1PIPE1_RQ_PENDING` [7]; `ME1PIPE2_RQ_PENDING` [8]; `ME1PIPE3_RQ_PENDING` [9]; `RLC_RQ_PENDING` [14]; `UTCL2_BUSY` [15]; `EA_BUSY` [16]; `RMI_BUSY` [17]; `UTCL2_RQ_PENDING` [18]; `SDMA_SCH_RQ_PENDING` [19]; `EA_LINK_BUSY` [20]; `SDMA_BUSY` [21]; `SDMA0_RQ_PENDING` [22]; `RLC_BUSY` [26]; `TCP_BUSY` [27]; `CPF_BUSY` [28]; `CPC_BUSY` [29]; `CPG_BUSY` [30]; `CPAXI_BUSY` [31] |
| 0x08014 | GRBM_STATUS_SE0 | `DB_CLEAN` [1]; `CB_CLEAN` [2]; `UTCL1_BUSY` [3]; `TCP_BUSY` [4]; `GL1CC_BUSY` [5]; `GL1H_BUSY` [6]; `PC_BUSY` [7]; `RMI_BUSY` [21]; `BCI_BUSY` [22]; `PA_BUSY` [24]; `TA_BUSY` [25]; `SX_BUSY` [26]; `SPI_BUSY` [27]; `SC_BUSY` [29]; `DB_BUSY` [30]; `CB_BUSY` [31] |
| 0x0801C | GRBM_STATUS3 | `GRBM_RLC_INTR_CREDIT_PENDING` [5]; `GRBM_CPF_INTR_CREDIT_PENDING` [7]; `MESPIPE0_RQ_PENDING` [8]; `MESPIPE1_RQ_PENDING` [9]; `PH_BUSY` [13]; `CH_BUSY` [14]; `GL2CC_BUSY` [15]; `GL1CC_BUSY` [16]; `PC_BUSY` [26]; `GL1H_BUSY` [27]; `GUS_LINK_BUSY` [28]; `GUS_BUSY` [29]; `UTCL1_BUSY` [30]; `PMM_BUSY` [31] |
| 0x28830 | PA_SU_SMALL_PRIM_FILTER_CNTL | `SMALL_PRIM_FILTER_ENABLE` [0]; `TRIANGLE_FILTER_DISABLE` [1]; `LINE_FILTER_DISABLE` [2]; `POINT_FILTER_DISABLE` [3]; `RECTANGLE_FILTER_DISABLE` [4]; `SC_1XMSAA_COMPATIBLE_DISABLE` [6] |
| 0x28B6C | VGT_TF_PARAM | `TYPE` [1:0] (VGT_TESS_TYPE); `PARTITIONING` [4:2] (VGT_TESS_PARTITION); `TOPOLOGY` [7:5] (VGT_TESS_TOPOLOGY); `RESERVED_REDUC_AXIS` [8]; `NOT_USED` [9]; `NUM_DS_WAVES_PER_SIMD` [13:10]; `DISABLE_DONUTS` [14]; `RDREQ_POLICY` [16:15] (VGT_RDREQ_POLICY); `DISTRIBUTION_MODE` [18:17] (VGT_DIST_MODE); `DETECT_ONE` [19] (VGT_DETECT_ONE); `DETECT_ZERO` [20] (VGT_DETECT_ZERO); `MTYPE` [25:23] |
| 0x28C54 | PA_SC_BINNER_CNTL_2 | `BIN_SIZE_X_MULT_BY_1P5X` [0]; `BIN_SIZE_Y_MULT_BY_1P5X` [1]; `ENABLE_LIGHT_VOLUME_RENDERING_OPTIMIZATION` [2]; `DUAL_LIGHT_SHAFT_IN_DRAW` [3]; `RESERVED_LIGHT_SHAFT_DRAW_CALL_LIMIT` [6:4]; `CONTEXT_DONE_EVENTS_PER_BIN` [10:7]; `ZPP_ENABLED` [11]; `ZPP_OPTIMIZATION_ENABLED` [12]; `ZPP_AREA_THRESHOLD` [20:13]; `DISABLE_NOPCEXPORT_BREAKBATCH_CONDITION` [21]; `SBB_ENABLE` [22]; `ENABLE_PING_PONG_BIN_ORDER` [23]; `PING_PONG_BIN_ORDER_FLIP` [25:24]; `LIGHT_SHAFT_DRAW_CALL_LIMIT` [30:26] |
| 0x30800 | GRBM_GFX_INDEX | `INSTANCE_INDEX` [6:0]; `SA_INDEX` [15:8]; `SE_INDEX` [23:16]; `SA_BROADCAST_WRITES` [29]; `INSTANCE_BROADCAST_WRITES` [30]; `SE_BROADCAST_WRITES` [31] |
| 0x36108 | GRBM_SE0_PERFCOUNTER_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `TA_BUSY_USER_DEFINED_MASK` [12]; `SX_BUSY_USER_DEFINED_MASK` [13]; `SPI_BUSY_USER_DEFINED_MASK` [15]; `SC_BUSY_USER_DEFINED_MASK` [16]; `DB_BUSY_USER_DEFINED_MASK` [17]; `CB_BUSY_USER_DEFINED_MASK` [18]; `PA_BUSY_USER_DEFINED_MASK` [20]; `BCI_BUSY_USER_DEFINED_MASK` [21]; `RMI_BUSY_USER_DEFINED_MASK` [22]; `UTCL1_BUSY_USER_DEFINED_MASK` [23]; `TCP_BUSY_USER_DEFINED_MASK` [24]; `GL1CC_BUSY_USER_DEFINED_MASK` [25]; `GL1H_BUSY_USER_DEFINED_MASK` [26]; `PC_BUSY_USER_DEFINED_MASK` [27] |
| 0x3610C | GRBM_SE1_PERFCOUNTER_SELECT | `PERF_SEL` [5:0]; `DB_CLEAN_USER_DEFINED_MASK` [10]; `CB_CLEAN_USER_DEFINED_MASK` [11]; `TA_BUSY_USER_DEFINED_MASK` [12]; `SX_BUSY_USER_DEFINED_MASK` [13]; `SPI_BUSY_USER_DEFINED_MASK` [15]; `SC_BUSY_USER_DEFINED_MASK` [16]; `DB_BUSY_USER_DEFINED_MASK` [17]; `CB_BUSY_USER_DEFINED_MASK` [18]; `PA_BUSY_USER_DEFINED_MASK` [20]; `BCI_BUSY_USER_DEFINED_MASK` [21]; `RMI_BUSY_USER_DEFINED_MASK` [22]; `UTCL1_BUSY_USER_DEFINED_MASK` [23]; `TCP_BUSY_USER_DEFINED_MASK` [24]; `GL1CC_BUSY_USER_DEFINED_MASK` [25]; `GL1H_BUSY_USER_DEFINED_MASK` [26]; `PC_BUSY_USER_DEFINED_MASK` [27] |
| 0x36814 | GCEA_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |
| 0x37258 | RLC_SPM_ACCUM_CTRLRAM_ADDR | `addr` [8:0]; `RESERVED` [31:9] |
| 0x3726C | RLC_SPM_ACCUM_MODE | `EnableAccum` [0]; `EnableSpmWithAccumMode` [1]; `EnableSPPMode` [2]; `AutoResetPerfmonDisable` [3]; `AutoAccumEn` [5]; `SwaAutoAccumEn` [6]; `AutoSpmEn` [7]; `SwaAutoSpmEn` [8]; `Globals_LoadOverride` [9]; `Globals_SwaLoadOverride` [10]; `SE0_LoadOverride` [11]; `SE0_SwaLoadOverride` [12] |
| 0x374E0 | GCMC_VM_L2_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |
| 0x374F4 | GCUTCL2_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |
| 0x37888 | SDMA0_PERFCNT_PERFCOUNTER_RSLT_CNTL | `PERF_COUNTER_SELECT` [3:0]; `ENABLE_ANY` [24]; `CLEAR_ALL` [25]; `STOP_ALL_ON_SATURATE` [26] |

## Enumerations

Values are decimal unless written with 0x. Enumerations of GFX11.5 that differ are listed after the GFX11 ones.

| Enumeration | Values |
|---|---|
| BinMapMode | 0 = BIN_MAP_MODE_NONE; 1 = BIN_MAP_MODE_RTA_INDEX; 2 = BIN_MAP_MODE_POPS |
| BinSizeExtend | 0 = BIN_SIZE_32_PIXELS; 1 = BIN_SIZE_64_PIXELS; 2 = BIN_SIZE_128_PIXELS; 3 = BIN_SIZE_256_PIXELS; 4 = BIN_SIZE_512_PIXELS |
| BinningMode | 0 = BINNING_ALLOWED; 1 = FORCE_BINNING_ON; 2 = BINNING_ONE_PRIM_PER_BATCH; 3 = BINNING_DISABLED |
| BlendOp | 0 = BLEND_ZERO; 1 = BLEND_ONE; 2 = BLEND_SRC_COLOR; 3 = BLEND_ONE_MINUS_SRC_COLOR; 4 = BLEND_SRC_ALPHA; 5 = BLEND_ONE_MINUS_SRC_ALPHA; 6 = BLEND_DST_ALPHA; 7 = BLEND_ONE_MINUS_DST_ALPHA; 8 = BLEND_DST_COLOR; 9 = BLEND_ONE_MINUS_DST_COLOR; 10 = BLEND_SRC_ALPHA_SATURATE; 11 = BLEND_CONSTANT_COLOR; 12 = BLEND_ONE_MINUS_CONSTANT_COLOR; 13 = BLEND_SRC1_COLOR; 14 = BLEND_INV_SRC1_COLOR; 15 = BLEND_SRC1_ALPHA; 16 = BLEND_INV_SRC1_ALPHA; 17 = BLEND_CONSTANT_ALPHA; 18 = BLEND_ONE_MINUS_CONSTANT_ALPHA |
| BlendOpt | 0 = FORCE_OPT_AUTO; 1 = FORCE_OPT_DISABLE; 2 = FORCE_OPT_ENABLE_IF_SRC_A_0; 3 = FORCE_OPT_ENABLE_IF_SRC_RGB_0; 4 = FORCE_OPT_ENABLE_IF_SRC_ARGB_0; 5 = FORCE_OPT_ENABLE_IF_SRC_A_1; 6 = FORCE_OPT_ENABLE_IF_SRC_RGB_1; 7 = FORCE_OPT_ENABLE_IF_SRC_ARGB_1 |
| CBMode | 0 = CB_DISABLE; 1 = CB_NORMAL; 2 = CB_ELIMINATE_FAST_CLEAR; 3 = CB_DCC_DECOMPRESS; 4 = CB_RESERVED |
| CBPerfClearFilterSel | 0 = CB_PERF_CLEAR_FILTER_SEL_NONCLEAR; 1 = CB_PERF_CLEAR_FILTER_SEL_CLEAR |
| CBPerfOpFilterSel | 0 = CB_PERF_OP_FILTER_SEL_WRITE_ONLY; 1 = CB_PERF_OP_FILTER_SEL_NEEDS_DESTINATION; 2 = CB_PERF_OP_FILTER_SEL_RESOLVE; 3 = CB_PERF_OP_FILTER_SEL_DECOMPRESS; 4 = CB_PERF_OP_FILTER_SEL_FMASK_DECOMPRESS; 5 = CB_PERF_OP_FILTER_SEL_ELIMINATE_FAST_CLEAR |
| CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE | 0 = MAX_BLOCK_SIZE_64B; 1 = MAX_BLOCK_SIZE_128B; 2 = MAX_BLOCK_SIZE_256B |
| CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE | 0 = MIN_BLOCK_SIZE_32B; 1 = MIN_BLOCK_SIZE_64B |
| CLIP_RULE | 1 = OUT; 2 = IN_0; 4 = IN_1; 8 = IN_10; 16 = IN_2; 32 = IN_20; 64 = IN_21; 128 = IN_210; 256 = IN_3; 512 = IN_30; 1024 = IN_31; 2048 = IN_310; 4096 = IN_32; 8192 = IN_320; 16384 = IN_321; 32768 = IN_3210 |
| CP_PERFMON_ENABLE_MODE | 0 = CP_PERFMON_ENABLE_MODE_ALWAYS_COUNT; 1 = CP_PERFMON_ENABLE_MODE_RESERVED_1; 2 = CP_PERFMON_ENABLE_MODE_COUNT_CONTEXT_TRUE; 3 = CP_PERFMON_ENABLE_MODE_COUNT_CONTEXT_FALSE |
| CP_PERFMON_STATE | 0 = CP_PERFMON_STATE_DISABLE_AND_RESET; 1 = CP_PERFMON_STATE_START_COUNTING; 2 = CP_PERFMON_STATE_STOP_COUNTING; 3 = CP_PERFMON_STATE_RESERVED_3; 4 = CP_PERFMON_STATE_DISABLE_AND_RESET_PHANTOM; 5 = CP_PERFMON_STATE_COUNT_AND_DUMP_PHANTOM |
| ColorFormat | 0 = COLOR_INVALID; 1 = COLOR_8; 2 = COLOR_16; 3 = COLOR_8_8; 4 = COLOR_32; 5 = COLOR_16_16; 6 = COLOR_10_11_11; 7 = COLOR_11_11_10; 8 = COLOR_10_10_10_2; 9 = COLOR_2_10_10_10; 10 = COLOR_8_8_8_8; 11 = COLOR_32_32; 12 = COLOR_16_16_16_16; 14 = COLOR_32_32_32_32; 16 = COLOR_5_6_5; 17 = COLOR_1_5_5_5; 18 = COLOR_5_5_5_1; 19 = COLOR_4_4_4_4; 20 = COLOR_8_24; 21 = COLOR_24_8; 22 = COLOR_X24_8_32_FLOAT; 24 = COLOR_5_9_9_9 |
| CombFunc | 0 = COMB_DST_PLUS_SRC; 1 = COMB_SRC_MINUS_DST; 2 = COMB_MIN_DST_SRC; 3 = COMB_MAX_DST_SRC; 4 = COMB_DST_MINUS_SRC |
| CompareFrag | 0 = FRAG_NEVER; 1 = FRAG_LESS; 2 = FRAG_EQUAL; 3 = FRAG_LEQUAL; 4 = FRAG_GREATER; 5 = FRAG_NOTEQUAL; 6 = FRAG_GEQUAL; 7 = FRAG_ALWAYS |
| ConservativeZExport | 0 = EXPORT_ANY_Z; 1 = EXPORT_LESS_THAN_Z; 2 = EXPORT_GREATER_THAN_Z; 3 = EXPORT_RESERVED |
| CovToShaderSel | 0 = INPUT_COVERAGE; 1 = INPUT_INNER_COVERAGE; 2 = INPUT_DEPTH_COVERAGE; 3 = RAW |
| DbPRTFaultBehavior | 0 = FAULT_ZERO; 1 = FAULT_ONE; 2 = FAULT_FAIL; 3 = FAULT_PASS |
| DbPSLControl | 0 = PSLC_AUTO; 1 = PSLC_ON_HANG_ONLY; 2 = PSLC_ASAP; 3 = PSLC_COUNTDOWN |
| EXCP_EN | 1 = INVALID; 2 = INPUT_DENORMAL; 4 = DIVIDE_BY_ZERO; 8 = OVERFLOW; 16 = UNDERFLOW; 32 = INEXACT; 64 = INT_DIVIDE_BY_ZERO; 128 = ADDRESS_WATCH; 256 = MEMORY_VIOLATION |
| FLOAT_MODE | 3 = FP_32_ROUND_TOWARDS_ZERO; 12 = FP_16_64_ROUND_TOWARDS_ZERO; 48 = FP_32_DENORMS; 192 = FP_16_64_DENORMS |
| ForceControl | 0 = FORCE_OFF; 1 = FORCE_ENABLE; 2 = FORCE_DISABLE; 3 = FORCE_RESERVED |
| GFX11_FORMAT | 0 = GFX11_FORMAT_INVALID; 1 = GFX11_FORMAT_8_UNORM; 2 = GFX11_FORMAT_8_SNORM; 3 = GFX11_FORMAT_8_USCALED; 4 = GFX11_FORMAT_8_SSCALED; 5 = GFX11_FORMAT_8_UINT; 6 = GFX11_FORMAT_8_SINT; 7 = GFX11_FORMAT_16_UNORM; 8 = GFX11_FORMAT_16_SNORM; 9 = GFX11_FORMAT_16_USCALED; 10 = GFX11_FORMAT_16_SSCALED; 11 = GFX11_FORMAT_16_UINT; 12 = GFX11_FORMAT_16_SINT; 13 = GFX11_FORMAT_16_FLOAT; 14 = GFX11_FORMAT_8_8_UNORM; 15 = GFX11_FORMAT_8_8_SNORM; 16 = GFX11_FORMAT_8_8_USCALED; 17 = GFX11_FORMAT_8_8_SSCALED; 18 = GFX11_FORMAT_8_8_UINT; 19 = GFX11_FORMAT_8_8_SINT; 20 = GFX11_FORMAT_32_UINT; 21 = GFX11_FORMAT_32_SINT; 22 = GFX11_FORMAT_32_FLOAT; 23 = GFX11_FORMAT_16_16_UNORM; 24 = GFX11_FORMAT_16_16_SNORM; 25 = GFX11_FORMAT_16_16_USCALED; 26 = GFX11_FORMAT_16_16_SSCALED; 27 = GFX11_FORMAT_16_16_UINT; 28 = GFX11_FORMAT_16_16_SINT; 29 = GFX11_FORMAT_16_16_FLOAT; 30 = GFX11_FORMAT_10_11_11_FLOAT; 31 = GFX11_FORMAT_11_11_10_FLOAT; 32 = GFX11_FORMAT_10_10_10_2_UNORM; 33 = GFX11_FORMAT_10_10_10_2_SNORM; 34 = GFX11_FORMAT_10_10_10_2_UINT; 35 = GFX11_FORMAT_10_10_10_2_SINT; 36 = GFX11_FORMAT_2_10_10_10_UNORM; 37 = GFX11_FORMAT_2_10_10_10_SNORM; 38 = GFX11_FORMAT_2_10_10_10_USCALED; 39 = GFX11_FORMAT_2_10_10_10_SSCALED; 40 = GFX11_FORMAT_2_10_10_10_UINT; 41 = GFX11_FORMAT_2_10_10_10_SINT; 42 = GFX11_FORMAT_8_8_8_8_UNORM; 43 = GFX11_FORMAT_8_8_8_8_SNORM; 44 = GFX11_FORMAT_8_8_8_8_USCALED; 45 = GFX11_FORMAT_8_8_8_8_SSCALED; 46 = GFX11_FORMAT_8_8_8_8_UINT; 47 = GFX11_FORMAT_8_8_8_8_SINT; 48 = GFX11_FORMAT_32_32_UINT; 49 = GFX11_FORMAT_32_32_SINT; 50 = GFX11_FORMAT_32_32_FLOAT; 51 = GFX11_FORMAT_16_16_16_16_UNORM; 52 = GFX11_FORMAT_16_16_16_16_SNORM; 53 = GFX11_FORMAT_16_16_16_16_USCALED; 54 = GFX11_FORMAT_16_16_16_16_SSCALED; 55 = GFX11_FORMAT_16_16_16_16_UINT; 56 = GFX11_FORMAT_16_16_16_16_SINT; 57 = GFX11_FORMAT_16_16_16_16_FLOAT; 58 = GFX11_FORMAT_32_32_32_UINT; 59 = GFX11_FORMAT_32_32_32_SINT; 60 = GFX11_FORMAT_32_32_32_FLOAT; 61 = GFX11_FORMAT_32_32_32_32_UINT; 62 = GFX11_FORMAT_32_32_32_32_SINT; 63 = GFX11_FORMAT_32_32_32_32_FLOAT; 64 = GFX11_FORMAT_8_SRGB; 65 = GFX11_FORMAT_8_8_SRGB; 66 = GFX11_FORMAT_8_8_8_8_SRGB; 67 = GFX11_FORMAT_5_9_9_9_FLOAT; 68 = GFX11_FORMAT_5_6_5_UNORM; 69 = GFX11_FORMAT_1_5_5_5_UNORM; 70 = GFX11_FORMAT_5_5_5_1_UNORM; 71 = GFX11_FORMAT_4_4_4_4_UNORM; 72 = GFX11_FORMAT_4_4_UNORM; 73 = GFX11_FORMAT_1_UNORM; 74 = GFX11_FORMAT_1_REVERSED_UNORM; 75 = GFX11_FORMAT_32_FLOAT_CLAMP; 76 = GFX11_FORMAT_8_24_UNORM; 77 = GFX11_FORMAT_8_24_UINT; 78 = GFX11_FORMAT_24_8_UNORM; 79 = GFX11_FORMAT_24_8_UINT; 80 = GFX11_FORMAT_X24_8_32_UINT; 81 = GFX11_FORMAT_X24_8_32_FLOAT; 82 = GFX11_FORMAT_GB_GR_UNORM; 83 = GFX11_FORMAT_GB_GR_SNORM; 84 = GFX11_FORMAT_GB_GR_UINT; 85 = GFX11_FORMAT_GB_GR_SRGB; 86 = GFX11_FORMAT_BG_RG_UNORM; 87 = GFX11_FORMAT_BG_RG_SNORM; 88 = GFX11_FORMAT_BG_RG_UINT; 89 = GFX11_FORMAT_BG_RG_SRGB; 90 = GFX11_FORMAT_MM_10_IN_16_UNORM; 91 = GFX11_FORMAT_MM_10_IN_16_UINT; 92 = GFX11_FORMAT_MM_10_IN_16_16_UNORM; 93 = GFX11_FORMAT_MM_10_IN_16_16_UINT; 94 = GFX11_FORMAT_MM_10_IN_16_16_16_16_UNORM ; 95 = GFX11_FORMAT_MM_10_IN_16_16_16_16_UINT; 109 = GFX11_FORMAT_BC1_UNORM; 110 = GFX11_FORMAT_BC1_SRGB; 111 = GFX11_FORMAT_BC2_UNORM; 112 = GFX11_FORMAT_BC2_SRGB; 113 = GFX11_FORMAT_BC3_UNORM; 114 = GFX11_FORMAT_BC3_SRGB; 115 = GFX11_FORMAT_BC4_UNORM; 116 = GFX11_FORMAT_BC4_SNORM; 117 = GFX11_FORMAT_BC5_UNORM; 118 = GFX11_FORMAT_BC5_SNORM; 119 = GFX11_FORMAT_BC6_UFLOAT; 120 = GFX11_FORMAT_BC6_SFLOAT; 121 = GFX11_FORMAT_BC7_UNORM; 122 = GFX11_FORMAT_BC7_SRGB; 205 = GFX11_FORMAT_YCBCR_UNORM; 206 = GFX11_FORMAT_YCBCR_SRGB; 207 = GFX11_FORMAT_MM_8_UNORM; 208 = GFX11_FORMAT_MM_8_UINT; 209 = GFX11_FORMAT_MM_8_8_UNORM; 210 = GFX11_FORMAT_MM_8_8_UINT; 211 = GFX11_FORMAT_MM_8_8_8_8_UNORM; 212 = GFX11_FORMAT_MM_8_8_8_8_UINT; 213 = GFX11_FORMAT_MM_VYUY8_UNORM; 214 = GFX11_FORMAT_MM_VYUY8_UINT; 215 = GFX11_FORMAT_MM_10_11_11_UNORM; 216 = GFX11_FORMAT_MM_10_11_11_UINT; 217 = GFX11_FORMAT_MM_2_10_10_10_UNORM; 218 = GFX11_FORMAT_MM_2_10_10_10_UINT; 219 = GFX11_FORMAT_MM_16_16_16_16_UNORM; 220 = GFX11_FORMAT_MM_16_16_16_16_UINT; 221 = GFX11_FORMAT_MM_12_IN_16_UNORM; 222 = GFX11_FORMAT_MM_12_IN_16_UINT; 223 = GFX11_FORMAT_MM_12_IN_16_16_UNORM; 224 = GFX11_FORMAT_MM_12_IN_16_16_UINT; 225 = GFX11_FORMAT_MM_12_IN_16_16_16_16_UNORM; 226 = GFX11_FORMAT_MM_12_IN_16_16_16_16_UINT; 227 = GFX11_FORMAT_6E4_FLOAT; 228 = GFX11_FORMAT_7E3_FLOAT |
| OreoMode | 0 = OMODE_BLEND; 1 = OMODE_O_THEN_B; 2 = OMODE_P_THEN_O_THEN_B; 3 = OMODE_RESERVED_3 |
| PA_SU_SC_MODE_CNTL__POLYMODE_FRONT_PTYPE | 0 = X_DRAW_POINTS; 1 = X_DRAW_LINES; 2 = X_DRAW_TRIANGLES |
| PA_SU_SC_MODE_CNTL__POLY_MODE | 0 = X_DISABLE_POLY_MODE; 1 = X_DUAL_MODE |
| PA_SU_VTX_CNTL__ROUND_MODE | 0 = X_TRUNCATE; 1 = X_ROUND; 2 = X_ROUND_TO_EVEN; 3 = X_ROUND_TO_ODD |
| PkrMap | 0 = RASTER_CONFIG_PKR_MAP_0; 1 = RASTER_CONFIG_PKR_MAP_1; 2 = RASTER_CONFIG_PKR_MAP_2; 3 = RASTER_CONFIG_PKR_MAP_3 |
| PkrXsel | 0 = RASTER_CONFIG_PKR_XSEL_0; 1 = RASTER_CONFIG_PKR_XSEL_1; 2 = RASTER_CONFIG_PKR_XSEL_2; 3 = RASTER_CONFIG_PKR_XSEL_3 |
| PkrXsel2 | 0 = RASTER_CONFIG_PKR_XSEL2_0; 1 = RASTER_CONFIG_PKR_XSEL2_1; 2 = RASTER_CONFIG_PKR_XSEL2_2; 3 = RASTER_CONFIG_PKR_XSEL2_3 |
| PkrYsel | 0 = RASTER_CONFIG_PKR_YSEL_0; 1 = RASTER_CONFIG_PKR_YSEL_1; 2 = RASTER_CONFIG_PKR_YSEL_2; 3 = RASTER_CONFIG_PKR_YSEL_3 |
| QUANT_MODE | 0 = X_16_8_FIXED_POINT_1_16TH; 1 = X_16_8_FIXED_POINT_1_8TH; 2 = X_16_8_FIXED_POINT_1_4TH; 3 = X_16_8_FIXED_POINT_1_2; 4 = X_16_8_FIXED_POINT_1; 5 = X_16_8_FIXED_POINT_1_256TH; 6 = X_14_10_FIXED_POINT_1_1024TH; 7 = X_12_12_FIXED_POINT_1_4096TH |
| ROP3 | 0 = ROP3_CLEAR; 5 = X_0X05; 10 = X_0X0A; 15 = X_0X0F; 17 = ROP3_NOR; 34 = ROP3_AND_INVERTED; 51 = ROP3_COPY_INVERTED; 68 = ROP3_AND_REVERSE; 80 = X_0X50; 85 = ROP3_INVERT; 90 = X_0X5A; 95 = X_0X5F; 102 = ROP3_XOR; 119 = ROP3_NAND; 136 = ROP3_AND; 153 = ROP3_EQUIVALENT; 160 = X_0XA0; 165 = X_0XA5; 170 = ROP3_NO_OP; 175 = X_0XAF; 187 = ROP3_OR_INVERTED; 204 = ROP3_COPY; 221 = ROP3_OR_REVERSE; 238 = ROP3_OR; 240 = X_0XF0; 245 = X_0XF5; 250 = X_0XFA; 255 = ROP3_SET |
| RbMap | 0 = RASTER_CONFIG_RB_MAP_0; 1 = RASTER_CONFIG_RB_MAP_1; 2 = RASTER_CONFIG_RB_MAP_2; 3 = RASTER_CONFIG_RB_MAP_3 |
| RbXsel | 0 = RASTER_CONFIG_RB_XSEL_0; 1 = RASTER_CONFIG_RB_XSEL_1 |
| RbXsel2 | 0 = RASTER_CONFIG_RB_XSEL2_0; 1 = RASTER_CONFIG_RB_XSEL2_1; 2 = RASTER_CONFIG_RB_XSEL2_2; 3 = RASTER_CONFIG_RB_XSEL2_3 |
| RbYsel | 0 = RASTER_CONFIG_RB_YSEL_0; 1 = RASTER_CONFIG_RB_YSEL_1 |
| ReadPolicy | 0 = CACHE_LRU_RD; 1 = CACHE_STREAM_RD; 2 = CACHE_NOA; 3 = RESERVED_RDPOLICY |
| SPI_PNT_SPRITE_OVERRIDE | 0 = SPI_PNT_SPRITE_SEL_0; 1 = SPI_PNT_SPRITE_SEL_1; 2 = SPI_PNT_SPRITE_SEL_S; 3 = SPI_PNT_SPRITE_SEL_T; 4 = SPI_PNT_SPRITE_SEL_NONE |
| SPI_SHADER_EX_FORMAT | 0 = SPI_SHADER_ZERO; 1 = SPI_SHADER_32_R; 2 = SPI_SHADER_32_GR; 3 = SPI_SHADER_32_AR; 4 = SPI_SHADER_FP16_ABGR; 5 = SPI_SHADER_UNORM16_ABGR; 6 = SPI_SHADER_SNORM16_ABGR; 7 = SPI_SHADER_UINT16_ABGR; 8 = SPI_SHADER_SINT16_ABGR; 9 = SPI_SHADER_32_ABGR |
| SPI_SHADER_FORMAT | 0 = SPI_SHADER_NONE; 1 = SPI_SHADER_1COMP; 2 = SPI_SHADER_2COMP; 3 = SPI_SHADER_4COMPRESS; 4 = SPI_SHADER_4COMP |
| SPM_PERFMON_STATE | 0 = STRM_PERFMON_STATE_DISABLE_AND_RESET; 1 = STRM_PERFMON_STATE_START_COUNTING; 2 = STRM_PERFMON_STATE_STOP_COUNTING; 3 = STRM_PERFMON_STATE_RESERVED_3; 4 = STRM_PERFMON_STATE_DISABLE_AND_RESET_PHANTOM; 5 = STRM_PERFMON_STATE_COUNT_AND_DUMP_PHANTOM |
| SQ_BUF_RSRC_WORD3__OOB_SELECT | 0 = OOB_SELECT_STRUCTURED_WITH_OFFSET; 1 = OOB_SELECT_STRUCTURED; 2 = OOB_SELECT_DISABLED; 3 = OOB_SELECT_RAW |
| SQ_IMG_RSRC_WORD3__BC_SWIZZLE | 0 = BC_SWIZZLE_XYZW; 1 = BC_SWIZZLE_XWYZ; 2 = BC_SWIZZLE_WZYX; 3 = BC_SWIZZLE_WXYZ; 4 = BC_SWIZZLE_ZYXW; 5 = BC_SWIZZLE_YXWZ |
| SX_BLEND_OPT | 0 = BLEND_OPT_PRESERVE_NONE_IGNORE_ALL; 1 = BLEND_OPT_PRESERVE_ALL_IGNORE_NONE; 2 = BLEND_OPT_PRESERVE_C1_IGNORE_C0; 3 = BLEND_OPT_PRESERVE_C0_IGNORE_C1; 4 = BLEND_OPT_PRESERVE_A1_IGNORE_A0; 5 = BLEND_OPT_PRESERVE_A0_IGNORE_A1; 6 = BLEND_OPT_PRESERVE_NONE_IGNORE_A0; 7 = BLEND_OPT_PRESERVE_NONE_IGNORE_NONE |
| SX_BLEND_OPT_EPSILON__MRT0_EPSILON | 0 = EXACT; 2 = 10BIT_FORMAT_0_5; 3 = 10BIT_FORMAT_0_75; 6 = 8BIT_FORMAT_0_5; 7 = 8BIT_FORMAT_0_75; 10 = 6BIT_FORMAT_0_5; 11 = 6BIT_FORMAT_0_75; 12 = 5BIT_FORMAT_0_5; 13 = 5BIT_FORMAT_0_75; 14 = 4BIT_FORMAT_0_5; 15 = 4BIT_FORMAT_0_75 |
| SX_DOWNCONVERT_FORMAT | 0 = SX_RT_EXPORT_NO_CONVERSION; 1 = SX_RT_EXPORT_32_R; 2 = SX_RT_EXPORT_32_A; 3 = SX_RT_EXPORT_10_11_11; 4 = SX_RT_EXPORT_2_10_10_10; 5 = SX_RT_EXPORT_8_8_8_8; 6 = SX_RT_EXPORT_5_6_5; 7 = SX_RT_EXPORT_1_5_5_5; 8 = SX_RT_EXPORT_4_4_4_4; 9 = SX_RT_EXPORT_16_16_GR; 10 = SX_RT_EXPORT_16_16_AR; 11 = SX_RT_EXPORT_9_9_9_E5; 12 = SX_RT_EXPORT_2_10_10_10_7E3; 13 = SX_RT_EXPORT_2_10_10_10_6E4 |
| SX_OPT_COMB_FCN | 0 = OPT_COMB_NONE; 1 = OPT_COMB_ADD; 2 = OPT_COMB_SUBTRACT; 3 = OPT_COMB_MIN; 4 = OPT_COMB_MAX; 5 = OPT_COMB_REVSUBTRACT; 6 = OPT_COMB_BLEND_DISABLED; 7 = OPT_COMB_SAFE_ADD |
| ScMap | 0 = RASTER_CONFIG_SC_MAP_0; 1 = RASTER_CONFIG_SC_MAP_1; 2 = RASTER_CONFIG_SC_MAP_2; 3 = RASTER_CONFIG_SC_MAP_3 |
| ScUncertaintyRegionMode | 0 = SC_HALF_LSB; 1 = SC_LSB_ONE_SIDED; 2 = SC_LSB_TWO_SIDED |
| ScXsel | 0 = RASTER_CONFIG_SC_XSEL_8_WIDE_TILE; 1 = RASTER_CONFIG_SC_XSEL_16_WIDE_TILE; 2 = RASTER_CONFIG_SC_XSEL_32_WIDE_TILE; 3 = RASTER_CONFIG_SC_XSEL_64_WIDE_TILE |
| ScYsel | 0 = RASTER_CONFIG_SC_YSEL_8_WIDE_TILE; 1 = RASTER_CONFIG_SC_YSEL_16_WIDE_TILE; 2 = RASTER_CONFIG_SC_YSEL_32_WIDE_TILE; 3 = RASTER_CONFIG_SC_YSEL_64_WIDE_TILE |
| SeMap | 0 = RASTER_CONFIG_SE_MAP_0; 1 = RASTER_CONFIG_SE_MAP_1; 2 = RASTER_CONFIG_SE_MAP_2; 3 = RASTER_CONFIG_SE_MAP_3 |
| SePairMap | 0 = RASTER_CONFIG_SE_PAIR_MAP_0; 1 = RASTER_CONFIG_SE_PAIR_MAP_1; 2 = RASTER_CONFIG_SE_PAIR_MAP_2; 3 = RASTER_CONFIG_SE_PAIR_MAP_3 |
| SePairXsel | 0 = RASTER_CONFIG_SE_PAIR_XSEL_8_WIDE_TILE; 1 = RASTER_CONFIG_SE_PAIR_XSEL_16_WIDE_TILE; 2 = RASTER_CONFIG_SE_PAIR_XSEL_32_WIDE_TILE; 3 = RASTER_CONFIG_SE_PAIR_XSEL_64_WIDE_TILE |
| SePairYsel | 0 = RASTER_CONFIG_SE_PAIR_YSEL_8_WIDE_TILE; 1 = RASTER_CONFIG_SE_PAIR_YSEL_16_WIDE_TILE; 2 = RASTER_CONFIG_SE_PAIR_YSEL_32_WIDE_TILE; 3 = RASTER_CONFIG_SE_PAIR_YSEL_64_WIDE_TILE |
| SeXsel | 0 = RASTER_CONFIG_SE_XSEL_8_WIDE_TILE; 1 = RASTER_CONFIG_SE_XSEL_16_WIDE_TILE; 2 = RASTER_CONFIG_SE_XSEL_32_WIDE_TILE; 3 = RASTER_CONFIG_SE_XSEL_64_WIDE_TILE |
| SeYsel | 0 = RASTER_CONFIG_SE_YSEL_8_WIDE_TILE; 1 = RASTER_CONFIG_SE_YSEL_16_WIDE_TILE; 2 = RASTER_CONFIG_SE_YSEL_32_WIDE_TILE; 3 = RASTER_CONFIG_SE_YSEL_64_WIDE_TILE |
| StencilFormat | 0 = STENCIL_INVALID; 1 = STENCIL_8 |
| StencilOp | 0 = STENCIL_KEEP; 1 = STENCIL_ZERO; 2 = STENCIL_ONES; 3 = STENCIL_REPLACE_TEST; 4 = STENCIL_REPLACE_OP; 5 = STENCIL_ADD_CLAMP; 6 = STENCIL_SUB_CLAMP; 7 = STENCIL_INVERT; 8 = STENCIL_ADD_WRAP; 9 = STENCIL_SUB_WRAP; 10 = STENCIL_AND; 11 = STENCIL_OR; 12 = STENCIL_XOR; 13 = STENCIL_NAND; 14 = STENCIL_NOR; 15 = STENCIL_XNOR |
| SurfaceNumber | 0 = NUMBER_UNORM; 1 = NUMBER_SNORM; 2 = NUMBER_USCALED; 3 = NUMBER_SSCALED; 4 = NUMBER_UINT; 5 = NUMBER_SINT; 6 = NUMBER_SRGB; 7 = NUMBER_FLOAT |
| SurfaceSwap | 0 = SWAP_STD; 1 = SWAP_ALT; 2 = SWAP_STD_REV; 3 = SWAP_ALT_REV |
| ThreadTraceRegInclude | 1 = REG_INCLUDE_SQDEC; 2 = REG_INCLUDE_SHDEC; 4 = REG_INCLUDE_GFXUDEC; 8 = REG_INCLUDE_COMP; 16 = REG_INCLUDE_CONTEXT; 32 = REG_INCLUDE_CONFIG; 64 = REG_INCLUDE_OTHER; 128 = REG_INCLUDE_READS |
| ThreadTraceTokenExclude | 1 = TOKEN_EXCLUDE_VMEMEXEC; 2 = TOKEN_EXCLUDE_ALUEXEC; 4 = TOKEN_EXCLUDE_VALUINST; 8 = TOKEN_EXCLUDE_WAVERDY; 16 = TOKEN_EXCLUDE_IMMED1; 32 = TOKEN_EXCLUDE_IMMEDIATE; 64 = TOKEN_EXCLUDE_REG; 128 = TOKEN_EXCLUDE_EVENT; 256 = TOKEN_EXCLUDE_INST; 512 = TOKEN_EXCLUDE_UTILCTR; 1024 = TOKEN_EXCLUDE_WAVEALLOC; 2048 = TOKEN_EXCLUDE_PERF |
| VGT_DETECT_ONE | 0 = ENABLE_TF1_OPT; 1 = DISABLE_TF1_OPT |
| VGT_DETECT_ZERO | 0 = ENABLE_TF0_OPT; 1 = DISABLE_TF0_OPT |
| VGT_DIST_MODE | 0 = NO_DIST; 1 = PATCHES; 2 = DONUTS; 3 = TRAPEZOIDS |
| VGT_DI_MAJOR_MODE_SELECT | 0 = DI_MAJOR_MODE_0; 1 = DI_MAJOR_MODE_1 |
| VGT_DI_PRIM_TYPE | 0 = DI_PT_NONE; 1 = DI_PT_POINTLIST; 2 = DI_PT_LINELIST; 3 = DI_PT_LINESTRIP; 4 = DI_PT_TRILIST; 5 = DI_PT_TRIFAN; 6 = DI_PT_TRISTRIP; 7 = DI_PT_2D_RECTANGLE; 8 = DI_PT_UNUSED_1; 9 = DI_PT_PATCH; 10 = DI_PT_LINELIST_ADJ; 11 = DI_PT_LINESTRIP_ADJ; 12 = DI_PT_TRILIST_ADJ; 13 = DI_PT_TRISTRIP_ADJ; 14 = DI_PT_UNUSED_3; 15 = DI_PT_UNUSED_4; 16 = DI_PT_UNUSED_5; 17 = DI_PT_RECTLIST; 18 = DI_PT_LINELOOP; 19 = DI_PT_QUADLIST; 20 = DI_PT_QUADSTRIP; 21 = DI_PT_POLYGON |
| VGT_DI_SOURCE_SELECT | 0 = DI_SRC_SEL_DMA; 1 = DI_SRC_SEL_IMMEDIATE; 2 = DI_SRC_SEL_AUTO_INDEX; 3 = DI_SRC_SEL_RESERVED |
| VGT_DMA_BUF_TYPE | 0 = VGT_DMA_BUF_MEM; 1 = VGT_DMA_BUF_RING; 2 = VGT_DMA_BUF_SETUP; 3 = VGT_DMA_PTR_UPDATE |
| VGT_DMA_SWAP_MODE | 0 = VGT_DMA_SWAP_NONE; 1 = VGT_DMA_SWAP_16_BIT; 2 = VGT_DMA_SWAP_32_BIT; 3 = VGT_DMA_SWAP_WORD |
| VGT_EVENT_TYPE | 0 = Reserved_0x00; 1 = SAMPLE_STREAMOUTSTATS1; 2 = SAMPLE_STREAMOUTSTATS2; 3 = SAMPLE_STREAMOUTSTATS3; 4 = CACHE_FLUSH_TS; 5 = CONTEXT_DONE; 6 = CACHE_FLUSH; 7 = CS_PARTIAL_FLUSH; 8 = VGT_STREAMOUT_SYNC; 9 = Reserved_0x09; 10 = VGT_STREAMOUT_RESET; 11 = END_OF_PIPE_INCR_DE; 12 = END_OF_PIPE_IB_END; 13 = RST_PIX_CNT; 14 = BREAK_BATCH; 15 = VS_PARTIAL_FLUSH; 16 = PS_PARTIAL_FLUSH; 17 = FLUSH_HS_OUTPUT; 18 = FLUSH_DFSM; 19 = RESET_TO_LOWEST_VGT; 20 = CACHE_FLUSH_AND_INV_TS_EVENT; 21 = WAIT_SYNC; 22 = CACHE_FLUSH_AND_INV_EVENT; 23 = PERFCOUNTER_START; 24 = PERFCOUNTER_STOP; 25 = PIPELINESTAT_START; 26 = PIPELINESTAT_STOP; 27 = PERFCOUNTER_SAMPLE; 28 = FLUSH_ES_OUTPUT; 29 = BIN_CONF_OVERRIDE_CHECK; 30 = SAMPLE_PIPELINESTAT; 31 = SO_VGTSTREAMOUT_FLUSH; 32 = SAMPLE_STREAMOUTSTATS; 33 = RESET_VTX_CNT; 34 = BLOCK_CONTEXT_DONE; 35 = CS_CONTEXT_DONE; 36 = VGT_FLUSH; 37 = TGID_ROLLOVER; 38 = SQ_NON_EVENT; 39 = SC_SEND_DB_VPZ; 40 = BOTTOM_OF_PIPE_TS; 41 = FLUSH_SX_TS; 42 = DB_CACHE_FLUSH_AND_INV; 43 = FLUSH_AND_INV_DB_DATA_TS; 44 = FLUSH_AND_INV_DB_META; 45 = FLUSH_AND_INV_CB_DATA_TS; 46 = FLUSH_AND_INV_CB_META; 47 = CS_DONE; 48 = PS_DONE; 49 = FLUSH_AND_INV_CB_PIXEL_DATA; 50 = SX_CB_RAT_ACK_REQUEST; 51 = THREAD_TRACE_START; 52 = THREAD_TRACE_STOP; 53 = THREAD_TRACE_MARKER; 54 = THREAD_TRACE_DRAW; 55 = THREAD_TRACE_FINISH; 56 = PIXEL_PIPE_STAT_CONTROL; 57 = PIXEL_PIPE_STAT_DUMP; 58 = PIXEL_PIPE_STAT_RESET; 59 = CONTEXT_SUSPEND; 60 = OFFCHIP_HS_DEALLOC; 61 = ENABLE_NGG_PIPELINE; 62 = ENABLE_LEGACY_PIPELINE; 63 = DRAW_DONE |
| VGT_GS_OUTPRIM_TYPE | 0 = POINTLIST; 1 = LINESTRIP; 2 = TRISTRIP; 3 = RECT_2D; 4 = RECTLIST |
| VGT_HS_OFFCHIP_PARAM__OFFCHIP_GRANULARITY | 0 = X_8K_DWORDS; 1 = X_4K_DWORDS; 2 = X_2K_DWORDS; 3 = X_1K_DWORDS |
| VGT_INDEX_TYPE_MODE | 0 = VGT_INDEX_16; 1 = VGT_INDEX_32; 2 = VGT_INDEX_8 |
| VGT_RDREQ_POLICY | 0 = VGT_POLICY_LRU; 1 = VGT_POLICY_STREAM; 2 = VGT_POLICY_BYPASS |
| VGT_STAGES_ES_EN | 0 = ES_STAGE_OFF; 1 = ES_STAGE_DS; 2 = ES_STAGE_REAL; 3 = RESERVED_ES |
| VGT_STAGES_GS_EN | 0 = GS_STAGE_OFF; 1 = GS_STAGE_ON |
| VGT_STAGES_HS_EN | 0 = HS_STAGE_OFF; 1 = HS_STAGE_ON |
| VGT_STAGES_LS_EN | 0 = LS_STAGE_OFF; 1 = LS_STAGE_ON; 2 = CS_STAGE_ON; 3 = RESERVED_LS |
| VGT_STAGES_VS_EN | 0 = VS_STAGE_REAL; 1 = VS_STAGE_DS; 2 = VS_STAGE_COPY_SHADER; 3 = RESERVED_VS |
| VGT_TESS_PARTITION | 0 = PART_INTEGER; 1 = PART_POW2; 2 = PART_FRAC_ODD; 3 = PART_FRAC_EVEN |
| VGT_TESS_TOPOLOGY | 0 = OUTPUT_POINT; 1 = OUTPUT_LINE; 2 = OUTPUT_TRIANGLE_CW; 3 = OUTPUT_TRIANGLE_CCW |
| VGT_TESS_TYPE | 0 = TESS_ISOLINE; 1 = TESS_TRIANGLE; 2 = TESS_QUAD |
| VRSCombinerModeSC | 0 = SC_VRS_COMB_MODE_PASSTHRU; 1 = SC_VRS_COMB_MODE_OVERRIDE; 2 = SC_VRS_COMB_MODE_MIN; 3 = SC_VRS_COMB_MODE_MAX; 4 = SC_VRS_COMB_MODE_SATURATE |
| VRSrate | 0 = VRS_SHADING_RATE_1X1; 1 = VRS_SHADING_RATE_1X2; 2 = VRS_SHADING_RATE_UNDEFINED0; 3 = VRS_SHADING_RATE_UNDEFINED1; 4 = VRS_SHADING_RATE_2X1; 5 = VRS_SHADING_RATE_2X2; 6 = VRS_SHADING_RATE_2X4; 7 = VRS_SHADING_RATE_UNDEFINED2; 8 = VRS_SHADING_RATE_UNDEFINED3; 9 = VRS_SHADING_RATE_4X2; 10 = VRS_SHADING_RATE_4X4; 11 = VRS_SHADING_RATE_UNDEFINED4; 12 = VRS_SHADING_RATE_16X_SSAA; 13 = VRS_SHADING_RATE_8X_SSAA; 14 = VRS_SHADING_RATE_4X_SSAA; 15 = VRS_SHADING_RATE_2X_SSAA |
| WritePolicy | 0 = CACHE_LRU_WR; 1 = CACHE_STREAM; 2 = CACHE_NOA_WR; 3 = CACHE_BYPASS |
| ZFormat | 0 = Z_INVALID; 1 = Z_16; 2 = Z_24; 3 = Z_32_FLOAT |
| ZLimitSumm | 0 = FORCE_SUMM_OFF; 1 = FORCE_SUMM_MINZ; 2 = FORCE_SUMM_MAXZ; 3 = FORCE_SUMM_BOTH |
| ZOrder | 0 = LATE_Z; 1 = EARLY_Z_THEN_LATE_Z; 2 = RE_Z; 3 = EARLY_Z_THEN_RE_Z |

### Enumerations that differ in GFX11.5

| Enumeration | Values |
|---|---|
| BinningMode | 0 = BINNING_ALLOWED; 1 = FORCE_BINNING_ON; 3 = BINNING_DISABLED |
