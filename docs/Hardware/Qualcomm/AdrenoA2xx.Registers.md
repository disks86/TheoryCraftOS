# Adreno A2xx register reference (generated)

Companion to [AdrenoA2xx.md](AdrenoA2xx.md). Generated from Mesa `src/freedreno/registers/adreno/a2xx.xml` (domains `A2XX` and
`A2XX_SQ_TEX`) and `adreno_common.xml` (domain `AXXX`, the CP/RBBM registers shared with A3xx), Mesa commit 3a97c266.
Offsets are in 32-bit words (dword index); the byte offset from the start of the register BAR is offset x 4.
Bit ranges are written `[high:low]` or `[bit]`. "value>>N" means the field holds the value shifted right by N (an address or
pitch whose low N bits must be zero). The access column is not in the database; see the main document for which registers are
written, read or both. Performance-counter registers are listed here by offset; their selectors are in
[AdrenoA2xx.PerfCounters.md](AdrenoA2xx.PerfCounters.md).

## CP and RBBM registers shared with A3xx (domain AXXX)

| Offset | Name | Type | Fields / notes |
|---|---|---|---|
| 0x01c0 | CP_RB_BASE |  |  |
| 0x01c1 | CP_RB_CNTL |  | `[31]` RPTR_WR_EN (boolean)<br>`[27]` NO_UPDATE (boolean)<br>`[20]` POLL_EN (boolean)<br>`[17:16]` BUF_SWAP<br>`[13:8]` BLKSZ<br>`[5:0]` BUFSZ |
| 0x01c3 | CP_RB_RPTR_ADDR |  | `[31:2]` ADDR (value>>2)<br>`[1:0]` SWAP (uint) |
| 0x01c4 | CP_RB_RPTR | uint |  |
| 0x01c5 | CP_RB_WPTR | uint |  |
| 0x01c6 | CP_RB_WPTR_DELAY |  |  |
| 0x01c7 | CP_RB_RPTR_WR |  |  |
| 0x01c8 | CP_RB_WPTR_BASE |  |  |
| 0x01d5 | CP_QUEUE_THRESHOLDS |  | `[19:16]` CSQ_ST_START (uint)<br>`[11:8]` CSQ_IB2_START (uint)<br>`[3:0]` CSQ_IB1_START (uint) |
| 0x01d6 | CP_MEQ_THRESHOLDS |  | `[28:24]` ROQ_END (uint)<br>`[20:16]` MEQ_END (uint) |
| 0x01d7 | CP_CSQ_AVAIL |  | `[22:16]` IB2 (uint)<br>`[14:8]` IB1 (uint)<br>`[6:0]` RING (uint) |
| 0x01d8 | CP_STQ_AVAIL |  | `[6:0]` ST (uint) |
| 0x01d9 | CP_MEQ_AVAIL |  | `[4:0]` MEQ (uint) |
| 0x01dc | SCRATCH_UMSK |  | `[17:16]` SWAP (uint)<br>`[7:0]` UMSK (uint) |
| 0x01dd | SCRATCH_ADDR |  |  |
| 0x01ea | CP_ME_RDADDR |  |  |
| 0x01ec | CP_STATE_DEBUG_INDEX |  |  |
| 0x01ed | CP_STATE_DEBUG_DATA |  |  |
| 0x01f2 | CP_INT_CNTL |  | `[31]` RB_INT_MASK (boolean)<br>`[30]` IB1_INT_MASK (boolean)<br>`[29]` IB2_INT_MASK (boolean)<br>`[27]` IB_ERROR_MASK (boolean)<br>`[26]` RESERVED_BIT_ERROR_MASK (boolean)<br>`[25]` PROTECTED_MODE_ERROR_MASK (boolean)<br>`[24]` OPCODE_ERROR_MASK (boolean)<br>`[23]` T0_PACKET_IN_IB_MASK (boolean)<br>`[19]` SW_INT_MASK (boolean) |
| 0x01f3 | CP_INT_STATUS |  |  |
| 0x01f4 | CP_INT_ACK |  |  |
| 0x01f6 | CP_ME_CNTL |  | `[29]` BUSY (boolean)<br>`[28]` HALT (boolean) |
| 0x01f7 | CP_ME_STATUS |  |  |
| 0x01f8 | CP_ME_RAM_WADDR |  |  |
| 0x01f9 | CP_ME_RAM_RADDR |  |  |
| 0x01fa | CP_ME_RAM_DATA |  |  |
| 0x01fc | CP_DEBUG |  | `[31]` MIU_WRITE_PACK_DISABLE (boolean)<br>`[30]` SIMPLE_ME_FLOW_CONTROL (boolean)<br>`[28]` PREFETCH_MATCH_DISABLE (boolean)<br>`[27]` DYNAMIC_CLK_DISABLE (boolean)<br>`[26]` PREFETCH_PASS_NOPS (boolean)<br>`[25]` MIU_128BIT_WRITE_ENABLE (boolean)<br>`[24]` PROG_END_PTR_ENABLE (boolean)<br>`[23]` PREDICATE_DISABLE (boolean) |
| 0x01fd | CP_CSQ_RB_STAT |  | `[22:16]` WPTR (uint)<br>`[6:0]` RPTR (uint) |
| 0x01fe | CP_CSQ_IB1_STAT |  | `[22:16]` WPTR (uint)<br>`[6:0]` RPTR (uint) |
| 0x01ff | CP_CSQ_IB2_STAT |  | `[22:16]` WPTR (uint)<br>`[6:0]` RPTR (uint) |
| 0x0440 | CP_NON_PREFETCH_CNTRS |  |  |
| 0x0443 | CP_STQ_ST_STAT |  |  |
| 0x044d | CP_ST_BASE |  |  |
| 0x044e | CP_ST_BUFSZ |  |  |
| 0x044f | CP_MEQ_STAT |  |  |
| 0x0452 | CP_MIU_TAG_STAT |  |  |
| 0x0454 | CP_BIN_MASK_LO |  |  |
| 0x0455 | CP_BIN_MASK_HI |  |  |
| 0x0456 | CP_BIN_SELECT_LO |  |  |
| 0x0457 | CP_BIN_SELECT_HI |  |  |
| 0x0458 | CP_IB1_BASE |  |  |
| 0x0459 | CP_IB1_BUFSZ |  |  |
| 0x045a | CP_IB2_BASE |  |  |
| 0x045b | CP_IB2_BUFSZ |  |  |
| 0x047f | CP_STAT |  | `[31]` CP_BUSY<br>`[30]` VS_EVENT_FIFO_BUSY<br>`[29]` PS_EVENT_FIFO_BUSY<br>`[28]` CF_EVENT_FIFO_BUSY<br>`[27]` RB_EVENT_FIFO_BUSY<br>`[26]` ME_BUSY<br>`[25]` MIU_WR_C_BUSY<br>`[23]` CP_3D_BUSY<br>`[22]` CP_NRT_BUSY<br>`[21]` RBIU_SCRATCH_BUSY<br>`[20]` RCIU_ME_BUSY<br>`[19]` RCIU_PFP_BUSY<br>`[18]` MEQ_RING_BUSY<br>`[17]` PFP_BUSY<br>`[16]` ST_QUEUE_BUSY<br>`[13]` INDIRECT2_QUEUE_BUSY<br>`[12]` INDIRECTS_QUEUE_BUSY<br>`[11]` RING_QUEUE_BUSY<br>`[10]` CSF_BUSY<br>`[9]` CSF_ST_BUSY<br>`[8]` EVENT_BUSY<br>`[7]` CSF_INDIRECT2_BUSY<br>`[6]` CSF_INDIRECTS_BUSY<br>`[5]` CSF_RING_BUSY<br>`[4]` RCIU_BUSY<br>`[3]` RBIU_BUSY<br>`[2]` MIU_RD_RETURN_BUSY<br>`[1]` MIU_RD_REQ_BUSY<br>`[0]` MIU_WR_BUSY |
| 0x0578 | CP_SCRATCH_REG0 | uint |  |
| 0x0579 | CP_SCRATCH_REG1 | uint |  |
| 0x057a | CP_SCRATCH_REG2 | uint |  |
| 0x057b | CP_SCRATCH_REG3 | uint |  |
| 0x057c | CP_SCRATCH_REG4 | uint |  |
| 0x057d | CP_SCRATCH_REG5 | uint |  |
| 0x057e | CP_SCRATCH_REG6 | uint |  |
| 0x057f | CP_SCRATCH_REG7 | uint |  |
| 0x0600 | CP_ME_VS_EVENT_SRC |  |  |
| 0x0601 | CP_ME_VS_EVENT_ADDR |  |  |
| 0x0602 | CP_ME_VS_EVENT_DATA |  |  |
| 0x0603 | CP_ME_VS_EVENT_ADDR_SWM |  |  |
| 0x0604 | CP_ME_VS_EVENT_DATA_SWM |  |  |
| 0x0605 | CP_ME_PS_EVENT_SRC |  |  |
| 0x0606 | CP_ME_PS_EVENT_ADDR |  |  |
| 0x0607 | CP_ME_PS_EVENT_DATA |  |  |
| 0x0608 | CP_ME_PS_EVENT_ADDR_SWM |  |  |
| 0x0609 | CP_ME_PS_EVENT_DATA_SWM |  |  |
| 0x060a | CP_ME_CF_EVENT_SRC |  |  |
| 0x060b | CP_ME_CF_EVENT_ADDR |  |  |
| 0x060c | CP_ME_CF_EVENT_DATA | uint |  |
| 0x060d | CP_ME_NRT_ADDR |  |  |
| 0x060e | CP_ME_NRT_DATA |  |  |
| 0x0612 | CP_ME_VS_FETCH_DONE_SRC |  |  |
| 0x0613 | CP_ME_VS_FETCH_DONE_ADDR |  |  |
| 0x0614 | CP_ME_VS_FETCH_DONE_DATA |  |  |

## A2xx registers (domain A2XX)

Offsets 0x2000 and above are context registers: the command stream normally writes them with `CP_SET_CONSTANT` (type 4,
offset - 0x2000), not with type-0 packets. 0x4000-0x4fff is the shader constant, fetch-constant, boolean and loop-constant
memory window. Some registers carry an `A220_`/`A225_` prefix: they exist (or are used) only on those chips.

