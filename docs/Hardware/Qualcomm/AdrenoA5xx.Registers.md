# Qualcomm Adreno A5xx: register reference

Companion of [AdrenoA5xx.md](AdrenoA5xx.md). Generated from the freedreno register database; the main document explains the
registers a driver must program and in which order. This file lists every register of the A5XX domain with its fields.

- Offsets are dword indices. The MMIO byte offset is `offset * 4` from the start of the GPU register region; PKT4 packets
  take the dword index directly. An array element `NAME[n].FIELD` is at `base + n * stride + field offset`.
- "64" in the width column marks a 64-bit register pair (low dword at the offset, high dword at offset + 1).
- Field bits are given as `[high:low]`. Types name an enum in [AdrenoA5xx.Enums.md](AdrenoA5xx.Enums.md) unless they are one
  of: `uint`, `int`, `hex`, `boolean`, `float` (IEEE single), `fixed`/`ufixed` (signed/unsigned fixed point with the given
  number of fractional bits), `address` (GPU virtual address the hardware reads from), `waddress` (GPU virtual address
  the hardware writes to),
  `a3xx_regid` (shader register id: `(reg << 2) | component`, 0xfc = none).
- Registers without fields are written as a whole value; their meaning is described in the main document where known.
  Names starting with `UNKNOWN_` have no known meaning; the values a driver writes to them are in the main document.
- Access is not recorded in the database. Status, counter and `*_STATUS*` registers are read-only; `*_CLEAR_CMD`/`*_CMD`
  registers are write-only; everything else is read/write (unverified for individual registers).

## Blocks