| Offset | Name | Type | Fields / notes |
|---|---|---|---|
| 0x0001 | RBBM_PATCH_RELEASE |  |  |
| 0x003b | RBBM_CNTL |  |  |
| 0x003c | RBBM_SOFT_RESET |  |  |
| 0x0040 | MH_MMU_CONFIG |  | `[25:24]` PA_W_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[23:22]` TC_R_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[21:20]` VGT_R1_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[19:18]` VGT_R0_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[17:16]` CP_R4_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[15:14]` CP_R3_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[13:12]` CP_R2_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[11:10]` CP_R1_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[9:8]` CP_R0_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[7:6]` CP_W_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[5:4]` RB_W_CLNT_BEHAVIOR (enum `adreno_mmu_clnt_beh`)<br>`[1]` SPLIT_MODE_ENABLE (boolean)<br>`[0]` MMU_ENABLE (boolean) |
| 0x0041 | MH_MMU_VA_RANGE |  | `[31:12]` VA_BASE (uint)<br>`[11:0]` NUM_64KB_REGIONS (uint) |
| 0x0042 | MH_MMU_PT_BASE |  |  |
| 0x0043 | MH_MMU_PAGE_FAULT |  |  |
| 0x0044 | MH_MMU_TRAN_ERROR |  |  |
| 0x0045 | MH_MMU_INVALIDATE |  | `[1]` INVALIDATE_TC (boolean)<br>`[0]` INVALIDATE_ALL (boolean) |
| 0x0046 | MH_MMU_MPU_BASE |  |  |
| 0x0047 | MH_MMU_MPU_END |  |  |
| 0x00c0 | CP_PFP_UCODE_ADDR |  |  |
| 0x00c1 | CP_PFP_UCODE_DATA |  |  |
| 0x0394 | NQWAIT_UNTIL |  |  |
| 0x0395 | RBBM_PERFCOUNTER0_SELECT |  |  |
| 0x0396 | RBBM_PERFCOUNTER1_SELECT |  |  |
| 0x0397 | RBBM_PERFCOUNTER0_LO |  |  |
| 0x0398 | RBBM_PERFCOUNTER0_HI |  |  |
| 0x0399 | RBBM_PERFCOUNTER1_LO |  |  |
| 0x039a | RBBM_PERFCOUNTER1_HI |  |  |
| 0x039b | RBBM_DEBUG |  |  |
| 0x039c | RBBM_PM_OVERRIDE1 |  | `[31]` MH_TCROQ_SCLK_PM_OVERRIDE (boolean)<br>`[30]` MH_MMU_SCLK_PM_OVERRIDE (boolean)<br>`[29]` MH_REG_SCLK_PM_OVERRIDE (boolean)<br>`[28]` MH_MH_SCLK_PM_OVERRIDE (boolean)<br>`[27]` RB_SCLK_PM_OVERRIDE (boolean)<br>`[26]` RB_REG_SCLK_PM_OVERRIDE (boolean)<br>`[25]` SPI_SCLK_PM_OVERRIDE (boolean)<br>`[24]` CP_G_REG_SCLK_PM_OVERRIDE (boolean)<br>`[23]` CP_REG_SCLK_PM_OVERRIDE (boolean)<br>`[22]` CP_G_SCLK_PM_OVERRIDE (boolean)<br>`[21]` TP_REG_SCLK_PM_OVERRIDE (boolean)<br>`[20]` TP_TP_SCLK_PM_OVERRIDE (boolean)<br>`[19]` TCF_TCB_READ_SCLK_PM_OVERRIDE (boolean)<br>`[18]` TCF_TCB_SCLK_PM_OVERRIDE (boolean)<br>`[17]` TCF_TCA_SCLK_PM_OVERRIDE (boolean)<br>`[16]` TPC_REG_SCLK_PM_OVERRIDE (boolean)<br>`[15]` TPC_TPC_SCLK_PM_OVERRIDE (boolean)<br>`[14]` TCM_REG_SCLK_PM_OVERRIDE (boolean)<br>`[13]` TCM_TCD_SCLK_PM_OVERRIDE (boolean)<br>`[12]` TCM_TCM_SCLK_PM_OVERRIDE (boolean)<br>`[11]` TCM_TCO_SCLK_PM_OVERRIDE (boolean)<br>`[10]` SX_REG_SCLK_PM_OVERRIDE (boolean)<br>`[9]` SX_SCLK_PM_OVERRIDE (boolean)<br>`[8]` SQ_SQ_SCLK_PM_OVERRIDE (boolean)<br>`[7]` SQ_CONST_MEM_SCLK_PM_OVERRIDE (boolean)<br>`[6]` SQ_REG_FIFOS_SCLK_PM_OVERRIDE (boolean)<br>`[5]` SQ_REG_SCLK_PM_OVERRIDE (boolean)<br>`[4]` SP_V0_SCLK_PM_OVERRIDE (boolean)<br>`[3]` SP_TOP_SCLK_PM_OVERRIDE (boolean)<br>`[2]` SC_SCLK_PM_OVERRIDE (boolean)<br>`[1]` SC_REG_SCLK_PM_OVERRIDE (boolean)<br>`[0]` RBBM_AHBCLK_PM_OVERRIDE (boolean) |
| 0x039d | RBBM_PM_OVERRIDE2 |  | `[11]` GC_GA_GMEM3_PM_OVERRIDE (boolean)<br>`[10]` GC_GA_GMEM2_PM_OVERRIDE (boolean)<br>`[9]` GC_GA_GMEM1_PM_OVERRIDE (boolean)<br>`[8]` GC_GA_GMEM0_PM_OVERRIDE (boolean)<br>`[7]` PERM_SCLK_PM_OVERRIDE (boolean)<br>`[6]` DEBUG_PERF_SCLK_PM_OVERRIDE (boolean)<br>`[5]` VGT_VGT_SCLK_PM_OVERRIDE (boolean)<br>`[4]` VGT_FIFOS_SCLK_PM_OVERRIDE (boolean)<br>`[3]` VGT_REG_SCLK_PM_OVERRIDE (boolean)<br>`[2]` PA_AG_SCLK_PM_OVERRIDE (boolean)<br>`[1]` PA_PA_SCLK_PM_OVERRIDE (boolean)<br>`[0]` PA_REG_SCLK_PM_OVERRIDE (boolean) |
| 0x03a0 | RBBM_DEBUG_OUT |  |  |
| 0x03a1 | RBBM_DEBUG_CNTL |  |  |
| 0x03b3 | RBBM_READ_ERROR |  |  |
| 0x03b4 | RBBM_INT_CNTL |  | `[19]` GUI_IDLE_INT_MASK (boolean)<br>`[1]` DISPLAY_UPDATE_INT_MASK (boolean)<br>`[0]` RDERR_INT_MASK (boolean) |
| 0x03b5 | RBBM_INT_STATUS |  |  |
| 0x03b6 | RBBM_INT_ACK |  |  |
| 0x03b7 | MASTER_INT_SIGNAL |  | `[31]` RBBM_INT_STAT (boolean)<br>`[30]` CP_INT_STAT (boolean)<br>`[26]` SQ_INT_STAT (boolean)<br>`[5]` MH_INT_STAT (boolean) |
| 0x03f9 | RBBM_PERIPHID1 |  |  |
| 0x03fa | RBBM_PERIPHID2 |  |  |
| 0x0444 | CP_PERFMON_CNTL |  | `[2:0]` PERF_MODE_CNT (enum `perf_mode_cnt`) |
| 0x0445 | CP_PERFCOUNTER_SELECT |  |  |
| 0x0446 | CP_PERFCOUNTER_LO |  |  |
| 0x0447 | CP_PERFCOUNTER_HI |  |  |
| 0x05d0 | RBBM_STATUS |  | `[31]` GUI_ACTIVE (boolean)<br>`[30]` RB_CNTX_BUSY (boolean)<br>`[28]` SQ_CNTX0_BUSY (boolean)<br>`[27]` SQ_CNTX17_BUSY (boolean)<br>`[26]` VGT_BUSY (boolean)<br>`[25]` PA_BUSY (boolean)<br>`[24]` SC_CNTX_BUSY (boolean)<br>`[22]` TPC_BUSY (boolean)<br>`[21]` SX_BUSY (boolean)<br>`[19]` MH_COHERENCY_BUSY (boolean)<br>`[18]` MH_BUSY (boolean)<br>`[16]` CP_NRT_BUSY (boolean)<br>`[14]` RBBM_WU_BUSY (boolean)<br>`[12]` VGT_BUSY_NO_DMA (boolean)<br>`[11]` PFRQ_PENDING (boolean)<br>`[10]` CFRQ_PENDING (boolean)<br>`[9]` CPRQ_PENDING (boolean)<br>`[8]` HIRQ_PENDING (boolean)<br>`[5]` TC_BUSY (boolean)<br>`[4:0]` CMDFIFO_AVAIL (uint) |
| 0x0a29 | COHER_SIZE_PM4 |  |  |
| 0x0a2a | COHER_BASE_PM4 |  |  |
| 0x0a2b | COHER_STATUS_PM4 |  |  |
| 0x0a40 | MH_ARBITER_CONFIG |  | `[26]` PA_CLNT_ENABLE (boolean)<br>`[25]` RB_CLNT_ENABLE (boolean)<br>`[24]` TC_CLNT_ENABLE (boolean)<br>`[23]` VGT_CLNT_ENABLE (boolean)<br>`[22]` CP_CLNT_ENABLE (boolean)<br>`[21:16]` IN_FLIGHT_LIMIT (uint)<br>`[15]` IN_FLIGHT_LIMIT_ENABLE (boolean)<br>`[14]` TC_ARB_HOLD_ENABLE (boolean)<br>`[13]` TC_REORDER_ENABLE (boolean)<br>`[12:10]` PAGE_SIZE (uint)<br>`[9]` L2_ARB_CONTROL (boolean)<br>`[8]` L1_ARB_HOLD_ENABLE (boolean)<br>`[7]` L1_ARB_ENABLE (boolean)<br>`[6]` SAME_PAGE_GRANULARITY (boolean)<br>`[5:0]` SAME_PAGE_LIMIT (uint) |
| 0x0a42 | MH_INTERRUPT_MASK |  | `[2]` MMU_PAGE_FAULT (boolean)<br>`[1]` AXI_WRITE_ERROR (boolean)<br>`[0]` AXI_READ_ERROR (boolean) |
| 0x0a43 | MH_INTERRUPT_STATUS |  |  |
| 0x0a44 | MH_INTERRUPT_CLEAR |  |  |
| 0x0a46 | MH_PERFCOUNTER0_SELECT |  |  |
| 0x0a47 | MH_PERFCOUNTER0_CONFIG |  |  |
| 0x0a48 | MH_PERFCOUNTER0_LOW |  |  |
| 0x0a49 | MH_PERFCOUNTER0_HI |  |  |
| 0x0a4a | MH_PERFCOUNTER1_SELECT |  |  |
| 0x0a4b | MH_PERFCOUNTER1_CONFIG |  |  |
| 0x0a4c | MH_PERFCOUNTER1_LOW |  |  |
| 0x0a4d | MH_PERFCOUNTER1_HI |  |  |
| 0x0a54 | MH_CLNT_INTF_CTRL_CONFIG1 |  |  |
| 0x0a55 | MH_CLNT_INTF_CTRL_CONFIG2 |  |  |
| 0x0c01 | A220_VSC_BIN_SIZE |  | `[9:5]` HEIGHT (uint, value>>5)<br>`[4:0]` WIDTH (uint, value>>5) |
| 0x0c06 | VSC_PIPE[i].CONFIG |  | i = 0..7, stride 3 words |
| 0x0c07 | VSC_PIPE[i].DATA_ADDRESS |  | i = 0..7, stride 3 words |
| 0x0c08 | VSC_PIPE[i].DATA_LENGTH |  | i = 0..7, stride 3 words |
| 0x0c38 | PC_DEBUG_CNTL |  |  |
| 0x0c39 | PC_DEBUG_DATA |  |  |
| 0x0c44 | PA_SC_VIZ_QUERY_STATUS |  |  |
| 0x0c48 | VGT_PERFCOUNTER0_SELECT |  |  |
| 0x0c49 | VGT_PERFCOUNTER1_SELECT |  |  |
| 0x0c4a | VGT_PERFCOUNTER2_SELECT |  |  |
| 0x0c4b | VGT_PERFCOUNTER3_SELECT |  |  |
| 0x0c4c | VGT_PERFCOUNTER0_LOW |  |  |
| 0x0c4d | VGT_PERFCOUNTER0_HI |  |  |
| 0x0c4e | VGT_PERFCOUNTER1_LOW |  |  |
| 0x0c4f | VGT_PERFCOUNTER1_HI |  |  |
| 0x0c50 | VGT_PERFCOUNTER2_LOW |  |  |
| 0x0c51 | VGT_PERFCOUNTER2_HI |  |  |
| 0x0c52 | VGT_PERFCOUNTER3_LOW |  |  |
| 0x0c53 | VGT_PERFCOUNTER3_HI |  |  |
| 0x0c80 | GRAS_DEBUG_CNTL |  |  |
| 0x0c80 | PA_SU_DEBUG_CNTL |  |  |
| 0x0c81 | GRAS_DEBUG_DATA |  |  |
| 0x0c81 | PA_SU_DEBUG_DATA |  |  |
| 0x0c86 | PA_SU_FACE_DATA |  | `[31:5]` BASE_ADDR (uint) |
| 0x0c88 | PA_SU_PERFCOUNTER0_SELECT |  |  |
| 0x0c89 | PA_SU_PERFCOUNTER1_SELECT |  |  |
| 0x0c8a | PA_SU_PERFCOUNTER2_SELECT |  |  |
| 0x0c8b | PA_SU_PERFCOUNTER3_SELECT |  |  |
| 0x0c8c | PA_SU_PERFCOUNTER0_LOW |  |  |
| 0x0c8d | PA_SU_PERFCOUNTER0_HI |  |  |
| 0x0c8e | PA_SU_PERFCOUNTER1_LOW |  |  |
| 0x0c8f | PA_SU_PERFCOUNTER1_HI |  |  |
| 0x0c90 | PA_SU_PERFCOUNTER2_LOW |  |  |
| 0x0c91 | PA_SU_PERFCOUNTER2_HI |  |  |
| 0x0c92 | PA_SU_PERFCOUNTER3_LOW |  |  |
| 0x0c93 | PA_SU_PERFCOUNTER3_HI |  |  |
| 0x0c98 | PA_SC_PERFCOUNTER0_SELECT |  |  |
| 0x0c99 | PA_SC_PERFCOUNTER0_LOW |  |  |
| 0x0c9a | PA_SC_PERFCOUNTER0_HI |  |  |
| 0x0d00 | SQ_GPR_MANAGEMENT |  | `[18:12]` REG_SIZE_VTX (uint)<br>`[10:4]` REG_SIZE_PIX (uint)<br>`[0]` REG_DYNAMIC (boolean) |
| 0x0d01 | SQ_FLOW_CONTROL |  |  |
| 0x0d02 | SQ_INST_STORE_MANAGMENT |  | `[27:16]` INST_BASE_VTX (uint)<br>`[11:0]` INST_BASE_PIX (uint) |
| 0x0d03 | SQ_RESOURCE_MANAGMENT |  | `[24:16]` EXPORT_BUF_ENTRIES (uint)<br>`[15:8]` PIX_THREAD_BUF_ENTRIES (uint)<br>`[7:0]` VTX_THREAD_BUF_ENTRIES (uint) |
| 0x0d05 | SQ_DEBUG_MISC |  |  |
| 0x0d34 | SQ_INT_CNTL |  |  |
| 0x0d35 | SQ_INT_STATUS |  |  |
| 0x0d36 | SQ_INT_ACK |  |  |
| 0x0dae | SQ_DEBUG_INPUT_FSM |  |  |
| 0x0daf | SQ_DEBUG_CONST_MGR_FSM |  |  |
| 0x0db0 | SQ_DEBUG_TP_FSM |  |  |
| 0x0db1 | SQ_DEBUG_FSM_ALU_0 |  |  |
| 0x0db2 | SQ_DEBUG_FSM_ALU_1 |  |  |
| 0x0db3 | SQ_DEBUG_EXP_ALLOC |  |  |
| 0x0db4 | SQ_DEBUG_PTR_BUFF |  |  |
| 0x0db5 | SQ_DEBUG_GPR_VTX |  |  |
| 0x0db6 | SQ_DEBUG_GPR_PIX |  |  |
| 0x0db7 | SQ_DEBUG_TB_STATUS_SEL |  |  |
| 0x0db8 | SQ_DEBUG_VTX_TB_0 |  |  |
| 0x0db9 | SQ_DEBUG_VTX_TB_1 |  |  |
| 0x0dba | SQ_DEBUG_VTX_TB_STATUS_REG |  |  |
| 0x0dbb | SQ_DEBUG_VTX_TB_STATE_MEM |  |  |
| 0x0dbc | SQ_DEBUG_PIX_TB_0 |  |  |
| 0x0dbd | SQ_DEBUG_PIX_TB_STATUS_REG_0 |  |  |
| 0x0dbe | SQ_DEBUG_PIX_TB_STATUS_REG_1 |  |  |
| 0x0dbf | SQ_DEBUG_PIX_TB_STATUS_REG_2 |  |  |
| 0x0dc0 | SQ_DEBUG_PIX_TB_STATUS_REG_3 |  |  |
| 0x0dc1 | SQ_DEBUG_PIX_TB_STATE_MEM |  |  |
| 0x0dc8 | SQ_PERFCOUNTER0_SELECT |  |  |
| 0x0dc9 | SQ_PERFCOUNTER1_SELECT |  |  |
| 0x0dca | SQ_PERFCOUNTER2_SELECT |  |  |
| 0x0dcb | SQ_PERFCOUNTER3_SELECT |  |  |
| 0x0dcc | SQ_PERFCOUNTER0_LOW |  |  |
| 0x0dcd | SQ_PERFCOUNTER0_HI |  |  |
| 0x0dce | SQ_PERFCOUNTER1_LOW |  |  |
| 0x0dcf | SQ_PERFCOUNTER1_HI |  |  |
| 0x0dd0 | SQ_PERFCOUNTER2_LOW |  |  |
| 0x0dd1 | SQ_PERFCOUNTER2_HI |  |  |
| 0x0dd2 | SQ_PERFCOUNTER3_LOW |  |  |
| 0x0dd3 | SQ_PERFCOUNTER3_HI |  |  |
| 0x0dd4 | SX_PERFCOUNTER0_SELECT |  |  |
| 0x0dd8 | SX_PERFCOUNTER0_LOW |  |  |
| 0x0dd9 | SX_PERFCOUNTER0_HI |  |  |
| 0x0e00 | TC_CNTL_STATUS |  | `[0]` L2_INVALIDATE (boolean) |
| 0x0e05 | TCR_PERFCOUNTER0_SELECT |  |  |
| 0x0e06 | TCR_PERFCOUNTER0_HI |  |  |
| 0x0e07 | TCR_PERFCOUNTER0_LOW |  |  |
| 0x0e08 | TCR_PERFCOUNTER1_SELECT |  |  |
| 0x0e09 | TCR_PERFCOUNTER1_HI |  |  |
| 0x0e0a | TCR_PERFCOUNTER1_LOW |  |  |
| 0x0e1e | TP0_CHICKEN |  |  |
| 0x0e1f | TP0_PERFCOUNTER0_SELECT |  |  |
| 0x0e20 | TP0_PERFCOUNTER0_HI |  |  |
| 0x0e21 | TP0_PERFCOUNTER0_LOW |  |  |
| 0x0e22 | TP0_PERFCOUNTER1_SELECT |  |  |
| 0x0e23 | TP0_PERFCOUNTER1_HI |  |  |
| 0x0e24 | TP0_PERFCOUNTER1_LOW |  |  |
| 0x0e54 | TCM_PERFCOUNTER0_SELECT |  |  |
| 0x0e55 | TCM_PERFCOUNTER0_HI |  |  |
| 0x0e56 | TCM_PERFCOUNTER0_LOW |  |  |
| 0x0e57 | TCM_PERFCOUNTER1_SELECT |  |  |
| 0x0e58 | TCM_PERFCOUNTER1_HI |  |  |
| 0x0e59 | TCM_PERFCOUNTER1_LOW |  |  |
| 0x0e5a | TCF_PERFCOUNTER0_SELECT |  |  |
| 0x0e5b | TCF_PERFCOUNTER0_HI |  |  |
| 0x0e5c | TCF_PERFCOUNTER0_LOW |  |  |
| 0x0e5d | TCF_PERFCOUNTER1_SELECT |  |  |
| 0x0e5e | TCF_PERFCOUNTER1_HI |  |  |
| 0x0e5f | TCF_PERFCOUNTER1_LOW |  |  |
| 0x0e60 | TCF_PERFCOUNTER2_SELECT |  |  |
| 0x0e61 | TCF_PERFCOUNTER2_HI |  |  |
| 0x0e62 | TCF_PERFCOUNTER2_LOW |  |  |
| 0x0e63 | TCF_PERFCOUNTER3_SELECT |  |  |
| 0x0e64 | TCF_PERFCOUNTER3_HI |  |  |
| 0x0e65 | TCF_PERFCOUNTER3_LOW |  |  |
| 0x0e66 | TCF_PERFCOUNTER4_SELECT |  |  |
| 0x0e67 | TCF_PERFCOUNTER4_HI |  |  |
| 0x0e68 | TCF_PERFCOUNTER4_LOW |  |  |
| 0x0e69 | TCF_PERFCOUNTER5_SELECT |  |  |
| 0x0e6a | TCF_PERFCOUNTER5_HI |  |  |
| 0x0e6b | TCF_PERFCOUNTER5_LOW |  |  |
| 0x0e6c | TCF_PERFCOUNTER6_SELECT |  |  |
| 0x0e6d | TCF_PERFCOUNTER6_HI |  |  |
| 0x0e6e | TCF_PERFCOUNTER6_LOW |  |  |
| 0x0e6f | TCF_PERFCOUNTER7_SELECT |  |  |
| 0x0e70 | TCF_PERFCOUNTER7_HI |  |  |
| 0x0e71 | TCF_PERFCOUNTER7_LOW |  |  |
| 0x0e72 | TCF_PERFCOUNTER8_SELECT |  |  |
| 0x0e73 | TCF_PERFCOUNTER8_HI |  |  |
| 0x0e74 | TCF_PERFCOUNTER8_LOW |  |  |
| 0x0e75 | TCF_PERFCOUNTER9_SELECT |  |  |
| 0x0e76 | TCF_PERFCOUNTER9_HI |  |  |
| 0x0e77 | TCF_PERFCOUNTER9_LOW |  |  |
| 0x0e78 | TCF_PERFCOUNTER10_SELECT |  |  |
| 0x0e79 | TCF_PERFCOUNTER10_HI |  |  |
| 0x0e7a | TCF_PERFCOUNTER10_LOW |  |  |
| 0x0e7b | TCF_PERFCOUNTER11_SELECT |  |  |
| 0x0e7c | TCF_PERFCOUNTER11_HI |  |  |
| 0x0e7d | TCF_PERFCOUNTER11_LOW |  |  |
| 0x0f01 | RB_BC_CONTROL |  | `[31]` RESERVED6 (boolean)<br>`[30]` CRC_SYSTEM (boolean)<br>`[29]` MEM_EXPORT_LINEAR_MODE_ENABLE (boolean)<br>`[28:27]` MEM_EXPORT_TIMEOUT_SELECT (uint)<br>`[26:23]` ACCUM_DATA_FIFO_LIMIT (uint)<br>`[22]` LINEAR_PERFORMANCE_ENABLE (boolean)<br>`[21:18]` ACCUM_ALLOC_MASK (uint)<br>`[17]` DISABLE_ACCUM (boolean)<br>`[16]` DISABLE_SAMPLE_COUNTERS (boolean)<br>`[15]` CRC_MODE (boolean)<br>`[14]` ENABLE_CRC_UPDATE (boolean)<br>`[12:8]` AZ_THROTTLE_COUNT (uint)<br>`[7]` ENABLE_AZ_THROTTLE (boolean)<br>`[6]` DISABLE_LZ_NULL_ZCMD_DROP (boolean)<br>`[5]` DISABLE_EZ_NULL_ZCMD_DROP (boolean)<br>`[4]` DISABLE_EZ_FAST_CONTEXT_SWITCH (boolean)<br>`[3]` DISABLE_EDRAM_CAM (boolean)<br>`[2:1]` ACCUM_TIMEOUT_SELECT (uint)<br>`[0]` ACCUM_LINEAR_MODE_ENABLE (boolean) |
| 0x0f02 | RB_EDRAM_INFO |  |  |
| 0x0f04 | RB_PERFCOUNTER0_SELECT |  |  |
| 0x0f05 | RB_PERFCOUNTER1_SELECT |  |  |
| 0x0f06 | RB_PERFCOUNTER2_SELECT |  |  |
| 0x0f07 | RB_PERFCOUNTER3_SELECT |  |  |
| 0x0f08 | RB_PERFCOUNTER0_LOW |  |  |
| 0x0f09 | RB_PERFCOUNTER0_HI |  |  |
| 0x0f0a | RB_PERFCOUNTER1_LOW |  |  |
| 0x0f0b | RB_PERFCOUNTER1_HI |  |  |
| 0x0f0c | RB_PERFCOUNTER2_LOW |  |  |
| 0x0f0d | RB_PERFCOUNTER2_HI |  |  |
| 0x0f0e | RB_PERFCOUNTER3_LOW |  |  |
| 0x0f0f | RB_PERFCOUNTER3_HI |  |  |
| 0x0f26 | RB_DEBUG_CNTL |  |  |
| 0x0f27 | RB_DEBUG_DATA |  |  |
| 0x2000 | RB_SURFACE_INFO |  | `[15:14]` MSAA_SAMPLES (uint)<br>`[13:0]` SURFACE_PITCH (uint) |
| 0x2001 | RB_COLOR_INFO |  | `[31:12]` BASE (value>>12)<br>`[10:9]` SWAP (uint)<br>`[8:7]` ENDIAN (uint)<br>`[6]` LINEAR (boolean)<br>`[5:4]` ROUND_MODE (uint)<br>`[3:0]` FORMAT (enum `a2xx_colorformatx`) |
| 0x2002 | RB_DEPTH_INFO |  | `[31:12]` DEPTH_BASE (uint, value>>12)<br>`[0]` DEPTH_FORMAT (enum `adreno_rb_depth_format`) |
| 0x2005 | A225_RB_COLOR_INFO3 |  |  |
| 0x2006 | COHER_DEST_BASE_0 |  |  |
| 0x200e | PA_SC_SCREEN_SCISSOR_TL |  | `[31]` WINDOW_OFFSET_DISABLE (boolean)<br>`[30:16]` Y (uint)<br>`[14:0]` X (uint) |
| 0x200f | PA_SC_SCREEN_SCISSOR_BR |  | `[31]` WINDOW_OFFSET_DISABLE (boolean)<br>`[30:16]` Y (uint)<br>`[14:0]` X (uint) |
| 0x2010 | UNKNOWN_2010 |  |  |
| 0x2080 | PA_SC_WINDOW_OFFSET |  | `[31]` DISABLE (boolean)<br>`[30:16]` Y (int)<br>`[14:0]` X (int) |
| 0x2081 | PA_SC_WINDOW_SCISSOR_TL |  | `[31]` WINDOW_OFFSET_DISABLE (boolean)<br>`[30:16]` Y (uint)<br>`[14:0]` X (uint) |
| 0x2082 | PA_SC_WINDOW_SCISSOR_BR |  | `[31]` WINDOW_OFFSET_DISABLE (boolean)<br>`[30:16]` Y (uint)<br>`[14:0]` X (uint) |
| 0x2100 | VGT_MAX_VTX_INDX |  |  |
| 0x2101 | VGT_MIN_VTX_INDX |  |  |
| 0x2102 | VGT_INDX_OFFSET |  |  |
| 0x2103 | A225_PC_MULTI_PRIM_IB_RESET_INDX |  |  |
| 0x2104 | RB_COLOR_MASK |  | `[3]` WRITE_ALPHA (boolean)<br>`[2]` WRITE_BLUE (boolean)<br>`[1]` WRITE_GREEN (boolean)<br>`[0]` WRITE_RED (boolean) |
| 0x2105 | RB_BLEND_RED |  |  |
| 0x2106 | RB_BLEND_GREEN |  |  |
| 0x2107 | RB_BLEND_BLUE |  |  |
| 0x2108 | RB_BLEND_ALPHA |  |  |
| 0x2109 | RB_FOG_COLOR |  | `[23:16]` FOG_BLUE (uint)<br>`[15:8]` FOG_GREEN (uint)<br>`[7:0]` FOG_RED (uint) |
| 0x210c | RB_STENCILREFMASK_BF |  | `[23:16]` STENCILWRITEMASK (hex)<br>`[15:8]` STENCILMASK (hex)<br>`[7:0]` STENCILREF (hex) |
| 0x210d | RB_STENCILREFMASK |  | `[23:16]` STENCILWRITEMASK (hex)<br>`[15:8]` STENCILMASK (hex)<br>`[7:0]` STENCILREF (hex) |
| 0x210e | RB_ALPHA_REF |  |  |
| 0x210f | PA_CL_VPORT_XSCALE | float |  |
| 0x2110 | PA_CL_VPORT_XOFFSET | float |  |
| 0x2111 | PA_CL_VPORT_YSCALE | float |  |
| 0x2112 | PA_CL_VPORT_YOFFSET | float |  |
| 0x2113 | PA_CL_VPORT_ZSCALE | float |  |
| 0x2114 | PA_CL_VPORT_ZOFFSET | float |  |
| 0x2180 | SQ_PROGRAM_CNTL |  | `[31]` GEN_INDEX_VTX (boolean)<br>`[30:27]` PS_EXPORT_MODE (uint)<br>`[26:24]` VS_EXPORT_MODE (enum `a2xx_sq_ps_vtx_mode`)<br>`[23:20]` VS_EXPORT_COUNT (uint)<br>`[19]` GEN_INDEX_PIX (boolean)<br>`[18]` PARAM_GEN (boolean)<br>`[17]` PS_RESOURCE (boolean)<br>`[16]` VS_RESOURCE (boolean)<br>`[15:8]` PS_REGS (uint)<br>`[7:0]` VS_REGS (uint) |
| 0x2181 | SQ_CONTEXT_MISC |  | `[18]` TX_CACHE_SEL (boolean)<br>`[17]` YEILD_OPTIMIZE (boolean)<br>`[16]` PERFCOUNTER_REF (boolean)<br>`[15:8]` PARAM_GEN_POS (uint)<br>`[3:2]` SC_SAMPLE_CNTL (enum `a2xx_sq_sample_cntl`)<br>`[1]` SC_OUTPUT_SCREEN_XY (boolean)<br>`[0]` INST_PRED_OPTIMIZE (boolean) |
| 0x2182 | SQ_INTERPOLATOR_CNTL |  | `[31:16]` SAMPLING_PATTERN (uint)<br>`[15:0]` PARAM_SHADE (uint) |
| 0x2183 | SQ_WRAPPING_0 |  | `[31:28]` PARAM_WRAP_7 (uint)<br>`[27:24]` PARAM_WRAP_6 (uint)<br>`[23:20]` PARAM_WRAP_5 (uint)<br>`[19:16]` PARAM_WRAP_4 (uint)<br>`[15:12]` PARAM_WRAP_3 (uint)<br>`[11:8]` PARAM_WRAP_2 (uint)<br>`[7:4]` PARAM_WRAP_1 (uint)<br>`[3:0]` PARAM_WRAP_0 (uint) |
| 0x2184 | SQ_WRAPPING_1 |  | `[31:28]` PARAM_WRAP_15 (uint)<br>`[27:24]` PARAM_WRAP_14 (uint)<br>`[23:20]` PARAM_WRAP_13 (uint)<br>`[19:16]` PARAM_WRAP_12 (uint)<br>`[15:12]` PARAM_WRAP_11 (uint)<br>`[11:8]` PARAM_WRAP_10 (uint)<br>`[7:4]` PARAM_WRAP_9 (uint)<br>`[3:0]` PARAM_WRAP_8 (uint) |
| 0x21f6 | SQ_PS_PROGRAM |  | `[23:12]` SIZE (uint)<br>`[11:0]` BASE (uint) |
| 0x21f7 | SQ_VS_PROGRAM |  | `[23:12]` SIZE (uint)<br>`[11:0]` BASE (uint) |
| 0x21f9 | VGT_EVENT_INITIATOR |  |  |
| 0x21fc | VGT_DRAW_INITIATOR |  | `[31:24]` NUM_INSTANCES (uint)<br>`[14]` PRE_DRAW_INITIATOR_ENABLE (boolean)<br>`[13]` SMALL_INDEX (boolean)<br>`[12]` NOT_EOP (boolean)<br>`[11]` INDEX_SIZE (enum `pc_di_index_size`)<br>`[10:9]` VIS_CULL (enum `pc_di_vis_cull_mode`)<br>`[7:6]` SOURCE_SELECT (enum `pc_di_src_sel`)<br>`[5:0]` PRIM_TYPE (enum `pc_di_primtype`) |
| 0x21fd | VGT_IMMED_DATA |  |  |
| 0x2200 | RB_DEPTHCONTROL |  | `[31:29]` STENCILZFAIL_BF (enum `adreno_stencil_op`)<br>`[28:26]` STENCILZPASS_BF (enum `adreno_stencil_op`)<br>`[25:23]` STENCILFAIL_BF (enum `adreno_stencil_op`)<br>`[22:20]` STENCILFUNC_BF (enum `adreno_compare_func`)<br>`[19:17]` STENCILZFAIL (enum `adreno_stencil_op`)<br>`[16:14]` STENCILZPASS (enum `adreno_stencil_op`)<br>`[13:11]` STENCILFAIL (enum `adreno_stencil_op`)<br>`[10:8]` STENCILFUNC (enum `adreno_compare_func`)<br>`[7]` BACKFACE_ENABLE (boolean)<br>`[6:4]` ZFUNC (enum `adreno_compare_func`)<br>`[3]` EARLY_Z_ENABLE (boolean)<br>`[2]` Z_WRITE_ENABLE (boolean)<br>`[1]` Z_ENABLE (boolean)<br>`[0]` STENCIL_ENABLE (boolean) |
| 0x2201 | RB_BLEND_CONTROL |  | `[30]` BLEND_FORCE (boolean)<br>`[29]` BLEND_FORCE_ENABLE (boolean)<br>`[28:24]` ALPHA_DESTBLEND (enum `adreno_rb_blend_factor`)<br>`[23:21]` ALPHA_COMB_FCN (enum `a2xx_rb_blend_opcode`)<br>`[20:16]` ALPHA_SRCBLEND (enum `adreno_rb_blend_factor`)<br>`[12:8]` COLOR_DESTBLEND (enum `adreno_rb_blend_factor`)<br>`[7:5]` COLOR_COMB_FCN (enum `a2xx_rb_blend_opcode`)<br>`[4:0]` COLOR_SRCBLEND (enum `adreno_rb_blend_factor`) |
| 0x2202 | RB_COLORCONTROL |  | `[31:30]` ALPHA_TO_MASK_OFFSET3 (uint)<br>`[29:28]` ALPHA_TO_MASK_OFFSET2 (uint)<br>`[27:26]` ALPHA_TO_MASK_OFFSET1 (uint)<br>`[25:24]` ALPHA_TO_MASK_OFFSET0 (uint)<br>`[16]` PIXEL_FOG (boolean)<br>`[15:14]` DITHER_TYPE (enum `a2xx_rb_dither_type`)<br>`[13:12]` DITHER_MODE (enum `adreno_rb_dither_mode`)<br>`[11:8]` ROP_CODE (uint)<br>`[7]` VS_EXPORTS_FOG (boolean)<br>`[6]` VOB_ENABLE (boolean)<br>`[5]` BLEND_DISABLE (boolean)<br>`[4]` ALPHA_TO_MASK_ENABLE (boolean)<br>`[3]` ALPHA_TEST_ENABLE (boolean)<br>`[2:0]` ALPHA_FUNC (enum `adreno_compare_func`) |
| 0x2203 | VGT_CURRENT_BIN_ID_MAX |  | `[8:6]` GUARD_BAND_MASK (uint)<br>`[5:3]` ROW (uint)<br>`[2:0]` COLUMN (uint) |
| 0x2204 | PA_CL_CLIP_CNTL |  | `[24]` W_NAN_RETAIN (boolean)<br>`[23]` Z_NAN_RETAIN (boolean)<br>`[22]` XY_NAN_RETAIN (boolean)<br>`[21]` VTX_KILL_OR (boolean)<br>`[20]` DIS_CLIP_ERR_DETECT (boolean)<br>`[19]` DX_CLIP_SPACE_DEF (enum `a2xx_dx_clip_space`)<br>`[18]` BOUNDARY_EDGE_FLAG_ENA (boolean)<br>`[16]` CLIP_DISABLE (boolean) |
| 0x2205 | PA_SU_SC_MODE_CNTL |  | `[31]` FACE_WRITE_ENABLE (boolean)<br>`[30]` FACE_KILL_ENABLE (boolean)<br>`[29]` ZERO_AREA_FACENESS (boolean)<br>`[28]` CLAMPED_FACENESS (boolean)<br>`[26]` WAIT_RB_IDLE_FIRST_TRI_NEW_STATE (boolean)<br>`[25]` WAIT_RB_IDLE_ALL_TRI (boolean)<br>`[23]` QUAD_ORDER_ENABLE (boolean)<br>`[21]` MULTI_PRIM_IB_ENA (boolean)<br>`[20]` PERSP_CORR_DIS (boolean)<br>`[19]` PROVOKING_VTX_LAST (boolean)<br>`[18]` LINE_STIPPLE_ENABLE (boolean)<br>`[16]` VTX_WINDOW_OFFSET_ENABLE (boolean)<br>`[15]` MSAA_ENABLE (boolean)<br>`[13]` POLY_OFFSET_PARA_ENABLE (boolean)<br>`[12]` POLY_OFFSET_BACK_ENABLE (boolean)<br>`[11]` POLY_OFFSET_FRONT_ENABLE (boolean)<br>`[10:8]` BACK_PTYPE (enum `adreno_pa_su_sc_draw`)<br>`[7:5]` FRONT_PTYPE (enum `adreno_pa_su_sc_draw`)<br>`[4:3]` POLYMODE (enum `a2xx_pa_su_sc_polymode`)<br>`[2]` FACE (boolean)<br>`[1]` CULL_BACK (boolean)<br>`[0]` CULL_FRONT (boolean) |
| 0x2206 | PA_CL_VTE_CNTL |  | `[11]` PERFCOUNTER_REF (boolean)<br>`[10]` VTX_W0_FMT (boolean)<br>`[9]` VTX_Z_FMT (boolean)<br>`[8]` VTX_XY_FMT (boolean)<br>`[5]` VPORT_Z_OFFSET_ENA (boolean)<br>`[4]` VPORT_Z_SCALE_ENA (boolean)<br>`[3]` VPORT_Y_OFFSET_ENA (boolean)<br>`[2]` VPORT_Y_SCALE_ENA (boolean)<br>`[1]` VPORT_X_OFFSET_ENA (boolean)<br>`[0]` VPORT_X_SCALE_ENA (boolean) |
| 0x2207 | VGT_CURRENT_BIN_ID_MIN |  | `[8:6]` GUARD_BAND_MASK (uint)<br>`[5:3]` ROW (uint)<br>`[2:0]` COLUMN (uint) |
| 0x2208 | RB_MODECONTROL |  | `[2:0]` EDRAM_MODE (enum `a2xx_rb_edram_mode`) |
| 0x2209 | A220_RB_LRZ_VSC_CONTROL |  |  |
| 0x220a | RB_SAMPLE_POS |  |  |
| 0x220b | CLEAR_COLOR |  | `[31:24]` ALPHA<br>`[23:16]` BLUE<br>`[15:8]` GREEN<br>`[7:0]` RED |
| 0x2210 | A220_GRAS_CONTROL |  |  |
| 0x2280 | PA_SU_POINT_SIZE |  | `[31:16]` WIDTH (ufixed, fixed point, 4 fraction bits)<br>`[15:0]` HEIGHT (ufixed, fixed point, 4 fraction bits) |
| 0x2281 | PA_SU_POINT_MINMAX |  | `[31:16]` MAX (ufixed, fixed point, 4 fraction bits)<br>`[15:0]` MIN (ufixed, fixed point, 4 fraction bits) |
| 0x2282 | PA_SU_LINE_CNTL |  | `[15:0]` WIDTH (ufixed, fixed point, 4 fraction bits) |
| 0x2283 | PA_SC_LINE_STIPPLE |  | `[30:29]` AUTO_RESET_CNTL (enum `a2xx_pa_sc_auto_reset_cntl`)<br>`[28]` PATTERN_BIT_ORDER (enum `a2xx_pa_sc_pattern_bit_order`)<br>`[23:16]` REPEAT_COUNT (uint)<br>`[15:0]` LINE_PATTERN (hex) |
| 0x2293 | PA_SC_VIZ_QUERY |  | `[7]` KILL_PIX_POST_EARLY_Z (boolean)<br>`[5:1]` VIZ_QUERY_ID (uint)<br>`[0]` VIZ_QUERY_ENA (boolean) |
| 0x2294 | VGT_ENHANCE |  |  |
| 0x2300 | PA_SC_LINE_CNTL |  | `[10]` LAST_PIXEL (boolean)<br>`[9]` EXPAND_LINE_WIDTH (boolean)<br>`[8]` USE_BRES_CNTL (boolean)<br>`[7:0]` BRES_CNTL (uint) |
| 0x2301 | PA_SC_AA_CONFIG |  | `[16:13]` MAX_SAMPLE_DIST (uint)<br>`[2:0]` MSAA_NUM_SAMPLES (uint) |
| 0x2302 | PA_SU_VTX_CNTL |  | `[5:3]` QUANT_MODE (enum `a2xx_pa_quantmode`)<br>`[2:1]` ROUND_MODE (enum `a2xx_pa_roundmode`)<br>`[0]` PIX_CENTER (enum `a2xx_pa_pixcenter`) |
| 0x2303 | PA_CL_GB_VERT_CLIP_ADJ | float |  |
| 0x2304 | PA_CL_GB_VERT_DISC_ADJ | float |  |
| 0x2305 | PA_CL_GB_HORZ_CLIP_ADJ | float |  |
| 0x2306 | PA_CL_GB_HORZ_DISC_ADJ | float |  |
| 0x2307 | SQ_VS_CONST |  | `[20:12]` SIZE (uint)<br>`[8:0]` BASE (uint) |
| 0x2308 | SQ_PS_CONST |  | `[20:12]` SIZE (uint)<br>`[8:0]` BASE (uint) |
| 0x2309 | SQ_DEBUG_MISC_0 |  |  |
| 0x230a | SQ_DEBUG_MISC_1 |  |  |
| 0x2312 | PA_SC_AA_MASK |  |  |
| 0x2316 | VGT_VERTEX_REUSE_BLOCK_CNTL |  | `[2:0]` VTX_REUSE_DEPTH (uint) |
| 0x2317 | VGT_OUT_DEALLOC_CNTL |  | `[1:0]` DEALLOC_DIST (uint) |
| 0x2318 | RB_COPY_CONTROL |  | `[7:4]` CLEAR_MASK (hex)<br>`[3]` DEPTH_CLEAR_ENABLE (boolean)<br>`[2:0]` COPY_SAMPLE_SELECT (enum `a2xx_rb_copy_sample_select`) |
| 0x2319 | RB_COPY_DEST_BASE |  |  |
| 0x231a | RB_COPY_DEST_PITCH | uint | value>>5 |
| 0x231b | RB_COPY_DEST_INFO |  | `[17]` WRITE_ALPHA (boolean)<br>`[16]` WRITE_BLUE (boolean)<br>`[15]` WRITE_GREEN (boolean)<br>`[14]` WRITE_RED (boolean)<br>`[13:12]` DITHER_TYPE (enum `a2xx_rb_dither_type`)<br>`[11:10]` DITHER_MODE (enum `adreno_rb_dither_mode`)<br>`[9:8]` SWAP (uint)<br>`[7:4]` FORMAT (enum `a2xx_colorformatx`)<br>`[3]` LINEAR (boolean)<br>`[2:0]` DEST_ENDIAN (enum `adreno_rb_surface_endian`) |
| 0x231c | RB_COPY_DEST_OFFSET |  | `[25:13]` Y (uint)<br>`[12:0]` X (uint) |
| 0x231d | RB_DEPTH_CLEAR |  |  |
| 0x2324 | RB_SAMPLE_COUNT_CTL |  |  |
| 0x2326 | RB_COLOR_DEST_MASK |  |  |
| 0x2340 | A225_GRAS_UCP0X |  |  |
| 0x2357 | A225_GRAS_UCP5W |  |  |
| 0x2360 | A225_GRAS_UCP_ENABLED |  |  |
| 0x2380 | PA_SU_POLY_OFFSET_FRONT_SCALE |  |  |
| 0x2381 | PA_SU_POLY_OFFSET_FRONT_OFFSET |  |  |
| 0x2382 | PA_SU_POLY_OFFSET_BACK_SCALE |  |  |
| 0x2383 | PA_SU_POLY_OFFSET_BACK_OFFSET |  |  |
| 0x4000 | SQ_CONSTANT_0 |  |  |
| 0x4800 | SQ_FETCH_0 |  |  |
| 0x4900 | SQ_CF_BOOLEANS |  |  |
| 0x4908 | SQ_CF_LOOP |  |  |

## Texture fetch constant (domain A2XX_SQ_TEX)

Six dwords per texture fetch constant, written with `CP_SET_CONSTANT` type 1 (see the main document). Dword 2 changes layout
with dword 5 `DIMENSION`.

| Dword | Fields |
|---|---|
| 0 | `[31]` TILED (boolean)<br>`[30:22]` PITCH (uint, value>>5)<br>`[18:16]` CLAMP_Z (enum `sq_tex_clamp`)<br>`[15:13]` CLAMP_Y (enum `sq_tex_clamp`)<br>`[12:10]` CLAMP_X (enum `sq_tex_clamp`)<br>`[9:8]` SIGN_W (enum `sq_tex_sign`)<br>`[7:6]` SIGN_Z (enum `sq_tex_sign`)<br>`[5:4]` SIGN_Y (enum `sq_tex_sign`)<br>`[3:2]` SIGN_X (enum `sq_tex_sign`)<br>`[1:0]` TYPE (enum `sq_tex_type`) |
| 1 | `[31:12]` BASE_ADDRESS (uint, value>>12)<br>`[11]` CLAMP_POLICY (enum `sq_tex_clamp_policy`)<br>`[10]` STACKED (boolean)<br>`[9:8]` REQUEST_SIZE (uint)<br>`[7:6]` ENDIANNESS (enum `sq_tex_endian`)<br>`[5:0]` FORMAT (enum `a2xx_sq_surfaceformat`) |
| 2 | `[31:26]` 2D_DEPTH (uint, only when SQ_TEX_DIMENSION_2D SQ_TEX_DIMENSION_CUBE)<br>`[31:22]` 3D_DEPTH (uint, only when SQ_TEX_DIMENSION_3D)<br>`[25:13]` 2D_HEIGHT (uint, only when SQ_TEX_DIMENSION_2D SQ_TEX_DIMENSION_CUBE)<br>`[23:0]` 1D_WIDTH (uint, only when SQ_TEX_DIMENSION_1D)<br>`[21:11]` 3D_HEIGHT (uint, only when SQ_TEX_DIMENSION_3D)<br>`[12:0]` 2D_WIDTH (uint, only when SQ_TEX_DIMENSION_2D SQ_TEX_DIMENSION_CUBE)<br>`[10:0]` 3D_WIDTH (uint, only when SQ_TEX_DIMENSION_3D) |
| 3 | `[31]` BORDER_SIZE (uint)<br>`[27:25]` ANISO_FILTER (enum `sq_tex_aniso_filter`)<br>`[24:23]` MIP_FILTER (enum `sq_tex_filter`)<br>`[22:21]` XY_MIN_FILTER (enum `sq_tex_filter`)<br>`[20:19]` XY_MAG_FILTER (enum `sq_tex_filter`)<br>`[18:13]` EXP_ADJUST (int)<br>`[12:10]` SWIZ_W (enum `sq_tex_swiz`)<br>`[9:7]` SWIZ_Z (enum `sq_tex_swiz`)<br>`[6:4]` SWIZ_Y (enum `sq_tex_swiz`)<br>`[3:1]` SWIZ_X (enum `sq_tex_swiz`)<br>`[0]` NUM_FORMAT (enum `sq_tex_num_format`) |
| 4 | `[31:27]` GRAD_EXP_ADJUST_V (uint)<br>`[26:22]` GRAD_EXP_ADJUST_H (uint)<br>`[21:12]` LOD_BIAS (fixed, fixed point, 5 fraction bits)<br>`[11]` MIN_ANISO_WALK (boolean)<br>`[10]` MAX_ANISO_WALK (boolean)<br>`[9:6]` MIP_MAX_LEVEL (uint)<br>`[5:2]` MIP_MIN_LEVEL (uint)<br>`[1]` VOL_MIN_FILTER (enum `sq_tex_filter`)<br>`[0]` VOL_MAG_FILTER (enum `sq_tex_filter`) |
| 5 | `[31:12]` MIP_ADDRESS (uint, value>>12)<br>`[11]` PACKED_MIPS (boolean)<br>`[10:9]` DIMENSION (enum `sq_tex_dimension`)<br>`[8:5]` ANISO_BIAS (fixed, fixed point, 0 fraction bits)<br>`[4:3]` TRI_CLAMP (uint)<br>`[2]` FORCE_BCW_MAX (boolean)<br>`[1:0]` BORDER_COLOR (enum `sq_tex_border_color`) |