| Block | Registers | Offset range |
|---|---|---|
| [RBBM](#rbbm) | 410 | 0x0004-0xf810 |
| [CP](#cp) | 83 | 0x0800-0xa86b |
| [VSC](#vsc) | 10 | 0x0bc1-0x0cdd |
| [UNKNOWN](#unknown) | 18 | 0x0bc5-0xe7d9 |
| [GRAS](#gras) | 55 | 0x0c81-0xe104 |
| [RB](#rb) | 112 | 0x0cc4-0xe267 |
| [PC](#pc) | 26 | 0x0d00-0xe3b0 |
| [HLSQ](#hlsq) | 58 | 0x0e00-0xe7dd |
| [VFD](#vfd) | 25 | 0x0e41-0xe4f0 |
| [VPC](#vpc) | 28 | 0x0e60-0xe2ac |
| [UCHE](#uche) | 34 | 0x0e80-0xa863 |
| [SP](#sp) | 77 | 0x0ec0-0xe661 |
| [TPL1](#tpl1) | 41 | 0x0f01-0xe764 |
| [VBIF](#vbif) | 45 | 0x3000-0x311a |
| [GPMU](#gpmu) | 55 | 0x8800-0xb9a0 |
| [TP](#tp) | 8 | 0xa848-0xa84f |
| [CCU](#ccu) | 4 | 0xa858-0xa85b |
| [GDPM](#gdpm) | 4 | 0xb80c-0xb811 |
| [GPU](#gpu) | 6 | 0xc41a-0xc557 |

## RBBM

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0004 | RBBM_CFG_DBGBUS_SEL_A | 32 |  |  |
| 0x0005 | RBBM_CFG_DBGBUS_SEL_B | 32 |  |  |
| 0x0006 | RBBM_CFG_DBGBUS_SEL_C | 32 |  |  |
| 0x0007 | RBBM_CFG_DBGBUS_SEL_D | 32 |  |  |
| 0x0008 | RBBM_CFG_DBGBUS_CNTLT | 32 |  |  |
| 0x0009 | RBBM_CFG_DBGBUS_CNTLM | 32 |  |  |
| 0x000a | RBBM_CFG_DBGBUS_OPL | 32 |  |  |
| 0x000b | RBBM_CFG_DBGBUS_OPE | 32 |  |  |
| 0x000c | RBBM_CFG_DBGBUS_IVTL_0 | 32 |  |  |
| 0x000d | RBBM_CFG_DBGBUS_IVTL_1 | 32 |  |  |
| 0x000e | RBBM_CFG_DBGBUS_IVTL_2 | 32 |  |  |
| 0x000f | RBBM_CFG_DBGBUS_IVTL_3 | 32 |  |  |
| 0x0010 | RBBM_CFG_DBGBUS_MASKL_0 | 32 |  |  |
| 0x0011 | RBBM_CFG_DBGBUS_MASKL_1 | 32 |  |  |
| 0x0012 | RBBM_CFG_DBGBUS_MASKL_2 | 32 |  |  |
| 0x0013 | RBBM_CFG_DBGBUS_MASKL_3 | 32 |  |  |
| 0x0014 | RBBM_CFG_DBGBUS_BYTEL_0 | 32 |  |  |
| 0x0015 | RBBM_CFG_DBGBUS_BYTEL_1 | 32 |  |  |
| 0x0016 | RBBM_CFG_DBGBUS_IVTE_0 | 32 |  |  |
| 0x0017 | RBBM_CFG_DBGBUS_IVTE_1 | 32 |  |  |
| 0x0018 | RBBM_CFG_DBGBUS_IVTE_2 | 32 |  |  |
| 0x0018 | RBBM_CFG_DEBBUS_CTLTM_ENABLE_SHIFT | 32 |  |  |
| 0x0019 | RBBM_CFG_DBGBUS_IVTE_3 | 32 |  |  |
| 0x001a | RBBM_CFG_DBGBUS_MASKE_0 | 32 |  |  |
| 0x001b | RBBM_CFG_DBGBUS_MASKE_1 | 32 |  |  |
| 0x001c | RBBM_CFG_DBGBUS_MASKE_2 | 32 |  |  |
| 0x001d | RBBM_CFG_DBGBUS_MASKE_3 | 32 |  |  |
| 0x001e | RBBM_CFG_DBGBUS_NIBBLEE | 32 |  |  |
| 0x001f | RBBM_CFG_DBGBUS_PTRC0 | 32 |  |  |
| 0x0020 | RBBM_CFG_DBGBUS_PTRC1 | 32 |  |  |
| 0x0021 | RBBM_CFG_DBGBUS_LOADREG | 32 |  |  |
| 0x0022 | RBBM_CFG_DBGBUS_IDX | 32 |  |  |
| 0x0023 | RBBM_CFG_DBGBUS_CLRC | 32 |  |  |
| 0x0024 | RBBM_CFG_DBGBUS_LOADIVT | 32 |  |  |
| 0x002f | RBBM_INTERFACE_HANG_INT_CNTL | 32 |  |  |
| 0x0037 | RBBM_INT_CLEAR_CMD | 32 |  |  |
| 0x0038 | RBBM_INT_0_MASK | 32 |  | ISDB_UNDER_DEBUG [31]<br>ISDB_CPU_IRQ [30]<br>GPMU_FIRMWARE [29]<br>GPMU_VOLTAGE_DROOP [28]<br>DEBBUS_INTR_1 [27]<br>DEBBUS_INTR_0 [26]<br>UCHE_TRAP_INTR [25]<br>UCHE_OOB_ACCESS [24]<br>MISC_HANG_DETECT [23]<br>RBBM_ATB_BUS_OVERFLOW [22]<br>CP_CACHE_FLUSH_TS [20]<br>CP_WT_DONE_TS [18]<br>CP_RB_DONE_TS [17]<br>CP_RB [15]<br>CP_IB1 [14]<br>CP_IB2 [13]<br>CP_CCU_RESOLVE_TS [12]<br>CP_CCU_FLUSH_COLOR_TS [11]<br>CP_CCU_FLUSH_DEPTH_TS [10]<br>CP_HW_ERROR [9]<br>CP_SW [8]<br>RBBM_GPC_ERROR [7]<br>RBBM_ATB_ASYNC_OVERFLOW [6]<br>RBBM_ETS_MS_TIMEOUT [5]<br>RBBM_PFP_MS_TIMEOUT [4]<br>RBBM_ME_MS_TIMEOUT [3]<br>RBBM_TRANSFER_TIMEOUT [2]<br>RBBM_AHB_ERROR [1]<br>RBBM_GPU_IDLE [0] |
| 0x003f | RBBM_AHB_DBG_CNTL | 32 |  |  |
| 0x0041 | RBBM_EXT_VBIF_DBG_CNTL | 32 |  |  |
| 0x0043 | RBBM_SW_RESET_CMD | 32 |  |  |
| 0x0045 | RBBM_BLOCK_SW_RESET_CMD | 32 |  |  |
| 0x0046 | RBBM_BLOCK_SW_RESET_CMD2 | 32 |  |  |
| 0x0048 | RBBM_DBG_LO_HI_GPIO | 32 |  |  |
| 0x0049 | RBBM_EXT_TRACE_BUS_CNTL | 32 |  |  |
| 0x004a | RBBM_CLOCK_CNTL_TP0 | 32 |  |  |
| 0x004b | RBBM_CLOCK_CNTL_TP1 | 32 |  |  |
| 0x004c | RBBM_CLOCK_CNTL_TP2 | 32 |  |  |
| 0x004d | RBBM_CLOCK_CNTL_TP3 | 32 |  |  |
| 0x004e | RBBM_CLOCK_CNTL2_TP0 | 32 |  |  |
| 0x004f | RBBM_CLOCK_CNTL2_TP1 | 32 |  |  |
| 0x0050 | RBBM_CLOCK_CNTL2_TP2 | 32 |  |  |
| 0x0051 | RBBM_CLOCK_CNTL2_TP3 | 32 |  |  |
| 0x0052 | RBBM_CLOCK_CNTL3_TP0 | 32 |  |  |
| 0x0053 | RBBM_CLOCK_CNTL3_TP1 | 32 |  |  |
| 0x0054 | RBBM_CLOCK_CNTL3_TP2 | 32 |  |  |
| 0x0055 | RBBM_CLOCK_CNTL3_TP3 | 32 |  |  |
| 0x0059 | RBBM_READ_AHB_THROUGH_DBG | 32 |  |  |
| 0x005a | RBBM_CLOCK_CNTL_UCHE | 32 |  |  |
| 0x005b | RBBM_CLOCK_CNTL2_UCHE | 32 |  |  |
| 0x005c | RBBM_CLOCK_CNTL3_UCHE | 32 |  |  |
| 0x005d | RBBM_CLOCK_CNTL4_UCHE | 32 |  |  |
| 0x005e | RBBM_CLOCK_HYST_UCHE | 32 |  |  |
| 0x005f | RBBM_CLOCK_DELAY_UCHE | 32 |  |  |
| 0x0060 | RBBM_CLOCK_MODE_GPC | 32 |  |  |
| 0x0061 | RBBM_CLOCK_DELAY_GPC | 32 |  |  |
| 0x0062 | RBBM_CLOCK_HYST_GPC | 32 |  |  |
| 0x0063 | RBBM_CLOCK_CNTL_TSE_RAS_RBBM | 32 |  |  |
| 0x0064 | RBBM_CLOCK_HYST_TSE_RAS_RBBM | 32 |  |  |
| 0x0065 | RBBM_CLOCK_DELAY_TSE_RAS_RBBM | 32 |  |  |
| 0x0066 | RBBM_CLOCK_DELAY_HLSQ | 32 |  |  |
| 0x0067 | RBBM_CLOCK_CNTL | 32 |  |  |
| 0x0068 | RBBM_CLOCK_CNTL_SP0 | 32 |  |  |
| 0x0069 | RBBM_CLOCK_CNTL_SP1 | 32 |  |  |
| 0x006a | RBBM_CLOCK_CNTL_SP2 | 32 |  |  |
| 0x006b | RBBM_CLOCK_CNTL_SP3 | 32 |  |  |
| 0x006c | RBBM_CLOCK_CNTL2_SP0 | 32 |  |  |
| 0x006d | RBBM_CLOCK_CNTL2_SP1 | 32 |  |  |
| 0x006e | RBBM_CLOCK_CNTL2_SP2 | 32 |  |  |
| 0x006f | RBBM_CLOCK_CNTL2_SP3 | 32 |  |  |
| 0x0070 | RBBM_CLOCK_HYST_SP0 | 32 |  |  |
| 0x0071 | RBBM_CLOCK_HYST_SP1 | 32 |  |  |
| 0x0072 | RBBM_CLOCK_HYST_SP2 | 32 |  |  |
| 0x0073 | RBBM_CLOCK_HYST_SP3 | 32 |  |  |
| 0x0074 | RBBM_CLOCK_DELAY_SP0 | 32 |  |  |
| 0x0075 | RBBM_CLOCK_DELAY_SP1 | 32 |  |  |
| 0x0076 | RBBM_CLOCK_DELAY_SP2 | 32 |  |  |
| 0x0077 | RBBM_CLOCK_DELAY_SP3 | 32 |  |  |
| 0x0078 | RBBM_CLOCK_CNTL_RB0 | 32 |  |  |
| 0x0079 | RBBM_CLOCK_CNTL_RB1 | 32 |  |  |
| 0x007a | RBBM_CLOCK_CNTL_RB2 | 32 |  |  |
| 0x007b | RBBM_CLOCK_CNTL_RB3 | 32 |  |  |
| 0x007c | RBBM_CLOCK_CNTL2_RB0 | 32 |  |  |
| 0x007d | RBBM_CLOCK_CNTL2_RB1 | 32 |  |  |
| 0x007e | RBBM_CLOCK_CNTL2_RB2 | 32 |  |  |
| 0x007f | RBBM_CLOCK_CNTL2_RB3 | 32 |  |  |
| 0x0080 | RBBM_CLOCK_HYST_RAC | 32 |  |  |
| 0x0081 | RBBM_CLOCK_DELAY_RAC | 32 |  |  |
| 0x0082 | RBBM_CLOCK_CNTL_CCU0 | 32 |  |  |
| 0x0083 | RBBM_CLOCK_CNTL_CCU1 | 32 |  |  |
| 0x0084 | RBBM_CLOCK_CNTL_CCU2 | 32 |  |  |
| 0x0085 | RBBM_CLOCK_CNTL_CCU3 | 32 |  |  |
| 0x0086 | RBBM_CLOCK_HYST_RB_CCU0 | 32 |  |  |
| 0x0087 | RBBM_CLOCK_HYST_RB_CCU1 | 32 |  |  |
| 0x0088 | RBBM_CLOCK_HYST_RB_CCU2 | 32 |  |  |
| 0x0089 | RBBM_CLOCK_HYST_RB_CCU3 | 32 |  |  |
| 0x008a | RBBM_CLOCK_CNTL_RAC | 32 |  |  |
| 0x008b | RBBM_CLOCK_CNTL2_RAC | 32 |  |  |
| 0x008c | RBBM_CLOCK_DELAY_RB_CCU_L1_0 | 32 |  |  |
| 0x008d | RBBM_CLOCK_DELAY_RB_CCU_L1_1 | 32 |  |  |
| 0x008e | RBBM_CLOCK_DELAY_RB_CCU_L1_2 | 32 |  |  |
| 0x008f | RBBM_CLOCK_DELAY_RB_CCU_L1_3 | 32 |  |  |
| 0x0090 | RBBM_CLOCK_HYST_VFD | 32 |  |  |
| 0x0091 | RBBM_CLOCK_MODE_VFD | 32 |  |  |
| 0x0092 | RBBM_CLOCK_DELAY_VFD | 32 |  |  |
| 0x0093 | RBBM_AHB_CNTL0 | 32 |  |  |
| 0x0094 | RBBM_AHB_CNTL1 | 32 |  |  |
| 0x0095 | RBBM_AHB_CNTL2 | 32 |  |  |
| 0x0096 | RBBM_AHB_CMD | 32 |  |  |
| 0x009c | RBBM_INTERFACE_HANG_MASK_CNTL11 | 32 |  |  |
| 0x009d | RBBM_INTERFACE_HANG_MASK_CNTL12 | 32 |  |  |
| 0x009e | RBBM_INTERFACE_HANG_MASK_CNTL13 | 32 |  |  |
| 0x009f | RBBM_INTERFACE_HANG_MASK_CNTL14 | 32 |  |  |
| 0x00a0 | RBBM_INTERFACE_HANG_MASK_CNTL15 | 32 |  |  |
| 0x00a1 | RBBM_INTERFACE_HANG_MASK_CNTL16 | 32 |  |  |
| 0x00a2 | RBBM_INTERFACE_HANG_MASK_CNTL17 | 32 |  |  |
| 0x00a3 | RBBM_INTERFACE_HANG_MASK_CNTL18 | 32 |  |  |
| 0x00a4 | RBBM_CLOCK_DELAY_TP0 | 32 |  |  |
| 0x00a5 | RBBM_CLOCK_DELAY_TP1 | 32 |  |  |
| 0x00a6 | RBBM_CLOCK_DELAY_TP2 | 32 |  |  |
| 0x00a7 | RBBM_CLOCK_DELAY_TP3 | 32 |  |  |
| 0x00a8 | RBBM_CLOCK_DELAY2_TP0 | 32 |  |  |
| 0x00a9 | RBBM_CLOCK_DELAY2_TP1 | 32 |  |  |
| 0x00aa | RBBM_CLOCK_DELAY2_TP2 | 32 |  |  |
| 0x00ab | RBBM_CLOCK_DELAY2_TP3 | 32 |  |  |
| 0x00ac | RBBM_CLOCK_DELAY3_TP0 | 32 |  |  |
| 0x00ad | RBBM_CLOCK_DELAY3_TP1 | 32 |  |  |
| 0x00ae | RBBM_CLOCK_DELAY3_TP2 | 32 |  |  |
| 0x00af | RBBM_CLOCK_DELAY3_TP3 | 32 |  |  |
| 0x00b0 | RBBM_CLOCK_HYST_TP0 | 32 |  |  |
| 0x00b1 | RBBM_CLOCK_HYST_TP1 | 32 |  |  |
| 0x00b2 | RBBM_CLOCK_HYST_TP2 | 32 |  |  |
| 0x00b3 | RBBM_CLOCK_HYST_TP3 | 32 |  |  |
| 0x00b4 | RBBM_CLOCK_HYST2_TP0 | 32 |  |  |
| 0x00b5 | RBBM_CLOCK_HYST2_TP1 | 32 |  |  |
| 0x00b6 | RBBM_CLOCK_HYST2_TP2 | 32 |  |  |
| 0x00b7 | RBBM_CLOCK_HYST2_TP3 | 32 |  |  |
| 0x00b8 | RBBM_CLOCK_HYST3_TP0 | 32 |  |  |
| 0x00b9 | RBBM_CLOCK_HYST3_TP1 | 32 |  |  |
| 0x00ba | RBBM_CLOCK_HYST3_TP2 | 32 |  |  |
| 0x00bb | RBBM_CLOCK_HYST3_TP3 | 32 |  |  |
| 0x00c8 | RBBM_CLOCK_CNTL_GPMU | 32 |  |  |
| 0x00c9 | RBBM_CLOCK_DELAY_GPMU | 32 |  |  |
| 0x00ca | RBBM_CLOCK_HYST_GPMU | 32 |  |  |
| 0x03a0 | RBBM_PERFCTR_CP_0_LO | 32 |  |  |
| 0x03a1 | RBBM_PERFCTR_CP_0_HI | 32 |  |  |
| 0x03a2 | RBBM_PERFCTR_CP_1_LO | 32 |  |  |
| 0x03a3 | RBBM_PERFCTR_CP_1_HI | 32 |  |  |
| 0x03a4 | RBBM_PERFCTR_CP_2_LO | 32 |  |  |
| 0x03a5 | RBBM_PERFCTR_CP_2_HI | 32 |  |  |
| 0x03a6 | RBBM_PERFCTR_CP_3_LO | 32 |  |  |
| 0x03a7 | RBBM_PERFCTR_CP_3_HI | 32 |  |  |
| 0x03a8 | RBBM_PERFCTR_CP_4_LO | 32 |  |  |
| 0x03a9 | RBBM_PERFCTR_CP_4_HI | 32 |  |  |
| 0x03aa | RBBM_PERFCTR_CP_5_LO | 32 |  |  |
| 0x03ab | RBBM_PERFCTR_CP_5_HI | 32 |  |  |
| 0x03ac | RBBM_PERFCTR_CP_6_LO | 32 |  |  |
| 0x03ad | RBBM_PERFCTR_CP_6_HI | 32 |  |  |
| 0x03ae | RBBM_PERFCTR_CP_7_LO | 32 |  |  |
| 0x03af | RBBM_PERFCTR_CP_7_HI | 32 |  |  |
| 0x03b0 | RBBM_PERFCTR_RBBM_0_LO | 32 |  |  |
| 0x03b1 | RBBM_PERFCTR_RBBM_0_HI | 32 |  |  |
| 0x03b2 | RBBM_PERFCTR_RBBM_1_LO | 32 |  |  |
| 0x03b3 | RBBM_PERFCTR_RBBM_1_HI | 32 |  |  |
| 0x03b4 | RBBM_PERFCTR_RBBM_2_LO | 32 |  |  |
| 0x03b5 | RBBM_PERFCTR_RBBM_2_HI | 32 |  |  |
| 0x03b6 | RBBM_PERFCTR_RBBM_3_LO | 32 |  |  |
| 0x03b7 | RBBM_PERFCTR_RBBM_3_HI | 32 |  |  |
| 0x03b8 | RBBM_PERFCTR_PC_0_LO | 32 |  |  |
| 0x03b9 | RBBM_PERFCTR_PC_0_HI | 32 |  |  |
| 0x03ba | RBBM_PERFCTR_PC_1_LO | 32 |  |  |
| 0x03bb | RBBM_PERFCTR_PC_1_HI | 32 |  |  |
| 0x03bc | RBBM_PERFCTR_PC_2_LO | 32 |  |  |
| 0x03bd | RBBM_PERFCTR_PC_2_HI | 32 |  |  |
| 0x03be | RBBM_PERFCTR_PC_3_LO | 32 |  |  |
| 0x03bf | RBBM_PERFCTR_PC_3_HI | 32 |  |  |
| 0x03c0 | RBBM_PERFCTR_PC_4_LO | 32 |  |  |
| 0x03c1 | RBBM_PERFCTR_PC_4_HI | 32 |  |  |
| 0x03c2 | RBBM_PERFCTR_PC_5_LO | 32 |  |  |
| 0x03c3 | RBBM_PERFCTR_PC_5_HI | 32 |  |  |
| 0x03c4 | RBBM_PERFCTR_PC_6_LO | 32 |  |  |
| 0x03c5 | RBBM_PERFCTR_PC_6_HI | 32 |  |  |
| 0x03c6 | RBBM_PERFCTR_PC_7_LO | 32 |  |  |
| 0x03c7 | RBBM_PERFCTR_PC_7_HI | 32 |  |  |
| 0x03c8 | RBBM_PERFCTR_VFD_0_LO | 32 |  |  |
| 0x03c9 | RBBM_PERFCTR_VFD_0_HI | 32 |  |  |
| 0x03ca | RBBM_PERFCTR_VFD_1_LO | 32 |  |  |
| 0x03cb | RBBM_PERFCTR_VFD_1_HI | 32 |  |  |
| 0x03cc | RBBM_PERFCTR_VFD_2_LO | 32 |  |  |
| 0x03cd | RBBM_PERFCTR_VFD_2_HI | 32 |  |  |
| 0x03ce | RBBM_PERFCTR_VFD_3_LO | 32 |  |  |
| 0x03cf | RBBM_PERFCTR_VFD_3_HI | 32 |  |  |
| 0x03d0 | RBBM_PERFCTR_VFD_4_LO | 32 |  |  |
| 0x03d1 | RBBM_PERFCTR_VFD_4_HI | 32 |  |  |
| 0x03d2 | RBBM_PERFCTR_VFD_5_LO | 32 |  |  |
| 0x03d3 | RBBM_PERFCTR_VFD_5_HI | 32 |  |  |
| 0x03d4 | RBBM_PERFCTR_VFD_6_LO | 32 |  |  |
| 0x03d5 | RBBM_PERFCTR_VFD_6_HI | 32 |  |  |
| 0x03d6 | RBBM_PERFCTR_VFD_7_LO | 32 |  |  |
| 0x03d7 | RBBM_PERFCTR_VFD_7_HI | 32 |  |  |
| 0x03d8 | RBBM_PERFCTR_HLSQ_0_LO | 32 |  |  |
| 0x03d9 | RBBM_PERFCTR_HLSQ_0_HI | 32 |  |  |
| 0x03da | RBBM_PERFCTR_HLSQ_1_LO | 32 |  |  |
| 0x03db | RBBM_PERFCTR_HLSQ_1_HI | 32 |  |  |
| 0x03dc | RBBM_PERFCTR_HLSQ_2_LO | 32 |  |  |
| 0x03dd | RBBM_PERFCTR_HLSQ_2_HI | 32 |  |  |
| 0x03de | RBBM_PERFCTR_HLSQ_3_LO | 32 |  |  |
| 0x03df | RBBM_PERFCTR_HLSQ_3_HI | 32 |  |  |
| 0x03e0 | RBBM_PERFCTR_HLSQ_4_LO | 32 |  |  |
| 0x03e1 | RBBM_PERFCTR_HLSQ_4_HI | 32 |  |  |
| 0x03e2 | RBBM_PERFCTR_HLSQ_5_LO | 32 |  |  |
| 0x03e3 | RBBM_PERFCTR_HLSQ_5_HI | 32 |  |  |
| 0x03e4 | RBBM_PERFCTR_HLSQ_6_LO | 32 |  |  |
| 0x03e5 | RBBM_PERFCTR_HLSQ_6_HI | 32 |  |  |
| 0x03e6 | RBBM_PERFCTR_HLSQ_7_LO | 32 |  |  |
| 0x03e7 | RBBM_PERFCTR_HLSQ_7_HI | 32 |  |  |
| 0x03e8 | RBBM_PERFCTR_VPC_0_LO | 32 |  |  |
| 0x03e9 | RBBM_PERFCTR_VPC_0_HI | 32 |  |  |
| 0x03ea | RBBM_PERFCTR_VPC_1_LO | 32 |  |  |
| 0x03eb | RBBM_PERFCTR_VPC_1_HI | 32 |  |  |
| 0x03ec | RBBM_PERFCTR_VPC_2_LO | 32 |  |  |
| 0x03ed | RBBM_PERFCTR_VPC_2_HI | 32 |  |  |
| 0x03ee | RBBM_PERFCTR_VPC_3_LO | 32 |  |  |
| 0x03ef | RBBM_PERFCTR_VPC_3_HI | 32 |  |  |
| 0x03f0 | RBBM_PERFCTR_CCU_0_LO | 32 |  |  |
| 0x03f1 | RBBM_PERFCTR_CCU_0_HI | 32 |  |  |
| 0x03f2 | RBBM_PERFCTR_CCU_1_LO | 32 |  |  |
| 0x03f3 | RBBM_PERFCTR_CCU_1_HI | 32 |  |  |
| 0x03f4 | RBBM_PERFCTR_CCU_2_LO | 32 |  |  |
| 0x03f5 | RBBM_PERFCTR_CCU_2_HI | 32 |  |  |
| 0x03f6 | RBBM_PERFCTR_CCU_3_LO | 32 |  |  |
| 0x03f7 | RBBM_PERFCTR_CCU_3_HI | 32 |  |  |
| 0x03f8 | RBBM_PERFCTR_TSE_0_LO | 32 |  |  |
| 0x03f9 | RBBM_PERFCTR_TSE_0_HI | 32 |  |  |
| 0x03fa | RBBM_PERFCTR_TSE_1_LO | 32 |  |  |
| 0x03fb | RBBM_PERFCTR_TSE_1_HI | 32 |  |  |
| 0x03fc | RBBM_PERFCTR_TSE_2_LO | 32 |  |  |
| 0x03fd | RBBM_PERFCTR_TSE_2_HI | 32 |  |  |
| 0x03fe | RBBM_PERFCTR_TSE_3_LO | 32 |  |  |
| 0x03ff | RBBM_PERFCTR_TSE_3_HI | 32 |  |  |
| 0x0400 | RBBM_PERFCTR_RAS_0_LO | 32 |  |  |
| 0x0401 | RBBM_PERFCTR_RAS_0_HI | 32 |  |  |
| 0x0402 | RBBM_PERFCTR_RAS_1_LO | 32 |  |  |
| 0x0403 | RBBM_PERFCTR_RAS_1_HI | 32 |  |  |
| 0x0404 | RBBM_PERFCTR_RAS_2_LO | 32 |  |  |
| 0x0405 | RBBM_PERFCTR_RAS_2_HI | 32 |  |  |
| 0x0406 | RBBM_PERFCTR_RAS_3_LO | 32 |  |  |
| 0x0407 | RBBM_PERFCTR_RAS_3_HI | 32 |  |  |
| 0x0408 | RBBM_PERFCTR_UCHE_0_LO | 32 |  |  |
| 0x0409 | RBBM_PERFCTR_UCHE_0_HI | 32 |  |  |
| 0x040a | RBBM_PERFCTR_UCHE_1_LO | 32 |  |  |
| 0x040b | RBBM_PERFCTR_UCHE_1_HI | 32 |  |  |
| 0x040c | RBBM_PERFCTR_UCHE_2_LO | 32 |  |  |
| 0x040d | RBBM_PERFCTR_UCHE_2_HI | 32 |  |  |
| 0x040e | RBBM_PERFCTR_UCHE_3_LO | 32 |  |  |
| 0x040f | RBBM_PERFCTR_UCHE_3_HI | 32 |  |  |
| 0x0410 | RBBM_PERFCTR_UCHE_4_LO | 32 |  |  |
| 0x0411 | RBBM_PERFCTR_UCHE_4_HI | 32 |  |  |
| 0x0412 | RBBM_PERFCTR_UCHE_5_LO | 32 |  |  |
| 0x0413 | RBBM_PERFCTR_UCHE_5_HI | 32 |  |  |
| 0x0414 | RBBM_PERFCTR_UCHE_6_LO | 32 |  |  |
| 0x0415 | RBBM_PERFCTR_UCHE_6_HI | 32 |  |  |
| 0x0416 | RBBM_PERFCTR_UCHE_7_LO | 32 |  |  |
| 0x0417 | RBBM_PERFCTR_UCHE_7_HI | 32 |  |  |
| 0x0418 | RBBM_PERFCTR_TP_0_LO | 32 |  |  |
| 0x0419 | RBBM_PERFCTR_TP_0_HI | 32 |  |  |
| 0x041a | RBBM_PERFCTR_TP_1_LO | 32 |  |  |
| 0x041b | RBBM_PERFCTR_TP_1_HI | 32 |  |  |
| 0x041c | RBBM_PERFCTR_TP_2_LO | 32 |  |  |
| 0x041d | RBBM_PERFCTR_TP_2_HI | 32 |  |  |
| 0x041e | RBBM_PERFCTR_TP_3_LO | 32 |  |  |
| 0x041f | RBBM_PERFCTR_TP_3_HI | 32 |  |  |
| 0x0420 | RBBM_PERFCTR_TP_4_LO | 32 |  |  |
| 0x0421 | RBBM_PERFCTR_TP_4_HI | 32 |  |  |
| 0x0422 | RBBM_PERFCTR_TP_5_LO | 32 |  |  |
| 0x0423 | RBBM_PERFCTR_TP_5_HI | 32 |  |  |
| 0x0424 | RBBM_PERFCTR_TP_6_LO | 32 |  |  |
| 0x0425 | RBBM_PERFCTR_TP_6_HI | 32 |  |  |
| 0x0426 | RBBM_PERFCTR_TP_7_LO | 32 |  |  |
| 0x0427 | RBBM_PERFCTR_TP_7_HI | 32 |  |  |
| 0x0428 | RBBM_PERFCTR_SP_0_LO | 32 |  |  |
| 0x0429 | RBBM_PERFCTR_SP_0_HI | 32 |  |  |
| 0x042a | RBBM_PERFCTR_SP_1_LO | 32 |  |  |
| 0x042b | RBBM_PERFCTR_SP_1_HI | 32 |  |  |
| 0x042c | RBBM_PERFCTR_SP_2_LO | 32 |  |  |
| 0x042d | RBBM_PERFCTR_SP_2_HI | 32 |  |  |
| 0x042e | RBBM_PERFCTR_SP_3_LO | 32 |  |  |
| 0x042f | RBBM_PERFCTR_SP_3_HI | 32 |  |  |
| 0x0430 | RBBM_PERFCTR_SP_4_LO | 32 |  |  |
| 0x0431 | RBBM_PERFCTR_SP_4_HI | 32 |  |  |
| 0x0432 | RBBM_PERFCTR_SP_5_LO | 32 |  |  |
| 0x0433 | RBBM_PERFCTR_SP_5_HI | 32 |  |  |
| 0x0434 | RBBM_PERFCTR_SP_6_LO | 32 |  |  |
| 0x0435 | RBBM_PERFCTR_SP_6_HI | 32 |  |  |
| 0x0436 | RBBM_PERFCTR_SP_7_LO | 32 |  |  |
| 0x0437 | RBBM_PERFCTR_SP_7_HI | 32 |  |  |
| 0x0438 | RBBM_PERFCTR_SP_8_LO | 32 |  |  |
| 0x0439 | RBBM_PERFCTR_SP_8_HI | 32 |  |  |
| 0x043a | RBBM_PERFCTR_SP_9_LO | 32 |  |  |
| 0x043b | RBBM_PERFCTR_SP_9_HI | 32 |  |  |
| 0x043c | RBBM_PERFCTR_SP_10_LO | 32 |  |  |
| 0x043d | RBBM_PERFCTR_SP_10_HI | 32 |  |  |
| 0x043e | RBBM_PERFCTR_SP_11_LO | 32 |  |  |
| 0x043f | RBBM_PERFCTR_SP_11_HI | 32 |  |  |
| 0x0440 | RBBM_PERFCTR_RB_0_LO | 32 |  |  |
| 0x0441 | RBBM_PERFCTR_RB_0_HI | 32 |  |  |
| 0x0442 | RBBM_PERFCTR_RB_1_LO | 32 |  |  |
| 0x0443 | RBBM_PERFCTR_RB_1_HI | 32 |  |  |
| 0x0444 | RBBM_PERFCTR_RB_2_LO | 32 |  |  |
| 0x0445 | RBBM_PERFCTR_RB_2_HI | 32 |  |  |
| 0x0446 | RBBM_PERFCTR_RB_3_LO | 32 |  |  |
| 0x0447 | RBBM_PERFCTR_RB_3_HI | 32 |  |  |
| 0x0448 | RBBM_PERFCTR_RB_4_LO | 32 |  |  |
| 0x0449 | RBBM_PERFCTR_RB_4_HI | 32 |  |  |
| 0x044a | RBBM_PERFCTR_RB_5_LO | 32 |  |  |
| 0x044b | RBBM_PERFCTR_RB_5_HI | 32 |  |  |
| 0x044c | RBBM_PERFCTR_RB_6_LO | 32 |  |  |
| 0x044d | RBBM_PERFCTR_RB_6_HI | 32 |  |  |
| 0x044e | RBBM_PERFCTR_RB_7_LO | 32 |  |  |
| 0x044f | RBBM_PERFCTR_RB_7_HI | 32 |  |  |
| 0x0450 | RBBM_PERFCTR_VSC_0_LO | 32 |  |  |
| 0x0451 | RBBM_PERFCTR_VSC_0_HI | 32 |  |  |
| 0x0452 | RBBM_PERFCTR_VSC_1_LO | 32 |  |  |
| 0x0453 | RBBM_PERFCTR_VSC_1_HI | 32 |  |  |
| 0x0454 | RBBM_PERFCTR_LRZ_0_LO | 32 |  |  |
| 0x0455 | RBBM_PERFCTR_LRZ_0_HI | 32 |  |  |
| 0x0456 | RBBM_PERFCTR_LRZ_1_LO | 32 |  |  |
| 0x0457 | RBBM_PERFCTR_LRZ_1_HI | 32 |  |  |
| 0x0458 | RBBM_PERFCTR_LRZ_2_LO | 32 |  |  |
| 0x0459 | RBBM_PERFCTR_LRZ_2_HI | 32 |  |  |
| 0x045a | RBBM_PERFCTR_LRZ_3_LO | 32 |  |  |
| 0x045b | RBBM_PERFCTR_LRZ_3_HI | 32 |  |  |
| 0x045c | RBBM_PERFCTR_CMP_0_LO | 32 |  |  |
| 0x045d | RBBM_PERFCTR_CMP_0_HI | 32 |  |  |
| 0x045e | RBBM_PERFCTR_CMP_1_LO | 32 |  |  |
| 0x045f | RBBM_PERFCTR_CMP_1_HI | 32 |  |  |
| 0x0460 | RBBM_PERFCTR_CMP_2_LO | 32 |  |  |
| 0x0461 | RBBM_PERFCTR_CMP_2_HI | 32 |  |  |
| 0x0462 | RBBM_PERFCTR_CMP_3_LO | 32 |  |  |
| 0x0463 | RBBM_PERFCTR_CMP_3_HI | 32 |  |  |
| 0x0464 | RBBM_PERFCTR_CNTL | 32 |  |  |
| 0x0465 | RBBM_PERFCTR_LOAD_CMD0 | 32 |  |  |
| 0x0466 | RBBM_PERFCTR_LOAD_CMD1 | 32 |  |  |
| 0x0467 | RBBM_PERFCTR_LOAD_CMD2 | 32 |  |  |
| 0x0468 | RBBM_PERFCTR_LOAD_CMD3 | 32 |  |  |
| 0x0469 | RBBM_PERFCTR_LOAD_VALUE_LO | 32 |  |  |
| 0x046a | RBBM_PERFCTR_LOAD_VALUE_HI | 32 |  |  |
| 0x046b | RBBM_PERFCTR_RBBM_SEL_0 | 32 |  | a5xx_rbbm_perfcounter_select |
| 0x046c | RBBM_PERFCTR_RBBM_SEL_1 | 32 |  | a5xx_rbbm_perfcounter_select |
| 0x046d | RBBM_PERFCTR_RBBM_SEL_2 | 32 |  | a5xx_rbbm_perfcounter_select |
| 0x046e | RBBM_PERFCTR_RBBM_SEL_3 | 32 |  | a5xx_rbbm_perfcounter_select |
| 0x046f | RBBM_PERFCTR_GPU_BUSY_MASKED | 32 |  |  |
| 0x04d2 | RBBM_ALWAYSON_COUNTER_LO | 32 |  |  |
| 0x04d3 | RBBM_ALWAYSON_COUNTER_HI | 32 |  |  |
| 0x04e1 | RBBM_INT_0_STATUS | 32 |  |  |
| 0x04ed | RBBM_AHB_ERROR | 32 |  |  |
| 0x04f0 | RBBM_AHB_ME_SPLIT_STATUS | 32 |  |  |
| 0x04f1 | RBBM_AHB_PFP_SPLIT_STATUS | 32 |  |  |
| 0x04f3 | RBBM_AHB_ETS_SPLIT_STATUS | 32 |  |  |
| 0x04f4 | RBBM_AHB_ERROR_STATUS | 32 |  |  |
| 0x04f5 | RBBM_STATUS | 32 |  | GPU_BUSY_IGN_AHB [31]<br>GPU_BUSY_IGN_AHB_CP [30]<br>HLSQ_BUSY [29]<br>VSC_BUSY [28]<br>TPL1_BUSY [27]<br>SP_BUSY [26]<br>UCHE_BUSY [25]<br>VPC_BUSY [24]<br>VFDP_BUSY [23]<br>VFD_BUSY [22]<br>TESS_BUSY [21]<br>PC_VSD_BUSY [20]<br>PC_DCALL_BUSY [19]<br>GPMU_SLAVE_BUSY [18]<br>DCOM_BUSY [17]<br>COM_BUSY [16]<br>LRZ_BUZY [15]<br>A2D_DSP_BUSY [14]<br>CCUFCHE_BUSY [13]<br>RB_BUSY [12]<br>RAS_BUSY [11]<br>TSE_BUSY [10]<br>VBIF_BUSY [9]<br>GPU_BUSY_IGN_AHB_HYST [8]<br>CP_BUSY_IGN_HYST [7]<br>CP_BUSY [6]<br>GPMU_MASTER_BUSY [5]<br>CP_CRASH_BUSY [4]<br>CP_ETS_BUSY [3]<br>CP_PFP_BUSY [2]<br>CP_ME_BUSY [1]<br>HI_BUSY [0] |
| 0x0504 | RBBM_CFG_DBGBUS_EVENT_LOGIC | 32 |  |  |
| 0x0505 | RBBM_CFG_DBGBUS_OVER | 32 |  |  |
| 0x0506 | RBBM_CFG_DBGBUS_COUNT0 | 32 |  |  |
| 0x0507 | RBBM_CFG_DBGBUS_COUNT1 | 32 |  |  |
| 0x0508 | RBBM_CFG_DBGBUS_COUNT2 | 32 |  |  |
| 0x0509 | RBBM_CFG_DBGBUS_COUNT3 | 32 |  |  |
| 0x050a | RBBM_CFG_DBGBUS_COUNT4 | 32 |  |  |
| 0x050b | RBBM_CFG_DBGBUS_COUNT5 | 32 |  |  |
| 0x050c | RBBM_CFG_DBGBUS_TRACE_ADDR | 32 |  |  |
| 0x050d | RBBM_CFG_DBGBUS_TRACE_BUF0 | 32 |  |  |
| 0x050e | RBBM_CFG_DBGBUS_TRACE_BUF1 | 32 |  |  |
| 0x050f | RBBM_CFG_DBGBUS_TRACE_BUF2 | 32 |  |  |
| 0x0510 | RBBM_CFG_DBGBUS_TRACE_BUF3 | 32 |  |  |
| 0x0511 | RBBM_CFG_DBGBUS_TRACE_BUF4 | 32 |  |  |
| 0x0512 | RBBM_CFG_DBGBUS_MISR0 | 32 |  |  |
| 0x0513 | RBBM_CFG_DBGBUS_MISR1 | 32 |  |  |
| 0x0530 | RBBM_STATUS3 | 32 |  | SMMU_STALLED_ON_FAULT [24] |
| 0x0533 | RBBM_ISDB_CNT | 32 |  |  |
| 0x0540 | RBBM_PIPESTAT_IAVERTICES | 64 |  |  |
| 0x0542 | RBBM_PIPESTAT_IAPRIMITIVES | 64 |  |  |
| 0x0544 | RBBM_PIPESTAT_VSINVOCATIONS | 64 |  |  |
| 0x0546 | RBBM_PIPESTAT_HSINVOCATIONS | 64 |  |  |
| 0x0548 | RBBM_PIPESTAT_DSINVOCATIONS | 64 |  |  |
| 0x054a | RBBM_PIPESTAT_GSINVOCATIONS | 64 |  |  |
| 0x054c | RBBM_PIPESTAT_GSPRIMITIVES | 64 |  |  |
| 0x054e | RBBM_PIPESTAT_CINVOCATIONS | 64 |  |  |
| 0x0550 | RBBM_PIPESTAT_CPRIMITIVES | 64 |  |  |
| 0x0552 | RBBM_PIPESTAT_PSINVOCATIONS | 64 |  |  |
| 0x0554 | RBBM_PIPESTAT_CSINVOCATIONS | 64 |  |  |
| 0xf000 | RBBM_SECVID_TRUST_CONFIG | 32 |  |  |
| 0xf400 | RBBM_SECVID_TRUST_CNTL | 32 |  |  |
| 0xf800 | RBBM_SECVID_TSB_TRUSTED_BASE_LO | 32 |  |  |
| 0xf801 | RBBM_SECVID_TSB_TRUSTED_BASE_HI | 32 |  |  |
| 0xf802 | RBBM_SECVID_TSB_TRUSTED_SIZE | 32 |  |  |
| 0xf803 | RBBM_SECVID_TSB_CNTL | 32 |  |  |
| 0xf804 | RBBM_SECVID_TSB_COMP_STATUS_LO | 32 |  |  |
| 0xf805 | RBBM_SECVID_TSB_COMP_STATUS_HI | 32 |  |  |
| 0xf806 | RBBM_SECVID_TSB_UCHE_STATUS_LO | 32 |  |  |
| 0xf807 | RBBM_SECVID_TSB_UCHE_STATUS_HI | 32 |  |  |
| 0xf810 | RBBM_SECVID_TSB_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |

## CP

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0800 | CP_RB_BASE | 32 |  |  |
| 0x0801 | CP_RB_BASE_HI | 32 |  |  |
| 0x0802 | CP_RB_CNTL | 32 |  |  |
| 0x0804 | CP_RB_RPTR_ADDR | 32 |  |  |
| 0x0805 | CP_RB_RPTR_ADDR_HI | 32 |  |  |
| 0x0806 | CP_RB_RPTR | 32 |  |  |
| 0x0807 | CP_RB_WPTR | 32 |  |  |
| 0x0808 | CP_PFP_STAT_ADDR | 32 |  |  |
| 0x0809 | CP_PFP_STAT_DATA | 32 |  |  |
| 0x080b | CP_DRAW_STATE_ADDR | 32 |  |  |
| 0x080c | CP_DRAW_STATE_DATA | 32 |  |  |
| 0x080d | CP_ME_NRT_ADDR_LO | 32 |  |  |
| 0x080e | CP_ME_NRT_ADDR_HI | 32 |  |  |
| 0x0810 | CP_ME_NRT_DATA | 32 |  |  |
| 0x0817 | CP_CRASH_SCRIPT_BASE_LO | 32 |  |  |
| 0x0818 | CP_CRASH_SCRIPT_BASE_HI | 32 |  |  |
| 0x0819 | CP_CRASH_DUMP_CNTL | 32 |  |  |
| 0x081a | CP_ME_STAT_ADDR | 32 |  |  |
| 0x081f | CP_ROQ_THRESHOLDS_1 | 32 |  |  |
| 0x0820 | CP_ROQ_THRESHOLDS_2 | 32 |  |  |
| 0x0821 | CP_ROQ_DBG_ADDR | 32 |  |  |
| 0x0822 | CP_ROQ_DBG_DATA | 32 |  |  |
| 0x0823 | CP_MEQ_DBG_ADDR | 32 |  |  |
| 0x0824 | CP_MEQ_DBG_DATA | 32 |  |  |
| 0x0825 | CP_MEQ_THRESHOLDS | 32 |  |  |
| 0x0826 | CP_MERCIU_SIZE | 32 |  |  |
| 0x0827 | CP_MERCIU_DBG_ADDR | 32 |  |  |
| 0x0828 | CP_MERCIU_DBG_DATA_1 | 32 |  |  |
| 0x0829 | CP_MERCIU_DBG_DATA_2 | 32 |  |  |
| 0x082a | CP_PFP_UCODE_DBG_ADDR | 32 |  |  |
| 0x082b | CP_PFP_UCODE_DBG_DATA | 32 |  |  |
| 0x082f | CP_ME_UCODE_DBG_ADDR | 32 |  |  |
| 0x0830 | CP_ME_UCODE_DBG_DATA | 32 |  |  |
| 0x0831 | CP_CNTL | 32 |  |  |
| 0x0832 | CP_PFP_ME_CNTL | 32 |  |  |
| 0x0833 | CP_CHICKEN_DBG | 32 |  |  |
| 0x0835 | CP_PFP_INSTR_BASE_LO | 32 |  |  |
| 0x0836 | CP_PFP_INSTR_BASE_HI | 32 |  |  |
| 0x0838 | CP_ME_INSTR_BASE_LO | 32 |  |  |
| 0x0839 | CP_ME_INSTR_BASE_HI | 32 |  |  |
| 0x083b | CP_CONTEXT_SWITCH_CNTL | 32 |  |  |
| 0x083c | CP_CONTEXT_SWITCH_RESTORE_ADDR_LO | 32 |  |  |
| 0x083d | CP_CONTEXT_SWITCH_RESTORE_ADDR_HI | 32 |  |  |
| 0x083e | CP_CONTEXT_SWITCH_SAVE_ADDR_LO | 32 |  |  |
| 0x083f | CP_CONTEXT_SWITCH_SAVE_ADDR_HI | 32 |  |  |
| 0x0840 | CP_CONTEXT_SWITCH_SMMU_INFO_LO | 32 |  |  |
| 0x0841 | CP_CONTEXT_SWITCH_SMMU_INFO_HI | 32 |  |  |
| 0x0860 | CP_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0880 | CP_PROTECT[n].REG | 32 | 32 entries, stride 0x1 | TRAP_READ [30]<br>TRAP_WRITE [29]<br>MASK_LEN [28:24]<br>BASE_ADDR [16:0] |
| 0x08a0 | CP_PROTECT_CNTL | 32 |  |  |
| 0x0b14 | CP_ME_STAT_DATA | 32 |  |  |
| 0x0b15 | CP_WFI_PEND_CTR | 32 |  |  |
| 0x0b18 | CP_INTERRUPT_STATUS | 32 |  |  |
| 0x0b1a | CP_HW_FAULT | 32 |  |  |
| 0x0b1b | CP_AHB_FAULT | 32 |  |  |
| 0x0b1c | CP_PROTECT_STATUS | 32 |  |  |
| 0x0b1f | CP_IB1_BASE | 32 |  |  |
| 0x0b20 | CP_IB1_BASE_HI | 32 |  |  |
| 0x0b21 | CP_IB1_BUFSZ | 32 |  |  |
| 0x0b22 | CP_IB2_BASE | 32 |  |  |
| 0x0b23 | CP_IB2_BASE_HI | 32 |  |  |
| 0x0b24 | CP_IB2_BUFSZ | 32 |  |  |
| 0x0b78 | CP_SCRATCH[n].REG | 32 | 8 entries, stride 0x1 | uint |
| 0x0bb0 | CP_PERFCTR_CP_SEL_0 | 32 |  | a5xx_cp_perfcounter_select |
| 0x0bb1 | CP_PERFCTR_CP_SEL_1 | 32 |  | a5xx_cp_perfcounter_select |
| 0x0bb2 | CP_PERFCTR_CP_SEL_2 | 32 |  | a5xx_cp_perfcounter_select |
| 0x0bb3 | CP_PERFCTR_CP_SEL_3 | 32 |  | a5xx_cp_perfcounter_select |
| 0x0bb4 | CP_PERFCTR_CP_SEL_4 | 32 |  | a5xx_cp_perfcounter_select |
| 0x0bb5 | CP_PERFCTR_CP_SEL_5 | 32 |  | a5xx_cp_perfcounter_select |
| 0x0bb6 | CP_PERFCTR_CP_SEL_6 | 32 |  | a5xx_cp_perfcounter_select |
| 0x0bb7 | CP_PERFCTR_CP_SEL_7 | 32 |  | a5xx_cp_perfcounter_select |
| 0x0bba | CP_POWERCTR_CP_SEL_0 | 32 |  |  |
| 0x0bbb | CP_POWERCTR_CP_SEL_1 | 32 |  |  |
| 0x0bbc | CP_POWERCTR_CP_SEL_2 | 32 |  |  |
| 0x0bbd | CP_POWERCTR_CP_SEL_3 | 32 |  |  |
| 0xa864 | CP_POWER_COUNTER_0_LO | 32 |  |  |
| 0xa865 | CP_POWER_COUNTER_0_HI | 32 |  |  |
| 0xa866 | CP_POWER_COUNTER_1_LO | 32 |  |  |
| 0xa867 | CP_POWER_COUNTER_1_HI | 32 |  |  |
| 0xa868 | CP_POWER_COUNTER_2_LO | 32 |  |  |
| 0xa869 | CP_POWER_COUNTER_2_HI | 32 |  |  |
| 0xa86a | CP_POWER_COUNTER_3_LO | 32 |  |  |
| 0xa86b | CP_POWER_COUNTER_3_HI | 32 |  |  |

## VSC

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0bc1 | VSC_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0bc2 | VSC_BIN_SIZE | 32 |  | HEIGHT [16:9] (uint, value >> 5)<br>WIDTH [7:0] (uint, value >> 5) |
| 0x0bc3 | VSC_SIZE_ADDRESS | 64 |  | waddress |
| 0x0bd0 | VSC_PIPE_CONFIG[n].REG | 32 | 16 entries, stride 0x1 | H [27:24] (uint)<br>W [23:20] (uint)<br>Y [19:10] (uint)<br>X [9:0] (uint) |
| 0x0be0 | VSC_PIPE_DATA_ADDRESS[n].LO | 32 | 16 entries, stride 0x2 |  |
| 0x0be1 | VSC_PIPE_DATA_ADDRESS[n].HI | 32 | 16 entries, stride 0x2 |  |
| 0x0c00 | VSC_PIPE_DATA_LENGTH[n].REG | 32 | 16 entries, stride 0x1 |  |
| 0x0c60 | VSC_PERFCTR_VSC_SEL_0 | 32 |  | a5xx_vsc_perfcounter_select |
| 0x0c61 | VSC_PERFCTR_VSC_SEL_1 | 32 |  | a5xx_vsc_perfcounter_select |
| 0x0cdd | VSC_RESOLVE_CNTL | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |

## UNKNOWN

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0bc5 | UNKNOWN_0BC5 | 32 |  |  |
| 0x0bc6 | UNKNOWN_0BC6 | 32 |  |  |
| 0x2184 | UNKNOWN_2184 | 32 |  |  |
| 0xe292 | UNKNOWN_E292 | 32 |  |  |
| 0xe293 | UNKNOWN_E293 | 32 |  |  |
| 0xe5ab | UNKNOWN_E5AB | 32 |  |  |
| 0xe5c2 | UNKNOWN_E5C2 | 32 |  |  |
| 0xe5db | UNKNOWN_E5DB | 32 |  |  |
| 0xe5f2 | UNKNOWN_E5F2 | 32 |  |  |
| 0xe602 | UNKNOWN_E602 | 32 |  |  |
| 0xe62b | UNKNOWN_E62B | 32 |  |  |
| 0xe65b | UNKNOWN_E65B | 32 |  |  |
| 0xe7c0 | UNKNOWN_E7C0 | 32 |  |  |
| 0xe7c5 | UNKNOWN_E7C5 | 32 |  |  |
| 0xe7ca | UNKNOWN_E7CA | 32 |  |  |
| 0xe7cf | UNKNOWN_E7CF | 32 |  |  |
| 0xe7d4 | UNKNOWN_E7D4 | 32 |  |  |
| 0xe7d9 | UNKNOWN_E7D9 | 32 |  |  |

## GRAS

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0c81 | GRAS_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0c90 | GRAS_PERFCTR_TSE_SEL_0 | 32 |  | a5xx_tse_perfcounter_select |
| 0x0c91 | GRAS_PERFCTR_TSE_SEL_1 | 32 |  | a5xx_tse_perfcounter_select |
| 0x0c92 | GRAS_PERFCTR_TSE_SEL_2 | 32 |  | a5xx_tse_perfcounter_select |
| 0x0c93 | GRAS_PERFCTR_TSE_SEL_3 | 32 |  | a5xx_tse_perfcounter_select |
| 0x0c94 | GRAS_PERFCTR_RAS_SEL_0 | 32 |  | a5xx_ras_perfcounter_select |
| 0x0c95 | GRAS_PERFCTR_RAS_SEL_1 | 32 |  | a5xx_ras_perfcounter_select |
| 0x0c96 | GRAS_PERFCTR_RAS_SEL_2 | 32 |  | a5xx_ras_perfcounter_select |
| 0x0c97 | GRAS_PERFCTR_RAS_SEL_3 | 32 |  | a5xx_ras_perfcounter_select |
| 0x0c98 | GRAS_PERFCTR_LRZ_SEL_0 | 32 |  | a5xx_lrz_perfcounter_select |
| 0x0c99 | GRAS_PERFCTR_LRZ_SEL_1 | 32 |  | a5xx_lrz_perfcounter_select |
| 0x0c9a | GRAS_PERFCTR_LRZ_SEL_2 | 32 |  | a5xx_lrz_perfcounter_select |
| 0x0c9b | GRAS_PERFCTR_LRZ_SEL_3 | 32 |  | a5xx_lrz_perfcounter_select |
| 0x2180 | GRAS_2D_BLIT_CNTL | 32 |  | UNK31 [31]<br>IFMT [30:28] (adreno_2d_ifmt)<br>ROP [26:23] (a3xx_rop_code) |
| 0x2181 | GRAS_2D_SRC_INFO | 32 |  | SRGB [13]<br>FLAGS [12]<br>COLOR_SWAP [11:10] (a3xx_color_swap)<br>TILE_MODE [9:8] (a5xx_tile_mode)<br>COLOR_FORMAT [7:0] (a5xx_color_fmt) |
| 0x2182 | GRAS_2D_DST_INFO | 32 |  | SRGB [13]<br>FLAGS [12]<br>COLOR_SWAP [11:10] (a3xx_color_swap)<br>TILE_MODE [9:8] (a5xx_tile_mode)<br>COLOR_FORMAT [7:0] (a5xx_color_fmt) |
| 0xe000 | GRAS_CL_CNTL | 32 |  | VP_CLIP_CODE_IGNORE [7]<br>ZERO_GB_SCALE_Z [6]<br>Z_CLAMP_ENABLE [5]<br>ZFAR_CLIP_DISABLE [2]<br>ZNEAR_CLIP_DISABLE [1] |
| 0xe001 | GRAS_VS_CL_CNTL | 32 |  | CULL_MASK [15:8]<br>CLIP_MASK [7:0] |
| 0xe003 | GRAS_GS_CL_CNTL | 32 |  | CULL_MASK [15:8]<br>CLIP_MASK [7:0] |
| 0xe004 | GRAS_CL_ARRAY_SIZE | 32 |  | uint |
| 0xe005 | GRAS_CNTL | 32 |  | COORD_MASK [9:6] (hex)<br>IJ_LINEAR_SAMPLE [5]<br>IJ_LINEAR_CENTROID [4]<br>IJ_LINEAR_PIXEL [3]<br>IJ_PERSP_SAMPLE [2]<br>IJ_PERSP_CENTROID [1]<br>IJ_PERSP_PIXEL [0] |
| 0xe006 | GRAS_CL_GUARDBAND_CLIP_ADJ | 32 |  | VERT [19:10] (uint)<br>HORZ [9:0] (uint) |
| 0xe010 | GRAS_CL_VPORT_XOFFSET_0 | 32 |  | float |
| 0xe011 | GRAS_CL_VPORT_XSCALE_0 | 32 |  | float |
| 0xe012 | GRAS_CL_VPORT_YOFFSET_0 | 32 |  | float |
| 0xe013 | GRAS_CL_VPORT_YSCALE_0 | 32 |  | float |
| 0xe014 | GRAS_CL_VPORT_ZOFFSET_0 | 32 |  | float |
| 0xe015 | GRAS_CL_VPORT_ZSCALE_0 | 32 |  | float |
| 0xe070 | GRAS_CL_VIEWPORT_ZCLAMP_NEAR_0 | 32 |  | float |
| 0xe071 | GRAS_CL_VIEWPORT_ZCLAMP_FAR_0 | 32 |  | float |
| 0xe090 | GRAS_SU_CNTL | 32 |  | LINE_MODE [13] (a5xx_line_mode)<br>POLY_OFFSET [11]<br>LINEHALFWIDTH [10:3] (fixed, 2 fractional bits)<br>FRONT_CW [2]<br>CULL_BACK [1]<br>CULL_FRONT [0] |
| 0xe091 | GRAS_SU_POINT_MINMAX | 32 |  | MAX [31:16] (ufixed, 4 fractional bits)<br>MIN [15:0] (ufixed, 4 fractional bits) |
| 0xe092 | GRAS_SU_POINT_SIZE | 32 |  | fixed, 4 fractional bits |
| 0xe093 | GRAS_SU_LAYERED | 32 |  | WRITES_LAYER [0] |
| 0xe094 | GRAS_SU_DEPTH_PLANE_CNTL | 32 |  | Z_MODE [1:0] (a5xx_ztest_mode) |
| 0xe095 | GRAS_SU_POLY_OFFSET_SCALE | 32 |  | float |
| 0xe096 | GRAS_SU_POLY_OFFSET_OFFSET | 32 |  | float |
| 0xe097 | GRAS_SU_POLY_OFFSET_OFFSET_CLAMP | 32 |  | float |
| 0xe098 | GRAS_SU_DEPTH_BUFFER_INFO | 32 |  | DEPTH_FORMAT [2:0] (a5xx_depth_format) |
| 0xe099 | GRAS_SU_CONSERVATIVE_RAS_CNTL | 32 |  |  |
| 0xe0a0 | GRAS_SC_CNTL | 32 |  | EARLYVIZOUTEN [15]<br>FLUSH_PER_OVERLAP [6]<br>BINNING_PASS [0] |
| 0xe0a1 | GRAS_SC_BIN_CNTL | 32 |  |  |
| 0xe0a2 | GRAS_SC_RAS_MSAA_CNTL | 32 |  | SAMPLES [1:0] (a3xx_msaa_samples) |
| 0xe0a3 | GRAS_SC_DEST_MSAA_CNTL | 32 |  | MSAA_DISABLE [2]<br>SAMPLES [1:0] (a3xx_msaa_samples) |
| 0xe0a4 | GRAS_SC_SCREEN_SCISSOR_CNTL | 32 |  |  |
| 0xe0aa | GRAS_SC_SCREEN_SCISSOR_TL_0 | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe0ab | GRAS_SC_SCREEN_SCISSOR_BR_0 | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe0ca | GRAS_SC_VIEWPORT_SCISSOR_TL_0 | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe0cb | GRAS_SC_VIEWPORT_SCISSOR_BR_0 | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe0ea | GRAS_SC_WINDOW_SCISSOR_TL | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe0eb | GRAS_SC_WINDOW_SCISSOR_BR | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe100 | GRAS_LRZ_CNTL | 32 |  | FC_ENABLE [3]<br>GREATER [2]<br>LRZ_WRITE [1]<br>ENABLE [0] |
| 0xe101 | GRAS_LRZ_BUFFER_BASE | 64 |  | waddress |
| 0xe103 | GRAS_LRZ_BUFFER_PITCH | 32 |  | uint, value >> 5 |
| 0xe104 | GRAS_LRZ_FAST_CLEAR_BUFFER_BASE | 64 |  | waddress |

## RB

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0cc4 | RB_DBG_ECO_CNTL | 32 |  |  |
| 0x0cc5 | RB_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0cc6 | RB_MODE_CNTL | 32 |  | HIGHESTBANKBIT [2:1] (uint) |
| 0x0cc7 | RB_CCU_CNTL | 32 |  | COLOR_OFFSET [31:21] (uint)<br>COLOR_CACHE_SIZE [20:19] (a5xx_ccu_cache_size)<br>DEPTH_OFFSET [18:8] (uint)<br>DEPTH_CACHE_SIZE [7:6] (a5xx_ccu_cache_size) |
| 0x0cd0 | RB_PERFCTR_RB_SEL_0 | 32 |  | a5xx_rb_perfcounter_select |
| 0x0cd1 | RB_PERFCTR_RB_SEL_1 | 32 |  | a5xx_rb_perfcounter_select |
| 0x0cd2 | RB_PERFCTR_RB_SEL_2 | 32 |  | a5xx_rb_perfcounter_select |
| 0x0cd3 | RB_PERFCTR_RB_SEL_3 | 32 |  | a5xx_rb_perfcounter_select |
| 0x0cd4 | RB_PERFCTR_RB_SEL_4 | 32 |  | a5xx_rb_perfcounter_select |
| 0x0cd5 | RB_PERFCTR_RB_SEL_5 | 32 |  | a5xx_rb_perfcounter_select |
| 0x0cd6 | RB_PERFCTR_RB_SEL_6 | 32 |  | a5xx_rb_perfcounter_select |
| 0x0cd7 | RB_PERFCTR_RB_SEL_7 | 32 |  | a5xx_rb_perfcounter_select |
| 0x0cd8 | RB_PERFCTR_CCU_SEL_0 | 32 |  | a5xx_ccu_perfcounter_select |
| 0x0cd9 | RB_PERFCTR_CCU_SEL_1 | 32 |  | a5xx_ccu_perfcounter_select |
| 0x0cda | RB_PERFCTR_CCU_SEL_2 | 32 |  | a5xx_ccu_perfcounter_select |
| 0x0cdb | RB_PERFCTR_CCU_SEL_3 | 32 |  | a5xx_ccu_perfcounter_select |
| 0x0ce0 | RB_POWERCTR_RB_SEL_0 | 32 |  |  |
| 0x0ce1 | RB_POWERCTR_RB_SEL_1 | 32 |  |  |
| 0x0ce2 | RB_POWERCTR_RB_SEL_2 | 32 |  |  |
| 0x0ce3 | RB_POWERCTR_RB_SEL_3 | 32 |  |  |
| 0x0ce4 | RB_POWERCTR_CCU_SEL_0 | 32 |  |  |
| 0x0ce5 | RB_POWERCTR_CCU_SEL_1 | 32 |  |  |
| 0x0cec | RB_PERFCTR_CMP_SEL_0 | 32 |  | a5xx_cmp_perfcounter_select |
| 0x0ced | RB_PERFCTR_CMP_SEL_1 | 32 |  | a5xx_cmp_perfcounter_select |
| 0x0cee | RB_PERFCTR_CMP_SEL_2 | 32 |  | a5xx_cmp_perfcounter_select |
| 0x0cef | RB_PERFCTR_CMP_SEL_3 | 32 |  | a5xx_cmp_perfcounter_select |
| 0x2100 | RB_2D_BLIT_CNTL | 32 |  | UNK31 [31]<br>IFMT [30:28] (adreno_2d_ifmt)<br>ROP [26:23] (a3xx_rop_code) |
| 0x2101 | RB_2D_SRC_SOLID_DW0 | 32 |  |  |
| 0x2102 | RB_2D_SRC_SOLID_DW1 | 32 |  |  |
| 0x2103 | RB_2D_SRC_SOLID_DW2 | 32 |  |  |
| 0x2104 | RB_2D_SRC_SOLID_DW3 | 32 |  |  |
| 0x2107 | RB_2D_SRC_INFO | 32 |  | SRGB [13]<br>FLAGS [12]<br>COLOR_SWAP [11:10] (a3xx_color_swap)<br>TILE_MODE [9:8] (a5xx_tile_mode)<br>COLOR_FORMAT [7:0] (a5xx_color_fmt) |
| 0x2108 | RB_2D_SRC | 64 |  | address |
| 0x210a | RB_2D_SRC_SIZE | 32 |  | ARRAY_PITCH [31:16] (uint, value >> 6)<br>PITCH [15:0] (uint, value >> 6) |
| 0x2110 | RB_2D_DST_INFO | 32 |  | SRGB [13]<br>FLAGS [12]<br>COLOR_SWAP [11:10] (a3xx_color_swap)<br>TILE_MODE [9:8] (a5xx_tile_mode)<br>COLOR_FORMAT [7:0] (a5xx_color_fmt) |
| 0x2111 | RB_2D_DST | 64 |  | address |
| 0x2113 | RB_2D_DST_SIZE | 32 |  | ARRAY_PITCH [31:16] (uint, value >> 6)<br>PITCH [15:0] (uint, value >> 6) |
| 0x2140 | RB_2D_SRC_FLAGS | 64 |  | address |
| 0x2142 | RB_2D_SRC_FLAGS_PITCH | 32 |  | uint, value >> 6 |
| 0x2143 | RB_2D_DST_FLAGS | 64 |  | address |
| 0x2145 | RB_2D_DST_FLAGS_PITCH | 32 |  | uint, value >> 6 |
| 0xa850 | RB_POWER_COUNTER_0_LO | 32 |  |  |
| 0xa851 | RB_POWER_COUNTER_0_HI | 32 |  |  |
| 0xa852 | RB_POWER_COUNTER_1_LO | 32 |  |  |
| 0xa853 | RB_POWER_COUNTER_1_HI | 32 |  |  |
| 0xa854 | RB_POWER_COUNTER_2_LO | 32 |  |  |
| 0xa855 | RB_POWER_COUNTER_2_HI | 32 |  |  |
| 0xa856 | RB_POWER_COUNTER_3_LO | 32 |  |  |
| 0xa857 | RB_POWER_COUNTER_3_HI | 32 |  |  |
| 0xe140 | RB_CNTL | 32 |  | BYPASS [17]<br>HEIGHT [16:9] (uint, value >> 5)<br>WIDTH [7:0] (uint, value >> 5) |
| 0xe141 | RB_RENDER_CNTL | 32 |  | FLAG_MRTS2 [31:24]<br>FLAG_MRTS [23:16]<br>FLAG_DEPTH2 [15]<br>FLAG_DEPTH [14]<br>DISABLE_COLOR_PIPE [7]<br>EARLYVIZOUTEN [6]<br>BINNING_PASS [0] |
| 0xe142 | RB_RAS_MSAA_CNTL | 32 |  | SAMPLES [1:0] (a3xx_msaa_samples) |
| 0xe143 | RB_DEST_MSAA_CNTL | 32 |  | MSAA_DISABLE [2]<br>SAMPLES [1:0] (a3xx_msaa_samples) |
| 0xe144 | RB_RENDER_CONTROL0 | 32 |  | COORD_MASK [9:6] (hex)<br>IJ_LINEAR_SAMPLE [5]<br>IJ_LINEAR_CENTROID [4]<br>IJ_LINEAR_PIXEL [3]<br>IJ_PERSP_SAMPLE [2]<br>IJ_PERSP_CENTROID [1]<br>IJ_PERSP_PIXEL [0] |
| 0xe145 | RB_RENDER_CONTROL1 | 32 |  | CENTERRHW [5]<br>SAMPLEMODE [4:3] (uint)<br>SAMPLEID [2]<br>FACENESS [1]<br>SAMPLEMASK [0] |
| 0xe146 | RB_FS_OUTPUT_CNTL | 32 |  | FRAG_WRITES_SAMPMASK [6]<br>FRAG_WRITES_Z [5]<br>DUAL_COLOR_IN_ENABLE [4]<br>MRT [3:0] (uint) |
| 0xe147 | RB_RENDER_COMPONENTS | 32 |  | RT7 [31:28]<br>RT6 [27:24]<br>RT5 [23:20]<br>RT4 [19:16]<br>RT3 [15:12]<br>RT2 [11:8]<br>RT1 [7:4]<br>RT0 [3:0] |
| 0xe150 | RB_MRT[n].CONTROL | 32 | 8 entries, stride 0x7 | COMPONENT_ENABLE [10:7] (hex)<br>ROP_CODE [6:3] (a3xx_rop_code)<br>ROP_ENABLE [2]<br>BLEND2 [1]<br>BLEND [0] |
| 0xe151 | RB_MRT[n].BLEND_CONTROL | 32 | 8 entries, stride 0x7 | ALPHA_DEST_FACTOR [28:24] (adreno_rb_blend_factor)<br>ALPHA_BLEND_OPCODE [23:21] (a3xx_rb_blend_opcode)<br>ALPHA_SRC_FACTOR [20:16] (adreno_rb_blend_factor)<br>RGB_DEST_FACTOR [12:8] (adreno_rb_blend_factor)<br>RGB_BLEND_OPCODE [7:5] (a3xx_rb_blend_opcode)<br>RGB_SRC_FACTOR [4:0] (adreno_rb_blend_factor) |
| 0xe152 | RB_MRT[n].BUF_INFO | 32 | 8 entries, stride 0x7 | COLOR_SRGB [15]<br>COLOR_SWAP [14:13] (a3xx_color_swap)<br>DITHER_MODE [12:11] (adreno_rb_dither_mode)<br>COLOR_TILE_MODE [9:8] (a5xx_tile_mode)<br>COLOR_FORMAT [7:0] (a5xx_color_fmt) |
| 0xe153 | RB_MRT[n].PITCH | 32 | 8 entries, stride 0x7 | uint, value >> 6 |
| 0xe154 | RB_MRT[n].ARRAY_PITCH | 32 | 8 entries, stride 0x7 | uint, value >> 6 |
| 0xe155 | RB_MRT[n].BASE | 64 | 8 entries, stride 0x7 | waddress |
| 0xe1a0 | RB_BLEND_RED | 32 |  | FLOAT [31:16] (float)<br>SINT [15:8] (hex)<br>UINT [7:0] (hex) |
| 0xe1a1 | RB_BLEND_RED_F32 | 32 |  | float |
| 0xe1a2 | RB_BLEND_GREEN | 32 |  | FLOAT [31:16] (float)<br>SINT [15:8] (hex)<br>UINT [7:0] (hex) |
| 0xe1a3 | RB_BLEND_GREEN_F32 | 32 |  | float |
| 0xe1a4 | RB_BLEND_BLUE | 32 |  | FLOAT [31:16] (float)<br>SINT [15:8] (hex)<br>UINT [7:0] (hex) |
| 0xe1a5 | RB_BLEND_BLUE_F32 | 32 |  | float |
| 0xe1a6 | RB_BLEND_ALPHA | 32 |  | FLOAT [31:16] (float)<br>SINT [15:8] (hex)<br>UINT [7:0] (hex) |
| 0xe1a7 | RB_BLEND_ALPHA_F32 | 32 |  | float |
| 0xe1a8 | RB_ALPHA_CONTROL | 32 |  | ALPHA_TEST_FUNC [11:9] (adreno_compare_func)<br>ALPHA_TEST [8]<br>ALPHA_REF [7:0] (hex) |
| 0xe1a9 | RB_BLEND_CNTL | 32 |  | SAMPLE_MASK [31:16]<br>ALPHA_TO_ONE [11]<br>ALPHA_TO_COVERAGE [10]<br>DUAL_COLOR_IN_ENABLE [9]<br>INDEPENDENT_BLEND [8]<br>ENABLE_BLEND [7:0] |
| 0xe1b0 | RB_DEPTH_PLANE_CNTL | 32 |  | Z_MODE [1:0] (a5xx_ztest_mode) |
| 0xe1b1 | RB_DEPTH_CNTL | 32 |  | Z_READ_ENABLE [6]<br>Z_CLAMP_ENABLE [5]<br>ZFUNC [4:2] (adreno_compare_func)<br>Z_WRITE_ENABLE [1]<br>Z_TEST_ENABLE [0] |
| 0xe1b2 | RB_DEPTH_BUFFER_INFO | 32 |  | DEPTH_FORMAT [2:0] (a5xx_depth_format) |
| 0xe1b3 | RB_DEPTH_BUFFER_BASE | 64 |  | waddress |
| 0xe1b5 | RB_DEPTH_BUFFER_PITCH | 32 |  | uint, value >> 6 |
| 0xe1b6 | RB_DEPTH_BUFFER_ARRAY_PITCH | 32 |  | uint, value >> 6 |
| 0xe1c0 | RB_STENCIL_CONTROL | 32 |  | ZFAIL_BF [31:29] (adreno_stencil_op)<br>ZPASS_BF [28:26] (adreno_stencil_op)<br>FAIL_BF [25:23] (adreno_stencil_op)<br>FUNC_BF [22:20] (adreno_compare_func)<br>ZFAIL [19:17] (adreno_stencil_op)<br>ZPASS [16:14] (adreno_stencil_op)<br>FAIL [13:11] (adreno_stencil_op)<br>FUNC [10:8] (adreno_compare_func)<br>STENCIL_READ [2]<br>STENCIL_ENABLE_BF [1]<br>STENCIL_ENABLE [0] |
| 0xe1c1 | RB_STENCIL_INFO | 32 |  | SEPARATE_STENCIL [0] |
| 0xe1c2 | RB_STENCIL_BASE | 64 |  | waddress |
| 0xe1c4 | RB_STENCIL_PITCH | 32 |  | uint, value >> 6 |
| 0xe1c5 | RB_STENCIL_ARRAY_PITCH | 32 |  | uint, value >> 6 |
| 0xe1c6 | RB_STENCILREFMASK | 32 |  | STENCILWRITEMASK [23:16] (hex)<br>STENCILMASK [15:8] (hex)<br>STENCILREF [7:0] (hex) |
| 0xe1c7 | RB_STENCILREFMASK_BF | 32 |  | STENCILWRITEMASK [23:16] (hex)<br>STENCILMASK [15:8] (hex)<br>STENCILREF [7:0] (hex) |
| 0xe1d0 | RB_WINDOW_OFFSET | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe1d1 | RB_SAMPLE_COUNT_CONTROL | 32 |  | COPY [1]<br>DISABLE [0] |
| 0xe200 | RB_VIEWPORT_ZCLAMP_NEAR | 32 |  | float |
| 0xe201 | RB_VIEWPORT_ZCLAMP_FAR | 32 |  | float |
| 0xe210 | RB_BLIT_CNTL | 32 |  | BUF [3:0] (a5xx_blit_buf) |
| 0xe211 | RB_RESOLVE_CNTL_1 | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe212 | RB_RESOLVE_CNTL_2 | 32 |  | WINDOW_OFFSET_DISABLE [31]<br>Y [30:16] (uint)<br>X [14:0] (uint) |
| 0xe213 | RB_RESOLVE_CNTL_3 | 32 |  | TILED [0] |
| 0xe214 | RB_BLIT_DST | 64 |  | waddress |
| 0xe216 | RB_BLIT_DST_PITCH | 32 |  | uint, value >> 6 |
| 0xe217 | RB_BLIT_DST_ARRAY_PITCH | 32 |  | uint, value >> 6 |
| 0xe218 | RB_CLEAR_COLOR_DW0 | 32 |  |  |
| 0xe219 | RB_CLEAR_COLOR_DW1 | 32 |  |  |
| 0xe21a | RB_CLEAR_COLOR_DW2 | 32 |  |  |
| 0xe21b | RB_CLEAR_COLOR_DW3 | 32 |  |  |
| 0xe21c | RB_CLEAR_CNTL | 32 |  | MASK [7:4]<br>MSAA_RESOLVE [2]<br>FAST_CLEAR [1] |
| 0xe240 | RB_DEPTH_FLAG_BUFFER_BASE | 64 |  | waddress |
| 0xe242 | RB_DEPTH_FLAG_BUFFER_PITCH | 32 |  | ARRAY_PITCH [31:11] (uint, value >> 6)<br>PITCH [10:0] (uint, value >> 6) |
| 0xe243 | RB_MRT_FLAG_BUFFER[n].ADDR | 64 | 8 entries, stride 0x4 | waddress |
| 0xe244 | RB_MRT_FLAG_BUFFER[n].ADDR_HI | 32 | 8 entries, stride 0x4 |  |
| 0xe245 | RB_MRT_FLAG_BUFFER[n].PITCH | 32 | 8 entries, stride 0x4 | uint, value >> 6 |
| 0xe246 | RB_MRT_FLAG_BUFFER[n].ARRAY_PITCH | 32 | 8 entries, stride 0x4 | uint, value >> 6 |
| 0xe263 | RB_BLIT_FLAG_DST | 64 |  | waddress |
| 0xe265 | RB_BLIT_FLAG_DST_PITCH | 32 |  | uint, value >> 6 |
| 0xe266 | RB_BLIT_FLAG_DST_ARRAY_PITCH | 32 |  | uint, value >> 6 |
| 0xe267 | RB_SAMPLE_COUNT_ADDR | 64 |  | waddress |

## PC

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0d00 | PC_DBG_ECO_CNTL | 32 |  | TWOPASSUSEWFI [8] |
| 0x0d01 | PC_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0d02 | PC_MODE_CNTL | 32 |  |  |
| 0x0d04 | PC_INDEX_BUF | 64 |  | waddress |
| 0x0d06 | PC_START_INDEX | 32 |  |  |
| 0x0d07 | PC_MAX_INDEX | 32 |  |  |
| 0x0d08 | PC_TESSFACTOR_ADDR | 64 |  | waddress |
| 0x0d10 | PC_PERFCTR_PC_SEL_0 | 32 |  | a5xx_pc_perfcounter_select |
| 0x0d11 | PC_PERFCTR_PC_SEL_1 | 32 |  | a5xx_pc_perfcounter_select |
| 0x0d12 | PC_PERFCTR_PC_SEL_2 | 32 |  | a5xx_pc_perfcounter_select |
| 0x0d13 | PC_PERFCTR_PC_SEL_3 | 32 |  | a5xx_pc_perfcounter_select |
| 0x0d14 | PC_PERFCTR_PC_SEL_4 | 32 |  | a5xx_pc_perfcounter_select |
| 0x0d15 | PC_PERFCTR_PC_SEL_5 | 32 |  | a5xx_pc_perfcounter_select |
| 0x0d16 | PC_PERFCTR_PC_SEL_6 | 32 |  | a5xx_pc_perfcounter_select |
| 0x0d17 | PC_PERFCTR_PC_SEL_7 | 32 |  | a5xx_pc_perfcounter_select |
| 0xe384 | PC_PRIMITIVE_CNTL | 32 |  | D3D_VERTEX_ORDERING [12]<br>PROVOKING_VTX_LAST [10]<br>COUNT_PRIMITIVES [9]<br>PRIMITIVE_RESTART [8]<br>STRIDE_IN_VPC [6:0] (uint) |
| 0xe385 | PC_PRIM_VTX_CNTL | 32 |  | PSIZE [11] |
| 0xe386 | PC_GS_PRIM_VTX_CNTL | 32 |  | PSIZE [11] |
| 0xe388 | PC_RASTER_CNTL | 32 |  | POLYMODE_ENABLE [6]<br>POLYMODE_BACK_PTYPE [5:3] (adreno_pa_su_sc_draw)<br>POLYMODE_FRONT_PTYPE [2:0] (adreno_pa_su_sc_draw) |
| 0xe389 | PC_CLIP_CNTL | 32 |  | CLIP_MASK [7:0] |
| 0xe38a | PC_GS_CLIP_CNTL | 32 |  | CLIP_MASK [7:0] |
| 0xe38c | PC_RESTART_INDEX | 32 |  |  |
| 0xe38d | PC_GS_LAYERED | 32 |  | WRITES_LAYER [0] |
| 0xe38e | PC_GS_PARAM | 32 |  | PRIMTYPE [24:23] (adreno_pa_su_sc_draw)<br>INVOCATIONS [15:11] (uint)<br>MAX_VERTICES [9:0] (uint) |
| 0xe38f | PC_HS_PARAM | 32 |  | CONNECTED [24]<br>CW [23]<br>SPACING [22:21] (a4xx_tess_spacing)<br>VERTICES_OUT [5:0] (uint) |
| 0xe3b0 | PC_POWER_CNTL | 32 |  |  |

## HLSQ

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0e00 | HLSQ_TIMEOUT_THRESHOLD_0 | 32 |  |  |
| 0x0e01 | HLSQ_TIMEOUT_THRESHOLD_1 | 32 |  |  |
| 0x0e04 | HLSQ_DBG_ECO_CNTL | 32 |  | LMLOADKILLDIS [18] |
| 0x0e05 | HLSQ_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0e06 | HLSQ_MODE_CNTL | 32 |  | SSBO_CONSTS_ENABLE [0] |
| 0x0e10 | HLSQ_PERFCTR_HLSQ_SEL_0 | 32 |  | a5xx_hlsq_perfcounter_select |
| 0x0e11 | HLSQ_PERFCTR_HLSQ_SEL_1 | 32 |  | a5xx_hlsq_perfcounter_select |
| 0x0e12 | HLSQ_PERFCTR_HLSQ_SEL_2 | 32 |  | a5xx_hlsq_perfcounter_select |
| 0x0e13 | HLSQ_PERFCTR_HLSQ_SEL_3 | 32 |  | a5xx_hlsq_perfcounter_select |
| 0x0e14 | HLSQ_PERFCTR_HLSQ_SEL_4 | 32 |  | a5xx_hlsq_perfcounter_select |
| 0x0e15 | HLSQ_PERFCTR_HLSQ_SEL_5 | 32 |  | a5xx_hlsq_perfcounter_select |
| 0x0e16 | HLSQ_PERFCTR_HLSQ_SEL_6 | 32 |  | a5xx_hlsq_perfcounter_select |
| 0x0e17 | HLSQ_PERFCTR_HLSQ_SEL_7 | 32 |  | a5xx_hlsq_perfcounter_select |
| 0x0f08 | HLSQ_SPTP_RDSEL | 32 |  |  |
| 0xa000 | HLSQ_DBG_AHB_READ_APERTURE | 32 |  |  |
| 0xbc00 | HLSQ_DBG_READ_SEL | 32 |  |  |
| 0xe784 | HLSQ_CONTROL_0_REG | 32 |  | CSTHREADSIZE [2] (a3xx_threadsize)<br>FSTHREADSIZE [0] (a3xx_threadsize) |
| 0xe785 | HLSQ_CONTROL_1_REG | 32 |  | PRIMALLOCTHRESHOLD [5:0] (uint) |
| 0xe786 | HLSQ_CONTROL_2_REG | 32 |  | CENTERRHW [31:24] (a3xx_regid)<br>SAMPLEMASK [23:16] (a3xx_regid)<br>SAMPLEID [15:8] (a3xx_regid)<br>FACEREGID [7:0] (a3xx_regid) |
| 0xe787 | HLSQ_CONTROL_3_REG | 32 |  | IJ_LINEAR_CENTROID [31:24] (a3xx_regid)<br>IJ_PERSP_CENTROID [23:16] (a3xx_regid)<br>IJ_LINEAR_PIXEL [15:8] (a3xx_regid)<br>IJ_PERSP_PIXEL [7:0] (a3xx_regid) |
| 0xe788 | HLSQ_CONTROL_4_REG | 32 |  | ZWCOORDREGID [31:24] (a3xx_regid)<br>XYCOORDREGID [23:16] (a3xx_regid)<br>IJ_LINEAR_SAMPLE [15:8] (a3xx_regid)<br>IJ_PERSP_SAMPLE [7:0] (a3xx_regid) |
| 0xe78a | HLSQ_UPDATE_CNTL | 32 |  |  |
| 0xe78b | HLSQ_VS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe78c | HLSQ_FS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe78d | HLSQ_HS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe78e | HLSQ_DS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe78f | HLSQ_GS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe790 | HLSQ_CS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe791 | HLSQ_VS_CNTL | 32 |  | INSTRLEN [31:1] (uint)<br>SSBO_ENABLE [0] |
| 0xe792 | HLSQ_FS_CNTL | 32 |  | INSTRLEN [31:1] (uint)<br>SSBO_ENABLE [0] |
| 0xe793 | HLSQ_HS_CNTL | 32 |  | INSTRLEN [31:1] (uint)<br>SSBO_ENABLE [0] |
| 0xe794 | HLSQ_DS_CNTL | 32 |  | INSTRLEN [31:1] (uint)<br>SSBO_ENABLE [0] |
| 0xe795 | HLSQ_GS_CNTL | 32 |  | INSTRLEN [31:1] (uint)<br>SSBO_ENABLE [0] |
| 0xe796 | HLSQ_CS_CNTL | 32 |  | INSTRLEN [31:1] (uint)<br>SSBO_ENABLE [0] |
| 0xe7b0 | HLSQ_CS_NDRANGE_0 | 32 |  | LOCALSIZEZ [31:22] (uint)<br>LOCALSIZEY [21:12] (uint)<br>LOCALSIZEX [11:2] (uint)<br>KERNELDIM [1:0] (uint) |
| 0xe7b1 | HLSQ_CS_NDRANGE_1 | 32 |  | GLOBALSIZE_X [31:0] (uint) |
| 0xe7b2 | HLSQ_CS_NDRANGE_2 | 32 |  | GLOBALOFF_X [31:0] (uint) |
| 0xe7b3 | HLSQ_CS_NDRANGE_3 | 32 |  | GLOBALSIZE_Y [31:0] (uint) |
| 0xe7b4 | HLSQ_CS_NDRANGE_4 | 32 |  | GLOBALOFF_Y [31:0] (uint) |
| 0xe7b5 | HLSQ_CS_NDRANGE_5 | 32 |  | GLOBALSIZE_Z [31:0] (uint) |
| 0xe7b6 | HLSQ_CS_NDRANGE_6 | 32 |  | GLOBALOFF_Z [31:0] (uint) |
| 0xe7b7 | HLSQ_CS_CNTL_0 | 32 |  | LOCALIDREGID [31:24] (a3xx_regid)<br>UNK1 [23:16] (a3xx_regid)<br>UNK0 [15:8] (a3xx_regid)<br>WGIDCONSTID [7:0] (a3xx_regid) |
| 0xe7b8 | HLSQ_CS_CNTL_1 | 32 |  | WORKITEMRASTORDER [0] (a5xx_workitem_rast_order) |
| 0xe7b9 | HLSQ_CS_KERNEL_GROUP_X | 32 |  |  |
| 0xe7ba | HLSQ_CS_KERNEL_GROUP_Y | 32 |  |  |
| 0xe7bb | HLSQ_CS_KERNEL_GROUP_Z | 32 |  |  |
| 0xe7c3 | HLSQ_VS_CONSTLEN | 32 |  | uint |
| 0xe7c4 | HLSQ_VS_INSTRLEN | 32 |  | uint |
| 0xe7c8 | HLSQ_HS_CONSTLEN | 32 |  | uint |
| 0xe7c9 | HLSQ_HS_INSTRLEN | 32 |  | uint |
| 0xe7cd | HLSQ_DS_CONSTLEN | 32 |  | uint |
| 0xe7ce | HLSQ_DS_INSTRLEN | 32 |  | uint |
| 0xe7d2 | HLSQ_GS_CONSTLEN | 32 |  | uint |
| 0xe7d3 | HLSQ_GS_INSTRLEN | 32 |  | uint |
| 0xe7d7 | HLSQ_FS_CONSTLEN | 32 |  | uint |
| 0xe7d8 | HLSQ_FS_INSTRLEN | 32 |  | uint |
| 0xe7dc | HLSQ_CS_CONSTLEN | 32 |  | uint |
| 0xe7dd | HLSQ_CS_INSTRLEN | 32 |  | uint |

## VFD

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0e41 | VFD_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0e42 | VFD_MODE_CNTL | 32 |  |  |
| 0x0e50 | VFD_PERFCTR_VFD_SEL_0 | 32 |  | a5xx_vfd_perfcounter_select |
| 0x0e51 | VFD_PERFCTR_VFD_SEL_1 | 32 |  | a5xx_vfd_perfcounter_select |
| 0x0e52 | VFD_PERFCTR_VFD_SEL_2 | 32 |  | a5xx_vfd_perfcounter_select |
| 0x0e53 | VFD_PERFCTR_VFD_SEL_3 | 32 |  | a5xx_vfd_perfcounter_select |
| 0x0e54 | VFD_PERFCTR_VFD_SEL_4 | 32 |  | a5xx_vfd_perfcounter_select |
| 0x0e55 | VFD_PERFCTR_VFD_SEL_5 | 32 |  | a5xx_vfd_perfcounter_select |
| 0x0e56 | VFD_PERFCTR_VFD_SEL_6 | 32 |  | a5xx_vfd_perfcounter_select |
| 0x0e57 | VFD_PERFCTR_VFD_SEL_7 | 32 |  | a5xx_vfd_perfcounter_select |
| 0xe400 | VFD_CONTROL_0 | 32 |  | VTXCNT [5:0] (uint) |
| 0xe401 | VFD_CONTROL_1 | 32 |  | REGID4PRIMID [23:16] (a3xx_regid)<br>REGID4INST [15:8] (a3xx_regid)<br>REGID4VTX [7:0] (a3xx_regid) |
| 0xe402 | VFD_CONTROL_2 | 32 |  | REGID_PATCHID [7:0] (a3xx_regid) |
| 0xe403 | VFD_CONTROL_3 | 32 |  | REGID_TESSY [31:24] (a3xx_regid)<br>REGID_TESSX [23:16] (a3xx_regid)<br>REGID_PATCHID [15:8] (a3xx_regid) |
| 0xe404 | VFD_CONTROL_4 | 32 |  |  |
| 0xe405 | VFD_CONTROL_5 | 32 |  | PRIMID4PSEN [0] |
| 0xe408 | VFD_INDEX_OFFSET | 32 |  |  |
| 0xe409 | VFD_INSTANCE_START_OFFSET | 32 |  |  |
| 0xe40a | VFD_FETCH[n].BASE | 64 | 32 entries, stride 0x4 | address |
| 0xe40c | VFD_FETCH[n].SIZE | 32 | 32 entries, stride 0x4 | uint |
| 0xe40d | VFD_FETCH[n].STRIDE | 32 | 32 entries, stride 0x4 | uint |
| 0xe48a | VFD_DECODE[n].INSTR | 32 | 32 entries, stride 0x2 | FLOAT [31]<br>UNK30 [30]<br>SWAP [29:28] (a3xx_color_swap)<br>FORMAT [27:20] (a5xx_vtx_fmt)<br>INSTANCED [17]<br>OFFSET [16:5]<br>IDX [4:0] (uint) |
| 0xe48b | VFD_DECODE[n].STEP_RATE | 32 | 32 entries, stride 0x2 |  |
| 0xe4ca | VFD_DEST_CNTL[n].INSTR | 32 | 32 entries, stride 0x1 | REGID [11:4] (a3xx_regid)<br>WRITEMASK [3:0] (hex) |
| 0xe4f0 | VFD_POWER_CNTL | 32 |  |  |

## VPC

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0e60 | VPC_DBG_ECO_CNTL | 32 |  | ALLFLATOPTDIS [10] |
| 0x0e61 | VPC_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0e62 | VPC_MODE_CNTL | 32 |  | BINNING_PASS [0] |
| 0x0e64 | VPC_PERFCTR_VPC_SEL_0 | 32 |  | a5xx_vpc_perfcounter_select |
| 0x0e65 | VPC_PERFCTR_VPC_SEL_1 | 32 |  | a5xx_vpc_perfcounter_select |
| 0x0e66 | VPC_PERFCTR_VPC_SEL_2 | 32 |  | a5xx_vpc_perfcounter_select |
| 0x0e67 | VPC_PERFCTR_VPC_SEL_3 | 32 |  | a5xx_vpc_perfcounter_select |
| 0xe280 | VPC_CNTL_0 | 32 |  | VARYING [11]<br>STRIDE_IN_VPC [6:0] (uint) |
| 0xe282 | VPC_VARYING_INTERP[n].MODE | 32 | 8 entries, stride 0x1 |  |
| 0xe28a | VPC_VARYING_PS_REPL[n].MODE | 32 | 8 entries, stride 0x1 |  |
| 0xe294 | VPC_VAR[n].DISABLE | 32 | 4 entries, stride 0x1 |  |
| 0xe298 | VPC_GS_SIV_CNTL | 32 |  | LAYERLOC [7:0] (uint) |
| 0xe299 | VPC_GS_PARAM | 32 |  | MAX_VERTICES [9:0] (uint) |
| 0xe29a | VPC_CLIP_CNTL | 32 |  | CLIP_DIST_47_LOC [23:16] (uint)<br>CLIP_DIST_03_LOC [15:8] (uint)<br>CLIP_MASK [7:0] (uint) |
| 0xe29b | VPC_GS_CLIP_CNTL | 32 |  | CLIP_DIST_47_LOC [23:16] (uint)<br>CLIP_DIST_03_LOC [15:8] (uint)<br>CLIP_MASK [7:0] (uint) |
| 0xe29d | VPC_PACK | 32 |  | PSIZELOC [15:8] (uint)<br>NUMNONPOSVAR [7:0] (uint) |
| 0xe29e | VPC_GS_PACK | 32 |  | PSIZELOC [15:8] (uint)<br>NUMNONPOSVAR [7:0] (uint) |
| 0xe2a0 | VPC_FS_PRIMITIVEID_CNTL | 32 |  | PRIMIDLOC [7:0] (uint) |
| 0xe2a1 | VPC_SO_BUF_CNTL | 32 |  | STREAM_ENABLE [18:15] (hex)<br>BUF3_STREAM [11:9] (uint)<br>BUF2_STREAM [8:6] (uint)<br>BUF1_STREAM [5:3] (uint)<br>BUF0_STREAM [2:0] (uint) |
| 0xe2a2 | VPC_SO_OVERRIDE | 32 |  | SO_DISABLE [0] |
| 0xe2a3 | VPC_SO_MAPPING_WPTR | 32 |  | RESET [16]<br>ADDR [7:0] (hex) |
| 0xe2a4 | VPC_SO_PROG | 32 |  | B_EN [23]<br>B_OFF [22:14] (uint, value >> 2)<br>B_BUF [13:12] (uint)<br>A_EN [11]<br>A_OFF [10:2] (uint, value >> 2)<br>A_BUF [1:0] (uint) |
| 0xe2a5 | VPC_SO_QUERY_BASE | 64 |  | waddress |
| 0xe2a7 | VPC_SO[n].BUFFER_BASE | 64 | 4 entries, stride 0x7 | waddress |
| 0xe2a9 | VPC_SO[n].BUFFER_SIZE | 32 | 4 entries, stride 0x7 |  |
| 0xe2aa | VPC_SO[n].BUFFER_STRIDE | 32 | 4 entries, stride 0x7 |  |
| 0xe2ab | VPC_SO[n].BUFFER_OFFSET | 32 | 4 entries, stride 0x7 |  |
| 0xe2ac | VPC_SO[n].FLUSH_BASE | 64 | 4 entries, stride 0x7 | waddress |

## UCHE

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0e80 | UCHE_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0e81 | UCHE_MODE_CNTL | 32 |  |  |
| 0x0e82 | UCHE_SVM_CNTL | 32 |  |  |
| 0x0e87 | UCHE_WRITE_THRU_BASE | 64 |  | waddress |
| 0x0e89 | UCHE_TRAP_BASE | 64 |  | waddress |
| 0x0e8b | UCHE_GMEM_RANGE_MIN | 64 |  | waddress |
| 0x0e8d | UCHE_GMEM_RANGE_MAX | 64 |  | waddress |
| 0x0e8f | UCHE_DBG_ECO_CNTL_2 | 32 |  |  |
| 0x0e90 | UCHE_DBG_ECO_CNTL | 32 |  |  |
| 0x0e91 | UCHE_CACHE_INVALIDATE_MIN | 64 |  | address |
| 0x0e93 | UCHE_CACHE_INVALIDATE_MAX | 64 |  | address |
| 0x0e95 | UCHE_CACHE_INVALIDATE | 32 |  |  |
| 0x0e96 | UCHE_CACHE_WAYS | 32 |  |  |
| 0x0ea0 | UCHE_PERFCTR_UCHE_SEL_0 | 32 |  | a5xx_uche_perfcounter_select |
| 0x0ea1 | UCHE_PERFCTR_UCHE_SEL_1 | 32 |  | a5xx_uche_perfcounter_select |
| 0x0ea2 | UCHE_PERFCTR_UCHE_SEL_2 | 32 |  | a5xx_uche_perfcounter_select |
| 0x0ea3 | UCHE_PERFCTR_UCHE_SEL_3 | 32 |  | a5xx_uche_perfcounter_select |
| 0x0ea4 | UCHE_PERFCTR_UCHE_SEL_4 | 32 |  | a5xx_uche_perfcounter_select |
| 0x0ea5 | UCHE_PERFCTR_UCHE_SEL_5 | 32 |  | a5xx_uche_perfcounter_select |
| 0x0ea6 | UCHE_PERFCTR_UCHE_SEL_6 | 32 |  | a5xx_uche_perfcounter_select |
| 0x0ea7 | UCHE_PERFCTR_UCHE_SEL_7 | 32 |  | a5xx_uche_perfcounter_select |
| 0x0ea8 | UCHE_POWERCTR_UCHE_SEL_0 | 32 |  |  |
| 0x0ea9 | UCHE_POWERCTR_UCHE_SEL_1 | 32 |  |  |
| 0x0eaa | UCHE_POWERCTR_UCHE_SEL_2 | 32 |  |  |
| 0x0eab | UCHE_POWERCTR_UCHE_SEL_3 | 32 |  |  |
| 0x0eb1 | UCHE_TRAP_LOG | 64 |  | waddress |
| 0xa85c | UCHE_POWER_COUNTER_0_LO | 32 |  |  |
| 0xa85d | UCHE_POWER_COUNTER_0_HI | 32 |  |  |
| 0xa85e | UCHE_POWER_COUNTER_1_LO | 32 |  |  |
| 0xa85f | UCHE_POWER_COUNTER_1_HI | 32 |  |  |
| 0xa860 | UCHE_POWER_COUNTER_2_LO | 32 |  |  |
| 0xa861 | UCHE_POWER_COUNTER_2_HI | 32 |  |  |
| 0xa862 | UCHE_POWER_COUNTER_3_LO | 32 |  |  |
| 0xa863 | UCHE_POWER_COUNTER_3_HI | 32 |  |  |

## SP

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0ec0 | SP_DBG_ECO_CNTL | 32 |  |  |
| 0x0ec1 | SP_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0ec2 | SP_MODE_CNTL | 32 |  | SSBO_CONSTS_ENABLE [4]<br>CONSTANT_DEMOTION_ENABLE [2]<br>F16_NO_INF [1] |
| 0x0ed0 | SP_PERFCTR_SP_SEL_0 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed1 | SP_PERFCTR_SP_SEL_1 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed2 | SP_PERFCTR_SP_SEL_2 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed3 | SP_PERFCTR_SP_SEL_3 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed4 | SP_PERFCTR_SP_SEL_4 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed5 | SP_PERFCTR_SP_SEL_5 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed6 | SP_PERFCTR_SP_SEL_6 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed7 | SP_PERFCTR_SP_SEL_7 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed8 | SP_PERFCTR_SP_SEL_8 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0ed9 | SP_PERFCTR_SP_SEL_9 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0eda | SP_PERFCTR_SP_SEL_10 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0edb | SP_PERFCTR_SP_SEL_11 | 32 |  | a5xx_sp_perfcounter_select |
| 0x0edc | SP_POWERCTR_SP_SEL_0 | 32 |  |  |
| 0x0edd | SP_POWERCTR_SP_SEL_1 | 32 |  |  |
| 0x0ede | SP_POWERCTR_SP_SEL_2 | 32 |  |  |
| 0x0edf | SP_POWERCTR_SP_SEL_3 | 32 |  |  |
| 0x2040 | SP_A2D_OUTPUT_INFO | 32 |  | SRGB [11]<br>COLOR_FORMAT [10:3] (a5xx_color_fmt)<br>IFMT_TYPE [2:1] (adreno_2d_output_ifmt_type)<br>HALF_PRECISION [0] |
| 0xa840 | SP_POWER_COUNTER_0_LO | 32 |  |  |
| 0xa841 | SP_POWER_COUNTER_0_HI | 32 |  |  |
| 0xa842 | SP_POWER_COUNTER_1_LO | 32 |  |  |
| 0xa843 | SP_POWER_COUNTER_1_HI | 32 |  |  |
| 0xa844 | SP_POWER_COUNTER_2_LO | 32 |  |  |
| 0xa845 | SP_POWER_COUNTER_2_HI | 32 |  |  |
| 0xa846 | SP_POWER_COUNTER_3_LO | 32 |  |  |
| 0xa847 | SP_POWER_COUNTER_3_HI | 32 |  |  |
| 0xe580 | SP_SP_CNTL | 32 |  |  |
| 0xe584 | SP_VS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe585 | SP_FS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe586 | SP_HS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe587 | SP_DS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe588 | SP_GS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe589 | SP_CS_CONFIG | 32 |  | SHADEROBJOFFSET [14:8] (uint)<br>CONSTOBJECTOFFSET [7:1] (uint)<br>ENABLED [0] |
| 0xe58a | SP_VS_CONFIG_MAX_CONST | 32 |  |  |
| 0xe58b | SP_FS_CONFIG_MAX_CONST | 32 |  |  |
| 0xe590 | SP_VS_CTRL_REG0 | 32 |  | BRANCHSTACK [31:24] (uint)<br>FULLREGFOOTPRINT [15:10] (uint)<br>HALFREGFOOTPRINT [9:4] (uint)<br>THREADSIZE [3] (a3xx_threadsize)<br>BUFFER [2] |
| 0xe592 | SP_PRIMITIVE_CNTL | 32 |  | VSOUT [4:0] (uint) |
| 0xe593 | SP_VS_OUT[n].REG | 32 | 16 entries, stride 0x1 | B_COMPMASK [27:24] (hex)<br>B_REGID [23:16] (a3xx_regid)<br>A_COMPMASK [11:8] (hex)<br>A_REGID [7:0] (a3xx_regid) |
| 0xe5a3 | SP_VS_VPC_DST[n].REG | 32 | 8 entries, stride 0x1 | OUTLOC3 [31:24] (uint)<br>OUTLOC2 [23:16] (uint)<br>OUTLOC1 [15:8] (uint)<br>OUTLOC0 [7:0] (uint) |
| 0xe5ac | SP_VS_OBJ_START | 64 |  | address |
| 0xe5ae | SP_VS_PVT_MEM_PARAM | 32 |  | HWSTACKSIZEPERTHREAD [31:24]<br>HWSTACKOFFSET [23:8] (uint, value >> 11)<br>MEMSIZEPERITEM [7:0] (value >> 9) |
| 0xe5af | SP_VS_PVT_MEM_ADDR | 64 |  | waddress |
| 0xe5b1 | SP_VS_PVT_MEM_SIZE | 32 |  | TOTALPVTMEMSIZE [17:0] (value >> 12) |
| 0xe5c0 | SP_FS_CTRL_REG0 | 32 |  | BRANCHSTACK [31:24] (uint)<br>PIXLODENABLE [20]<br>LODPIXMASK [17]<br>VARYING [16]<br>FULLREGFOOTPRINT [15:10] (uint)<br>HALFREGFOOTPRINT [9:4] (uint)<br>THREADSIZE [3] (a3xx_threadsize)<br>BUFFER [2] |
| 0xe5c3 | SP_FS_OBJ_START | 64 |  | address |
| 0xe5c5 | SP_FS_PVT_MEM_PARAM | 32 |  | HWSTACKSIZEPERTHREAD [31:24]<br>HWSTACKOFFSET [23:8] (uint, value >> 11)<br>MEMSIZEPERITEM [7:0] (value >> 9) |
| 0xe5c6 | SP_FS_PVT_MEM_ADDR | 64 |  | waddress |
| 0xe5c8 | SP_FS_PVT_MEM_SIZE | 32 |  | TOTALPVTMEMSIZE [17:0] (value >> 12) |
| 0xe5c9 | SP_BLEND_CNTL | 32 |  | ALPHA_TO_COVERAGE [10]<br>DUAL_COLOR_IN_ENABLE [9]<br>UNK8 [8]<br>ENABLE_BLEND [7:0] |
| 0xe5ca | SP_FS_OUTPUT_CNTL | 32 |  | SAMPLEMASK_REGID [20:13] (a3xx_regid)<br>DEPTH_REGID [12:5] (a3xx_regid)<br>DUAL_COLOR_IN_ENABLE [4]<br>MRT [3:0] (uint) |
| 0xe5cb | SP_FS_OUTPUT[n].REG | 32 | 8 entries, stride 0x1 | HALF_PRECISION [8]<br>REGID [7:0] (a3xx_regid) |
| 0xe5d3 | SP_FS_MRT[n].REG | 32 | 8 entries, stride 0x1 | COLOR_SRGB [10]<br>COLOR_UINT [9]<br>COLOR_SINT [8]<br>COLOR_FORMAT [7:0] (a5xx_color_fmt) |
| 0xe5f0 | SP_CS_CTRL_REG0 | 32 |  | BRANCHSTACK [31:24] (uint)<br>FULLREGFOOTPRINT [15:10] (uint)<br>HALFREGFOOTPRINT [9:4] (uint)<br>THREADSIZE [3] (a3xx_threadsize)<br>BUFFER [2] |
| 0xe5f3 | SP_CS_OBJ_START | 64 |  | address |
| 0xe5f5 | SP_CS_PVT_MEM_PARAM | 32 |  | HWSTACKSIZEPERTHREAD [31:24]<br>HWSTACKOFFSET [23:8] (uint, value >> 11)<br>MEMSIZEPERITEM [7:0] (value >> 9) |
| 0xe5f6 | SP_CS_PVT_MEM_ADDR | 64 |  | waddress |
| 0xe5f8 | SP_CS_PVT_MEM_SIZE | 32 |  | TOTALPVTMEMSIZE [17:0] (value >> 12) |
| 0xe600 | SP_HS_CTRL_REG0 | 32 |  | BRANCHSTACK [31:24] (uint)<br>FULLREGFOOTPRINT [15:10] (uint)<br>HALFREGFOOTPRINT [9:4] (uint)<br>THREADSIZE [3] (a3xx_threadsize)<br>BUFFER [2] |
| 0xe603 | SP_HS_OBJ_START | 64 |  | address |
| 0xe605 | SP_HS_PVT_MEM_PARAM | 32 |  | HWSTACKSIZEPERTHREAD [31:24]<br>HWSTACKOFFSET [23:8] (uint, value >> 11)<br>MEMSIZEPERITEM [7:0] (value >> 9) |
| 0xe606 | SP_HS_PVT_MEM_ADDR | 64 |  | waddress |
| 0xe608 | SP_HS_PVT_MEM_SIZE | 32 |  | TOTALPVTMEMSIZE [17:0] (value >> 12) |
| 0xe610 | SP_DS_CTRL_REG0 | 32 |  | BRANCHSTACK [31:24] (uint)<br>FULLREGFOOTPRINT [15:10] (uint)<br>HALFREGFOOTPRINT [9:4] (uint)<br>THREADSIZE [3] (a3xx_threadsize)<br>BUFFER [2] |
| 0xe62c | SP_DS_OBJ_START | 64 |  | address |
| 0xe62e | SP_DS_PVT_MEM_PARAM | 32 |  | HWSTACKSIZEPERTHREAD [31:24]<br>HWSTACKOFFSET [23:8] (uint, value >> 11)<br>MEMSIZEPERITEM [7:0] (value >> 9) |
| 0xe62f | SP_DS_PVT_MEM_ADDR | 64 |  | waddress |
| 0xe631 | SP_DS_PVT_MEM_SIZE | 32 |  | TOTALPVTMEMSIZE [17:0] (value >> 12) |
| 0xe640 | SP_GS_CTRL_REG0 | 32 |  | BRANCHSTACK [31:24] (uint)<br>LOCAL_SIZE [23:16] (uint)<br>FULLREGFOOTPRINT [15:10] (uint)<br>HALFREGFOOTPRINT [9:4] (uint)<br>THREADSIZE [3] (a3xx_threadsize)<br>BUFFER [2] |
| 0xe642 | SP_GS_PRIMITIVE_CNTL | 32 |  | FLAGS_REGID [13:6] (a3xx_regid)<br>GSOUT [4:0] (uint) |
| 0xe643 | SP_GS_OUT[n].REG | 32 | 16 entries, stride 0x1 | B_COMPMASK [27:24] (hex)<br>B_REGID [23:16] (a3xx_regid)<br>A_COMPMASK [11:8] (hex)<br>A_REGID [7:0] (a3xx_regid) |
| 0xe653 | SP_GS_VPC_DST[n].REG | 32 | 8 entries, stride 0x1 | OUTLOC3 [31:24] (uint)<br>OUTLOC2 [23:16] (uint)<br>OUTLOC1 [15:8] (uint)<br>OUTLOC0 [7:0] (uint) |
| 0xe65c | SP_GS_OBJ_START | 64 |  | address |
| 0xe65e | SP_GS_PVT_MEM_PARAM | 32 |  | HWSTACKSIZEPERTHREAD [31:24]<br>HWSTACKOFFSET [23:8] (uint, value >> 11)<br>MEMSIZEPERITEM [7:0] (value >> 9) |
| 0xe65f | SP_GS_PVT_MEM_ADDR | 64 |  | waddress |
| 0xe661 | SP_GS_PVT_MEM_SIZE | 32 |  | TOTALPVTMEMSIZE [17:0] (value >> 12) |

## TPL1

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x0f01 | TPL1_ADDR_MODE_CNTL | 32 |  | a5xx_address_mode |
| 0x0f02 | TPL1_MODE_CNTL | 32 |  | HIGHESTBANKBIT [8:7] (uint) |
| 0x0f10 | TPL1_PERFCTR_TP_SEL_0 | 32 |  | a5xx_tp_perfcounter_select |
| 0x0f11 | TPL1_PERFCTR_TP_SEL_1 | 32 |  | a5xx_tp_perfcounter_select |
| 0x0f12 | TPL1_PERFCTR_TP_SEL_2 | 32 |  | a5xx_tp_perfcounter_select |
| 0x0f13 | TPL1_PERFCTR_TP_SEL_3 | 32 |  | a5xx_tp_perfcounter_select |
| 0x0f14 | TPL1_PERFCTR_TP_SEL_4 | 32 |  | a5xx_tp_perfcounter_select |
| 0x0f15 | TPL1_PERFCTR_TP_SEL_5 | 32 |  | a5xx_tp_perfcounter_select |
| 0x0f16 | TPL1_PERFCTR_TP_SEL_6 | 32 |  | a5xx_tp_perfcounter_select |
| 0x0f17 | TPL1_PERFCTR_TP_SEL_7 | 32 |  | a5xx_tp_perfcounter_select |
| 0x0f18 | TPL1_POWERCTR_TP_SEL_0 | 32 |  |  |
| 0x0f19 | TPL1_POWERCTR_TP_SEL_1 | 32 |  |  |
| 0x0f1a | TPL1_POWERCTR_TP_SEL_2 | 32 |  |  |
| 0x0f1b | TPL1_POWERCTR_TP_SEL_3 | 32 |  |  |
| 0x2000 | TPL1_A2D_SRC_TEXTURE_INFO | 32 |  | SRGB [13]<br>FLAGS [12]<br>COLOR_SWAP [11:10] (a3xx_color_swap)<br>TILE_MODE [9:8] (a5xx_tile_mode)<br>COLOR_FORMAT [7:0] (a5xx_color_fmt) |
| 0x2001 | TPL1_A2D_SRC_TEXTURE_SIZE | 32 |  | HEIGHT [29:15] (uint)<br>WIDTH [14:0] (uint) |
| 0x2002 | TPL1_A2D_SRC_TEXTURE_BASE | 64 |  | address |
| 0x2004 | TPL1_A2D_SRC_TEXTURE_PITCH | 32 |  | PITCH [23:9] (uint, value >> 6) |
| 0xe700 | TPL1_VS_TEX_COUNT | 32 |  | uint |
| 0xe701 | TPL1_HS_TEX_COUNT | 32 |  | uint |
| 0xe702 | TPL1_DS_TEX_COUNT | 32 |  | uint |
| 0xe703 | TPL1_GS_TEX_COUNT | 32 |  | uint |
| 0xe704 | TPL1_TP_RAS_MSAA_CNTL | 32 |  | SAMPLES [1:0] (a3xx_msaa_samples) |
| 0xe705 | TPL1_TP_DEST_MSAA_CNTL | 32 |  | MSAA_DISABLE [2]<br>SAMPLES [1:0] (a3xx_msaa_samples) |
| 0xe706 | TPL1_GFX_BORDER_COLOR_BASE | 64 |  | address |
| 0xe722 | TPL1_VS_TEX_SAMP | 64 |  | address |
| 0xe724 | TPL1_HS_TEX_SAMP | 64 |  | address |
| 0xe726 | TPL1_DS_TEX_SAMP | 64 |  | address |
| 0xe728 | TPL1_GS_TEX_SAMP | 64 |  | address |
| 0xe72a | TPL1_VS_TEX_CONST | 64 |  | address |
| 0xe72c | TPL1_HS_TEX_CONST | 64 |  | address |
| 0xe72e | TPL1_DS_TEX_CONST | 64 |  | address |
| 0xe730 | TPL1_GS_TEX_CONST | 64 |  | address |
| 0xe750 | TPL1_FS_TEX_COUNT | 32 |  | uint |
| 0xe751 | TPL1_CS_TEX_COUNT | 32 |  | uint |
| 0xe75a | TPL1_FS_TEX_SAMP | 64 |  | address |
| 0xe75c | TPL1_CS_TEX_SAMP | 64 |  | address |
| 0xe75e | TPL1_FS_TEX_CONST | 64 |  | address |
| 0xe760 | TPL1_CS_TEX_CONST | 64 |  | address |
| 0xe762 | TPL1_CS_BORDER_COLOR_BASE | 64 |  | address |
| 0xe764 | TPL1_TP_FS_ROTATION_CNTL | 32 |  |  |

## VBIF

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x3000 | VBIF_VERSION | 32 |  |  |
| 0x3001 | VBIF_CLKON | 32 |  |  |
| 0x3028 | VBIF_ABIT_SORT | 32 |  |  |
| 0x3029 | VBIF_ABIT_SORT_CONF | 32 |  |  |
| 0x302a | VBIF_GATE_OFF_WRREQ_EN | 32 |  |  |
| 0x302c | VBIF_IN_RD_LIM_CONF0 | 32 |  |  |
| 0x302d | VBIF_IN_RD_LIM_CONF1 | 32 |  |  |
| 0x3049 | VBIF_ROUND_ROBIN_QOS_ARB | 32 |  |  |
| 0x3080 | VBIF_XIN_HALT_CTRL0 | 32 |  |  |
| 0x3081 | VBIF_XIN_HALT_CTRL1 | 32 |  |  |
| 0x3084 | VBIF_TEST_BUS_OUT_CTRL | 32 |  |  |
| 0x3085 | VBIF_TEST_BUS1_CTRL0 | 32 |  |  |
| 0x3086 | VBIF_TEST_BUS1_CTRL1 | 32 |  |  |
| 0x3087 | VBIF_TEST_BUS2_CTRL0 | 32 |  |  |
| 0x3088 | VBIF_TEST_BUS2_CTRL1 | 32 |  |  |
| 0x308c | VBIF_TEST_BUS_OUT | 32 |  |  |
| 0x30c0 | VBIF_PERF_CNT_EN0 | 32 |  |  |
| 0x30c1 | VBIF_PERF_CNT_EN1 | 32 |  |  |
| 0x30c2 | VBIF_PERF_CNT_EN2 | 32 |  |  |
| 0x30c3 | VBIF_PERF_CNT_EN3 | 32 |  |  |
| 0x30c8 | VBIF_PERF_CNT_CLR0 | 32 |  |  |
| 0x30c9 | VBIF_PERF_CNT_CLR1 | 32 |  |  |
| 0x30ca | VBIF_PERF_CNT_CLR2 | 32 |  |  |
| 0x30cb | VBIF_PERF_CNT_CLR3 | 32 |  |  |
| 0x30d0 | VBIF_PERF_CNT_SEL0 | 32 |  | a5xx_vbif_perfcounter_select |
| 0x30d1 | VBIF_PERF_CNT_SEL1 | 32 |  | a5xx_vbif_perfcounter_select |
| 0x30d2 | VBIF_PERF_CNT_SEL2 | 32 |  | a5xx_vbif_perfcounter_select |
| 0x30d3 | VBIF_PERF_CNT_SEL3 | 32 |  | a5xx_vbif_perfcounter_select |
| 0x30d8 | VBIF_PERF_CNT_LOW0 | 32 |  |  |
| 0x30d9 | VBIF_PERF_CNT_LOW1 | 32 |  |  |
| 0x30da | VBIF_PERF_CNT_LOW2 | 32 |  |  |
| 0x30db | VBIF_PERF_CNT_LOW3 | 32 |  |  |
| 0x30e0 | VBIF_PERF_CNT_HIGH0 | 32 |  |  |
| 0x30e1 | VBIF_PERF_CNT_HIGH1 | 32 |  |  |
| 0x30e2 | VBIF_PERF_CNT_HIGH2 | 32 |  |  |
| 0x30e3 | VBIF_PERF_CNT_HIGH3 | 32 |  |  |
| 0x3100 | VBIF_PERF_PWR_CNT_EN0 | 32 |  |  |
| 0x3101 | VBIF_PERF_PWR_CNT_EN1 | 32 |  |  |
| 0x3102 | VBIF_PERF_PWR_CNT_EN2 | 32 |  |  |
| 0x3110 | VBIF_PERF_PWR_CNT_LOW0 | 32 |  |  |
| 0x3111 | VBIF_PERF_PWR_CNT_LOW1 | 32 |  |  |
| 0x3112 | VBIF_PERF_PWR_CNT_LOW2 | 32 |  |  |
| 0x3118 | VBIF_PERF_PWR_CNT_HIGH0 | 32 |  |  |
| 0x3119 | VBIF_PERF_PWR_CNT_HIGH1 | 32 |  |  |
| 0x311a | VBIF_PERF_PWR_CNT_HIGH2 | 32 |  |  |

## GPMU

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0x8800 | GPMU_INST_RAM_BASE | 32 |  |  |
| 0x9800 | GPMU_DATA_RAM_BASE | 32 |  |  |
| 0xa86c | GPMU_POWER_COUNTER_0_LO | 32 |  |  |
| 0xa86d | GPMU_POWER_COUNTER_0_HI | 32 |  |  |
| 0xa86e | GPMU_POWER_COUNTER_1_LO | 32 |  |  |
| 0xa86f | GPMU_POWER_COUNTER_1_HI | 32 |  |  |
| 0xa870 | GPMU_POWER_COUNTER_2_LO | 32 |  |  |
| 0xa871 | GPMU_POWER_COUNTER_2_HI | 32 |  |  |
| 0xa872 | GPMU_POWER_COUNTER_3_LO | 32 |  |  |
| 0xa873 | GPMU_POWER_COUNTER_3_HI | 32 |  |  |
| 0xa874 | GPMU_POWER_COUNTER_4_LO | 32 |  |  |
| 0xa875 | GPMU_POWER_COUNTER_4_HI | 32 |  |  |
| 0xa876 | GPMU_POWER_COUNTER_5_LO | 32 |  |  |
| 0xa877 | GPMU_POWER_COUNTER_5_HI | 32 |  |  |
| 0xa878 | GPMU_POWER_COUNTER_ENABLE | 32 |  |  |
| 0xa879 | GPMU_ALWAYS_ON_COUNTER_LO | 32 |  |  |
| 0xa87a | GPMU_ALWAYS_ON_COUNTER_HI | 32 |  |  |
| 0xa87b | GPMU_ALWAYS_ON_COUNTER_RESET | 32 |  |  |
| 0xa87c | GPMU_POWER_COUNTER_SELECT_0 | 32 |  |  |
| 0xa87d | GPMU_POWER_COUNTER_SELECT_1 | 32 |  |  |
| 0xa880 | GPMU_GPMU_SP_CLOCK_CONTROL | 32 |  |  |
| 0xa881 | GPMU_SP_POWER_CNTL | 32 |  |  |
| 0xa886 | GPMU_RBCCU_CLOCK_CNTL | 32 |  |  |
| 0xa887 | GPMU_RBCCU_POWER_CNTL | 32 |  |  |
| 0xa88b | GPMU_SP_PWR_CLK_STATUS | 32 |  | PWR_ON [20] |
| 0xa88d | GPMU_RBCCU_PWR_CLK_STATUS | 32 |  | PWR_ON [20] |
| 0xa891 | GPMU_PWR_COL_STAGGER_DELAY | 32 |  |  |
| 0xa892 | GPMU_PWR_COL_INTER_FRAME_CTRL | 32 |  |  |
| 0xa893 | GPMU_PWR_COL_INTER_FRAME_HYST | 32 |  |  |
| 0xa894 | GPMU_PWR_COL_BINNING_CTRL | 32 |  |  |
| 0xa8a3 | GPMU_CLOCK_THROTTLE_CTRL | 32 |  |  |
| 0xa8a8 | GPMU_THROTTLE_UNMASK_FORCE_CTRL | 32 |  |  |
| 0xa8c1 | GPMU_WFI_CONFIG | 32 |  |  |
| 0xa8d6 | GPMU_RBBM_INTR_INFO | 32 |  |  |
| 0xa8d8 | GPMU_CM3_SYSRESET | 32 |  |  |
| 0xa8e0 | GPMU_GENERAL_0 | 32 |  |  |
| 0xa8e1 | GPMU_GENERAL_1 | 32 |  |  |
| 0xac00 | GPMU_TEMP_SENSOR_ID | 32 |  |  |
| 0xac01 | GPMU_TEMP_SENSOR_CONFIG | 32 |  |  |
| 0xac02 | GPMU_TEMP_VAL | 32 |  |  |
| 0xac03 | GPMU_DELTA_TEMP_THRESHOLD | 32 |  |  |
| 0xac05 | GPMU_TEMP_THRESHOLD_INTR_STATUS | 32 |  |  |
| 0xac06 | GPMU_TEMP_THRESHOLD_INTR_EN_MASK | 32 |  |  |
| 0xac40 | GPMU_LEAKAGE_TEMP_COEFF_0_1 | 32 |  |  |
| 0xac41 | GPMU_LEAKAGE_TEMP_COEFF_2_3 | 32 |  |  |
| 0xac42 | GPMU_LEAKAGE_VTG_COEFF_0_1 | 32 |  |  |
| 0xac43 | GPMU_LEAKAGE_VTG_COEFF_2_3 | 32 |  |  |
| 0xac46 | GPMU_BASE_LEAKAGE | 32 |  |  |
| 0xac60 | GPMU_GPMU_VOLTAGE | 32 |  |  |
| 0xac61 | GPMU_GPMU_VOLTAGE_INTR_STATUS | 32 |  |  |
| 0xac62 | GPMU_GPMU_VOLTAGE_INTR_EN_MASK | 32 |  |  |
| 0xac80 | GPMU_GPMU_PWR_THRESHOLD | 32 |  |  |
| 0xacc4 | GPMU_GPMU_LLM_GLM_SLEEP_CTRL | 32 |  |  |
| 0xacc5 | GPMU_GPMU_LLM_GLM_SLEEP_STATUS | 32 |  |  |
| 0xb9a0 | GPMU_BEC_ENABLE | 32 |  |  |

## TP

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0xa848 | TP_POWER_COUNTER_0_LO | 32 |  |  |
| 0xa849 | TP_POWER_COUNTER_0_HI | 32 |  |  |
| 0xa84a | TP_POWER_COUNTER_1_LO | 32 |  |  |
| 0xa84b | TP_POWER_COUNTER_1_HI | 32 |  |  |
| 0xa84c | TP_POWER_COUNTER_2_LO | 32 |  |  |
| 0xa84d | TP_POWER_COUNTER_2_HI | 32 |  |  |
| 0xa84e | TP_POWER_COUNTER_3_LO | 32 |  |  |
| 0xa84f | TP_POWER_COUNTER_3_HI | 32 |  |  |

## CCU

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0xa858 | CCU_POWER_COUNTER_0_LO | 32 |  |  |
| 0xa859 | CCU_POWER_COUNTER_0_HI | 32 |  |  |
| 0xa85a | CCU_POWER_COUNTER_1_LO | 32 |  |  |
| 0xa85b | CCU_POWER_COUNTER_1_HI | 32 |  |  |

## GDPM

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0xb80c | GDPM_CONFIG1 | 32 |  |  |
| 0xb80d | GDPM_CONFIG2 | 32 |  |  |
| 0xb80f | GDPM_INT_EN | 32 |  |  |
| 0xb811 | GDPM_INT_MASK | 32 |  |  |

## GPU

| Offset | Name | Width | Array | Fields / type |
|---|---|---|---|---|
| 0xc41a | GPU_CS_SENSOR_GENERAL_STATUS | 32 |  |  |
| 0xc41d | GPU_CS_AMP_CALIBRATION_STATUS1_0 | 32 |  |  |
| 0xc41f | GPU_CS_AMP_CALIBRATION_STATUS1_2 | 32 |  |  |
| 0xc421 | GPU_CS_AMP_CALIBRATION_STATUS1_4 | 32 |  |  |
| 0xc520 | GPU_CS_ENABLE_REG | 32 |  |  |
| 0xc557 | GPU_CS_AMP_CALIBRATION_CONTROL1 | 32 |  |  |

## Descriptor and constant layouts

These are not registers but memory or state layouts consumed by the texture and shader units. Offsets are dword indices
within one descriptor. They are loaded with `CP_LOAD_STATE4` (see the main document).

### A5XX_TEX_SAMP

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | LOD_BIAS [31:19] (fixed, 8 fractional bits)<br>ANISO [16:14] (a5xx_tex_aniso)<br>WRAP_R [13:11] (a5xx_tex_clamp)<br>WRAP_T [10:8] (a5xx_tex_clamp)<br>WRAP_S [7:5] (a5xx_tex_clamp)<br>XY_MIN [4:3] (a5xx_tex_filter)<br>XY_MAG [2:1] (a5xx_tex_filter)<br>MIPFILTER_LINEAR_NEAR [0] |
| 1 | 1 | 32 | MIN_LOD [31:20] (ufixed, 8 fractional bits)<br>MAX_LOD [19:8] (ufixed, 8 fractional bits)<br>MIPFILTER_LINEAR_FAR [6]<br>UNNORM_COORDS [5]<br>CUBEMAPSEAMLESSFILTOFF [4]<br>COMPARE_FUNC [3:1] (adreno_compare_func) |
| 2 | 2 | 32 | BCOLOR_OFFSET [31:7] |
| 3 | 3 | 32 |  |

### A5XX_TEX_CONST

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | SWAP [31:30] (a3xx_color_swap)<br>FMT [29:22] (a5xx_tex_fmt)<br>SAMPLES [21:20] (a3xx_msaa_samples)<br>MIPLVLS [19:16] (uint)<br>SWIZ_W [15:13] (a5xx_tex_swiz)<br>SWIZ_Z [12:10] (a5xx_tex_swiz)<br>SWIZ_Y [9:7] (a5xx_tex_swiz)<br>SWIZ_X [6:4] (a5xx_tex_swiz)<br>SRGB [2]<br>TILE_MODE [1:0] (a5xx_tile_mode) |
| 1 | 1 | 32 | HEIGHT [29:15] (uint)<br>WIDTH [14:0] (uint) |
| 2 | 2 | 32 | TYPE [31:29] (a5xx_tex_type)<br>PITCH [28:7] (uint)<br>BUFFER [4]<br>PITCHALIGN [3:0] (uint) |
| 3 | 3 | 32 | FLAG [28]<br>TILE_ALL [27]<br>MIN_LAYERSZ [26:23] (value >> 12)<br>ARRAY_PITCH [13:0] (uint, value >> 12) |
| 4 | 4 | 32 | BASE_LO [31:5] (value >> 5) |
| 5 | 5 | 32 | DEPTH [29:17] (uint)<br>BASE_HI [16:0] |
| 6 | 6 | 32 | MIN_LOD_CLAMP [11:0] (ufixed, 8 fractional bits) |
| 7 | 7 | 32 |  |
| 8 | 8 | 32 |  |
| 9 | 9 | 32 |  |
| 10 | 10 | 32 |  |
| 11 | 11 | 32 |  |

### A5XX_SSBO_0

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | BASE_LO [31:5] (value >> 5) |
| 1 | 1 | 32 | PITCH [21:0] (uint) |
| 2 | 2 | 32 | ARRAY_PITCH [25:12] (uint, value >> 12) |
| 3 | 3 | 32 | CPP [5:0] (uint) |

### A5XX_SSBO_1

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | WIDTH [31:16] (uint)<br>FMT [15:8] (a5xx_tex_fmt)<br>SWAP [7:6] (a3xx_color_swap) |
| 1 | 1 | 32 | DEPTH [31:16] (uint)<br>HEIGHT [15:0] (uint) |

### A5XX_SSBO_2

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | BASE_LO [31:0] |
| 1 | 1 | 32 | BASE_HI [31:0] |

### A5XX_UBO

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | BASE_LO [31:0] |
| 1 | 1 | 32 | BASE_HI [16:0] |