## Enumerations used by the fields above

### `a2xx_colorformatx`

| Value | Name |
|---|---|
| 0 | COLORX_4_4_4_4 |
| 1 | COLORX_1_5_5_5 |
| 2 | COLORX_5_6_5 |
| 3 | COLORX_8 |
| 4 | COLORX_8_8 |
| 5 | COLORX_8_8_8_8 |
| 6 | COLORX_S8_8_8_8 |
| 7 | COLORX_16_FLOAT |
| 8 | COLORX_16_16_FLOAT |
| 9 | COLORX_16_16_16_16_FLOAT |
| 10 | COLORX_32_FLOAT |
| 11 | COLORX_32_32_FLOAT |
| 12 | COLORX_32_32_32_32_FLOAT |
| 13 | COLORX_2_3_3 |
| 14 | COLORX_8_8_8 |

### `a2xx_dx_clip_space`

| Value | Name |
|---|---|
| 0 | DXCLIP_OPENGL |
| 1 | DXCLIP_DIRECTX |

### `a2xx_pa_pixcenter`

| Value | Name |
|---|---|
| 0 | PIXCENTER_D3D |
| 1 | PIXCENTER_OGL |

### `a2xx_pa_quantmode`

| Value | Name |
|---|---|
| 0 | ONE_SIXTEENTH |
| 1 | ONE_EIGTH |
| 2 | ONE_QUARTER |
| 3 | ONE_HALF |
| 4 | ONE |

### `a2xx_pa_roundmode`

| Value | Name |
|---|---|
| 0 | TRUNCATE |
| 1 | ROUND |
| 2 | ROUNDTOEVEN |
| 3 | ROUNDTOODD |

### `a2xx_pa_sc_auto_reset_cntl`

| Value | Name |
|---|---|
| 0 | NEVER |
| 1 | EACH_PRIMITIVE |
| 2 | EACH_PACKET |

### `a2xx_pa_sc_pattern_bit_order`

| Value | Name |
|---|---|
| 0 | LITTLE |
| 1 | BIG |

### `a2xx_pa_su_sc_polymode`

| Value | Name |
|---|---|
| 0 | POLY_DISABLED |
| 1 | POLY_DUALMODE |

### `a2xx_rb_blend_opcode`

| Value | Name |
|---|---|
| 0 | BLEND2_DST_PLUS_SRC |
| 1 | BLEND2_SRC_MINUS_DST |
| 2 | BLEND2_MIN_DST_SRC |
| 3 | BLEND2_MAX_DST_SRC |
| 4 | BLEND2_DST_MINUS_SRC |
| 5 | BLEND2_DST_PLUS_SRC_BIAS |

### `a2xx_rb_copy_sample_select`

| Value | Name |
|---|---|
| 0 | SAMPLE_0 |
| 1 | SAMPLE_1 |
| 2 | SAMPLE_2 |
| 3 | SAMPLE_3 |
| 4 | SAMPLE_01 |
| 5 | SAMPLE_23 |
| 6 | SAMPLE_0123 |

### `a2xx_rb_dither_type`

| Value | Name |
|---|---|
| 0 | DITHER_PIXEL |
| 1 | DITHER_SUBPIXEL |

### `a2xx_rb_edram_mode`

| Value | Name |
|---|---|
| 0 | EDRAM_NOP |
| 4 | COLOR_DEPTH |
| 5 | DEPTH_ONLY |
| 6 | EDRAM_COPY |

### `a2xx_sq_ps_vtx_mode`

| Value | Name |
|---|---|
| 0 | POSITION_1_VECTOR |
| 1 | POSITION_2_VECTORS_UNUSED |
| 2 | POSITION_2_VECTORS_SPRITE |
| 3 | POSITION_2_VECTORS_EDGE |
| 4 | POSITION_2_VECTORS_KILL |
| 5 | POSITION_2_VECTORS_SPRITE_KILL |
| 6 | POSITION_2_VECTORS_EDGE_KILL |
| 7 | MULTIPASS |

### `a2xx_sq_sample_cntl`

| Value | Name |
|---|---|
| 0 | CENTROIDS_ONLY |
| 1 | CENTERS_ONLY |
| 2 | CENTROIDS_AND_CENTERS |

### `a2xx_sq_surfaceformat`

| Value | Name |
|---|---|
| 0 | FMT_1_REVERSE |
| 1 | FMT_1 |
| 2 | FMT_8 |
| 3 | FMT_1_5_5_5 |
| 4 | FMT_5_6_5 |
| 5 | FMT_6_5_5 |
| 6 | FMT_8_8_8_8 |
| 7 | FMT_2_10_10_10 |
| 8 | FMT_8_A |
| 9 | FMT_8_B |
| 10 | FMT_8_8 |
| 11 | FMT_Cr_Y1_Cb_Y0 |
| 12 | FMT_Y1_Cr_Y0_Cb |
| 13 | FMT_5_5_5_1 |
| 14 | FMT_8_8_8_8_A |
| 15 | FMT_4_4_4_4 |
| 16 | FMT_8_8_8 |
| 18 | FMT_DXT1 |
| 19 | FMT_DXT2_3 |
| 20 | FMT_DXT4_5 |
| 21 | FMT_10_10_10_2 |
| 22 | FMT_24_8 |
| 24 | FMT_16 |
| 25 | FMT_16_16 |
| 26 | FMT_16_16_16_16 |
| 27 | FMT_16_EXPAND |
| 28 | FMT_16_16_EXPAND |
| 29 | FMT_16_16_16_16_EXPAND |
| 30 | FMT_16_FLOAT |
| 31 | FMT_16_16_FLOAT |
| 32 | FMT_16_16_16_16_FLOAT |
| 33 | FMT_32 |
| 34 | FMT_32_32 |
| 35 | FMT_32_32_32_32 |
| 36 | FMT_32_FLOAT |
| 37 | FMT_32_32_FLOAT |
| 38 | FMT_32_32_32_32_FLOAT |
| 39 | FMT_ATI_TC_RGB |
| 40 | FMT_ATI_TC_RGBA |
| 41 | FMT_ATI_TC_555_565_RGB |
| 42 | FMT_ATI_TC_555_565_RGBA |
| 43 | FMT_ATI_TC_RGBA_INTERP |
| 44 | FMT_ATI_TC_555_565_RGBA_INTERP |
| 46 | FMT_ETC1_RGBA_INTERP |
| 47 | FMT_ETC1_RGB |
| 48 | FMT_ETC1_RGBA |
| 49 | FMT_DXN |
| 51 | FMT_2_3_3 |
| 54 | FMT_2_10_10_10_AS_16_16_16_16 |
| 55 | FMT_10_10_10_2_AS_16_16_16_16 |
| 57 | FMT_32_32_32_FLOAT |
| 58 | FMT_DXT3A |
| 59 | FMT_DXT5A |
| 60 | FMT_CTX1 |

### `adreno_compare_func`

| Value | Name |
|---|---|
| 0 | FUNC_NEVER |
| 1 | FUNC_LESS |
| 2 | FUNC_EQUAL |
| 3 | FUNC_LEQUAL |
| 4 | FUNC_GREATER |
| 5 | FUNC_NOTEQUAL |
| 6 | FUNC_GEQUAL |
| 7 | FUNC_ALWAYS |

### `adreno_mmu_clnt_beh`

| Value | Name |
|---|---|
| 0 | BEH_NEVR |
| 1 | BEH_TRAN_RNG |
| 2 | BEH_TRAN_FLT |

### `adreno_pa_su_sc_draw`

| Value | Name |
|---|---|
| 0 | PC_DRAW_POINTS |
| 1 | PC_DRAW_LINES |
| 2 | PC_DRAW_TRIANGLES |

### `adreno_rb_blend_factor`

| Value | Name |
|---|---|
| 0 | FACTOR_ZERO |
| 1 | FACTOR_ONE |
| 4 | FACTOR_SRC_COLOR |
| 5 | FACTOR_ONE_MINUS_SRC_COLOR |
| 6 | FACTOR_SRC_ALPHA |
| 7 | FACTOR_ONE_MINUS_SRC_ALPHA |
| 8 | FACTOR_DST_COLOR |
| 9 | FACTOR_ONE_MINUS_DST_COLOR |
| 10 | FACTOR_DST_ALPHA |
| 11 | FACTOR_ONE_MINUS_DST_ALPHA |
| 12 | FACTOR_CONSTANT_COLOR |
| 13 | FACTOR_ONE_MINUS_CONSTANT_COLOR |
| 14 | FACTOR_CONSTANT_ALPHA |
| 15 | FACTOR_ONE_MINUS_CONSTANT_ALPHA |
| 16 | FACTOR_SRC_ALPHA_SATURATE |
| 20 | FACTOR_SRC1_COLOR |
| 21 | FACTOR_ONE_MINUS_SRC1_COLOR |
| 22 | FACTOR_SRC1_ALPHA |
| 23 | FACTOR_ONE_MINUS_SRC1_ALPHA |

### `adreno_rb_depth_format`

| Value | Name |
|---|---|
| 0 | DEPTHX_16 |
| 1 | DEPTHX_24_8 |
| 2 | DEPTHX_32 |

### `adreno_rb_dither_mode`

| Value | Name |
|---|---|
| 0 | DITHER_DISABLE |
| 1 | DITHER_ALWAYS |
| 2 | DITHER_IF_ALPHA_OFF |

### `adreno_rb_surface_endian`

| Value | Name |
|---|---|
| 0 | ENDIAN_NONE |
| 1 | ENDIAN_8IN16 |
| 2 | ENDIAN_8IN32 |
| 3 | ENDIAN_16IN32 |
| 4 | ENDIAN_8IN64 |
| 5 | ENDIAN_8IN128 |

### `adreno_stencil_op`

| Value | Name |
|---|---|
| 0 | STENCIL_KEEP |
| 1 | STENCIL_ZERO |
| 2 | STENCIL_REPLACE |
| 3 | STENCIL_INCR_CLAMP |
| 4 | STENCIL_DECR_CLAMP |
| 5 | STENCIL_INVERT |
| 6 | STENCIL_INCR_WRAP |
| 7 | STENCIL_DECR_WRAP |

### `pc_di_index_size`

| Value | Name |
|---|---|
| 0 | INDEX_SIZE_IGN |
| 0 | INDEX_SIZE_16_BIT |
| 1 | INDEX_SIZE_32_BIT |
| 2 | INDEX_SIZE_8_BIT |
| (none) | INDEX_SIZE_INVALID |

### `pc_di_primtype`

| Value | Name |
|---|---|
| 0 | DI_PT_NONE |
| 1 | DI_PT_POINTLIST_PSIZE |
| 2 | DI_PT_LINELIST |
| 3 | DI_PT_LINESTRIP |
| 4 | DI_PT_TRILIST |
| 5 | DI_PT_TRIFAN |
| 6 | DI_PT_TRISTRIP |
| 7 | DI_PT_LINELOOP |
| 8 | DI_PT_RECTLIST |
| 9 | DI_PT_POINTLIST |
| 0xa | DI_PT_LINE_ADJ |
| 0xb | DI_PT_LINESTRIP_ADJ |
| 0xc | DI_PT_TRI_ADJ |
| 0xd | DI_PT_TRISTRIP_ADJ |

### `pc_di_src_sel`

| Value | Name |
|---|---|
| 0 | DI_SRC_SEL_DMA |
| 1 | DI_SRC_SEL_IMMEDIATE |
| 2 | DI_SRC_SEL_AUTO_INDEX |
| 3 | DI_SRC_SEL_AUTO_XFB |

### `pc_di_vis_cull_mode`

| Value | Name |
|---|---|
| 0 | IGNORE_VISIBILITY |
| 1 | USE_VISIBILITY |

### `perf_mode_cnt`

| Value | Name |
|---|---|
| 0 | PERF_STATE_RESET |
| 1 | PERF_STATE_ENABLE |
| 2 | PERF_STATE_FREEZE |

### `sq_tex_aniso_filter`

| Value | Name |
|---|---|
| 0 | SQ_TEX_ANISO_FILTER_DISABLED |
| 1 | SQ_TEX_ANISO_FILTER_MAX_1_1 |
| 2 | SQ_TEX_ANISO_FILTER_MAX_2_1 |
| 3 | SQ_TEX_ANISO_FILTER_MAX_4_1 |
| 4 | SQ_TEX_ANISO_FILTER_MAX_8_1 |
| 5 | SQ_TEX_ANISO_FILTER_MAX_16_1 |
| 7 | SQ_TEX_ANISO_FILTER_USE_FETCH_CONST |

### `sq_tex_border_color`

| Value | Name |
|---|---|
| 0 | SQ_TEX_BORDER_COLOR_BLACK |
| 1 | SQ_TEX_BORDER_COLOR_WHITE |
| 2 | SQ_TEX_BORDER_COLOR_ACBYCR_BLACK |
| 3 | SQ_TEX_BORDER_COLOR_ACBCRY_BLACK |

### `sq_tex_clamp`

| Value | Name |
|---|---|
| 0 | SQ_TEX_WRAP |
| 1 | SQ_TEX_MIRROR |
| 2 | SQ_TEX_CLAMP_LAST_TEXEL |
| 3 | SQ_TEX_MIRROR_ONCE_LAST_TEXEL |
| 4 | SQ_TEX_CLAMP_HALF_BORDER |
| 5 | SQ_TEX_MIRROR_ONCE_HALF_BORDER |
| 6 | SQ_TEX_CLAMP_BORDER |
| 7 | SQ_TEX_MIRROR_ONCE_BORDER |

### `sq_tex_clamp_policy`

| Value | Name |
|---|---|
| 0 | SQ_TEX_CLAMP_POLICY_D3D |
| 1 | SQ_TEX_CLAMP_POLICY_OGL |

### `sq_tex_dimension`

| Value | Name |
|---|---|
| 0 | SQ_TEX_DIMENSION_1D |
| 1 | SQ_TEX_DIMENSION_2D |
| 2 | SQ_TEX_DIMENSION_3D |
| 3 | SQ_TEX_DIMENSION_CUBE |

### `sq_tex_endian`

| Value | Name |
|---|---|
| 0 | SQ_TEX_ENDIAN_NONE |
| 1 | SQ_TEX_ENDIAN_8IN16 |
| 2 | SQ_TEX_ENDIAN_8IN32 |
| 3 | SQ_TEX_ENDIAN_16IN32 |

### `sq_tex_filter`

| Value | Name |
|---|---|
| 0 | SQ_TEX_FILTER_POINT |
| 1 | SQ_TEX_FILTER_BILINEAR |
| 2 | SQ_TEX_FILTER_BASEMAP |
| 3 | SQ_TEX_FILTER_USE_FETCH_CONST |

### `sq_tex_num_format`

| Value | Name |
|---|---|
| 0 | SQ_TEX_NUM_FORMAT_FRAC |
| 1 | SQ_TEX_NUM_FORMAT_INT |

### `sq_tex_sign`

| Value | Name |
|---|---|
| 0 | SQ_TEX_SIGN_UNSIGNED |
| 1 | SQ_TEX_SIGN_SIGNED |
| 2 | SQ_TEX_SIGN_UNSIGNED_BIASED |
| 3 | SQ_TEX_SIGN_GAMMA |

### `sq_tex_swiz`

| Value | Name |
|---|---|
| 0 | SQ_TEX_X |
| 1 | SQ_TEX_Y |
| 2 | SQ_TEX_Z |
| 3 | SQ_TEX_W |
| 4 | SQ_TEX_ZERO |
| 5 | SQ_TEX_ONE |

### `sq_tex_type`

| Value | Name |
|---|---|
| 0 | SQ_TEX_TYPE_INVALID_TEXTURE |
| 1 | SQ_TEX_TYPE_INVALID_BUFFER |
| 2 | SQ_TEX_TYPE_VALID_TEXTURE |
| 3 | SQ_TEX_TYPE_VALID_BUFFER |

## Register ranges captured in a GPU state dump

The Linux driver reads these inclusive ranges when it records the GPU state after a hang (each range is believed to be
safe to read on that chip). Generated from the `a200_registers`, `a220_registers` and `a225_registers` tables in
`drivers/gpu/drm/msm/adreno/a2xx_gpu.c` (Linux 7.4-rc7).

### A200 (100 ranges)

0x0000-0x0002, 0x0004-0x000b, 0x003b-0x003d, 0x0040-0x0044, 0x0046-0x0047, 0x01c0-0x01c1, 0x01c3-0x01c8, 0x01d5-0x01d9,
0x01dc-0x01dd, 0x01ea, 0x01ee-0x01f3, 0x01f6-0x01f7, 0x01fc-0x01ff, 0x0391-0x0392, 0x039b-0x039e, 0x03b2-0x03b5,
0x03b7, 0x03f8-0x03fb, 0x0440, 0x0443-0x0444, 0x044b, 0x044d-0x044f, 0x0452, 0x0454-0x045b,
0x047f, 0x0578-0x0587, 0x05c9, 0x05d0, 0x0601-0x0604, 0x0606-0x0609, 0x060b-0x060e, 0x0613-0x0614,
0x0a29-0x0a2b, 0x0a2f-0x0a31, 0x0a40-0x0a43, 0x0a45, 0x0a4e-0x0a4f, 0x0c2c, 0x0c30, 0x0c38-0x0c3c,
0x0c40, 0x0c44, 0x0c80-0x0c86, 0x0c88-0x0c94, 0x0c99-0x0c9a, 0x0ca4-0x0ca5, 0x0d00-0x0d03, 0x0d06,
0x0d08-0x0d0b, 0x0d34-0x0d35, 0x0dae-0x0dc1, 0x0dc8-0x0dd4, 0x0dd8-0x0dd9, 0x0e00, 0x0e02-0x0e04, 0x0e17-0x0e1e,
0x0ec0-0x0ec9, 0x0ecb-0x0ecc, 0x0ed0, 0x0ed4-0x0ed7, 0x0ee0-0x0ee2, 0x0f01-0x0f02, 0x0f0c, 0x0f0e-0x0f12,
0x0f26-0x0f2a, 0x0f2c, 0x2000-0x2002, 0x2006-0x200f, 0x2080-0x2082, 0x2100-0x2109, 0x210c-0x2114, 0x2180-0x2184,
0x21f5-0x21f7, 0x2200-0x2208, 0x2280-0x2283, 0x2293-0x2294, 0x2300-0x2308, 0x2312, 0x2316-0x231d, 0x2324-0x2326,
0x2380-0x2383, 0x2400-0x2402, 0x2406-0x240f, 0x2480-0x2482, 0x2500-0x2509, 0x250c-0x2514, 0x2580-0x2584, 0x25f5-0x25f7,
0x2600-0x2608, 0x2680-0x2683, 0x2693-0x2694, 0x2700-0x2708, 0x2712, 0x2716-0x271d, 0x2724-0x2726, 0x2780-0x2783,
0x4000-0x4003, 0x4800-0x4805, 0x4900, 0x4908

### A220 (102 ranges)

0x0000-0x0002, 0x0004-0x000b, 0x003b-0x003d, 0x0040-0x0044, 0x0046-0x0047, 0x01c0-0x01c1, 0x01c3-0x01c8, 0x01d5-0x01d9,
0x01dc-0x01dd, 0x01ea, 0x01ee-0x01f3, 0x01f6-0x01f7, 0x01fc-0x01ff, 0x0391-0x0392, 0x039b-0x039e, 0x03b2-0x03b5,
0x03b7, 0x03f8-0x03fb, 0x0440, 0x0443-0x0444, 0x044b, 0x044d-0x044f, 0x0452, 0x0454-0x045b,
0x047f, 0x0578-0x0587, 0x05c9, 0x05d0, 0x0601-0x0604, 0x0606-0x0609, 0x060b-0x060e, 0x0613-0x0614,
0x0a29-0x0a2b, 0x0a2f-0x0a31, 0x0a40, 0x0a42-0x0a43, 0x0a45, 0x0a4e-0x0a4f, 0x0c30, 0x0c38-0x0c39,
0x0c3c, 0x0c80-0x0c81, 0x0c88-0x0c93, 0x0d00-0x0d03, 0x0d05-0x0d06, 0x0d08-0x0d0b, 0x0d34-0x0d35, 0x0dae-0x0dc1,
0x0dc8-0x0dd4, 0x0dd8-0x0dd9, 0x0e00, 0x0e02-0x0e04, 0x0e17-0x0e1e, 0x0ec0-0x0ec9, 0x0ecb-0x0ecc, 0x0ed0,
0x0ed4-0x0ed7, 0x0ee0-0x0ee2, 0x0f01-0x0f02, 0x2000-0x2002, 0x2006-0x200f, 0x2080-0x2082, 0x2100-0x2102, 0x2104-0x2109,
0x210c-0x2114, 0x2180-0x2184, 0x21f5-0x21f7, 0x2200-0x2202, 0x2204, 0x2208, 0x2280-0x2282, 0x2294,
0x2300-0x2308, 0x2309-0x230a, 0x2312, 0x2316, 0x2318-0x231d, 0x2324-0x2326, 0x2380-0x2383, 0x2400-0x2402,
0x2406-0x240f, 0x2480-0x2482, 0x2500-0x2502, 0x2504-0x2509, 0x250c-0x2514, 0x2580-0x2584, 0x25f5-0x25f7, 0x2600-0x2602,
0x2604-0x2606, 0x2608, 0x2680-0x2682, 0x2694, 0x2700-0x2708, 0x2712, 0x2716, 0x2718-0x271d,
0x2724-0x2726, 0x2780-0x2783, 0x4000-0x4003, 0x4800-0x4805, 0x4900, 0x4908

### A225 (109 ranges)

0x0000-0x0002, 0x0004-0x000b, 0x003b-0x003d, 0x0040-0x0044, 0x0046-0x0047, 0x013c, 0x0140-0x014f, 0x01c0-0x01c1,
0x01c3-0x01c8, 0x01d5-0x01d9, 0x01dc-0x01dd, 0x01ea, 0x01ee-0x01f3, 0x01f6-0x01f7, 0x01fc-0x01ff, 0x0391-0x0392,
0x039b-0x039e, 0x03b2-0x03b5, 0x03b7, 0x03f8-0x03fb, 0x0440, 0x0443-0x0444, 0x044b, 0x044d-0x044f,
0x0452, 0x0454-0x045b, 0x047f, 0x0578-0x0587, 0x05c9, 0x05d0, 0x0601-0x0604, 0x0606-0x0609,
0x060b-0x060e, 0x0613-0x0614, 0x0a29-0x0a2b, 0x0a2f-0x0a31, 0x0a40, 0x0a42-0x0a43, 0x0a45, 0x0a4e-0x0a4f,
0x0c01-0x0c1d, 0x0c30, 0x0c38-0x0c39, 0x0c3c, 0x0c80-0x0c81, 0x0c88-0x0c93, 0x0d00-0x0d03, 0x0d05-0x0d06,
0x0d08-0x0d0b, 0x0d34-0x0d35, 0x0dae-0x0dc1, 0x0dc8-0x0dd4, 0x0dd8-0x0dd9, 0x0e00, 0x0e02-0x0e04, 0x0e17-0x0e1e,
0x0ec0-0x0ec9, 0x0ecb-0x0ecc, 0x0ed0, 0x0ed4-0x0ed7, 0x0ee0-0x0ee2, 0x0f01-0x0f02, 0x2000-0x200f, 0x2080-0x2082,
0x2100-0x2109, 0x210c-0x2114, 0x2180-0x2184, 0x21f5-0x21f7, 0x2200-0x2202, 0x2204-0x2206, 0x2208-0x2210, 0x2220-0x2222,
0x2280-0x2282, 0x2294, 0x2297, 0x2300-0x230a, 0x2312, 0x2315-0x2316, 0x2318-0x231d, 0x2324-0x2326,
0x2340-0x2357, 0x2360, 0x2380-0x2383, 0x2400-0x240f, 0x2480-0x2482, 0x2500-0x2509, 0x250c-0x2514, 0x2580-0x2584,
0x25f5-0x25f7, 0x2600-0x2602, 0x2604-0x2606, 0x2608-0x2610, 0x2620-0x2622, 0x2680-0x2682, 0x2694, 0x2697,
0x2700-0x270a, 0x2712, 0x2715-0x2716, 0x2718-0x271d, 0x2724-0x2726, 0x2740-0x2757, 0x2760, 0x2780-0x2783,
0x4000-0x4003, 0x4800-0x4806, 0x4808, 0x4900, 0x4908
