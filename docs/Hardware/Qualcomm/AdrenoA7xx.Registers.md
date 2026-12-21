# Qualcomm Adreno A7xx: register reference

Companion to [AdrenoA7xx.md](AdrenoA7xx.md). Generated from the freedreno register database (Mesa 3a97c266,
`src/freedreno/registers/adreno/a6xx.xml` and `a6xx_gmu.xml`), keeping every register and field that the
database marks valid for A7XX (no variant attribute, or a variant range that includes A7XX). Command-stream
packets are in [AdrenoA7xx.Commands.md](AdrenoA7xx.Commands.md), counter selectors in
[AdrenoA7xx.PerfCounters.md](AdrenoA7xx.PerfCounters.md).

## Conventions

- Offset is a dword index; the byte offset is offset x 4. GPU and GMU registers are both counted from the start
  of the GPU window (`kgsl_3d0_reg_memory`). The GMU window (`gmu`) begins part-way into that range (on SM8550
  at GPU base + 0x6a000 bytes, dword 0x1a800), so a GMU register sits at byte (offset x 4) - (gmu base - gpu
  base) inside the GMU mapping. RSCC, PDC, CX_DBGC and CX_MISC offsets are relative to their own windows.
- Width: 32 or 64. A 64-bit register is two dwords, low word at the offset, high word at offset + 1.
- Access: the database does not record access. Registers below 0x8000 are non-context registers: the CPU may
  read and write them over MMIO (subject to the CP protect table when written from a command stream). Registers
  from 0x8000 up are context (pipeline state) registers; they are written from the command stream (PKT4 or
  CP_CONTEXT_REG_BUNCH) and are banked per pipe (BR/BV) and per context.
- Usage (from the database): `init` written once to bring the GPU into a known state, `cmd` set outside render
  passes, `draw`/`compute`/`blit`/`resolve` used by that kind of work. Empty means not recorded.
- Field notation: `NAME[hi:lo] type` or `NAME[bit] type`. `enum X` refers to the enumeration tables at the end.
  `{...}` is a nested bitset. `(value>>N)` means the field holds the value shifted right by N.
  `(when V)` means the field or register is only present when another selector has value V.
- Names with `UNKNOWN` in them are registers whose meaning is not known (meaning unknown); values written to
  them come from traces of the vendor driver.
- `NAME(0..n)` is an array; element i is at offset + i x stride.

## GPU registers (A6XX domain filtered to A7XX)

### RBBM

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x00011 | 0x000044 | RBBM_GBIF_CLIENT_QOS_CNTL | 32 |  |  |
| 0x00016 | 0x000058 | RBBM_GBIF_HALT | 32 |  |  |
| 0x00017 | 0x00005c | RBBM_GBIF_HALT_ACK | 32 |  |  |
| 0x0001a | 0x000068 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 32 |  |  |
| 0x0001b | 0x00006c | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 32 |  |  |
| 0x0001f | 0x00007c | RBBM_INTERFACE_HANG_INT_CNTL | 32 |  |  |
| 0x00037 | 0x0000dc | RBBM_INT_CLEAR_CMD | 32 |  | RBBM_GPU_IDLE[0] boolean; CP_AHB_ERROR[1] boolean; CP_IPC_INTR_0[4] boolean; CP_IPC_INTR_1[5] boolean; RBBM_ATB_ASYNCFIFO_OVERFLOW[6] boolean; RBBM_GPC_ERROR[7] boolean; CP_SW[8] boolean; CP_HW_ERROR[9] boolean; CP_CCU_FLUSH_DEPTH_TS[10] boolean; CP_CCU_FLUSH_COLOR_TS[11] boolean; CP_CCU_RESOLVE_TS[12] boolean; CP_IB2[13] boolean; CP_IB1[14] boolean; PM4CPINTERRUPT[15] boolean; PM4CPINTERRUPTLPAC[16] boolean; CP_RB_DONE_TS[17] boolean; CP_WT_DONE_TS[18] boolean; CP_CACHE_FLUSH_TS[20] boolean; CP_CACHE_FLUSH_TS_LPAC[21] boolean; RBBM_ATB_BUS_OVERFLOW[22] boolean; RBBM_HANG_DETECT[23] boolean; UCHE_OOB_ACCESS[24] boolean; UCHE_TRAP_INTR[25] boolean; DEBBUS_INTR_0[26] boolean; DEBBUS_INTR_1[27] boolean; TSBWRITEERROR[28] boolean; SWFUSEVIOLATION[29] boolean; ISDB_CPU_IRQ[30] boolean; ISDB_UNDER_DEBUG[31] boolean |
| 0x00038 | 0x0000e0 | RBBM_INT_0_MASK | 32 |  | RBBM_GPU_IDLE[0] boolean; CP_AHB_ERROR[1] boolean; CP_IPC_INTR_0[4] boolean; CP_IPC_INTR_1[5] boolean; RBBM_ATB_ASYNCFIFO_OVERFLOW[6] boolean; RBBM_GPC_ERROR[7] boolean; CP_SW[8] boolean; CP_HW_ERROR[9] boolean; CP_CCU_FLUSH_DEPTH_TS[10] boolean; CP_CCU_FLUSH_COLOR_TS[11] boolean; CP_CCU_RESOLVE_TS[12] boolean; CP_IB2[13] boolean; CP_IB1[14] boolean; PM4CPINTERRUPT[15] boolean; PM4CPINTERRUPTLPAC[16] boolean; CP_RB_DONE_TS[17] boolean; CP_WT_DONE_TS[18] boolean; CP_CACHE_FLUSH_TS[20] boolean; CP_CACHE_FLUSH_TS_LPAC[21] boolean; RBBM_ATB_BUS_OVERFLOW[22] boolean; RBBM_HANG_DETECT[23] boolean; UCHE_OOB_ACCESS[24] boolean; UCHE_TRAP_INTR[25] boolean; DEBBUS_INTR_0[26] boolean; DEBBUS_INTR_1[27] boolean; TSBWRITEERROR[28] boolean; SWFUSEVIOLATION[29] boolean; ISDB_CPU_IRQ[30] boolean; ISDB_UNDER_DEBUG[31] boolean |
| 0x0003a | 0x0000e8 | RBBM_INT_2_MASK | 32 |  |  |
| 0x00042 | 0x000108 | RBBM_SP_HYST_CNT | 32 |  |  |
| 0x00043 | 0x00010c | RBBM_SW_RESET_CMD | 32 |  |  |
| 0x00044 | 0x000110 | RBBM_RAC_THRESHOLD_CNT | 32 |  |  |
| 0x000ad | 0x0002b4 | RBBM_CLOCK_CNTL_GLOBAL | 32 |  |  |
| 0x000ae | 0x0002b8 | RBBM_CLOCK_CNTL | 32 |  |  |
| 0x000b0 | 0x0002c0 | RBBM_CLOCK_CNTL_SP0 | 32 |  |  |
| 0x000b1 | 0x0002c4 | RBBM_CLOCK_CNTL_SP1 | 32 |  |  |
| 0x000b2 | 0x0002c8 | RBBM_CLOCK_CNTL_SP2 | 32 |  |  |
| 0x000b3 | 0x0002cc | RBBM_CLOCK_CNTL_SP3 | 32 |  |  |
| 0x000b4 | 0x0002d0 | RBBM_CLOCK_CNTL2_SP0 | 32 |  |  |
| 0x000b5 | 0x0002d4 | RBBM_CLOCK_CNTL2_SP1 | 32 |  |  |
| 0x000b6 | 0x0002d8 | RBBM_CLOCK_CNTL2_SP2 | 32 |  |  |
| 0x000b7 | 0x0002dc | RBBM_CLOCK_CNTL2_SP3 | 32 |  |  |
| 0x000b8 | 0x0002e0 | RBBM_CLOCK_DELAY_SP0 | 32 |  |  |
| 0x000b9 | 0x0002e4 | RBBM_CLOCK_DELAY_SP1 | 32 |  |  |
| 0x000ba | 0x0002e8 | RBBM_CLOCK_DELAY_SP2 | 32 |  |  |
| 0x000bb | 0x0002ec | RBBM_CLOCK_DELAY_SP3 | 32 |  |  |
| 0x000bc | 0x0002f0 | RBBM_CLOCK_HYST_SP0 | 32 |  |  |
| 0x000bd | 0x0002f4 | RBBM_CLOCK_HYST_SP1 | 32 |  |  |
| 0x000be | 0x0002f8 | RBBM_CLOCK_HYST_SP2 | 32 |  |  |
| 0x000bf | 0x0002fc | RBBM_CLOCK_HYST_SP3 | 32 |  |  |
| 0x000c0 | 0x000300 | RBBM_CLOCK_CNTL_TP0 | 32 |  |  |
| 0x000c1 | 0x000304 | RBBM_CLOCK_CNTL_TP1 | 32 |  |  |
| 0x000c2 | 0x000308 | RBBM_CLOCK_CNTL_TP2 | 32 |  |  |
| 0x000c3 | 0x00030c | RBBM_CLOCK_CNTL_TP3 | 32 |  |  |
| 0x000c4 | 0x000310 | RBBM_CLOCK_CNTL2_TP0 | 32 |  |  |
| 0x000c5 | 0x000314 | RBBM_CLOCK_CNTL2_TP1 | 32 |  |  |
| 0x000c6 | 0x000318 | RBBM_CLOCK_CNTL2_TP2 | 32 |  |  |
| 0x000c7 | 0x00031c | RBBM_CLOCK_CNTL2_TP3 | 32 |  |  |
| 0x000c8 | 0x000320 | RBBM_CLOCK_CNTL3_TP0 | 32 |  |  |
| 0x000c9 | 0x000324 | RBBM_CLOCK_CNTL3_TP1 | 32 |  |  |
| 0x000ca | 0x000328 | RBBM_CLOCK_CNTL3_TP2 | 32 |  |  |
| 0x000cb | 0x00032c | RBBM_CLOCK_CNTL3_TP3 | 32 |  |  |
| 0x000cc | 0x000330 | RBBM_CLOCK_CNTL4_TP0 | 32 |  |  |
| 0x000cd | 0x000334 | RBBM_CLOCK_CNTL4_TP1 | 32 |  |  |
| 0x000ce | 0x000338 | RBBM_CLOCK_CNTL4_TP2 | 32 |  |  |
| 0x000cf | 0x00033c | RBBM_CLOCK_CNTL4_TP3 | 32 |  |  |
| 0x000d0 | 0x000340 | RBBM_CLOCK_DELAY_TP0 | 32 |  |  |
| 0x000d1 | 0x000344 | RBBM_CLOCK_DELAY_TP1 | 32 |  |  |
| 0x000d2 | 0x000348 | RBBM_CLOCK_DELAY_TP2 | 32 |  |  |
| 0x000d3 | 0x00034c | RBBM_CLOCK_DELAY_TP3 | 32 |  |  |
| 0x000d4 | 0x000350 | RBBM_CLOCK_DELAY2_TP0 | 32 |  |  |
| 0x000d5 | 0x000354 | RBBM_CLOCK_DELAY2_TP1 | 32 |  |  |
| 0x000d6 | 0x000358 | RBBM_CLOCK_DELAY2_TP2 | 32 |  |  |
| 0x000d7 | 0x00035c | RBBM_CLOCK_DELAY2_TP3 | 32 |  |  |
| 0x000d8 | 0x000360 | RBBM_CLOCK_DELAY3_TP0 | 32 |  |  |
| 0x000d9 | 0x000364 | RBBM_CLOCK_DELAY3_TP1 | 32 |  |  |
| 0x000da | 0x000368 | RBBM_CLOCK_DELAY3_TP2 | 32 |  |  |
| 0x000db | 0x00036c | RBBM_CLOCK_DELAY3_TP3 | 32 |  |  |
| 0x000dc | 0x000370 | RBBM_CLOCK_DELAY4_TP0 | 32 |  |  |
| 0x000dd | 0x000374 | RBBM_CLOCK_DELAY4_TP1 | 32 |  |  |
| 0x000de | 0x000378 | RBBM_CLOCK_DELAY4_TP2 | 32 |  |  |
| 0x000df | 0x00037c | RBBM_CLOCK_DELAY4_TP3 | 32 |  |  |
| 0x000e0 | 0x000380 | RBBM_CLOCK_HYST_TP0 | 32 |  |  |
| 0x000e1 | 0x000384 | RBBM_CLOCK_HYST_TP1 | 32 |  |  |
| 0x000e2 | 0x000388 | RBBM_CLOCK_HYST_TP2 | 32 |  |  |
| 0x000e3 | 0x00038c | RBBM_CLOCK_HYST_TP3 | 32 |  |  |
| 0x000e4 | 0x000390 | RBBM_CLOCK_HYST2_TP0 | 32 |  |  |
| 0x000e5 | 0x000394 | RBBM_CLOCK_HYST2_TP1 | 32 |  |  |
| 0x000e6 | 0x000398 | RBBM_CLOCK_HYST2_TP2 | 32 |  |  |
| 0x000e7 | 0x00039c | RBBM_CLOCK_HYST2_TP3 | 32 |  |  |
| 0x000e8 | 0x0003a0 | RBBM_CLOCK_HYST3_TP0 | 32 |  |  |
| 0x000e9 | 0x0003a4 | RBBM_CLOCK_HYST3_TP1 | 32 |  |  |
| 0x000ea | 0x0003a8 | RBBM_CLOCK_HYST3_TP2 | 32 |  |  |
| 0x000eb | 0x0003ac | RBBM_CLOCK_HYST3_TP3 | 32 |  |  |
| 0x000ec | 0x0003b0 | RBBM_CLOCK_HYST4_TP0 | 32 |  |  |
| 0x000ed | 0x0003b4 | RBBM_CLOCK_HYST4_TP1 | 32 |  |  |
| 0x000ee | 0x0003b8 | RBBM_CLOCK_HYST4_TP2 | 32 |  |  |
| 0x000ef | 0x0003bc | RBBM_CLOCK_HYST4_TP3 | 32 |  |  |
| 0x000f0 | 0x0003c0 | RBBM_CLOCK_CNTL_RB0 | 32 |  |  |
| 0x000f1 | 0x0003c4 | RBBM_CLOCK_CNTL_RB1 | 32 |  |  |
| 0x000f2 | 0x0003c8 | RBBM_CLOCK_CNTL_RB2 | 32 |  |  |
| 0x000f3 | 0x0003cc | RBBM_CLOCK_CNTL_RB3 | 32 |  |  |
| 0x000f4 | 0x0003d0 | RBBM_CLOCK_CNTL2_RB0 | 32 |  |  |
| 0x000f5 | 0x0003d4 | RBBM_CLOCK_CNTL2_RB1 | 32 |  |  |
| 0x000f6 | 0x0003d8 | RBBM_CLOCK_CNTL2_RB2 | 32 |  |  |
| 0x000f7 | 0x0003dc | RBBM_CLOCK_CNTL2_RB3 | 32 |  |  |
| 0x000f8 | 0x0003e0 | RBBM_CLOCK_CNTL_CCU0 | 32 |  |  |
| 0x000f9 | 0x0003e4 | RBBM_CLOCK_CNTL_CCU1 | 32 |  |  |
| 0x000fa | 0x0003e8 | RBBM_CLOCK_CNTL_CCU2 | 32 |  |  |
| 0x000fb | 0x0003ec | RBBM_CLOCK_CNTL_CCU3 | 32 |  |  |
| 0x00100 | 0x000400 | RBBM_CLOCK_HYST_RB_CCU0 | 32 |  |  |
| 0x00101 | 0x000404 | RBBM_CLOCK_HYST_RB_CCU1 | 32 |  |  |
| 0x00102 | 0x000408 | RBBM_CLOCK_HYST_RB_CCU2 | 32 |  |  |
| 0x00103 | 0x00040c | RBBM_CLOCK_HYST_RB_CCU3 | 32 |  |  |
| 0x00104 | 0x000410 | RBBM_CLOCK_CNTL_RAC | 32 |  |  |
| 0x00105 | 0x000414 | RBBM_CLOCK_CNTL2_RAC | 32 |  |  |
| 0x00106 | 0x000418 | RBBM_CLOCK_DELAY_RAC | 32 |  |  |
| 0x00107 | 0x00041c | RBBM_CLOCK_HYST_RAC | 32 |  |  |
| 0x00108 | 0x000420 | RBBM_CLOCK_CNTL_TSE_RAS_RBBM | 32 |  |  |
| 0x00109 | 0x000424 | RBBM_CLOCK_DELAY_TSE_RAS_RBBM | 32 |  |  |
| 0x0010a | 0x000428 | RBBM_CLOCK_HYST_TSE_RAS_RBBM | 32 |  |  |
| 0x0010b | 0x00042c | RBBM_CLOCK_CNTL_UCHE | 32 |  |  |
| 0x0010c | 0x000430 | RBBM_CLOCK_CNTL2_UCHE | 32 |  |  |
| 0x0010d | 0x000434 | RBBM_CLOCK_CNTL3_UCHE | 32 |  |  |
| 0x0010e | 0x000438 | RBBM_CLOCK_CNTL4_UCHE | 32 |  |  |
| 0x0010f | 0x00043c | RBBM_CLOCK_DELAY_UCHE | 32 |  |  |
| 0x00110 | 0x000440 | RBBM_CLOCK_HYST_UCHE | 32 |  |  |
| 0x00111 | 0x000444 | RBBM_CLOCK_MODE_VFD | 32 |  |  |
| 0x00112 | 0x000448 | RBBM_CLOCK_DELAY_VFD | 32 |  |  |
| 0x00113 | 0x00044c | RBBM_CLOCK_HYST_VFD | 32 |  |  |
| 0x00114 | 0x000450 | RBBM_CLOCK_MODE_GPC | 32 |  |  |
| 0x00115 | 0x000454 | RBBM_CLOCK_DELAY_GPC | 32 |  |  |
| 0x00116 | 0x000458 | RBBM_CLOCK_HYST_GPC | 32 |  |  |
| 0x00117 | 0x00045c | RBBM_CLOCK_DELAY_HLSQ_2 | 32 |  |  |
| 0x00118 | 0x000460 | RBBM_CLOCK_CNTL_GMU_GX | 32 |  |  |
| 0x00119 | 0x000464 | RBBM_CLOCK_DELAY_GMU_GX | 32 |  |  |
| 0x0011a | 0x000468 | RBBM_CLOCK_HYST_GMU_GX | 32 |  |  |
| 0x0011b | 0x00046c | RBBM_CLOCK_MODE_HLSQ | 32 |  |  |
| 0x0011c | 0x000470 | RBBM_CLOCK_DELAY_HLSQ | 32 |  |  |
| 0x0011d | 0x000474 | RBBM_CLOCK_HYST_HLSQ | 32 |  |  |
| 0x0011e | 0x000478 | RBBM_CGC_GLOBAL_LOAD_CMD | 32 |  |  |
| 0x0011f | 0x00047c | RBBM_CGC_P2S_TRIG_CMD | 32 |  |  |
| 0x00120 | 0x000480 | RBBM_CGC_P2S_CNTL | 32 |  |  |
| 0x00121 | 0x000484 | RBBM_CLOCK_DELAY_TEX_FCHE | 32 |  |  |
| 0x00122 | 0x000488 | RBBM_CGC_P2S_STATUS | 32 |  | TXDONE[0] boolean |
| 0x00123 | 0x00048c | RBBM_CLOCK_CNTL_FCHE | 32 |  |  |
| 0x00124 | 0x000490 | RBBM_CLOCK_DELAY_FCHE | 32 |  |  |
| 0x00125 | 0x000494 | RBBM_CLOCK_HYST_FCHE | 32 |  |  |
| 0x00126 | 0x000498 | RBBM_CLOCK_CNTL_MHUB | 32 |  |  |
| 0x00127 | 0x00049c | RBBM_CLOCK_DELAY_MHUB | 32 |  |  |
| 0x00128 | 0x0004a0 | RBBM_CLOCK_HYST_MHUB | 32 |  |  |
| 0x00129 | 0x0004a4 | RBBM_CLOCK_DELAY_GLC | 32 |  |  |
| 0x0012a | 0x0004a8 | RBBM_CLOCK_HYST_GLC | 32 |  |  |
| 0x0012b | 0x0004ac | RBBM_CLOCK_CNTL_GLC | 32 |  |  |
| 0x0012f | 0x0004bc | RBBM_CLOCK_HYST2_VFD | 32 |  |  |
| 0x00195 | 0x000654 | RBBM_CGC_0_PC | 32 |  |  |
| 0x00201 | 0x000804 | RBBM_INT_0_STATUS | 32 |  | RBBM_GPU_IDLE[0] boolean; CP_AHB_ERROR[1] boolean; CP_IPC_INTR_0[4] boolean; CP_IPC_INTR_1[5] boolean; RBBM_ATB_ASYNCFIFO_OVERFLOW[6] boolean; RBBM_GPC_ERROR[7] boolean; CP_SW[8] boolean; CP_HW_ERROR[9] boolean; CP_CCU_FLUSH_DEPTH_TS[10] boolean; CP_CCU_FLUSH_COLOR_TS[11] boolean; CP_CCU_RESOLVE_TS[12] boolean; CP_IB2[13] boolean; CP_IB1[14] boolean; PM4CPINTERRUPT[15] boolean; PM4CPINTERRUPTLPAC[16] boolean; CP_RB_DONE_TS[17] boolean; CP_WT_DONE_TS[18] boolean; CP_CACHE_FLUSH_TS[20] boolean; CP_CACHE_FLUSH_TS_LPAC[21] boolean; RBBM_ATB_BUS_OVERFLOW[22] boolean; RBBM_HANG_DETECT[23] boolean; UCHE_OOB_ACCESS[24] boolean; UCHE_TRAP_INTR[25] boolean; DEBBUS_INTR_0[26] boolean; DEBBUS_INTR_1[27] boolean; TSBWRITEERROR[28] boolean; SWFUSEVIOLATION[29] boolean; ISDB_CPU_IRQ[30] boolean; ISDB_UNDER_DEBUG[31] boolean |
| 0x00210 | 0x000840 | RBBM_STATUS | 32 |  | GPU_BUSY_IGN_AHB[23] boolean; GPU_BUSY_IGN_AHB_CP[22] boolean; HLSQ_BUSY[21] boolean; VSC_BUSY[20] boolean; TPL1_BUSY[19] boolean; SP_BUSY[18] boolean; UCHE_BUSY[17] boolean; VPC_BUSY[16] boolean; VFD_BUSY[15] boolean; TESS_BUSY[14] boolean; PC_VSD_BUSY[13] boolean; PC_DCALL_BUSY[12] boolean; COM_DCOM_BUSY[11] boolean; LRZ_BUSY[10] boolean; A2D_BUSY[9] boolean; CCU_BUSY[8] boolean; RB_BUSY[7] boolean; RAS_BUSY[6] boolean; TSE_BUSY[5] boolean; VBIF_BUSY[4] boolean; GFX_DBGC_BUSY[3] boolean; CP_BUSY[2] boolean; CP_AHB_BUSY_CP_MASTER[1] boolean; CP_AHB_BUSY_CX_MASTER[0] boolean |
| 0x00211 | 0x000844 | RBBM_STATUS1 | 32 |  |  |
| 0x00212 | 0x000848 | RBBM_STATUS2 | 32 |  |  |
| 0x00213 | 0x00084c | RBBM_STATUS3 | 32 |  | SMMU_STALLED_ON_FAULT[24] boolean |
| 0x00260 | 0x000980 | RBBM_CLOCK_MODE_CP | 32 |  |  |
| 0x00284 | 0x000a10 | RBBM_CLOCK_MODE_BV_LRZ | 32 |  |  |
| 0x00285 | 0x000a14 | RBBM_CLOCK_MODE_BV_GRAS | 32 |  |  |
| 0x00286 | 0x000a18 | RBBM_CLOCK_MODE2_GRAS | 32 |  |  |
| 0x00287 | 0x000a1c | RBBM_CLOCK_MODE_BV_VFD | 32 |  |  |
| 0x00288 | 0x000a20 | RBBM_CLOCK_MODE_BV_GPC | 32 |  |  |
| 0x002c0 | 0x000b00 | RBBM_SW_FUSE_INT_STATUS | 32 |  |  |
| 0x002c1 | 0x000b04 | RBBM_SW_FUSE_INT_MASK | 32 |  |  |
| 0x00300 | 0x000c00 | RBBM_PERFCTR_CP(0..13) (stride 2) | 32 |  |  |
| 0x0031c | 0x000c70 | RBBM_PERFCTR_RBBM(0..3) (stride 2) | 32 |  |  |
| 0x00324 | 0x000c90 | RBBM_PERFCTR_PC(0..7) (stride 2) | 32 |  |  |
| 0x00334 | 0x000cd0 | RBBM_PERFCTR_VFD(0..7) (stride 2) | 32 |  |  |
| 0x00344 | 0x000d10 | RBBM_PERFCTR_HLSQ(0..5) (stride 2) | 32 |  |  |
| 0x00350 | 0x000d40 | RBBM_PERFCTR_VPC(0..5) (stride 2) | 32 |  |  |
| 0x0035c | 0x000d70 | RBBM_PERFCTR_CCU(0..4) (stride 2) | 32 |  |  |
| 0x00366 | 0x000d98 | RBBM_PERFCTR_TSE(0..3) (stride 2) | 32 |  |  |
| 0x0036e | 0x000db8 | RBBM_PERFCTR_RAS(0..3) (stride 2) | 32 |  |  |
| 0x00376 | 0x000dd8 | RBBM_PERFCTR_UCHE(0..11) (stride 2) | 32 |  |  |
| 0x0038e | 0x000e38 | RBBM_PERFCTR_TP(0..11) (stride 2) | 32 |  |  |
| 0x003a6 | 0x000e98 | RBBM_PERFCTR_SP(0..23) (stride 2) | 32 |  |  |
| 0x003d6 | 0x000f58 | RBBM_PERFCTR_RB(0..7) (stride 2) | 32 |  |  |
| 0x003e6 | 0x000f98 | RBBM_PERFCTR_VSC(0..1) (stride 2) | 32 |  |  |
| 0x003ea | 0x000fa8 | RBBM_PERFCTR_LRZ(0..3) (stride 2) | 32 |  |  |
| 0x003f2 | 0x000fc8 | RBBM_PERFCTR_CMP(0..3) (stride 2) | 32 |  |  |
| 0x003fa | 0x000fe8 | RBBM_PERFCTR_UFC(0..3) (stride 2) | 32 |  |  |
| 0x00410 | 0x001040 | RBBM_PERFCTR2_HLSQ(0..5) (stride 2) | 32 |  |  |
| 0x0041c | 0x001070 | RBBM_PERFCTR2_CP(0..6) (stride 2) | 32 |  |  |
| 0x0042a | 0x0010a8 | RBBM_PERFCTR2_SP(0..11) (stride 2) | 32 |  |  |
| 0x00442 | 0x001108 | RBBM_PERFCTR2_TP(0..5) (stride 2) | 32 |  |  |
| 0x0044e | 0x001138 | RBBM_PERFCTR2_UFC(0..1) (stride 2) | 32 |  |  |
| 0x00460 | 0x001180 | RBBM_PERFCTR_BV_PC(0..7) (stride 2) | 32 |  |  |
| 0x00470 | 0x0011c0 | RBBM_PERFCTR_BV_VFD(0..7) (stride 2) | 32 |  |  |
| 0x00480 | 0x001200 | RBBM_PERFCTR_BV_VPC(0..5) (stride 2) | 32 |  |  |
| 0x0048c | 0x001230 | RBBM_PERFCTR_BV_TSE(0..3) (stride 2) | 32 |  |  |
| 0x00494 | 0x001250 | RBBM_PERFCTR_BV_RAS(0..3) (stride 2) | 32 |  |  |
| 0x0049c | 0x001270 | RBBM_PERFCTR_BV_LRZ(0..3) (stride 2) | 32 |  |  |
| 0x00500 | 0x001400 | RBBM_PERFCTR_CNTL | 32 |  |  |
| 0x00507 | 0x00141c | RBBM_PERFCTR_RBBM_SEL(0..3) (stride 1) | 32 |  |  |
| 0x0050b | 0x00142c | RBBM_PERFCTR_GPU_BUSY_MASKED | 32 |  |  |
| 0x0050e | 0x001438 | RBBM_PERFCTR_SRAM_INIT_CMD | 32 |  |  |
| 0x0050f | 0x00143c | RBBM_PERFCTR_SRAM_INIT_STATUS | 32 |  |  |
| 0x00533 | 0x0014cc | RBBM_ISDB_CNT | 32 |  |  |
| 0x00534 | 0x0014d0 | RBBM_NC_MODE_CNTL | 32 |  |  |
| 0x00535 | 0x0014d4 | RBBM_SNAPSHOT_STATUS | 32 |  |  |
| 0x00540 | 0x001500 | RBBM_PIPESTAT_IAVERTICES | 64 |  |  |
| 0x00542 | 0x001508 | RBBM_PIPESTAT_IAPRIMITIVES | 64 |  |  |
| 0x00544 | 0x001510 | RBBM_PIPESTAT_VSINVOCATIONS | 64 |  |  |
| 0x00546 | 0x001518 | RBBM_PIPESTAT_HSINVOCATIONS | 64 |  |  |
| 0x00548 | 0x001520 | RBBM_PIPESTAT_DSINVOCATIONS | 64 |  |  |
| 0x0054a | 0x001528 | RBBM_PIPESTAT_GSINVOCATIONS | 64 |  |  |
| 0x0054c | 0x001530 | RBBM_PIPESTAT_GSPRIMITIVES | 64 |  |  |
| 0x0054e | 0x001538 | RBBM_PIPESTAT_CINVOCATIONS | 64 |  |  |
| 0x00550 | 0x001540 | RBBM_PIPESTAT_CPRIMITIVES | 64 |  |  |
| 0x00552 | 0x001548 | RBBM_PIPESTAT_PSINVOCATIONS | 64 |  |  |
| 0x00554 | 0x001550 | RBBM_PIPESTAT_CSINVOCATIONS | 64 |  |  |
| 0x00556 | 0x001558 | RBBM_PIPESTAT_ASINVOCATIONS | 64 |  |  |
| 0x00558 | 0x001560 | RBBM_PIPESTAT_MSINVOCATIONS | 64 |  |  |
| 0x0055a | 0x001568 | RBBM_PIPESTAT_MSPRIMITIVES | 64 |  |  |
| 0x005ff | 0x0017fc | RBBM_LPAC_GBIF_CLIENT_QOS_CNTL | 32 |  |  |
| 0x0f400 | 0x03d000 | RBBM_SECVID_TRUST_CNTL | 32 |  |  |
| 0x0f800 | 0x03e000 | RBBM_SECVID_TSB_TRUSTED_BASE | 64 |  |  |
| 0x0f802 | 0x03e008 | RBBM_SECVID_TSB_TRUSTED_SIZE | 32 |  |  |
| 0x0f803 | 0x03e00c | RBBM_SECVID_TSB_CNTL | 32 |  |  |
| 0x0fc00 | 0x03f000 | RBBM_SECVID_TSB_STATUS | 64 |  |  |

### DBGC

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x00600 | 0x001800 | DBGC_CFG_DBGBUS_SEL_A | 32 |  |  |
| 0x00601 | 0x001804 | DBGC_CFG_DBGBUS_SEL_B | 32 |  |  |
| 0x00602 | 0x001808 | DBGC_CFG_DBGBUS_SEL_C | 32 |  |  |
| 0x00603 | 0x00180c | DBGC_CFG_DBGBUS_SEL_D | 32 |  | PING_INDEX[7:0] uint; PING_BLK_SEL[24:16] uint |
| 0x00604 | 0x001810 | DBGC_CFG_DBGBUS_CNTLT | 32 |  | TRACEEN[5:0] uint; GRANU[14:12] uint; SEGT[31:28] uint |
| 0x00605 | 0x001814 | DBGC_CFG_DBGBUS_CNTLM | 32 |  | ENABLE[27:24] uint |
| 0x00606 | 0x001818 | DBGC_CFG_DBGBUS_OPL | 32 |  |  |
| 0x00607 | 0x00181c | DBGC_CFG_DBGBUS_OPE | 32 |  |  |
| 0x00608 | 0x001820 | DBGC_CFG_DBGBUS_IVTL_0 | 32 |  |  |
| 0x00609 | 0x001824 | DBGC_CFG_DBGBUS_IVTL_1 | 32 |  |  |
| 0x0060a | 0x001828 | DBGC_CFG_DBGBUS_IVTL_2 | 32 |  |  |
| 0x0060b | 0x00182c | DBGC_CFG_DBGBUS_IVTL_3 | 32 |  |  |
| 0x0060c | 0x001830 | DBGC_CFG_DBGBUS_MASKL_0 | 32 |  |  |
| 0x0060d | 0x001834 | DBGC_CFG_DBGBUS_MASKL_1 | 32 |  |  |
| 0x0060e | 0x001838 | DBGC_CFG_DBGBUS_MASKL_2 | 32 |  |  |
| 0x0060f | 0x00183c | DBGC_CFG_DBGBUS_MASKL_3 | 32 |  |  |
| 0x00610 | 0x001840 | DBGC_CFG_DBGBUS_BYTEL_0 | 32 |  | BYTEL0[3:0] uint; BYTEL1[7:4] uint; BYTEL2[11:8] uint; BYTEL3[15:12] uint; BYTEL4[19:16] uint; BYTEL5[23:20] uint; BYTEL6[27:24] uint; BYTEL7[31:28] uint |
| 0x00611 | 0x001844 | DBGC_CFG_DBGBUS_BYTEL_1 | 32 |  | BYTEL8[3:0] uint; BYTEL9[7:4] uint; BYTEL10[11:8] uint; BYTEL11[15:12] uint; BYTEL12[19:16] uint; BYTEL13[23:20] uint; BYTEL14[27:24] uint; BYTEL15[31:28] uint |
| 0x00612 | 0x001848 | DBGC_CFG_DBGBUS_IVTE_0 | 32 |  |  |
| 0x00613 | 0x00184c | DBGC_CFG_DBGBUS_IVTE_1 | 32 |  |  |
| 0x00614 | 0x001850 | DBGC_CFG_DBGBUS_IVTE_2 | 32 |  |  |
| 0x00615 | 0x001854 | DBGC_CFG_DBGBUS_IVTE_3 | 32 |  |  |
| 0x00616 | 0x001858 | DBGC_CFG_DBGBUS_MASKE_0 | 32 |  |  |
| 0x00617 | 0x00185c | DBGC_CFG_DBGBUS_MASKE_1 | 32 |  |  |
| 0x00618 | 0x001860 | DBGC_CFG_DBGBUS_MASKE_2 | 32 |  |  |
| 0x00619 | 0x001864 | DBGC_CFG_DBGBUS_MASKE_3 | 32 |  |  |
| 0x0061a | 0x001868 | DBGC_CFG_DBGBUS_NIBBLEE | 32 |  |  |
| 0x0061b | 0x00186c | DBGC_CFG_DBGBUS_PTRC0 | 32 |  |  |
| 0x0061c | 0x001870 | DBGC_CFG_DBGBUS_PTRC1 | 32 |  |  |
| 0x0061d | 0x001874 | DBGC_CFG_DBGBUS_LOADREG | 32 |  |  |
| 0x0061e | 0x001878 | DBGC_CFG_DBGBUS_IDX | 32 |  |  |
| 0x0061f | 0x00187c | DBGC_CFG_DBGBUS_CLRC | 32 |  |  |
| 0x00620 | 0x001880 | DBGC_CFG_DBGBUS_LOADIVT | 32 |  |  |
| 0x00621 | 0x001884 | DBGC_VBIF_DBG_CNTL | 32 |  |  |
| 0x00622 | 0x001888 | DBGC_DBG_LO_HI_GPIO | 32 |  |  |
| 0x00623 | 0x00188c | DBGC_EXT_TRACE_BUS_CNTL | 32 |  |  |
| 0x00624 | 0x001890 | DBGC_READ_AHB_THROUGH_DBG | 32 |  |  |
| 0x00625 | 0x001894 | DBGC_CFG_DBGBUS_EVENT_LOGIC | 32 |  |  |
| 0x00626 | 0x001898 | DBGC_CFG_DBGBUS_OVER | 32 |  |  |
| 0x00627 | 0x00189c | DBGC_CFG_DBGBUS_COUNT0 | 32 |  |  |
| 0x00628 | 0x0018a0 | DBGC_CFG_DBGBUS_COUNT1 | 32 |  |  |
| 0x00629 | 0x0018a4 | DBGC_CFG_DBGBUS_COUNT2 | 32 |  |  |
| 0x0062a | 0x0018a8 | DBGC_CFG_DBGBUS_COUNT3 | 32 |  |  |
| 0x0062b | 0x0018ac | DBGC_CFG_DBGBUS_COUNT4 | 32 |  |  |
| 0x0062c | 0x0018b0 | DBGC_CFG_DBGBUS_COUNT5 | 32 |  |  |
| 0x0062d | 0x0018b4 | DBGC_CFG_DBGBUS_TRACE_ADDR | 32 |  |  |
| 0x0062e | 0x0018b8 | DBGC_CFG_DBGBUS_TRACE_BUF0 | 32 |  |  |
| 0x0062f | 0x0018bc | DBGC_CFG_DBGBUS_TRACE_BUF1 | 32 |  |  |
| 0x00630 | 0x0018c0 | DBGC_CFG_DBGBUS_TRACE_BUF2 | 32 |  |  |
| 0x00631 | 0x0018c4 | DBGC_CFG_DBGBUS_TRACE_BUF3 | 32 |  |  |
| 0x00632 | 0x0018c8 | DBGC_CFG_DBGBUS_TRACE_BUF4 | 32 |  |  |
| 0x00633 | 0x0018cc | DBGC_CFG_DBGBUS_MISR0 | 32 |  |  |
| 0x00634 | 0x0018d0 | DBGC_CFG_DBGBUS_MISR1 | 32 |  |  |
| 0x00635 | 0x0018d4 | DBGC_EVT_CFG | 32 |  |  |
| 0x00636 | 0x0018d8 | DBGC_EVT_INTF_SEL_0 | 32 |  |  |
| 0x00637 | 0x0018dc | DBGC_EVT_INTF_SEL_1 | 32 |  |  |
| 0x00638 | 0x0018e0 | DBGC_EVT_SLICE_CFG | 32 |  |  |
| 0x00639 | 0x0018e4 | DBGC_QDSS_TIMESTAMP_0 | 32 |  |  |
| 0x0063a | 0x0018e8 | DBGC_QDSS_TIMESTAMP_1 | 32 |  |  |
| 0x0063b | 0x0018ec | DBGC_ECO_CNTL | 32 |  |  |
| 0x0063c | 0x0018f0 | DBGC_AHB_DBG_CNTL | 32 |  |  |
| 0x0063d | 0x0018f4 | DBGC_EVT_INTF_SEL_2 | 32 |  |  |
| 0x00640 | 0x001900 | DBGC_CFG_DBGBUS_PONG_SEL_A | 32 |  |  |
| 0x00641 | 0x001904 | DBGC_CFG_DBGBUS_PONG_SEL_B | 32 |  |  |
| 0x00642 | 0x001908 | DBGC_CFG_DBGBUS_PONG_SEL_C | 32 |  |  |
| 0x00643 | 0x00190c | DBGC_CFG_DBGBUS_PONG_SEL_D | 32 |  |  |
| 0x00644 | 0x001910 | DBGC_CFG_DBGBUS_MISC_MODE | 32 |  |  |
| 0x00650 | 0x001940 | DBGC_EVT_INTF_SEL_3_0 | 32 |  |  |
| 0x00651 | 0x001944 | DBGC_EVT_INTF_SEL_3_1 | 32 |  |  |
| 0x00652 | 0x001948 | DBGC_EVT_INTF_SEL_3_2 | 32 |  |  |
| 0x00653 | 0x00194c | DBGC_EVT_INTF_SEL_3_3 | 32 |  |  |
| 0x00654 | 0x001950 | DBGC_EVT_INTF_SEL_3_4 | 32 |  |  |
| 0x00655 | 0x001954 | DBGC_EVT_INTF_SEL_3_5 | 32 |  |  |
| 0x00660 | 0x001980 | DBGC_TRACE_BUFFER_STATUS | 32 |  |  |
| 0x00661 | 0x001984 | DBGC_TRACE_BUFFER_CMD | 32 |  |  |
| 0x00662 | 0x001988 | DBGC_DBG_TRACE_BUFFER_RD_ADDR | 32 |  |  |
| 0x00663 | 0x00198c | DBGC_DBG_TRACE_BUFFER_RD_DATA | 32 |  |  |
| 0x00664 | 0x001990 | DBGC_TRACE_BUFFER_ATB_RD_STATUS | 32 |  |  |
| 0x00665 | 0x001994 | DBGC_SMMU_FAULT_BLOCK_HALT_CFG | 32 |  |  |
| 0x00666 | 0x001998 | DBGC_DBG_LOPC_SB_RD_ADDR | 32 |  |  |
| 0x00667 | 0x00199c | DBGC_DBG_LOPC_SB_RD_DATA | 32 |  |  |
| 0x00668 | 0x0019a0 | DBGC_DBG_LOPC_SB_WR_ADDR | 32 |  |  |
| 0x00669 | 0x0019a4 | DBGC_DBG_LOPC_SB_WR_DATA | 32 |  |  |
| 0x0066a | 0x0019a8 | DBGC_INTERRUPT_STATUS | 32 |  |  |
| 0x00680 | 0x001a00 | DBGC_GBIF_DBG_BASE | 64 |  |  |
| 0x00682 | 0x001a08 | DBGC_GBIF_DBG_BUFF_SIZE | 32 |  |  |
| 0x00683 | 0x001a0c | DBGC_GBIF_DBG_CNTL | 32 |  |  |
| 0x00684 | 0x001a10 | DBGC_GBIF_DBG_CMD | 32 |  |  |
| 0x00685 | 0x001a14 | DBGC_GBIF_DBG_STATUS | 32 |  |  |

### CP

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x00800 | 0x002000 | CP_RB_BASE | 64 |  |  |
| 0x00802 | 0x002008 | CP_RB_CNTL | 32 |  |  |
| 0x00803 | 0x00200c | CP_RB_RPTR_WR | 32 |  |  |
| 0x00804 | 0x002010 | CP_RB_RPTR_ADDR | 64 |  |  |
| 0x00806 | 0x002018 | CP_RB_RPTR | 32 |  |  |
| 0x00807 | 0x00201c | CP_RB_WPTR | 32 |  |  |
| 0x00808 | 0x002020 | CP_SQE_CNTL | 32 |  |  |
| 0x00812 | 0x002048 | CP_CP2GMU_STATUS | 32 |  | IFPC[0] boolean |
| 0x00821 | 0x002084 | CP_HW_FAULT | 32 |  |  |
| 0x00823 | 0x00208c | CP_INTERRUPT_STATUS | 32 |  | CP_OPCODE_ERROR[0] boolean; CP_UCODE_ERROR[1] boolean; CP_HW_FAULT_ERROR[2] boolean; CP_REGISTER_PROTECTION_ERROR[4] boolean; CP_AHB_ERROR[5] boolean; CP_VSD_PARITY_ERROR[6] boolean; CP_ILLEGAL_INSTR_ERROR[7] boolean; CP_OPCODE_ERROR_LPAC[8] boolean; CP_UCODE_ERROR_LPAC[9] boolean; CP_HW_FAULT_ERROR_LPAC[10] boolean; CP_REGISTER_PROTECTION_ERROR_LPAC[11] boolean; CP_ILLEGAL_INSTR_ERROR_LPAC[12] boolean; CP_OPCODE_ERROR_BV[13] boolean; CP_UCODE_ERROR_BV[14] boolean; CP_HW_FAULT_ERROR_BV[15] boolean; CP_REGISTER_PROTECTION_ERROR_BV[16] boolean; CP_ILLEGAL_INSTR_ERROR_BV[17] boolean |
| 0x00824 | 0x002090 | CP_PROTECT_STATUS | 32 |  | ADDR[17:0] uint; READ[20] boolean; CP_HALTED[21] boolean; ACCESS_VIOLATION[22] boolean |
| 0x00825 | 0x002094 | CP_STATUS_1 | 32 |  |  |
| 0x00830 | 0x0020c0 | CP_SQE_INSTR_BASE | 64 |  |  |
| 0x00840 | 0x002100 | CP_MISC_CNTL | 32 |  |  |
| 0x00841 | 0x002104 | CP_CHICKEN_DBG | 32 |  |  |
| 0x00843 | 0x00210c | CP_DBG_ECO_CNTL | 32 |  |  |
| 0x00844 | 0x002110 | CP_APRIV_CNTL | 32 |  | CDWRITE[6] boolean; CDREAD[5] boolean; SCRATCHWT[4] boolean; RBRPWB[3] boolean; RBPRIVLEVEL[2] boolean; RBFETCH[1] boolean; ICACHE[0] boolean |
| 0x0084f | 0x00213c | CP_PROTECT_CNTL | 32 |  | LAST_SPAN_INF_RANGE[3] boolean; ACCESS_FAULT_ON_VIOL_EN[1] boolean; ACCESS_PROT_EN[0] boolean |
| 0x00850 | 0x002140 | CP_PROTECT(0..31) (stride 1) | 32 |  | BASE_ADDR[17:0] uint; MASK_LEN[30:18] uint; READ[31] boolean |
| 0x00883 | 0x00220c | CP_SCRATCH(0..7) (stride 1) | 32 |  | value: uint |
| 0x008a0 | 0x002280 | CP_CONTEXT_SWITCH_CNTL | 32 |  | STOP[0] boolean; LEVEL[7:6] uint; USES_GMEM[8] boolean; SKIP_SAVE_RESTORE[9] boolean |
| 0x008a1 | 0x002284 | CP_CONTEXT_SWITCH_SMMU_INFO | 64 |  |  |
| 0x008a3 | 0x00228c | CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_ADDR | 64 |  |  |
| 0x008a5 | 0x002294 | CP_CONTEXT_SWITCH_PRIV_SECURE_RESTORE_ADDR | 64 |  |  |
| 0x008a7 | 0x00229c | CP_CONTEXT_SWITCH_NON_PRIV_RESTORE_ADDR | 64 |  |  |
| 0x008ab | 0x0022ac | CP_CONTEXT_SWITCH_LEVEL_STATUS | 32 |  |  |
| 0x008c0 | 0x002300 | CP_PREEMPT_THRESHOLD | 32 |  |  |
| 0x008d0 | 0x002340 | CP_PERFCTR_CP_SEL(0..13) (stride 1) | 32 |  |  |
| 0x008e0 | 0x002380 | CP_BV_PERFCTR_CP_SEL(0..6) (stride 1) | 32 |  |  |
| 0x00900 | 0x002400 | CP_CRASH_DUMP_SCRIPT_BASE | 64 |  |  |
| 0x00902 | 0x002408 | CP_CRASH_DUMP_CNTL | 32 |  |  |
| 0x00903 | 0x00240c | CP_CRASH_DUMP_STATUS | 32 |  |  |
| 0x00908 | 0x002420 | CP_SQE_STAT_ADDR | 32 |  |  |
| 0x00909 | 0x002424 | CP_SQE_STAT_DATA | 32 |  |  |
| 0x0090a | 0x002428 | CP_DRAW_STATE_ADDR | 32 |  |  |
| 0x0090b | 0x00242c | CP_DRAW_STATE_DATA | 32 |  |  |
| 0x0090c | 0x002430 | CP_ROQ_DBG_ADDR | 32 |  |  |
| 0x0090d | 0x002434 | CP_ROQ_DBG_DATA | 32 |  |  |
| 0x0090e | 0x002438 | CP_MEM_POOL_DBG_ADDR | 32 |  |  |
| 0x0090f | 0x00243c | CP_MEM_POOL_DBG_DATA | 32 |  |  |
| 0x00910 | 0x002440 | CP_SQE_UCODE_DBG_ADDR | 32 |  |  |
| 0x00911 | 0x002444 | CP_SQE_UCODE_DBG_DATA | 32 |  |  |
| 0x00928 | 0x0024a0 | CP_IB1_BASE | 64 |  |  |
| 0x0092a | 0x0024a8 | CP_IB1_REM_SIZE | 32 |  |  |
| 0x0092b | 0x0024ac | CP_IB2_BASE | 64 |  |  |
| 0x0092d | 0x0024b4 | CP_IB2_REM_SIZE | 32 |  |  |
| 0x0092e | 0x0024b8 | CP_SDS_BASE | 64 |  |  |
| 0x00930 | 0x0024c0 | CP_SDS_REM_SIZE | 32 |  |  |
| 0x00931 | 0x0024c4 | CP_MRB_BASE | 64 |  |  |
| 0x00933 | 0x0024cc | CP_MRB_REM_SIZE | 32 |  |  |
| 0x00934 | 0x0024d0 | CP_VSD_BASE | 64 |  |  |
| 0x00939 | 0x0024e4 | CP_ROQ_RB_STATUS | 32 |  | RPTR[9:0] uint; WPTR[25:16] uint |
| 0x0093a | 0x0024e8 | CP_ROQ_IB1_STATUS | 32 |  | RPTR[9:0] uint; WPTR[25:16] uint |
| 0x0093b | 0x0024ec | CP_ROQ_IB2_STATUS | 32 |  | RPTR[9:0] uint; WPTR[25:16] uint |
| 0x0093c | 0x0024f0 | CP_ROQ_SDS_STATUS | 32 |  | RPTR[9:0] uint; WPTR[25:16] uint |
| 0x0093d | 0x0024f4 | CP_ROQ_MRB_STATUS | 32 |  | RPTR[9:0] uint; WPTR[25:16] uint |
| 0x0093e | 0x0024f8 | CP_ROQ_VSD_STATUS | 32 |  | RPTR[9:0] uint; WPTR[25:16] uint |
| 0x00943 | 0x00250c | CP_IB1_INIT_SIZE | 32 |  |  |
| 0x00944 | 0x002510 | CP_IB2_INIT_SIZE | 32 |  |  |
| 0x00945 | 0x002514 | CP_SDS_INIT_SIZE | 32 |  |  |
| 0x00946 | 0x002518 | CP_MRB_INIT_SIZE | 32 |  |  |
| 0x00947 | 0x00251c | CP_VSD_INIT_SIZE | 32 |  |  |
| 0x00948 | 0x002520 | CP_ROQ_AVAIL_RB | 32 |  | REM[31:16] uint |
| 0x00949 | 0x002524 | CP_ROQ_AVAIL_IB1 | 32 |  | REM[31:16] uint |
| 0x0094a | 0x002528 | CP_ROQ_AVAIL_IB2 | 32 |  | REM[31:16] uint |
| 0x0094b | 0x00252c | CP_ROQ_AVAIL_SDS | 32 |  | REM[31:16] uint |
| 0x0094c | 0x002530 | CP_ROQ_AVAIL_MRB | 32 |  | REM[31:16] uint |
| 0x0094d | 0x002534 | CP_ROQ_AVAIL_VSD | 32 |  | REM[31:16] uint |
| 0x00980 | 0x002600 | CP_ALWAYS_ON_COUNTER | 64 |  |  |
| 0x00982 | 0x002608 | CP_ALWAYS_ON_CONTEXT | 64 |  |  |
| 0x0098d | 0x002634 | CP_AHB_CNTL | 32 |  |  |
| 0x009b4 | 0x0026d0 | CP_RL_ERROR_DETAILS_0 | 32 |  | ADDR[19:0] uint; WRITE[28] boolean |
| 0x009cf | 0x00273c | CP_RL_ERROR_DETAILS_1 | 32 |  |  |
| 0x00a00 | 0x002800 | CP_APERTURE_CNTL_HOST | 32 |  | PIPE[13:12] enum adreno_pipe; CLUSTER[10:8] enum a7xx_cluster; CONTEXT[5:4] uint |
| 0x00a03 | 0x00280c | CP_APERTURE_CNTL_CD | 32 |  | PIPE[13:12] enum adreno_pipe; CLUSTER[10:8] enum a7xx_cluster; CONTEXT[5:4] uint |
| 0x00a61 | 0x002984 | CP_BV_PROTECT_STATUS | 32 |  |  |
| 0x00a64 | 0x002990 | CP_BV_HW_FAULT | 32 |  |  |
| 0x00a66 | 0x002998 | CP_BV_RB_RPTR | 32 |  |  |
| 0x00a6d | 0x0029b4 | CP_BV_IB1_BASE | 64 |  |  |
| 0x00a70 | 0x0029c0 | CP_BV_IB1_REM_SIZE | 32 |  |  |
| 0x00a71 | 0x0029c4 | CP_BV_IB2_BASE | 64 |  |  |
| 0x00a74 | 0x0029d0 | CP_BV_IB2_REM_SIZE | 32 |  |  |
| 0x00a81 | 0x002a04 | CP_BV_DRAW_STATE_ADDR | 32 |  |  |
| 0x00a82 | 0x002a08 | CP_BV_DRAW_STATE_DATA | 32 |  |  |
| 0x00a83 | 0x002a0c | CP_BV_ROQ_DBG_ADDR | 32 |  |  |
| 0x00a84 | 0x002a10 | CP_BV_ROQ_DBG_DATA | 32 |  |  |
| 0x00a85 | 0x002a14 | CP_BV_SQE_UCODE_DBG_ADDR | 32 |  |  |
| 0x00a86 | 0x002a18 | CP_BV_SQE_UCODE_DBG_DATA | 32 |  |  |
| 0x00a87 | 0x002a1c | CP_BV_SQE_STAT_ADDR | 32 |  |  |
| 0x00a88 | 0x002a20 | CP_BV_SQE_STAT_DATA | 32 |  |  |
| 0x00a8f | 0x002a3c | CP_BV_ROQ_AVAIL_RB | 32 |  | REM[31:16] uint |
| 0x00a90 | 0x002a40 | CP_BV_ROQ_AVAIL_IB1 | 32 |  | REM[31:16] uint |
| 0x00a91 | 0x002a44 | CP_BV_ROQ_AVAIL_IB2 | 32 |  | REM[31:16] uint |
| 0x00a96 | 0x002a58 | CP_BV_MEM_POOL_DBG_ADDR | 32 |  |  |
| 0x00a97 | 0x002a5c | CP_BV_MEM_POOL_DBG_DATA | 32 |  |  |
| 0x00a98 | 0x002a60 | CP_BV_RB_RPTR_ADDR | 64 |  |  |
| 0x00a9a | 0x002a68 | CP_RESOURCE_TABLE_DBG_ADDR | 32 |  |  |
| 0x00a9b | 0x002a6c | CP_RESOURCE_TABLE_DBG_DATA | 32 |  |  |
| 0x00a9c | 0x002a70 | CP_RESERVED_REG(0..3) (stride 1) | 32 |  |  |
| 0x00ad0 | 0x002b40 | CP_BV_APRIV_CNTL | 32 |  |  |
| 0x00ada | 0x002b68 | CP_BV_CHICKEN_DBG | 32 |  |  |
| 0x00b0a | 0x002c28 | CP_LPAC_DRAW_STATE_ADDR | 32 |  |  |
| 0x00b0b | 0x002c2c | CP_LPAC_DRAW_STATE_DATA | 32 |  |  |
| 0x00b0c | 0x002c30 | CP_LPAC_ROQ_DBG_ADDR | 32 |  |  |
| 0x00b27 | 0x002c9c | CP_SQE_AC_UCODE_DBG_ADDR | 32 |  |  |
| 0x00b28 | 0x002ca0 | CP_SQE_AC_UCODE_DBG_DATA | 32 |  |  |
| 0x00b29 | 0x002ca4 | CP_SQE_AC_STAT_ADDR | 32 |  |  |
| 0x00b2a | 0x002ca8 | CP_SQE_AC_STAT_DATA | 32 |  |  |
| 0x00b31 | 0x002cc4 | CP_LPAC_APRIV_CNTL | 32 |  |  |
| 0x00b34 | 0x002cd0 | CP_LPAC_PROG_FIFO_SIZE | 32 |  |  |
| 0x00b35 | 0x002cd4 | CP_LPAC_ROQ_DBG_DATA | 32 |  |  |
| 0x00b36 | 0x002cd8 | CP_LPAC_FIFO_DBG_DATA | 32 |  |  |
| 0x00b40 | 0x002d00 | CP_LPAC_FIFO_DBG_ADDR | 32 |  |  |
| 0x00b70 | 0x002dc0 | CP_AQE_INSTR_BASE_0 | 64 |  |  |
| 0x00b72 | 0x002dc8 | CP_AQE_INSTR_BASE_1 | 64 |  |  |
| 0x00b78 | 0x002de0 | CP_AQE_APRIV_CNTL | 32 |  |  |
| 0x00b81 | 0x002e04 | CP_LPAC_SQE_CNTL | 32 |  |  |
| 0x00b82 | 0x002e08 | CP_LPAC_SQE_INSTR_BASE | 64 |  |  |
| 0x00ba8 | 0x002ea0 | CP_AQE_ROQ_DBG_ADDR_0 | 32 |  |  |
| 0x00ba9 | 0x002ea4 | CP_AQE_ROQ_DBG_ADDR_1 | 32 |  |  |
| 0x00bac | 0x002eb0 | CP_AQE_ROQ_DBG_DATA_0 | 32 |  |  |
| 0x00bad | 0x002eb4 | CP_AQE_ROQ_DBG_DATA_1 | 32 |  |  |
| 0x00bb0 | 0x002ec0 | CP_AQE_UCODE_DBG_ADDR_0 | 32 |  |  |
| 0x00bb1 | 0x002ec4 | CP_AQE_UCODE_DBG_ADDR_1 | 32 |  |  |
| 0x00bb4 | 0x002ed0 | CP_AQE_UCODE_DBG_DATA_0 | 32 |  |  |
| 0x00bb5 | 0x002ed4 | CP_AQE_UCODE_DBG_DATA_1 | 32 |  |  |
| 0x00bb8 | 0x002ee0 | CP_AQE_STAT_ADDR_0 | 32 |  |  |
| 0x00bb9 | 0x002ee4 | CP_AQE_STAT_ADDR_1 | 32 |  |  |
| 0x00bbc | 0x002ef0 | CP_AQE_STAT_DATA_0 | 32 |  |  |
| 0x00bbd | 0x002ef4 | CP_AQE_STAT_DATA_1 | 32 |  |  |
| 0x0d600 | 0x035800 | CP_EVENT_START | 32 |  | STATE_ID[7:0] uint |
| 0x0d601 | 0x035804 | CP_EVENT_END | 32 |  | STATE_ID[7:0] uint |
| 0x0d700 | 0x035c00 | CP_2D_EVENT_START | 32 |  | STATE_ID[7:0] uint |
| 0x0d701 | 0x035c04 | CP_2D_EVENT_END | 32 |  | STATE_ID[7:0] uint |

### VSC

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x00c00 | 0x003000 | VSC_DBG_ECO_CNTL | 32 |  |  |
| 0x00c02 | 0x003008 | VSC_BIN_SIZE | 32 | cmd | BINW[7:0] uint (value>>5); BINH[16:8] uint (value>>4) |
| 0x00c03 | 0x00300c | VSC_SIZE_BASE | 64 | cmd | value: waddress |
| 0x00c06 | 0x003018 | VSC_EXPANDED_BIN_CNTL | 32 | cmd | NX[10:1] uint; NY[20:11] uint |
| 0x00c10 | 0x003040 | VSC_PIPE_CONFIG(0..31) (stride 1) | 32 | cmd | X[9:0] uint; Y[19:10] uint; W[25:20] uint; H[31:26] uint |
| 0x00c30 | 0x0030c0 | VSC_PIPE_DATA_PRIM_BASE | 64 | cmd | value: waddress |
| 0x00c32 | 0x0030c8 | VSC_PIPE_DATA_PRIM_STRIDE | 32 | cmd |  |
| 0x00c33 | 0x0030cc | VSC_PIPE_DATA_PRIM_LENGTH | 32 | cmd |  |
| 0x00c34 | 0x0030d0 | VSC_PIPE_DATA_DRAW_BASE | 64 | cmd | value: waddress |
| 0x00c36 | 0x0030d8 | VSC_PIPE_DATA_DRAW_STRIDE | 32 | cmd |  |
| 0x00c37 | 0x0030dc | VSC_PIPE_DATA_DRAW_LENGTH | 32 | cmd |  |
| 0x00c38 | 0x0030e0 | VSC_CHANNEL_VISIBILITY(0..31) (stride 1) | 32 | cmd |  |
| 0x00c58 | 0x003160 | VSC_PIPE_DATA_PRIM_SIZE(0..31) (stride 1) | 32 | cmd |  |
| 0x00c78 | 0x0031e0 | VSC_PIPE_DATA_DRAW_SIZE(0..31) (stride 1) | 32 | cmd |  |
| 0x00cd8 | 0x003360 | VSC_PERFCTR_VSC_SEL(0..1) (stride 1) | 32 |  |  |
| 0x00d08 | 0x003420 | VSC_UNKNOWN_0D08 | 32 | cmd |  |

### SP

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x00ce2 | 0x003388 | SP_UNKNOWN_0CE2 | 64 | cmd |  |
| 0x00ce4 | 0x003390 | SP_UNKNOWN_0CE4 | 64 | cmd |  |
| 0x00ce6 | 0x003398 | SP_UNKNOWN_0CE6 | 64 | cmd |  |
| 0x0a800 | 0x02a000 | SP_VS_CNTL_0 | 32 | draw | THREADMODE[0] enum a3xx_threadmode; HALFREGFOOTPRINT[6:1] uint; FULLREGFOOTPRINT[12:7] uint; BRANCHSTACK[19:13] uint; MERGEDREGS[20] boolean; EARLYPREAMBLE[21] boolean |
| 0x0a801 | 0x02a004 | SP_VS_BOOLEAN_CF_MASK | 32 |  | value: hex |
| 0x0a802 | 0x02a008 | SP_VS_OUTPUT_CNTL | 32 | draw | OUT[5:0] uint |
| 0x0a803 | 0x02a00c | SP_VS_OUTPUT(0..15) (stride 1) | 32 | draw | A_REGID[7:0] a3xx_regid; A_COMPMASK[11:8] hex; B_REGID[23:16] a3xx_regid; B_COMPMASK[27:24] hex |
| 0x0a813 | 0x02a04c | SP_VS_VPC_DEST(0..7) (stride 1) | 32 | draw | OUTLOC0[7:0] uint; OUTLOC1[15:8] uint; OUTLOC2[23:16] uint; OUTLOC3[31:24] uint |
| 0x0a81b | 0x02a06c | SP_VS_PROGRAM_COUNTER_OFFSET | 32 | draw | value: uint |
| 0x0a81c | 0x02a070 | SP_VS_BASE | 64 | draw | value: address |
| 0x0a81e | 0x02a078 | SP_VS_PVT_MEM_PARAM | 32 | draw | MEMSIZEPERITEM[7:0] uint (value>>9); HWSTACKSIZEPERTHREAD[31:24] uint |
| 0x0a81f | 0x02a07c | SP_VS_PVT_MEM_BASE | 64 | draw | value: waddress |
| 0x0a821 | 0x02a084 | SP_VS_PVT_MEM_SIZE | 32 | draw | TOTALPVTMEMSIZE[17:0] uint (value>>12); PERWAVEMEMLAYOUT[31] boolean |
| 0x0a822 | 0x02a088 | SP_VS_TSIZE | 32 | draw | value: uint |
| 0x0a823 | 0x02a08c | SP_VS_CONFIG | 32 | draw | BINDLESS_TEX[0] boolean; BINDLESS_SAMP[1] boolean; BINDLESS_UAV[2] boolean; BINDLESS_UBO[3] boolean; ENABLED[8] boolean; NTEX[16:9] uint; NSAMP[21:17] uint; NUAV[28:22] uint |
| 0x0a824 | 0x02a090 | SP_VS_INSTR_SIZE | 32 | draw | value: uint |
| 0x0a825 | 0x02a094 | SP_VS_PVT_MEM_STACK_OFFSET | 32 | draw | OFFSET[18:0] uint (value>>11) |
| 0x0a826 | 0x02a098 | SP_VS_HYSTERESIS | 32 |  |  |
| 0x0a827 | 0x02a09c | SP_VS_CONST_CONFIG | 32 | draw | CONSTLEN[7:0] uint (value>>2); ENABLED[8] boolean; READ_IMM_SHARED_CONSTS[9] boolean |
| 0x0a82d | 0x02a0b4 | SP_VS_VGS_CNTL | 32 | cmd |  |
| 0x0a82f | 0x02a0bc | SP_HS_VGS_CNTL | 32 | cmd |  |
| 0x0a830 | 0x02a0c0 | SP_HS_CNTL_0 | 32 | draw | THREADMODE[0] enum a3xx_threadmode; HALFREGFOOTPRINT[6:1] uint; FULLREGFOOTPRINT[12:7] uint; BRANCHSTACK[19:13] uint; EARLYPREAMBLE[20] boolean |
| 0x0a831 | 0x02a0c4 | SP_HS_CNTL_1 | 32 | draw | value: uint |
| 0x0a832 | 0x02a0c8 | SP_HS_BOOLEAN_CF_MASK | 32 | draw | value: hex |
| 0x0a833 | 0x02a0cc | SP_HS_PROGRAM_COUNTER_OFFSET | 32 | draw | value: uint |
| 0x0a834 | 0x02a0d0 | SP_HS_BASE | 64 | draw | value: address |
| 0x0a836 | 0x02a0d8 | SP_HS_PVT_MEM_PARAM | 32 | draw | MEMSIZEPERITEM[7:0] uint (value>>9); HWSTACKSIZEPERTHREAD[31:24] uint |
| 0x0a837 | 0x02a0dc | SP_HS_PVT_MEM_BASE | 64 | draw | value: waddress |
| 0x0a839 | 0x02a0e4 | SP_HS_PVT_MEM_SIZE | 32 | draw | TOTALPVTMEMSIZE[17:0] uint (value>>12); PERWAVEMEMLAYOUT[31] boolean |
| 0x0a83a | 0x02a0e8 | SP_HS_TSIZE | 32 | draw | value: uint |
| 0x0a83b | 0x02a0ec | SP_HS_CONFIG | 32 | draw | BINDLESS_TEX[0] boolean; BINDLESS_SAMP[1] boolean; BINDLESS_UAV[2] boolean; BINDLESS_UBO[3] boolean; ENABLED[8] boolean; NTEX[16:9] uint; NSAMP[21:17] uint; NUAV[28:22] uint |
| 0x0a83c | 0x02a0f0 | SP_HS_INSTR_SIZE | 32 | draw | value: uint |
| 0x0a83d | 0x02a0f4 | SP_HS_PVT_MEM_STACK_OFFSET | 32 | draw | OFFSET[18:0] uint (value>>11) |
| 0x0a83e | 0x02a0f8 | SP_HS_HYSTERESIS | 32 |  |  |
| 0x0a83f | 0x02a0fc | SP_HS_CONST_CONFIG | 32 | draw | CONSTLEN[7:0] uint (value>>2); ENABLED[8] boolean; READ_IMM_SHARED_CONSTS[9] boolean |
| 0x0a840 | 0x02a100 | SP_DS_CNTL_0 | 32 | draw | THREADMODE[0] enum a3xx_threadmode; HALFREGFOOTPRINT[6:1] uint; FULLREGFOOTPRINT[12:7] uint; BRANCHSTACK[19:13] uint; EARLYPREAMBLE[20] boolean |
| 0x0a841 | 0x02a104 | SP_DS_BOOLEAN_CF_MASK | 32 |  | value: hex |
| 0x0a842 | 0x02a108 | SP_DS_OUTPUT_CNTL | 32 | draw | OUT[5:0] uint |
| 0x0a843 | 0x02a10c | SP_DS_OUTPUT(0..15) (stride 1) | 32 | draw | A_REGID[7:0] a3xx_regid; A_COMPMASK[11:8] hex; B_REGID[23:16] a3xx_regid; B_COMPMASK[27:24] hex |
| 0x0a853 | 0x02a14c | SP_DS_VPC_DEST(0..7) (stride 1) | 32 | draw | OUTLOC0[7:0] uint; OUTLOC1[15:8] uint; OUTLOC2[23:16] uint; OUTLOC3[31:24] uint |
| 0x0a85b | 0x02a16c | SP_DS_PROGRAM_COUNTER_OFFSET | 32 | draw | value: uint |
| 0x0a85c | 0x02a170 | SP_DS_BASE | 64 | draw | value: address |
| 0x0a85e | 0x02a178 | SP_DS_PVT_MEM_PARAM | 32 | draw | MEMSIZEPERITEM[7:0] uint (value>>9); HWSTACKSIZEPERTHREAD[31:24] uint |
| 0x0a85f | 0x02a17c | SP_DS_PVT_MEM_BASE | 64 | draw | value: waddress |
| 0x0a861 | 0x02a184 | SP_DS_PVT_MEM_SIZE | 32 | draw | TOTALPVTMEMSIZE[17:0] uint (value>>12); PERWAVEMEMLAYOUT[31] boolean |
| 0x0a862 | 0x02a188 | SP_DS_TSIZE | 32 | draw | value: uint |
| 0x0a863 | 0x02a18c | SP_DS_CONFIG | 32 | draw | BINDLESS_TEX[0] boolean; BINDLESS_SAMP[1] boolean; BINDLESS_UAV[2] boolean; BINDLESS_UBO[3] boolean; ENABLED[8] boolean; NTEX[16:9] uint; NSAMP[21:17] uint; NUAV[28:22] uint |
| 0x0a864 | 0x02a190 | SP_DS_INSTR_SIZE | 32 | draw | value: uint |
| 0x0a865 | 0x02a194 | SP_DS_PVT_MEM_STACK_OFFSET | 32 | draw | OFFSET[18:0] uint (value>>11) |
| 0x0a866 | 0x02a198 | SP_DS_HYSTERESIS | 32 |  |  |
| 0x0a867 | 0x02a19c | SP_DS_CONST_CONFIG | 32 | draw | CONSTLEN[7:0] uint (value>>2); ENABLED[8] boolean; READ_IMM_SHARED_CONSTS[9] boolean |
| 0x0a868 | 0x02a1a0 | SP_DS_VGS_CNTL | 32 | cmd |  |
| 0x0a870 | 0x02a1c0 | SP_GS_CNTL_0 | 32 | draw | THREADMODE[0] enum a3xx_threadmode; HALFREGFOOTPRINT[6:1] uint; FULLREGFOOTPRINT[12:7] uint; BRANCHSTACK[19:13] uint; EARLYPREAMBLE[20] boolean |
| 0x0a871 | 0x02a1c4 | SP_GS_CNTL_1 | 32 | draw | value: uint |
| 0x0a872 | 0x02a1c8 | SP_GS_BOOLEAN_CF_MASK | 32 | draw | value: hex |
| 0x0a873 | 0x02a1cc | SP_GS_OUTPUT_CNTL | 32 | draw | OUT[5:0] uint; FLAGS_REGID[13:6] a3xx_regid |
| 0x0a874 | 0x02a1d0 | SP_GS_OUTPUT(0..15) (stride 1) | 32 | draw | A_REGID[7:0] a3xx_regid; A_COMPMASK[11:8] hex; B_REGID[23:16] a3xx_regid; B_COMPMASK[27:24] hex |
| 0x0a884 | 0x02a210 | SP_GS_VPC_DEST(0..7) (stride 1) | 32 | draw | OUTLOC0[7:0] uint; OUTLOC1[15:8] uint; OUTLOC2[23:16] uint; OUTLOC3[31:24] uint |
| 0x0a88c | 0x02a230 | SP_GS_PROGRAM_COUNTER_OFFSET | 32 | draw | value: uint |
| 0x0a88d | 0x02a234 | SP_GS_BASE | 64 | draw | value: address |
| 0x0a88f | 0x02a23c | SP_GS_PVT_MEM_PARAM | 32 | draw | MEMSIZEPERITEM[7:0] uint (value>>9); HWSTACKSIZEPERTHREAD[31:24] uint |
| 0x0a890 | 0x02a240 | SP_GS_PVT_MEM_BASE | 64 | draw | value: waddress |
| 0x0a892 | 0x02a248 | SP_GS_PVT_MEM_SIZE | 32 | draw | TOTALPVTMEMSIZE[17:0] uint (value>>12); PERWAVEMEMLAYOUT[31] boolean |
| 0x0a893 | 0x02a24c | SP_GS_TSIZE | 32 | draw | value: uint |
| 0x0a894 | 0x02a250 | SP_GS_CONFIG | 32 | draw | BINDLESS_TEX[0] boolean; BINDLESS_SAMP[1] boolean; BINDLESS_UAV[2] boolean; BINDLESS_UBO[3] boolean; ENABLED[8] boolean; NTEX[16:9] uint; NSAMP[21:17] uint; NUAV[28:22] uint |
| 0x0a895 | 0x02a254 | SP_GS_INSTR_SIZE | 32 | draw | value: uint |
| 0x0a896 | 0x02a258 | SP_GS_PVT_MEM_STACK_OFFSET | 32 | draw | OFFSET[18:0] uint (value>>11) |
| 0x0a897 | 0x02a25c | SP_GS_HYSTERESIS | 32 |  |  |
| 0x0a898 | 0x02a260 | SP_GS_CONST_CONFIG | 32 | draw | CONSTLEN[7:0] uint (value>>2); ENABLED[8] boolean; READ_IMM_SHARED_CONSTS[9] boolean |
| 0x0a899 | 0x02a264 | SP_GS_VGS_CNTL | 32 | cmd |  |
| 0x0a8a0 | 0x02a280 | SP_VS_SAMPLER_BASE | 64 | cmd | value: address |
| 0x0a8a2 | 0x02a288 | SP_HS_SAMPLER_BASE | 64 | cmd | value: address |
| 0x0a8a4 | 0x02a290 | SP_DS_SAMPLER_BASE | 64 | cmd | value: address |
| 0x0a8a6 | 0x02a298 | SP_GS_SAMPLER_BASE | 64 | cmd | value: address |
| 0x0a8a8 | 0x02a2a0 | SP_VS_TEXMEMOBJ_BASE | 64 | cmd | value: address |
| 0x0a8aa | 0x02a2a8 | SP_HS_TEXMEMOBJ_BASE | 64 | cmd | value: address |
| 0x0a8ac | 0x02a2b0 | SP_DS_TEXMEMOBJ_BASE | 64 | cmd | value: address |
| 0x0a8ae | 0x02a2b8 | SP_GS_TEXMEMOBJ_BASE | 64 | cmd | value: address |
| 0x0a980 | 0x02a600 | SP_PS_CNTL_0 | 32 | draw | THREADMODE[0] enum a3xx_threadmode; HALFREGFOOTPRINT[6:1] uint; FULLREGFOOTPRINT[12:7] uint; BRANCHSTACK[19:13] uint; THREADSIZE[20] enum a6xx_threadsize; UNK21[21] boolean; VARYING[22] boolean; LODPIXMASK[23] boolean; INOUTREGOVERLAP[24] boolean; UNK25[25] boolean; PIXLODENABLE[26] boolean; EARLYPREAMBLE[28] boolean; MERGEDREGS[31] boolean |
| 0x0a981 | 0x02a604 | SP_PS_BOOLEAN_CF_MASK | 32 |  | value: hex |
| 0x0a982 | 0x02a608 | SP_PS_PROGRAM_COUNTER_OFFSET | 32 | draw | value: uint |
| 0x0a983 | 0x02a60c | SP_PS_BASE | 64 | draw | value: address |
| 0x0a985 | 0x02a614 | SP_PS_PVT_MEM_PARAM | 32 | draw | MEMSIZEPERITEM[7:0] uint (value>>9); HWSTACKSIZEPERTHREAD[31:24] uint |
| 0x0a986 | 0x02a618 | SP_PS_PVT_MEM_BASE | 64 | draw | value: waddress |
| 0x0a988 | 0x02a620 | SP_PS_PVT_MEM_SIZE | 32 | draw | TOTALPVTMEMSIZE[17:0] uint (value>>12); PERWAVEMEMLAYOUT[31] boolean |
| 0x0a989 | 0x02a624 | SP_BLEND_CNTL | 32 | draw | ENABLE_BLEND[7:0] uint; INDEPENDENT_BLEND_EN[8] boolean; DUAL_COLOR_IN_ENABLE[9] boolean; ALPHA_TO_COVERAGE[10] boolean |
| 0x0a98a | 0x02a628 | SP_SRGB_CNTL | 32 | draw | SRGB_MRT0[0] boolean; SRGB_MRT1[1] boolean; SRGB_MRT2[2] boolean; SRGB_MRT3[3] boolean; SRGB_MRT4[4] boolean; SRGB_MRT5[5] boolean; SRGB_MRT6[6] boolean; SRGB_MRT7[7] boolean |
| 0x0a98b | 0x02a62c | SP_PS_OUTPUT_MASK | 32 | draw | RT0[3:0] uint; RT1[7:4] uint; RT2[11:8] uint; RT3[15:12] uint; RT4[19:16] uint; RT5[23:20] uint; RT6[27:24] uint; RT7[31:28] uint |
| 0x0a98c | 0x02a630 | SP_PS_OUTPUT_CNTL | 32 | draw | DUAL_COLOR_IN_ENABLE[0] boolean; DEPTH_REGID[15:8] a3xx_regid; SAMPMASK_REGID[23:16] a3xx_regid; STENCILREF_REGID[31:24] a3xx_regid |
| 0x0a98d | 0x02a634 | SP_PS_MRT_CNTL | 32 | draw | MRT[3:0] uint |
| 0x0a98e | 0x02a638 | SP_PS_OUTPUT(0..7) (stride 1) | 32 | draw | REGID[7:0] a3xx_regid; HALF_PRECISION[8] boolean |
| 0x0a996 | 0x02a658 | SP_PS_MRT(0..7) (stride 1) | 32 | draw | COLOR_FORMAT[7:0] enum a6xx_format; COLOR_SINT[8] boolean; COLOR_UINT[9] boolean; UNK10[10] boolean |
| 0x0a99e | 0x02a678 | SP_PS_INITIAL_TEX_LOAD_CNTL | 32 | draw | COUNT[2:0] uint; IJ_WRITE_DISABLE[3] boolean; ENDOFQUAD[4] boolean; WRITE_COLOR_TO_OUTPUT[5] boolean; CONSTSLOTID[14:6] uint; CONSTSLOTID4COORD[24:16] uint |
| 0x0a99f | 0x02a67c | SP_PS_INITIAL_TEX_LOAD(0..3)_CMD (stride 1) | 32 | draw | SRC[6:0] uint; SAMP_ID[9:7] uint; TEX_ID[12:10] uint; DST[18:13] a3xx_regid; WRMASK[22:19] hex; HALF[23] boolean; BINDLESS[25] boolean; CMD[29:26] enum a6xx_tex_prefetch_cmd |
| 0x0a9a3 | 0x02a68c | SP_PS_INITIAL_TEX_INDEX(0..3)_CMD (stride 1) | 32 | draw | SAMP_ID[15:0] uint; TEX_ID[31:16] uint |
| 0x0a9a7 | 0x02a69c | SP_PS_TSIZE | 32 | draw | value: uint |
| 0x0a9a8 | 0x02a6a0 | SP_UNKNOWN_A9A8 | 32 | cmd |  |
| 0x0a9a9 | 0x02a6a4 | SP_PS_PVT_MEM_STACK_OFFSET | 32 | draw | OFFSET[18:0] uint (value>>11) |
| 0x0a9aa | 0x02a6a8 | SP_RENDER_CNTL | 32 | draw | FS_DISABLE[0] boolean |
| 0x0a9ab | 0x02a6ac | SP_PS_HYSTERESIS | 32 |  |  |
| 0x0a9ac | 0x02a6b0 | SP_DITHER_CNTL | 32 | cmd | DITHER_MODE_MRT0[1:0] enum adreno_rb_dither_mode; DITHER_MODE_MRT1[3:2] enum adreno_rb_dither_mode; DITHER_MODE_MRT2[5:4] enum adreno_rb_dither_mode; DITHER_MODE_MRT3[7:6] enum adreno_rb_dither_mode; DITHER_MODE_MRT4[9:8] enum adreno_rb_dither_mode; DITHER_MODE_MRT5[11:10] enum adreno_rb_dither_mode; DITHER_MODE_MRT6[13:12] enum adreno_rb_dither_mode; DITHER_MODE_MRT7[15:14] enum adreno_rb_dither_mode |
| 0x0a9ad | 0x02a6b4 | SP_VRS_CONFIG | 32 | draw | PIPELINE_FSR_ENABLE[0] boolean; ATTACHMENT_FSR_ENABLE[1] boolean; PRIMITIVE_FSR_ENABLE[3] boolean |
| 0x0a9ae | 0x02a6b8 | SP_PS_CNTL_1 | 32 | draw | SYSVAL_REGS_COUNT[7:0] uint; DEFER_WAVE_ALLOC_DIS[8] boolean; EVICT_BUF_MODE[10:9] uint; NUM_TOTAL_VAR[20:13] uint |
| 0x0a9b0 | 0x02a6c0 | SP_CS_CNTL_0 | 32 | compute | THREADMODE[0] enum a3xx_threadmode; HALFREGFOOTPRINT[6:1] uint; FULLREGFOOTPRINT[12:7] uint; BRANCHSTACK[19:13] uint; THREADSIZE[20] enum a6xx_threadsize; UNK21[21] boolean; COMPUTERRMODEEN[22] boolean; EARLYPREAMBLE[23] boolean; MERGEDREGS[31] boolean |
| 0x0a9b1 | 0x02a6c4 | SP_CS_CNTL_1 | 32 | compute | SHARED_SIZE[4:0] uint; CONSTANTRAMMODE[6:5] enum a6xx_const_ram_mode; ALT_LM_ENCODE[26] boolean |
| 0x0a9b2 | 0x02a6c8 | SP_CS_BOOLEAN_CF_MASK | 32 | compute | value: hex |
| 0x0a9b3 | 0x02a6cc | SP_CS_PROGRAM_COUNTER_OFFSET | 32 | compute | value: uint |
| 0x0a9b4 | 0x02a6d0 | SP_CS_BASE | 64 | compute | value: address |
| 0x0a9b6 | 0x02a6d8 | SP_CS_PVT_MEM_PARAM | 32 | compute | MEMSIZEPERITEM[7:0] uint (value>>9); HWSTACKSIZEPERTHREAD[31:24] uint |
| 0x0a9b7 | 0x02a6dc | SP_CS_PVT_MEM_BASE | 64 | compute | value: waddress |
| 0x0a9b9 | 0x02a6e4 | SP_CS_PVT_MEM_SIZE | 32 | compute | TOTALPVTMEMSIZE[17:0] uint (value>>12); PERWAVEMEMLAYOUT[31] boolean |
| 0x0a9ba | 0x02a6e8 | SP_CS_TSIZE | 32 | compute | value: uint |
| 0x0a9bb | 0x02a6ec | SP_CS_CONFIG | 32 | compute | BINDLESS_TEX[0] boolean; BINDLESS_SAMP[1] boolean; BINDLESS_UAV[2] boolean; BINDLESS_UBO[3] boolean; ENABLED[8] boolean; NTEX[16:9] uint; NSAMP[21:17] uint; NUAV[28:22] uint |
| 0x0a9bc | 0x02a6f0 | SP_CS_INSTR_SIZE | 32 | compute | value: uint |
| 0x0a9bd | 0x02a6f4 | SP_CS_PVT_MEM_STACK_OFFSET | 32 | compute | OFFSET[18:0] uint (value>>11) |
| 0x0a9be | 0x02a6f8 | SP_CS_HYSTERESIS | 32 | compute |  |
| 0x0a9bf | 0x02a6fc | SP_A2D_OUTPUT_INFO | 32 | blit | HALF_PRECISION[0] boolean; IFMT_TYPE[2:1] enum adreno_2d_output_ifmt_type; COLOR_FORMAT[10:3] enum a6xx_format; SRGB[11] boolean; MASK[15:12] uint |
| 0x0a9c0 | 0x02a700 | SP_CS_BINDLESS_INVALIDATE | 32 | compute |  |
| 0x0a9c2 | 0x02a708 | SP_CS_WIE_CNTL_0 | 32 | compute | WGIDCONSTID[7:0] a3xx_regid; WGSIZECONSTID[15:8] a3xx_regid; WGOFFSETCONSTID[23:16] a3xx_regid; LOCALIDREGID[31:24] a3xx_regid |
| 0x0a9c3 | 0x02a70c | SP_CS_WIE_CNTL_1 | 32 | compute | LINEARLOCALIDREGID[7:0] a3xx_regid; THREADSIZE[8] enum a6xx_threadsize; THREADSIZE_SCALAR[9] boolean; WORKITEMRASTORDER[15] enum a7xx_workitem_rast_order |
| 0x0a9c5 | 0x02a714 | SP_CS_VGS_CNTL | 32 | cmd |  |
| 0x0a9c6 | 0x02a718 | SP_PS_WAVE_CNTL | 32 | draw | THREADSIZE[0] enum a6xx_threadsize; VARYINGS[1] boolean; UNK2[11:2] uint |
| 0x0a9c7 | 0x02a71c | SP_LB_PARAM_LIMIT | 32 | draw | PRIMALLOCTHRESHOLD[2:0] uint |
| 0x0a9c8 | 0x02a720 | SP_REG_PROG_ID_0 | 32 | draw | FACEREGID[7:0] a3xx_regid; SAMPLEID[15:8] a3xx_regid; SAMPLEMASK[23:16] a3xx_regid; CENTERRHW[31:24] a3xx_regid |
| 0x0a9c9 | 0x02a724 | SP_REG_PROG_ID_1 | 32 | draw | IJ_PERSP_PIXEL[7:0] a3xx_regid; IJ_LINEAR_PIXEL[15:8] a3xx_regid; IJ_PERSP_CENTROID[23:16] a3xx_regid; IJ_LINEAR_CENTROID[31:24] a3xx_regid |
| 0x0a9ca | 0x02a728 | SP_REG_PROG_ID_2 | 32 | draw | IJ_PERSP_SAMPLE[7:0] a3xx_regid; IJ_LINEAR_SAMPLE[15:8] a3xx_regid; XYCOORDREGID[23:16] a3xx_regid; ZWCOORDREGID[31:24] a3xx_regid |
| 0x0a9cb | 0x02a72c | SP_REG_PROG_ID_3 | 32 | draw | LINELENGTHREGID[7:0] a3xx_regid; FOVEATIONQUALITYREGID[15:8] a3xx_regid |
| 0x0a9cd | 0x02a734 | SP_CS_CONST_CONFIG | 32 | compute | CONSTLEN[7:0] uint (value>>2); ENABLED[8] boolean; READ_IMM_SHARED_CONSTS[9] boolean |
| 0x0a9d4 | 0x02a750 | SP_CS_NDRANGE_0 | 32 | compute | KERNELDIM[1:0] uint; LOCALSIZEX[11:2] uint; LOCALSIZEY[21:12] uint; LOCALSIZEZ[31:22] uint |
| 0x0a9d5 | 0x02a754 | SP_CS_NDRANGE_1 | 32 | compute | GLOBALSIZE_X[31:0] uint |
| 0x0a9d6 | 0x02a758 | SP_CS_NDRANGE_2 | 32 | compute | GLOBALOFF_X[31:0] uint |
| 0x0a9d7 | 0x02a75c | SP_CS_NDRANGE_3 | 32 | compute | GLOBALSIZE_Y[31:0] uint |
| 0x0a9d8 | 0x02a760 | SP_CS_NDRANGE_4 | 32 | compute | GLOBALOFF_Y[31:0] uint |
| 0x0a9d9 | 0x02a764 | SP_CS_NDRANGE_5 | 32 | compute | GLOBALSIZE_Z[31:0] uint |
| 0x0a9da | 0x02a768 | SP_CS_NDRANGE_6 | 32 | compute | GLOBALOFF_Z[31:0] uint |
| 0x0a9db | 0x02a76c | SP_CS_WGE_CNTL | 32 | compute | LINEARLOCALIDREGID[7:0] a3xx_regid; THREADSIZE[9] enum a6xx_threadsize; WORKGROUPRASTORDERZFIRSTEN[11] boolean; WGTILEWIDTH[25:20] uint; WGTILEHEIGHT[31:26] uint |
| 0x0a9dc | 0x02a770 | SP_CS_KERNEL_GROUP_X | 32 | compute |  |
| 0x0a9dd | 0x02a774 | SP_CS_KERNEL_GROUP_Y | 32 | compute |  |
| 0x0a9de | 0x02a778 | SP_CS_KERNEL_GROUP_Z | 32 | compute |  |
| 0x0a9df | 0x02a77c | SP_CS_NDRANGE_7 | 32 | compute | LOCALSIZEX[11:2] uint; LOCALSIZEY[21:12] uint; LOCALSIZEZ[31:22] uint |
| 0x0a9e0 | 0x02a780 | SP_PS_SAMPLER_BASE | 64 | draw | value: address |
| 0x0a9e2 | 0x02a788 | SP_CS_SAMPLER_BASE | 64 | compute | value: address |
| 0x0a9e4 | 0x02a790 | SP_PS_TEXMEMOBJ_BASE | 64 | draw | value: address |
| 0x0a9e6 | 0x02a798 | SP_CS_TEXMEMOBJ_BASE | 64 | compute | value: address |
| 0x0a9e8 | 0x02a7a0 | SP_CS_BINDLESS_BASE(0..7)_DESCRIPTOR (stride 2) | 64 | compute | DESC_SIZE[1:0] enum a6xx_bindless_descriptor_size; ADDR[63:2] address (value>>2) |
| 0x0a9f8 | 0x02a7e0 | SP_CS_UAV_BASE | 64 | compute | value: address |
| 0x0aa00 | 0x02a800 | SP_CS_USIZE | 32 | compute | value: uint |
| 0x0aa01 | 0x02a804 | SP_PS_VGS_CNTL | 32 | cmd | value: uint |
| 0x0aa02 | 0x02a808 | SP_PS_OUTPUT_CONST_CNTL | 32 | cmd | ENABLED[0] boolean |
| 0x0aa03 | 0x02a80c | SP_PS_OUTPUT_CONST_MASK | 32 | cmd | RT0[3:0] uint; RT1[7:4] uint; RT2[11:8] uint; RT3[15:12] uint; RT4[19:16] uint; RT5[23:20] uint; RT6[27:24] uint; RT7[31:28] uint |
| 0x0aaf2 | 0x02abc8 | SP_UNKNOWN_AAF2 | 32 | cmd | value: uint |
| 0x0ab00 | 0x02ac00 | SP_MODE_CNTL | 32 | draw | CONSTANT_DEMOTION_ENABLE[0] boolean; ISAMMODE[2:1] enum a6xx_isam_mode; SHARED_CONSTS_ENABLE[3] boolean |
| 0x0ab01 | 0x02ac04 | SP_UNKNOWN_AB01 | 32 | cmd |  |
| 0x0ab02 | 0x02ac08 | SP_HLSQ_MODE_CNTL | 32 | cmd | SHARED_CONSTS_ENABLE[0] boolean |
| 0x0ab03 | 0x02ac0c | SP_PS_CONST_CONFIG | 32 | draw | CONSTLEN[7:0] uint (value>>2); ENABLED[8] boolean; READ_IMM_SHARED_CONSTS[9] boolean |
| 0x0ab04 | 0x02ac10 | SP_PS_CONFIG | 32 | draw | BINDLESS_TEX[0] boolean; BINDLESS_SAMP[1] boolean; BINDLESS_UAV[2] boolean; BINDLESS_UBO[3] boolean; ENABLED[8] boolean; NTEX[16:9] uint; NSAMP[21:17] uint; NUAV[28:22] uint |
| 0x0ab05 | 0x02ac14 | SP_PS_INSTR_SIZE | 32 | draw | value: uint |
| 0x0ab08 | 0x02ac20 | SP_GFX_BINDLESS_INVALIDATE | 32 | draw |  |
| 0x0ab0a | 0x02ac28 | SP_GFX_BINDLESS_BASE(0..7)_DESCRIPTOR (stride 2) | 64 | draw | DESC_SIZE[1:0] enum a6xx_bindless_descriptor_size; ADDR[63:2] address (value>>2) |
| 0x0ab1a | 0x02ac68 | SP_GFX_UAV_BASE | 64 | cmd | value: address |
| 0x0ab1c | 0x02ac70 | SP_DRAW_INITIATOR | 32 |  | STATE_ID[7:0] uint |
| 0x0ab1d | 0x02ac74 | SP_KERNEL_INITIATOR | 32 |  | STATE_ID[7:0] uint |
| 0x0ab1e | 0x02ac78 | SP_EVENT_INITIATOR | 32 |  | STATE_ID[23:16] uint; EVENT[6:0] enum vgt_event_type |
| 0x0ab1f | 0x02ac7c | SP_UPDATE_CNTL | 32 | cmd,compute | VS_STATE[0] boolean; HS_STATE[1] boolean; DS_STATE[2] boolean; GS_STATE[3] boolean; FS_STATE[4] boolean; CS_STATE[5] boolean; CS_UAV[6] boolean; GFX_UAV[7] boolean; CS_BINDLESS[16:9] hex; GFX_BINDLESS[24:17] hex |
| 0x0ab20 | 0x02ac80 | SP_GFX_USIZE | 32 | cmd | value: uint |
| 0x0ab21 | 0x02ac84 | SP_WINDOW_OFFSET | 32 | cmd | X[13:0] uint; Y[29:16] uint |
| 0x0ab22 | 0x02ac88 | SP_UNKNOWN_AB22 | 32 | cmd |  |
| 0x0ab40 | 0x02ad00 | SP_SHARED_CONSTANT_GFX(0..63) (stride 1) | 32 | draw |  |
| 0x0ae00 | 0x02b800 | SP_DBG_ECO_CNTL | 32 | init |  |
| 0x0ae02 | 0x02b808 | SP_NC_MODE_CNTL | 32 |  |  |
| 0x0ae03 | 0x02b80c | SP_CHICKEN_BITS | 32 | init | EOLM_ENABLE[1] boolean |
| 0x0ae04 | 0x02b810 | SP_NC_MODE_CNTL_2 | 32 | init | F16_NO_INF[3] boolean |
| 0x0ae06 | 0x02b818 | SP_ISDB_CNTL | 32 | init |  |
| 0x0ae07 | 0x02b81c | SP_PERFCTR_CNTL | 32 |  |  |
| 0x0ae08 | 0x02b820 | SP_CHICKEN_BITS_1 | 32 | init |  |
| 0x0ae09 | 0x02b824 | SP_CHICKEN_BITS_2 | 32 | init | INDEPENDENT_ICACHE_MISS[30] boolean |
| 0x0ae0a | 0x02b828 | SP_CHICKEN_BITS_3 | 32 | init |  |
| 0x0ae0c | 0x02b830 | SP_STATUS | 32 |  |  |
| 0x0ae0f | 0x02b83c | SP_PERFCTR_SHADER_MASK | 32 | init | VS[0] boolean; HS[1] boolean; DS[2] boolean; GS[3] boolean; FS[4] boolean; CS[5] boolean |
| 0x0ae30 | 0x02b8c0 | SP_ISDB_BATCH_COUNT | 32 |  |  |
| 0x0ae31 | 0x02b8c4 | SP_ISDB_BATCH_COUNT_INCR_EN | 32 |  |  |
| 0x0ae32 | 0x02b8c8 | SP_ISDB_BATCH_COUNT_SHADERS | 32 |  |  |
| 0x0ae35 | 0x02b8d4 | SP_ISDB_DEBUG_CONFIG | 32 |  |  |
| 0x0ae3a | 0x02b8e8 | SP_SELF_THROTTLE_CONTROL | 32 |  |  |
| 0x0ae3b | 0x02b8ec | SP_DISPATCH_CNTL | 32 |  |  |
| 0x0ae3c | 0x02b8f0 | SP_SW_DEBUG_ADDR | 64 |  |  |
| 0x0ae3e | 0x02b8f8 | SP_ISDB_DEBUG_ADDR | 64 |  |  |
| 0x0ae52 | 0x02b948 | SP_CONTEXT_SWITCH_GFX_PREEMPTION_SAFE_MODE | 32 |  |  |
| 0x0ae60 | 0x02b980 | SP_PERFCTR_HLSQ_SEL(0..5) (stride 1) | 32 |  |  |
| 0x0ae6a | 0x02b9a8 | SP_UNKNOWN_AE6A | 32 | init |  |
| 0x0ae6b | 0x02b9ac | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 32 | init |  |
| 0x0ae6c | 0x02b9b0 | SP_HLSQ_DBG_ECO_CNTL | 32 | init |  |
| 0x0ae6d | 0x02b9b4 | SP_READ_SEL | 32 |  | CONTEXT[30:26] uint; SLICE[25:21] uint; LOCATION[20:18] enum a7xx_state_location; PIPE[17:16] enum adreno_pipe; STATETYPE[15:8] enum a7xx_statetype_id; USPTP[7:4] uint; SPTP[3:0] uint |
| 0x0ae71 | 0x02b9c4 | SP_DBG_CNTL | 32 |  |  |
| 0x0ae73 | 0x02b9cc | SP_HLSQ_DBG_ECO_CNTL_1 | 32 |  |  |
| 0x0ae74 | 0x02b9d0 | SP_HLSQ_DBG_ECO_CNTL_2 | 32 |  |  |
| 0x0ae80 | 0x02ba00 | SP_PERFCTR_SP_SEL(0..35) (stride 1) | 32 |  |  |
| 0x0aec0 | 0x02bb00 | SP_PERFCTR_HLSQ_SEL_2(0..5) (stride 1) | 32 |  |  |
| 0x0b190 | 0x02c640 | SP_UNKNOWN_B190 | 32 |  |  |
| 0x0b191 | 0x02c644 | SP_UNKNOWN_B191 | 32 |  |  |
| 0x0b2cd | 0x02cb34 | SP_PS_UNKNOWN_B4CD | 32 | blit |  |
| 0x0b2ce | 0x02cb38 | SP_PS_UNKNOWN_B4CE | 32 | blit |  |
| 0x0b2cf | 0x02cb3c | SP_PS_UNKNOWN_B4CF | 32 | blit |  |
| 0x0b2d0 | 0x02cb40 | SP_PS_UNKNOWN_B4D0 | 32 | blit |  |
| 0x0b310 | 0x02cc40 | SP_UNKNOWN_B310 | 32 | cmd |  |
| 0x0c000 | 0x030000 | SP_AHB_READ_APERTURE | 32 |  |  |

### UCHE

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x00e01 | 0x003804 | UCHE_MODE_CNTL | 32 |  |  |
| 0x00e07 | 0x00381c | UCHE_WRITE_THRU_BASE | 64 |  |  |
| 0x00e09 | 0x003824 | UCHE_TRAP_BASE | 64 |  |  |
| 0x00e0b | 0x00382c | UCHE_GMEM_RANGE_MIN | 64 |  |  |
| 0x00e0d | 0x003834 | UCHE_GMEM_RANGE_MAX | 64 |  |  |
| 0x00e10 | 0x003840 | UCHE_UNKNOWN_0E10 | 32 | init |  |
| 0x00e11 | 0x003844 | UCHE_UNKNOWN_0E11 | 32 | init |  |
| 0x00e12 | 0x003848 | UCHE_UNKNOWN_0E12 | 32 | init |  |
| 0x00e17 | 0x00385c | UCHE_CACHE_WAYS | 32 | init |  |
| 0x00e18 | 0x003860 | UCHE_FILTER_CNTL | 32 |  |  |
| 0x00e19 | 0x003864 | UCHE_CLIENT_PF | 32 | init | PERFSEL[7:0] uint |
| 0x00e1c | 0x003870 | UCHE_PERFCTR_UCHE_SEL(0..11) (stride 1) | 32 |  |  |
| 0x00e3a | 0x0038e8 | UCHE_GBIF_GX_CONFIG | 32 |  |  |
| 0x00e3c | 0x0038f0 | UCHE_CMDQ_CONFIG | 32 |  |  |

### GBIF

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x03c00 | 0x00f000 | GBIF_CX_CONFIG | 32 |  |  |
| 0x03c01 | 0x00f004 | GBIF_SCACHE_CNTL0 | 32 |  |  |
| 0x03c02 | 0x00f008 | GBIF_SCACHE_CNTL1 | 32 |  |  |
| 0x03c03 | 0x00f00c | GBIF_QSB_SIDE0 | 32 |  |  |
| 0x03c04 | 0x00f010 | GBIF_QSB_SIDE1 | 32 |  |  |
| 0x03c05 | 0x00f014 | GBIF_QSB_SIDE2 | 32 |  |  |
| 0x03c06 | 0x00f018 | GBIF_QSB_SIDE3 | 32 |  |  |
| 0x03c45 | 0x00f114 | GBIF_HALT | 32 |  |  |
| 0x03c46 | 0x00f118 | GBIF_HALT_ACK | 32 |  |  |
| 0x03cc0 | 0x00f300 | GBIF_PERF_PWR_CNT_EN | 32 |  |  |
| 0x03cc1 | 0x00f304 | GBIF_PERF_PWR_CNT_CLR | 32 |  |  |
| 0x03cc2 | 0x00f308 | GBIF_PERF_CNT_SEL | 32 |  |  |
| 0x03cc3 | 0x00f30c | GBIF_PERF_PWR_CNT_SEL | 32 |  |  |
| 0x03cc4 | 0x00f310 | GBIF_PERF_CNT_LOW0 | 32 |  |  |
| 0x03cc5 | 0x00f314 | GBIF_PERF_CNT_LOW1 | 32 |  |  |
| 0x03cc6 | 0x00f318 | GBIF_PERF_CNT_LOW2 | 32 |  |  |
| 0x03cc7 | 0x00f31c | GBIF_PERF_CNT_LOW3 | 32 |  |  |
| 0x03cc8 | 0x00f320 | GBIF_PERF_CNT_HIGH0 | 32 |  |  |
| 0x03cc9 | 0x00f324 | GBIF_PERF_CNT_HIGH1 | 32 |  |  |
| 0x03cca | 0x00f328 | GBIF_PERF_CNT_HIGH2 | 32 |  |  |
| 0x03ccb | 0x00f32c | GBIF_PERF_CNT_HIGH3 | 32 |  |  |
| 0x03ccc | 0x00f330 | GBIF_PWR_CNT_LOW0 | 32 |  |  |
| 0x03ccd | 0x00f334 | GBIF_PWR_CNT_LOW1 | 32 |  |  |
| 0x03cce | 0x00f338 | GBIF_PWR_CNT_LOW2 | 32 |  |  |
| 0x03ccf | 0x00f33c | GBIF_PWR_CNT_HIGH0 | 32 |  |  |
| 0x03cd0 | 0x00f340 | GBIF_PWR_CNT_HIGH1 | 32 |  |  |
| 0x03cd1 | 0x00f344 | GBIF_PWR_CNT_HIGH2 | 32 |  |  |

### GRAS

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x08000 | 0x020000 | GRAS_CL_CNTL | 32 | draw | CLIP_DISABLE[0] boolean; ZNEAR_CLIP_DISABLE[1] boolean; ZFAR_CLIP_DISABLE[2] boolean; Z_CLAMP_ENABLE[5] boolean; ZERO_GB_SCALE_Z[6] boolean; VP_CLIP_CODE_IGNORE[7] boolean; VP_XFORM_DISABLE[8] boolean; PERSP_DIVISION_DISABLE[9] boolean |
| 0x08001 | 0x020004 | GRAS_CL_VS_CLIP_CULL_DISTANCE | 32 | draw | CLIP_MASK[7:0] uint; CULL_MASK[15:8] uint |
| 0x08002 | 0x020008 | GRAS_CL_DS_CLIP_CULL_DISTANCE | 32 | draw | CLIP_MASK[7:0] uint; CULL_MASK[15:8] uint |
| 0x08003 | 0x02000c | GRAS_CL_GS_CLIP_CULL_DISTANCE | 32 | draw | CLIP_MASK[7:0] uint; CULL_MASK[15:8] uint |
| 0x08004 | 0x020010 | GRAS_CL_ARRAY_SIZE | 32 | draw | value: uint |
| 0x08005 | 0x020014 | GRAS_CL_INTERP_CNTL | 32 | draw | IJ_PERSP_PIXEL[0] boolean; IJ_PERSP_CENTROID[1] boolean; IJ_PERSP_SAMPLE[2] boolean; IJ_LINEAR_PIXEL[3] boolean; IJ_LINEAR_CENTROID[4] boolean; IJ_LINEAR_SAMPLE[5] boolean; COORD_MASK[9:6] hex; FACENESS[10] boolean; CENTERRHW[11] boolean |
| 0x08006 | 0x020018 | GRAS_CL_GUARDBAND_CLIP_ADJ | 32 | draw | HORZ[8:0] uint; VERT[18:10] uint |
| 0x08007 | 0x02001c | GRAS_LRZ_CB_CNTL | 32 | draw | DOUBLE_BUFFER_PITCH[31:8] uint (value>>8) |
| 0x08008 | 0x020020 | GRAS_BIN_FOVEAT | 32 | cmd | BINSCALEEN[6] boolean; XSCALE_0[9:8] a7xx_bin_scale; YSCALE_0[11:10] a7xx_bin_scale; XSCALE_1[13:12] a7xx_bin_scale; YSCALE_1[15:14] a7xx_bin_scale; XSCALE_2[17:16] a7xx_bin_scale; YSCALE_2[19:18] a7xx_bin_scale; XSCALE_3[21:20] a7xx_bin_scale; YSCALE_3[23:22] a7xx_bin_scale; XSCALE_4[25:24] a7xx_bin_scale; YSCALE_4[27:26] a7xx_bin_scale; XSCALE_5[29:28] a7xx_bin_scale; YSCALE_5[31:30] a7xx_bin_scale |
| 0x08009 | 0x020024 | GRAS_BIN_FOVEAT_OFFSET_0 | 32 | cmd | XOFFSET_0[9:0] uint (value>>2); XOFFSET_1[19:10] uint (value>>2); XOFFSET_2[29:20] uint (value>>2) |
| 0x0800a | 0x020028 | GRAS_BIN_FOVEAT_OFFSET_1 | 32 | cmd | XOFFSET_3[9:0] uint (value>>2); XOFFSET_4[19:10] uint (value>>2); XOFFSET_5[29:20] uint (value>>2) |
| 0x0800b | 0x02002c | GRAS_BIN_FOVEAT_OFFSET_2 | 32 | cmd | YOFFSET_0[9:0] uint (value>>2); YOFFSET_1[19:10] uint (value>>2); YOFFSET_2[29:20] uint (value>>2) |
| 0x0800c | 0x020030 | GRAS_BIN_FOVEAT_OFFSET_3 | 32 | cmd | YOFFSET_3[9:0] uint (value>>2); YOFFSET_4[19:10] uint (value>>2); YOFFSET_5[29:20] uint (value>>2) |
| 0x08010 | 0x020040 | GRAS_CL_VIEWPORT(0..15)_XOFFSET (stride 6) | 32 | draw | value: float |
| 0x08011 | 0x020044 | GRAS_CL_VIEWPORT(0..15)_XSCALE (stride 6) | 32 | draw | value: float |
| 0x08012 | 0x020048 | GRAS_CL_VIEWPORT(0..15)_YOFFSET (stride 6) | 32 | draw | value: float |
| 0x08013 | 0x02004c | GRAS_CL_VIEWPORT(0..15)_YSCALE (stride 6) | 32 | draw | value: float |
| 0x08014 | 0x020050 | GRAS_CL_VIEWPORT(0..15)_ZOFFSET (stride 6) | 32 | draw | value: float |
| 0x08015 | 0x020054 | GRAS_CL_VIEWPORT(0..15)_ZSCALE (stride 6) | 32 | draw | value: float |
| 0x08070 | 0x0201c0 | GRAS_CL_VIEWPORT_ZCLAMP(0..15)_MIN (stride 2) | 32 | draw | value: float |
| 0x08071 | 0x0201c4 | GRAS_CL_VIEWPORT_ZCLAMP(0..15)_MAX (stride 2) | 32 | draw | value: float |
| 0x08090 | 0x020240 | GRAS_SU_CNTL | 32 | draw | CULL_FRONT[0] boolean; CULL_BACK[1] boolean; FRONT_CW[2] boolean; LINEHALFWIDTH[10:3] fixed (radix 2); POLY_OFFSET[11] boolean; UNK12[12] boolean; LINE_MODE[13] enum a5xx_line_mode; UNK15[16:15] uint; MULTIVIEW_ENABLE[17] boolean; RENDERTARGETINDEXINCR[18] boolean; VIEWPORTINDEXINCR[19] boolean; UNK20[22:20] uint |
| 0x08091 | 0x020244 | GRAS_SU_POINT_MINMAX | 32 | draw | MIN[15:0] ufixed (radix 4); MAX[31:16] ufixed (radix 4) |
| 0x08092 | 0x020248 | GRAS_SU_POINT_SIZE | 32 | draw | value: fixed |
| 0x08094 | 0x020250 | GRAS_SU_DEPTH_PLANE_CNTL | 32 | draw | Z_MODE[1:0] enum a6xx_ztest_mode |
| 0x08095 | 0x020254 | GRAS_SU_POLY_OFFSET_SCALE | 32 | draw | value: float |
| 0x08096 | 0x020258 | GRAS_SU_POLY_OFFSET_OFFSET | 32 | draw | value: float |
| 0x08097 | 0x02025c | GRAS_SU_POLY_OFFSET_OFFSET_CLAMP | 32 | draw | value: float |
| 0x08098 | 0x020260 | GRAS_SU_DEPTH_BUFFER_INFO | 32 | draw | DEPTH_FORMAT[2:0] enum a6xx_depth_format; READ_ONLY[3] boolean |
| 0x08099 | 0x020264 | GRAS_SU_CONSERVATIVE_RAS_CNTL | 32 | cmd | CONSERVATIVERASEN[0] boolean; SHIFTAMOUNT[2:1] a6xx_shift_amount; INNERCONSERVATIVERASEN[3] boolean; UNK4[5:4] uint |
| 0x0809a | 0x020268 | GRAS_SU_PATH_RENDERING_CNTL | 32 |  | UNK0[0] boolean; LINELENGTHEN[1] boolean |
| 0x0809b | 0x02026c | GRAS_SU_VS_SIV_CNTL | 32 | draw | WRITES_LAYER[0] boolean; WRITES_VIEW[1] boolean |
| 0x0809c | 0x020270 | GRAS_SU_GS_SIV_CNTL | 32 | draw | WRITES_LAYER[0] boolean; WRITES_VIEW[1] boolean |
| 0x0809d | 0x020274 | GRAS_SU_DS_SIV_CNTL | 32 | draw | WRITES_LAYER[0] boolean; WRITES_VIEW[1] boolean |
| 0x080a0 | 0x020280 | GRAS_SC_CNTL | 32 | draw | SINGLE_PRIM_MODE[4:3] enum a6xx_single_prim_mode; RASTER_MODE[5] enum a6xx_raster_mode; RASTER_DIRECTION[7:6] enum a6xx_raster_direction; SEQUENCED_THREAD_DISTRIBUTION[8] enum a6xx_sequenced_thread_dist; UNK9[9] boolean; ROTATION[11:10] uint; EARLYVIZOUTEN[12] boolean; CCUSINGLECACHELINESIZE[2:0] uint |
| 0x080a1 | 0x020284 | GRAS_SC_BIN_CNTL | 32 | cmd | BINW[5:0] uint (value>>5); BINH[14:8] uint (value>>4); RENDER_MODE[20:18] enum a6xx_render_mode; FORCE_LRZ_WRITE_DIS[21] boolean; LRZ_FEEDBACK_ZMODE_MASK[26:24] enum a6xx_lrz_feedback_mask; FORCE_LRZ_DIS[27] boolean |
| 0x080a2 | 0x020288 | GRAS_SC_RAS_MSAA_CNTL | 32 | draw | SAMPLES[1:0] enum a3xx_msaa_samples; UNK2[2] boolean; UNK3[3] boolean |
| 0x080a3 | 0x02028c | GRAS_SC_DEST_MSAA_CNTL | 32 | draw | SAMPLES[1:0] enum a3xx_msaa_samples; MSAA_DISABLE[2] boolean |
| 0x080a4 | 0x020290 | GRAS_SC_MSAA_SAMPLE_POS_CNTL | 32 | draw | UNK0[0] boolean; LOCATION_ENABLE[1] boolean |
| 0x080a5 | 0x020294 | GRAS_SC_PROGRAMMABLE_MSAA_POS_0 | 32 | draw | SAMPLE_0_X[3:0] fixed (radix 4); SAMPLE_0_Y[7:4] fixed (radix 4); SAMPLE_1_X[11:8] fixed (radix 4); SAMPLE_1_Y[15:12] fixed (radix 4); SAMPLE_2_X[19:16] fixed (radix 4); SAMPLE_2_Y[23:20] fixed (radix 4); SAMPLE_3_X[27:24] fixed (radix 4); SAMPLE_3_Y[31:28] fixed (radix 4) |
| 0x080a6 | 0x020298 | GRAS_SC_PROGRAMMABLE_MSAA_POS_1 | 32 | draw | SAMPLE_0_X[3:0] fixed (radix 4); SAMPLE_0_Y[7:4] fixed (radix 4); SAMPLE_1_X[11:8] fixed (radix 4); SAMPLE_1_Y[15:12] fixed (radix 4); SAMPLE_2_X[19:16] fixed (radix 4); SAMPLE_2_Y[23:20] fixed (radix 4); SAMPLE_3_X[27:24] fixed (radix 4); SAMPLE_3_Y[31:28] fixed (radix 4) |
| 0x080a7 | 0x02029c | GRAS_ROTATION_CNTL | 32 | cmd |  |
| 0x080af | 0x0202bc | GRAS_SC_SCREEN_SCISSOR_CNTL | 32 | cmd | SCISSOR_DISABLE[0] boolean |
| 0x080b0 | 0x0202c0 | GRAS_SC_SCREEN_SCISSOR(0..15)_TL (stride 2) | 32 | draw | X[15:0] uint; Y[31:16] uint |
| 0x080b1 | 0x0202c4 | GRAS_SC_SCREEN_SCISSOR(0..15)_BR (stride 2) | 32 | draw | X[15:0] uint; Y[31:16] uint |
| 0x080d0 | 0x020340 | GRAS_SC_VIEWPORT_SCISSOR(0..15)_TL (stride 2) | 32 | draw | X[15:0] uint; Y[31:16] uint |
| 0x080d1 | 0x020344 | GRAS_SC_VIEWPORT_SCISSOR(0..15)_BR (stride 2) | 32 | draw | X[15:0] uint; Y[31:16] uint |
| 0x080f0 | 0x0203c0 | GRAS_SC_WINDOW_SCISSOR_TL | 32 | draw | X[13:0] uint; Y[29:16] uint |
| 0x080f1 | 0x0203c4 | GRAS_SC_WINDOW_SCISSOR_BR | 32 | draw | X[13:0] uint; Y[29:16] uint |
| 0x080f4 | 0x0203d0 | GRAS_VRS_CONFIG | 32 | draw | PIPELINE_FSR_ENABLE[0] boolean; FRAG_SIZE_X[2:1] uint; FRAG_SIZE_Y[4:3] uint; COMBINER_OP_1[7:5] enum a6xx_fsr_combiner; COMBINER_OP_2[10:8] enum a6xx_fsr_combiner; COMBINER_CLAMP_MODE[12:11] enum a6xx_fsr_combiner_clamp_mode; ATTACHMENT_FSR_ENABLE[13] boolean; PRIMITIVE_FSR_ENABLE[20] boolean; QUALITY_BUFFER_SHIFT_X[15:14] uint; QUALITY_BUFFER_SHIFT_Y[17:16] uint |
| 0x080f5 | 0x0203d4 | GRAS_QUALITY_BUFFER_INFO | 32 | draw | LAYERED[0] boolean; TILE_MODE[2:1] enum a6xx_tile_mode |
| 0x080f6 | 0x0203d8 | GRAS_QUALITY_BUFFER_DIMENSION | 32 | draw | WIDTH[15:0] uint; HEIGHT[31:16] uint |
| 0x080f8 | 0x0203e0 | GRAS_QUALITY_BUFFER_BASE | 64 | draw | value: waddress |
| 0x080fa | 0x0203e8 | GRAS_QUALITY_BUFFER_PITCH | 32 | draw | PITCH[7:0] uint (value>>6); ARRAY_PITCH[28:10] uint (value>>6) |
| 0x08100 | 0x020400 | GRAS_LRZ_CNTL | 32 | draw | ENABLE[0] boolean; LRZ_WRITE[1] boolean; GREATER[2] boolean; Z_WRITE_ENABLE[4] boolean; Z_BOUNDS_ENABLE[5] boolean; DIR[7:6] enum a6xx_lrz_dir_status; DIR_WRITE[8] boolean; Z_FUNC[13:11] enum adreno_compare_func |
| 0x08101 | 0x020404 | GRAS_LRZ_PS_INPUT_CNTL | 32 | draw | SAMPLEID[0] boolean; FRAGCOORDSAMPLEMODE[2:1] enum a6xx_fragcoord_sample_mode |
| 0x08102 | 0x020408 | GRAS_LRZ_MRT_BUFFER_INFO_0 | 32 | draw | COLOR_FORMAT[7:0] enum a6xx_format |
| 0x08103 | 0x02040c | GRAS_LRZ_BUFFER_BASE | 64 | draw | value: waddress |
| 0x08105 | 0x020414 | GRAS_LRZ_BUFFER_PITCH | 32 | draw | PITCH[7:0] uint (value>>6); ARRAY_PITCH[28:10] uint (value>>8) |
| 0x08106 | 0x020418 | GRAS_LRZ_FAST_CLEAR_BUFFER_BASE | 64 | resolve | value: waddress |
| 0x08109 | 0x020424 | GRAS_LRZ_PS_SAMPLEFREQ_CNTL | 32 | draw | PER_SAMP_MODE[0] boolean |
| 0x0810a | 0x020428 | GRAS_LRZ_VIEW_INFO | 32 | cmd | BASE_LAYER[10:0] uint; LAYER_COUNT[26:16] uint; BASE_MIP_LEVEL[31:28] uint |
| 0x0810b | 0x02042c | GRAS_LRZ_CNTL2 | 32 | draw | DISABLE_ON_WRONG_DIR[0] boolean; FC_ENABLE[1] boolean |
| 0x08110 | 0x020440 | GRAS_MODE_CNTL | 32 | cmd |  |
| 0x08111 | 0x020444 | GRAS_LRZ_DEPTH_CLEAR | 32 |  | value: float |
| 0x08113 | 0x02044c | GRAS_LRZ_DEPTH_BUFFER_INFO | 32 | draw | DEPTH_FORMAT[2:0] enum a6xx_depth_format; READ_ONLY[3] boolean |
| 0x08114 | 0x020450 | GRAS_SU_DEPTH_CNTL | 32 | draw | Z_TEST_ENABLE[0] boolean |
| 0x08115 | 0x020454 | GRAS_SU_STENCIL_CNTL | 32 | draw | STENCIL_ENABLE[0] boolean |
| 0x08116 | 0x020458 | GRAS_SU_RENDER_CNTL | 32 | draw | FS_DISABLE[7] boolean |
| 0x08120 | 0x020480 | GRAS_LRZ_QUALITY_LOOKUP_TABLE(0..1) (stride 1) | 32 |  |  |
| 0x08400 | 0x021000 | GRAS_A2D_BLT_CNTL | 32 | blit | ROTATE[2:0] enum a6xx_rotation; OVERWRITEEN[3] boolean; UNK4[6:4] uint; SOLID_COLOR[7] boolean; COLOR_FORMAT[15:8] enum a6xx_format; SCISSOR[16] boolean; UNK17[18:17] uint; IS_SRC_YUV[19] boolean; MASK[23:20] uint; IFMT[26:24] enum adreno_2d_ifmt; FULL_RANGE_YUV[27] boolean; LINEAR_YUV[28] boolean; RASTER_MODE[29] enum a6xx_raster_mode; COPY[30] boolean |
| 0x08401 | 0x021004 | GRAS_A2D_SRC_XMIN | 32 | blit | value: int |
| 0x08402 | 0x021008 | GRAS_A2D_SRC_XMAX | 32 | blit | value: int |
| 0x08403 | 0x02100c | GRAS_A2D_SRC_YMIN | 32 | blit | value: int |
| 0x08404 | 0x021010 | GRAS_A2D_SRC_YMAX | 32 | blit | value: int |
| 0x08405 | 0x021014 | GRAS_A2D_DEST_TL | 32 | blit | X[13:0] uint; Y[29:16] uint |
| 0x08406 | 0x021018 | GRAS_A2D_DEST_BR | 32 | blit | X[13:0] uint; Y[29:16] uint |
| 0x0840a | 0x021028 | GRAS_A2D_SCISSOR_TL | 32 | blit | X[13:0] uint; Y[29:16] uint |
| 0x0840b | 0x02102c | GRAS_A2D_SCISSOR_BR | 32 | blit | X[13:0] uint; Y[29:16] uint |
| 0x08600 | 0x021800 | GRAS_DBG_ECO_CNTL | 32 | init | UNK7[7] boolean; LRZCACHELOCKDIS[11] boolean |
| 0x08602 | 0x021808 | GRAS_NC_MODE_CNTL | 32 |  |  |
| 0x08610 | 0x021840 | GRAS_PERFCTR_TSE_SEL(0..3) (stride 1) | 32 |  |  |
| 0x08614 | 0x021850 | GRAS_PERFCTR_RAS_SEL(0..3) (stride 1) | 32 |  |  |
| 0x08618 | 0x021860 | GRAS_PERFCTR_LRZ_SEL(0..3) (stride 1) | 32 |  |  |

### RB

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x08800 | 0x022000 | RB_CNTL | 32 | cmd | BINW[5:0] uint (value>>5); BINH[14:8] uint (value>>4); RENDER_MODE[20:18] enum a6xx_render_mode; FORCE_LRZ_WRITE_DIS[21] boolean; LRZ_FEEDBACK_ZMODE_MASK[26:24] enum a6xx_lrz_feedback_mask; FORCE_LRZ_DIS[27] boolean |
| 0x08801 | 0x022004 | RB_RENDER_CNTL | 32 | draw | EARLYVIZOUTEN[6] boolean; FS_DISABLE[7] boolean; RASTER_MODE[8] enum a6xx_raster_mode; RASTER_DIRECTION[10:9] enum a6xx_raster_direction; CONSERVATIVERASEN[11] boolean; INNERCONSERVATIVERASEN[12] boolean |
| 0x08802 | 0x022008 | RB_RAS_MSAA_CNTL | 32 | draw | SAMPLES[1:0] enum a3xx_msaa_samples; UNK2[2] boolean; UNK3[3] boolean |
| 0x08803 | 0x02200c | RB_DEST_MSAA_CNTL | 32 | draw | SAMPLES[1:0] enum a3xx_msaa_samples; MSAA_DISABLE[2] boolean |
| 0x08804 | 0x022010 | RB_MSAA_SAMPLE_POS_CNTL | 32 | draw | UNK0[0] boolean; LOCATION_ENABLE[1] boolean |
| 0x08805 | 0x022014 | RB_PROGRAMMABLE_MSAA_POS_0 | 32 | draw | SAMPLE_0_X[3:0] fixed (radix 4); SAMPLE_0_Y[7:4] fixed (radix 4); SAMPLE_1_X[11:8] fixed (radix 4); SAMPLE_1_Y[15:12] fixed (radix 4); SAMPLE_2_X[19:16] fixed (radix 4); SAMPLE_2_Y[23:20] fixed (radix 4); SAMPLE_3_X[27:24] fixed (radix 4); SAMPLE_3_Y[31:28] fixed (radix 4) |
| 0x08806 | 0x022018 | RB_PROGRAMMABLE_MSAA_POS_1 | 32 | draw | SAMPLE_0_X[3:0] fixed (radix 4); SAMPLE_0_Y[7:4] fixed (radix 4); SAMPLE_1_X[11:8] fixed (radix 4); SAMPLE_1_Y[15:12] fixed (radix 4); SAMPLE_2_X[19:16] fixed (radix 4); SAMPLE_2_Y[23:20] fixed (radix 4); SAMPLE_3_X[27:24] fixed (radix 4); SAMPLE_3_Y[31:28] fixed (radix 4) |
| 0x08809 | 0x022024 | RB_INTERP_CNTL | 32 | draw | IJ_PERSP_PIXEL[0] boolean; IJ_PERSP_CENTROID[1] boolean; IJ_PERSP_SAMPLE[2] boolean; IJ_LINEAR_PIXEL[3] boolean; IJ_LINEAR_CENTROID[4] boolean; IJ_LINEAR_SAMPLE[5] boolean; COORD_MASK[9:6] hex; INTERP_EN[10] boolean |
| 0x0880a | 0x022028 | RB_PS_INPUT_CNTL | 32 | draw | SAMPLEMASK[0] boolean; POSTDEPTHCOVERAGE[1] boolean; FACENESS[2] boolean; SAMPLEID[3] boolean; FRAGCOORDSAMPLEMODE[5:4] enum a6xx_fragcoord_sample_mode; CENTERRHW[6] boolean; LINELENGTHEN[7] boolean; FOVEATION[8] boolean |
| 0x0880b | 0x02202c | RB_PS_OUTPUT_CNTL | 32 | draw | DUAL_COLOR_IN_ENABLE[0] boolean; FRAG_WRITES_Z[1] boolean; FRAG_WRITES_SAMPMASK[2] boolean; FRAG_WRITES_STENCILREF[3] boolean |
| 0x0880c | 0x022030 | RB_PS_MRT_CNTL | 32 | draw | MRT[3:0] uint |
| 0x0880d | 0x022034 | RB_PS_OUTPUT_MASK | 32 | draw | RT0[3:0] uint; RT1[7:4] uint; RT2[11:8] uint; RT3[15:12] uint; RT4[19:16] uint; RT5[23:20] uint; RT6[27:24] uint; RT7[31:28] uint |
| 0x0880e | 0x022038 | RB_DITHER_CNTL | 32 | cmd | DITHER_MODE_MRT0[1:0] enum adreno_rb_dither_mode; DITHER_MODE_MRT1[3:2] enum adreno_rb_dither_mode; DITHER_MODE_MRT2[5:4] enum adreno_rb_dither_mode; DITHER_MODE_MRT3[7:6] enum adreno_rb_dither_mode; DITHER_MODE_MRT4[9:8] enum adreno_rb_dither_mode; DITHER_MODE_MRT5[11:10] enum adreno_rb_dither_mode; DITHER_MODE_MRT6[13:12] enum adreno_rb_dither_mode; DITHER_MODE_MRT7[15:14] enum adreno_rb_dither_mode |
| 0x0880f | 0x02203c | RB_SRGB_CNTL | 32 | draw | SRGB_MRT0[0] boolean; SRGB_MRT1[1] boolean; SRGB_MRT2[2] boolean; SRGB_MRT3[3] boolean; SRGB_MRT4[4] boolean; SRGB_MRT5[5] boolean; SRGB_MRT6[6] boolean; SRGB_MRT7[7] boolean |
| 0x08810 | 0x022040 | RB_PS_SAMPLEFREQ_CNTL | 32 | draw | PER_SAMP_MODE[0] boolean |
| 0x08811 | 0x022044 | RB_MODE_CNTL | 32 | cmd |  |
| 0x08812 | 0x022048 | RB_BUFFER_CNTL | 32 | draw | Z_SYSMEM[0] boolean; S_SYSMEM[1] boolean; RT0_SYSMEM[2] boolean; RT1_SYSMEM[3] boolean; RT2_SYSMEM[4] boolean; RT3_SYSMEM[5] boolean; RT4_SYSMEM[6] boolean; RT5_SYSMEM[7] boolean; RT6_SYSMEM[8] boolean; RT7_SYSMEM[9] boolean |
| 0x08818 | 0x022060 | RB_UNKNOWN_8818 | 32 | cmd |  |
| 0x08819 | 0x022064 | RB_UNKNOWN_8819 | 32 | cmd |  |
| 0x0881a | 0x022068 | RB_UNKNOWN_881A | 32 | cmd |  |
| 0x0881b | 0x02206c | RB_UNKNOWN_881B | 32 | cmd |  |
| 0x0881c | 0x022070 | RB_UNKNOWN_881C | 32 | cmd |  |
| 0x0881d | 0x022074 | RB_UNKNOWN_881D | 32 | cmd |  |
| 0x0881e | 0x022078 | RB_UNKNOWN_881E | 32 | cmd |  |
| 0x08820 | 0x022080 | RB_MRT(0..7)_CONTROL (stride 8) | 32 | draw | COLOR_BLEND_EN[0] boolean; ALPHA_BLEND_EN[1] boolean; ROP_ENABLE[2] boolean; ROP_CODE[6:3] enum a3xx_rop_code; COMPONENT_ENABLE[10:7] hex |
| 0x08821 | 0x022084 | RB_MRT(0..7)_BLEND_CONTROL (stride 8) | 32 | draw | RGB_SRC_FACTOR[4:0] enum adreno_rb_blend_factor; RGB_BLEND_OPCODE[7:5] enum a3xx_rb_blend_opcode; RGB_DEST_FACTOR[12:8] enum adreno_rb_blend_factor; ALPHA_SRC_FACTOR[20:16] enum adreno_rb_blend_factor; ALPHA_BLEND_OPCODE[23:21] enum a3xx_rb_blend_opcode; ALPHA_DEST_FACTOR[28:24] enum adreno_rb_blend_factor |
| 0x08822 | 0x022088 | RB_MRT(0..7)_BUF_INFO (stride 8) | 32 | draw | COLOR_FORMAT[7:0] enum a6xx_format; COLOR_TILE_MODE[9:8] enum a6xx_tile_mode; UNK10[10] boolean; LOSSLESSCOMPEN[11] boolean; COLOR_SWAP[14:13] enum a3xx_color_swap; MUTABLEEN[16] boolean |
| 0x08823 | 0x02208c | RB_MRT(0..7)_PITCH (stride 8) | 32 | draw | value: uint (value>>6) |
| 0x08824 | 0x022090 | RB_MRT(0..7)_ARRAY_PITCH (stride 8) | 32 | draw | value: uint (value>>6) |
| 0x08825 | 0x022094 | RB_MRT(0..7)_BASE (stride 8) | 64 | draw | value: waddress |
| 0x08827 | 0x02209c | RB_MRT(0..7)_BASE_GMEM (stride 8) | 32 | draw | (value>>12) |
| 0x08860 | 0x022180 | RB_BLEND_CONSTANT_RED_FP32 | 32 | draw | value: float |
| 0x08861 | 0x022184 | RB_BLEND_CONSTANT_GREEN_FP32 | 32 | draw | value: float |
| 0x08862 | 0x022188 | RB_BLEND_CONSTANT_BLUE_FP32 | 32 | draw | value: float |
| 0x08863 | 0x02218c | RB_BLEND_CONSTANT_ALPHA_FP32 | 32 | draw | value: float |
| 0x08864 | 0x022190 | RB_ALPHA_TEST_CNTL | 32 | cmd | ALPHA_REF[7:0] hex; ALPHA_TEST[8] boolean; ALPHA_TEST_FUNC[11:9] enum adreno_compare_func |
| 0x08865 | 0x022194 | RB_BLEND_CNTL | 32 | draw | BLEND_READS_DEST[7:0] uint; INDEPENDENT_BLEND[8] boolean; DUAL_COLOR_IN_ENABLE[9] boolean; ALPHA_TO_COVERAGE[10] boolean; ALPHA_TO_ONE[11] boolean; SAMPLE_MASK[31:16] uint |
| 0x08870 | 0x0221c0 | RB_DEPTH_PLANE_CNTL | 32 | draw | Z_MODE[1:0] enum a6xx_ztest_mode |
| 0x08871 | 0x0221c4 | RB_DEPTH_CNTL | 32 | draw | Z_TEST_ENABLE[0] boolean; Z_WRITE_ENABLE[1] boolean; ZFUNC[4:2] enum adreno_compare_func; Z_CLAMP_ENABLE[5] boolean; Z_READ_ENABLE[6] boolean; Z_BOUNDS_ENABLE[7] boolean |
| 0x08872 | 0x0221c8 | RB_DEPTH_BUFFER_INFO | 32 | draw | DEPTH_FORMAT[2:0] enum a6xx_depth_format; READ_ONLY[3] boolean; PRT[4:3] uint; TILEMODE[6:5] enum a6xx_tile_mode; LOSSLESSCOMPEN[7] boolean |
| 0x08873 | 0x0221cc | RB_DEPTH_BUFFER_PITCH | 32 | draw | value: uint (value>>6) |
| 0x08874 | 0x0221d0 | RB_DEPTH_BUFFER_ARRAY_PITCH | 32 | draw | value: uint (value>>6) |
| 0x08875 | 0x0221d4 | RB_DEPTH_BUFFER_BASE | 64 | draw | value: waddress |
| 0x08877 | 0x0221dc | RB_DEPTH_GMEM_BASE | 32 | draw | (value>>12) |
| 0x08878 | 0x0221e0 | RB_DEPTH_BOUND_MIN | 32 | draw | value: float |
| 0x08879 | 0x0221e4 | RB_DEPTH_BOUND_MAX | 32 | draw | value: float |
| 0x08880 | 0x022200 | RB_STENCIL_CNTL | 32 | draw | STENCIL_ENABLE[0] boolean; STENCIL_ENABLE_BF[1] boolean; STENCIL_READ[2] boolean; FUNC[10:8] enum adreno_compare_func; FAIL[13:11] enum adreno_stencil_op; ZPASS[16:14] enum adreno_stencil_op; ZFAIL[19:17] enum adreno_stencil_op; FUNC_BF[22:20] enum adreno_compare_func; FAIL_BF[25:23] enum adreno_stencil_op; ZPASS_BF[28:26] enum adreno_stencil_op; ZFAIL_BF[31:29] enum adreno_stencil_op |
| 0x08881 | 0x022204 | RB_STENCIL_BUFFER_INFO | 32 | draw | SEPARATE_STENCIL[0] boolean; UNK1[1] boolean; TILEMODE[3:2] enum a6xx_tile_mode |
| 0x08882 | 0x022208 | RB_STENCIL_BUFFER_PITCH | 32 | draw | value: uint (value>>6) |
| 0x08883 | 0x02220c | RB_STENCIL_BUFFER_ARRAY_PITCH | 32 | draw | value: uint (value>>6) |
| 0x08884 | 0x022210 | RB_STENCIL_BUFFER_BASE | 64 | draw | value: waddress |
| 0x08886 | 0x022218 | RB_STENCIL_GMEM_BASE | 32 | draw | (value>>12) |
| 0x08887 | 0x02221c | RB_STENCIL_REF_CNTL | 32 | draw | REF[7:0] uint; BFREF[15:8] uint |
| 0x08888 | 0x022220 | RB_STENCIL_MASK | 32 | draw | MASK[7:0] uint; BFMASK[15:8] uint |
| 0x08889 | 0x022224 | RB_STENCIL_WRITE_MASK | 32 | draw | WRMASK[7:0] uint; BFWRMASK[15:8] uint |
| 0x08890 | 0x022240 | RB_WINDOW_OFFSET | 32 | cmd | X[13:0] uint; Y[29:16] uint |
| 0x08891 | 0x022244 | RB_SAMPLE_COUNTER_CNTL | 32 | cmd | DISABLE[0] boolean; COPY[1] boolean |
| 0x08898 | 0x022260 | RB_LRZ_CNTL | 32 | draw | ENABLE[0] boolean |
| 0x08899 | 0x022264 | RB_LRZ_CNTL2 | 32 | cmd | ENABLE_BIDIRECTIONAL_LRZ[0] boolean |
| 0x088c0 | 0x022300 | RB_VIEWPORT_ZCLAMP_MIN | 32 | draw | value: float |
| 0x088c1 | 0x022304 | RB_VIEWPORT_ZCLAMP_MAX | 32 | draw | value: float |
| 0x088d0 | 0x022340 | RB_RESOLVE_CNTL_0 | 32 | resolve | YUV_PLANE_ID[1:0] uint |
| 0x088d1 | 0x022344 | RB_RESOLVE_CNTL_1 | 32 | resolve | X[13:0] uint; Y[29:16] uint |
| 0x088d2 | 0x022348 | RB_RESOLVE_CNTL_2 | 32 | resolve | X[13:0] uint; Y[29:16] uint |
| 0x088d3 | 0x02234c | RB_RESOLVE_CNTL_3 | 32 | resolve | BINW[5:0] uint (value>>5); BINH[14:8] uint (value>>4) |
| 0x088d4 | 0x022350 | RB_RESOLVE_WINDOW_OFFSET | 32 | resolve | X[13:0] uint; Y[29:16] uint |
| 0x088d5 | 0x022354 | RB_RESOLVE_GMEM_BUFFER_INFO | 32 | resolve | SAMPLES[4:3] enum a3xx_msaa_samples |
| 0x088d6 | 0x022358 | RB_RESOLVE_GMEM_BUFFER_BASE | 32 | resolve | (value>>12) |
| 0x088d7 | 0x02235c | RB_RESOLVE_SYSTEM_BUFFER_INFO | 32 | resolve | TILE_MODE[1:0] enum a6xx_tile_mode; FLAGS[2] boolean; SAMPLES[4:3] enum a3xx_msaa_samples; COLOR_SWAP[6:5] enum a3xx_color_swap; COLOR_FORMAT[14:7] enum a6xx_format; UNK15[15] boolean; MUTABLEEN[16] boolean |
| 0x088d8 | 0x022360 | RB_RESOLVE_SYSTEM_BUFFER_BASE | 64 | resolve | value: waddress |
| 0x088da | 0x022368 | RB_RESOLVE_SYSTEM_BUFFER_PITCH | 32 | resolve | value: uint (value>>6) |
| 0x088db | 0x02236c | RB_RESOLVE_SYSTEM_BUFFER_ARRAY_PITCH | 32 | resolve | value: uint (value>>6) |
| 0x088dc | 0x022370 | RB_RESOLVE_SYSTEM_FLAG_BUFFER_BASE | 64 | resolve | value: waddress |
| 0x088de | 0x022378 | RB_RESOLVE_SYSTEM_FLAG_BUFFER_PITCH | 32 | resolve | PITCH[10:0] uint (value>>6); ARRAY_PITCH[28:11] uint (value>>7) |
| 0x088df | 0x02237c | RB_RESOLVE_CLEAR_COLOR_DW0 | 32 | resolve |  |
| 0x088e0 | 0x022380 | RB_RESOLVE_CLEAR_COLOR_DW1 | 32 | resolve |  |
| 0x088e1 | 0x022384 | RB_RESOLVE_CLEAR_COLOR_DW2 | 32 | resolve |  |
| 0x088e2 | 0x022388 | RB_RESOLVE_CLEAR_COLOR_DW3 | 32 | resolve |  |
| 0x088e3 | 0x02238c | RB_RESOLVE_OPERATION | 32 | resolve | TYPE[1:0] enum a6xx_blit_event_type; SAMPLE_0[2] boolean; DEPTH[3] boolean; CLEAR_MASK[7:4] uint; LAST[9:8] uint; BUFFER_ID[15:12] uint |
| 0x088e4 | 0x022390 | RB_CLEAR_TARGET | 32 | resolve | CLEAR_MODE[0] enum a7xx_blit_clear_mode |
| 0x088e5 | 0x022394 | RB_CCU_CACHE_CNTL | 32 | cmd | DEPTH_OFFSET_HI[0] hex; COLOR_OFFSET_HI[2] hex; DEPTH_CACHE_SIZE[11:10] enum a6xx_ccu_cache_size; DEPTH_OFFSET[20:12] hex (value>>12); COLOR_CACHE_SIZE[22:21] enum a6xx_ccu_cache_size; COLOR_OFFSET[31:23] hex (value>>12) |
| 0x088f4 | 0x0223d0 | RB_VRS_CONFIG | 32 | draw | UNK2[2] boolean; PIPELINE_FSR_ENABLE[4] boolean; ATTACHMENT_FSR_ENABLE[5] boolean; PRIMITIVE_FSR_ENABLE[18] boolean |
| 0x088f5 | 0x0223d4 | RB_BIN_FOVEAT | 32 | cmd | BINSCALEEN[6] boolean |
| 0x08900 | 0x022400 | RB_DEPTH_FLAG_BUFFER_BASE | 64 | draw | value: waddress |
| 0x08902 | 0x022408 | RB_DEPTH_FLAG_BUFFER_PITCH | 32 | draw | PITCH[6:0] uint (value>>6); UNK8[10:8] uint; ARRAY_PITCH[27:11] uint (value>>7) |
| 0x08903 | 0x02240c | RB_COLOR_FLAG_BUFFER(0..7)_ADDR (stride 3) | 64 | draw | value: waddress |
| 0x08905 | 0x022414 | RB_COLOR_FLAG_BUFFER(0..7)_PITCH (stride 3) | 32 | draw | PITCH[10:0] uint (value>>6); ARRAY_PITCH[28:11] uint (value>>7) |
| 0x08927 | 0x02249c | RB_SAMPLE_COUNTER_BASE | 64 | cmd | value: waddress |
| 0x08c00 | 0x023000 | RB_A2D_BLT_CNTL | 32 | blit | ROTATE[2:0] enum a6xx_rotation; OVERWRITEEN[3] boolean; UNK4[6:4] uint; SOLID_COLOR[7] boolean; COLOR_FORMAT[15:8] enum a6xx_format; SCISSOR[16] boolean; UNK17[18:17] uint; IS_SRC_YUV[19] boolean; MASK[23:20] uint; IFMT[26:24] enum adreno_2d_ifmt; FULL_RANGE_YUV[27] boolean; LINEAR_YUV[28] boolean; RASTER_MODE[29] enum a6xx_raster_mode; COPY[30] boolean |
| 0x08c01 | 0x023004 | RB_A2D_PIXEL_CNTL | 32 | blit | PIXEL_OP[1:0] enum a6xx_a2d_pixel_op; COLOR_SRC_FACTOR[10:6] enum adreno_rb_blend_factor; COLOR_BLEND_OP[13:11] enum a3xx_rb_blend_opcode; COLOR_DST_FACTOR[18:14] enum adreno_rb_blend_factor; ALPHA_SRC_FACTOR[23:19] enum adreno_rb_blend_factor; ALPHA_BLEND_OP[26:24] enum a3xx_rb_blend_opcode; ALPHA_DST_FACTOR[31:27] enum adreno_rb_blend_factor |
| 0x08c17 | 0x02305c | RB_A2D_DEST_BUFFER_INFO | 32 | blit | COLOR_FORMAT[7:0] enum a6xx_format; TILE_MODE[9:8] enum a6xx_tile_mode; COLOR_SWAP[11:10] enum a3xx_color_swap; FLAGS[12] boolean; SRGB[13] boolean; SAMPLES[15:14] enum a3xx_msaa_samples; MUTABLEEN[17] boolean |
| 0x08c18 | 0x023060 | RB_A2D_DEST_BUFFER_BASE | 64 | blit | value: waddress |
| 0x08c1a | 0x023068 | RB_A2D_DEST_BUFFER_PITCH | 32 | blit | value: uint (value>>6) |
| 0x08c1b | 0x02306c | RB_A2D_DEST_BUFFER_BASE_1 | 64 | blit | value: waddress |
| 0x08c1d | 0x023074 | RB_A2D_DEST_BUFFER_PITCH_1 | 32 | blit | value: uint (value>>6) |
| 0x08c1e | 0x023078 | RB_A2D_DEST_BUFFER_BASE_2 | 64 | blit | value: waddress |
| 0x08c20 | 0x023080 | RB_A2D_DEST_FLAG_BUFFER_BASE | 64 | blit | value: waddress |
| 0x08c22 | 0x023088 | RB_A2D_DEST_FLAG_BUFFER_PITCH | 32 | blit | PITCH[10:0] uint (value>>6); ARRAY_PITCH[28:11] uint (value>>7) |
| 0x08c23 | 0x02308c | RB_A2D_DEST_FLAG_BUFFER_BASE_1 | 64 | blit | value: waddress |
| 0x08c25 | 0x023094 | RB_A2D_DEST_FLAG_BUFFER_PITCH_1 | 32 | blit | value: uint (value>>6) |
| 0x08c2c | 0x0230b0 | RB_A2D_CLEAR_COLOR_DW0 | 32 | blit |  |
| 0x08c2d | 0x0230b4 | RB_A2D_CLEAR_COLOR_DW1 | 32 | blit |  |
| 0x08c2e | 0x0230b8 | RB_A2D_CLEAR_COLOR_DW2 | 32 | blit |  |
| 0x08c2f | 0x0230bc | RB_A2D_CLEAR_COLOR_DW3 | 32 | blit |  |
| 0x08c34 | 0x0230d0 | RB_A2D_DEST_BUFFER_ARRAY_PITCH | 32 | blit |  |
| 0x08e01 | 0x023804 | RB_RBP_CNTL | 32 | cmd |  |
| 0x08e04 | 0x023810 | RB_DBG_ECO_CNTL | 32 | cmd |  |
| 0x08e06 | 0x023818 | RB_CCU_DBG_ECO_CNTL | 32 | cmd |  |
| 0x08e07 | 0x02381c | RB_CCU_CNTL | 32 | cmd | GMEM_FAST_CLEAR_DISABLE[0] boolean; CONCURRENT_RESOLVE_MODE[3:2] enum a7xx_concurrent_resolve_mode; CONCURRENT_UNRESOLVE_MODE[6:5] enum a7xx_concurrent_unresolve_mode |
| 0x08e08 | 0x023820 | RB_NC_MODE_CNTL | 32 |  | MODE[0] boolean; LOWER_BIT[2:1] uint; MIN_ACCESS_LENGTH[3] boolean; AMSBC[4] boolean; UPPER_BIT[10] uint; RGB565_PREDICATOR[11] boolean; UNK12[13:12] uint |
| 0x08e09 | 0x023824 | RB_UNKNOWN_8E09 | 32 | cmd |  |
| 0x08e10 | 0x023840 | RB_PERFCTR_RB_SEL(0..7) (stride 1) | 32 |  |  |
| 0x08e18 | 0x023860 | RB_PERFCTR_CCU_SEL(0..4) (stride 1) | 32 |  |  |
| 0x08e28 | 0x0238a0 | RB_CMP_DBG_ECO_CNTL | 32 |  |  |
| 0x08e2c | 0x0238b0 | RB_PERFCTR_CMP_SEL(0..3) (stride 1) | 32 |  |  |
| 0x08e30 | 0x0238c0 | RB_PERFCTR_UFC_SEL(0..5) (stride 1) | 32 |  |  |
| 0x08e3b | 0x0238ec | RB_SUB_BLOCK_SEL_CNTL_HOST | 32 |  |  |
| 0x08e3d | 0x0238f4 | RB_SUB_BLOCK_SEL_CNTL_CD | 32 |  |  |
| 0x08e50 | 0x023940 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE | 32 |  | value: boolean |
| 0x08e51 | 0x023944 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ADDR | 32 |  | value: waddress |
| 0x08e79 | 0x0239e4 | RB_UNKNOWN_8E79 | 32 | init |  |

### VPC

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x09101 | 0x024404 | VPC_VS_CLIP_CULL_CNTL | 32 | draw | CLIP_MASK[7:0] uint; CLIP_DIST_03_LOC[15:8] uint; CLIP_DIST_47_LOC[23:16] uint |
| 0x09102 | 0x024408 | VPC_GS_CLIP_CULL_CNTL | 32 | draw | CLIP_MASK[7:0] uint; CLIP_DIST_03_LOC[15:8] uint; CLIP_DIST_47_LOC[23:16] uint |
| 0x09103 | 0x02440c | VPC_DS_CLIP_CULL_CNTL | 32 | draw | CLIP_MASK[7:0] uint; CLIP_DIST_03_LOC[15:8] uint; CLIP_DIST_47_LOC[23:16] uint |
| 0x09104 | 0x024410 | VPC_VS_SIV_CNTL | 32 | draw | LAYERLOC[7:0] uint; VIEWLOC[15:8] uint; SHADINGRATELOC[23:16] uint |
| 0x09105 | 0x024414 | VPC_GS_SIV_CNTL | 32 | draw | LAYERLOC[7:0] uint; VIEWLOC[15:8] uint; SHADINGRATELOC[23:16] uint |
| 0x09106 | 0x024418 | VPC_DS_SIV_CNTL | 32 | draw | LAYERLOC[7:0] uint; VIEWLOC[15:8] uint; SHADINGRATELOC[23:16] uint |
| 0x09107 | 0x02441c | VPC_RAST_STREAM_CNTL | 32 | draw | STREAM[1:0] uint; DISCARD[2] boolean |
| 0x09108 | 0x024420 | VPC_RAST_CNTL | 32 | draw | MODE[1:0] enum a6xx_polygon_mode |
| 0x09109 | 0x024424 | VPC_PC_CNTL | 32 | draw | PRIMITIVE_RESTART[0] boolean; PROVOKING_VTX_LAST[1] boolean; D3D_VERTEX_ORDERING[2] boolean; UNK3[3] boolean |
| 0x0910a | 0x024428 | VPC_GS_PARAM_0 | 32 | draw | GS_VERTICES_OUT[7:0] uint; GS_INVOCATIONS[14:10] uint; LINELENGTHEN[15] boolean; GS_OUTPUT[17:16] enum a6xx_tess_output; UNK18[18] boolean |
| 0x0910b | 0x02442c | VPC_STEREO_RENDERING_VIEWMASK | 32 | draw | value: hex |
| 0x0910c | 0x024430 | VPC_STEREO_RENDERING_CNTL | 32 | draw | ENABLE[0] boolean; DISABLEMULTIPOS[1] boolean; VIEWS[6:2] uint |
| 0x09200 | 0x024800 | VPC_VARYING_INTERP_MODE(0..7)_MODE (stride 1) | 32 | draw |  |
| 0x09208 | 0x024820 | VPC_VARYING_REPLACE_MODE(0..7)_MODE (stride 1) | 32 | draw |  |
| 0x09212 | 0x024848 | VPC_VARYING_LM_TRANSFER_CNTL(0..3)_DISABLE (stride 1) | 32 | draw |  |
| 0x09216 | 0x024858 | VPC_SO_MAPPING_WPTR | 32 | draw | ADDR[7:0] hex; RESET[16] boolean |
| 0x09217 | 0x02485c | VPC_SO_MAPPING_PORT | 32 | draw | A_BUF[1:0] uint; A_OFF[10:2] uint (value>>2); A_EN[11] boolean; B_BUF[13:12] uint; B_OFF[22:14] uint (value>>2); B_EN[23] boolean |
| 0x09218 | 0x024860 | VPC_SO_QUERY_BASE | 64 | cmd | value: waddress |
| 0x0921a | 0x024868 | VPC_SO(0..3)_BUFFER_BASE (stride 7) | 64 | cmd | value: waddress |
| 0x0921c | 0x024870 | VPC_SO(0..3)_BUFFER_SIZE (stride 7) | 32 | cmd | (value>>2) |
| 0x0921d | 0x024874 | VPC_SO(0..3)_BUFFER_STRIDE (stride 7) | 32 | cmd | (value>>2) |
| 0x0921e | 0x024878 | VPC_SO(0..3)_BUFFER_OFFSET (stride 7) | 32 | cmd | (value>>2) |
| 0x0921f | 0x02487c | VPC_SO(0..3)_FLUSH_BASE (stride 7) | 64 | cmd | value: waddress |
| 0x09236 | 0x0248d8 | VPC_REPLACE_MODE_CNTL | 32 | cmd | INVERT[0] boolean |
| 0x09237 | 0x0248dc | VPC_PA_CNTL | 32 | cmd | NUMTOTALPAVAR[7:0] uint; STARTVARYID4PA[15:8] uint; VPCPAFETCHEN[16] boolean |
| 0x0923b | 0x0248ec | VPC_PA_BUFFER_STRIDE | 32 | cmd | value: uint |
| 0x09300 | 0x024c00 | VPC_ROTATION_CNTL | 32 | cmd |  |
| 0x09301 | 0x024c04 | VPC_VS_CNTL | 32 | draw | STRIDE_IN_VPC[7:0] uint; POSITIONLOC[15:8] uint; PSIZELOC[23:16] uint; EXTRAPOS[27:24] uint |
| 0x09302 | 0x024c08 | VPC_GS_CNTL | 32 | draw | STRIDE_IN_VPC[7:0] uint; POSITIONLOC[15:8] uint; PSIZELOC[23:16] uint; EXTRAPOS[27:24] uint |
| 0x09303 | 0x024c0c | VPC_DS_CNTL | 32 | draw | STRIDE_IN_VPC[7:0] uint; POSITIONLOC[15:8] uint; PSIZELOC[23:16] uint; EXTRAPOS[27:24] uint |
| 0x09304 | 0x024c10 | VPC_PS_CNTL | 32 | draw | NUMNONPOSVAR[7:0] uint; PRIMIDLOC[15:8] uint; VARYING[16] boolean; VIEWIDLOC[31:24] uint |
| 0x09305 | 0x024c14 | VPC_SO_CNTL | 32 | draw | BUF0_STREAM[2:0] uint; BUF1_STREAM[5:3] uint; BUF2_STREAM[8:6] uint; BUF3_STREAM[11:9] uint; STREAM_ENABLE[18:15] hex |
| 0x09306 | 0x024c18 | VPC_SO_OVERRIDE | 32 | draw | DISABLE[0] boolean |
| 0x09307 | 0x024c1c | VPC_PS_RAST_CNTL | 32 | draw | MODE[1:0] enum a6xx_polygon_mode |
| 0x09308 | 0x024c20 | VPC_ATTR_BUF_GMEM_SIZE | 32 | cmd | value: uint |
| 0x09309 | 0x024c24 | VPC_ATTR_BUF_GMEM_BASE | 32 | cmd | value: hex |
| 0x0930a | 0x024c28 | VPC_MESH_CNTL | 32 | draw | MESHSHADEREN[0] boolean; VIEW[1] boolean; LAYER[2] boolean; SHADINGRATE[3] boolean |
| 0x09311 | 0x024c44 | VPC_VS_CLIP_CULL_CNTL_V2 | 32 | draw | CLIP_MASK[7:0] uint; CLIP_DIST_03_LOC[15:8] uint; CLIP_DIST_47_LOC[23:16] uint |
| 0x09312 | 0x024c48 | VPC_GS_CLIP_CULL_CNTL_V2 | 32 | draw | CLIP_MASK[7:0] uint; CLIP_DIST_03_LOC[15:8] uint; CLIP_DIST_47_LOC[23:16] uint |
| 0x09313 | 0x024c4c | VPC_DS_CLIP_CULL_CNTL_V2 | 32 | draw | CLIP_MASK[7:0] uint; CLIP_DIST_03_LOC[15:8] uint; CLIP_DIST_47_LOC[23:16] uint |
| 0x09314 | 0x024c50 | VPC_VS_SIV_CNTL_V2 | 32 | draw | LAYERLOC[7:0] uint; VIEWLOC[15:8] uint; SHADINGRATELOC[23:16] uint |
| 0x09315 | 0x024c54 | VPC_GS_SIV_CNTL_V2 | 32 | draw | LAYERLOC[7:0] uint; VIEWLOC[15:8] uint; SHADINGRATELOC[23:16] uint |
| 0x09316 | 0x024c58 | VPC_DS_SIV_CNTL_V2 | 32 | draw | LAYERLOC[7:0] uint; VIEWLOC[15:8] uint; SHADINGRATELOC[23:16] uint |
| 0x09317 | 0x024c5c | VPC_RAST_STREAM_CNTL_V2 | 32 | draw | STREAM[1:0] uint; DISCARD[2] boolean |
| 0x09600 | 0x025800 | VPC_DBG_ECO_CNTL | 32 | cmd |  |
| 0x09602 | 0x025808 | VPC_LB_MODE_CNTL | 32 | init |  |
| 0x09603 | 0x02580c | VPC_STATUS | 32 |  |  |
| 0x0960a | 0x025828 | VPC_FLATSHADE_MODE_CNTL | 32 |  |  |
| 0x0960b | 0x02582c | VPC_PERFCTR_VPC_SEL(0..11) (stride 1) | 32 |  |  |
| 0x09634 | 0x0258d0 | VPC_CONTEXT_SWITCH_SO_SAVE_ADDR | 64 |  | value: waddress |

### PC

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x09800 | 0x026000 | PC_HS_PARAM_0 | 32 | draw | value: uint |
| 0x09801 | 0x026004 | PC_HS_PARAM_1 | 32 | draw | SIZE[10:0] uint; UNK13[13] boolean |
| 0x09802 | 0x026008 | PC_DS_PARAM | 32 | draw | SPACING[1:0] enum a6xx_tess_spacing; OUTPUT[3:2] enum a6xx_tess_output |
| 0x09803 | 0x02600c | PC_RESTART_INDEX | 32 | draw | value: uint |
| 0x09804 | 0x026010 | PC_MODE_CNTL | 32 | draw | COUNT1[4:0] uint; UNK5[5] boolean; UNK7[7] boolean; COUNT2[13:8] uint |
| 0x09806 | 0x026018 | PC_PS_CNTL | 32 | draw | PRIMITIVEIDEN[0] boolean |
| 0x09807 | 0x02601c | PC_DGEN_SO_OVERRIDE | 32 | draw | DISABLE[0] boolean |
| 0x09808 | 0x026020 | PC_DGEN_SO_CNTL | 32 | draw | STREAM_ENABLE[18:15] hex |
| 0x09809 | 0x026024 | PC_DGEN_RAST_CNTL | 32 | draw | MODE[1:0] enum a6xx_polygon_mode |
| 0x0980a | 0x026028 | PC_DGEN_SU_CONSERVATIVE_RAS_CNTL | 32 |  | CONSERVATIVERASEN[0] boolean |
| 0x09810 | 0x026040 | PC_TESS_BASE | 64 | cmd | value: waddress |
| 0x09840 | 0x026100 | PC_DRAW_INITIATOR | 32 |  | STATE_ID[7:0] uint |
| 0x09841 | 0x026104 | PC_KERNEL_INITIATOR | 32 |  | STATE_ID[7:0] uint |
| 0x09842 | 0x026108 | PC_EVENT_INITIATOR | 32 |  | STATE_ID[23:16] uint; EVENT[6:0] enum vgt_event_type |
| 0x09880 | 0x026200 | PC_MARKER | 32 |  |  |
| 0x09884 | 0x026210 | PC_HS_PATCH_SIZE | 32 | cmd |  |
| 0x09885 | 0x026214 | PC_HS_BUFFER_SIZE | 32 | cmd |  |
| 0x09886 | 0x026218 | PC_TF_BUFFER_SIZE | 32 | cmd |  |
| 0x09b00 | 0x026c00 | PC_CNTL | 32 | draw | PRIMITIVE_RESTART[0] boolean; PROVOKING_VTX_LAST[1] boolean; D3D_VERTEX_ORDERING[2] boolean; UNK3[3] boolean |
| 0x09b01 | 0x026c04 | PC_VS_CNTL | 32 | draw | STRIDE_IN_VPC[7:0] uint; PSIZE[8] boolean; LAYER[9] boolean; VIEW[10] boolean; PRIMITIVE_ID[11] boolean; CLIP_MASK[23:16] uint; SHADINGRATE[24] boolean |
| 0x09b02 | 0x026c08 | PC_GS_CNTL | 32 | draw | STRIDE_IN_VPC[7:0] uint; PSIZE[8] boolean; LAYER[9] boolean; VIEW[10] boolean; PRIMITIVE_ID[11] boolean; CLIP_MASK[23:16] uint; SHADINGRATE[24] boolean |
| 0x09b03 | 0x026c0c | PC_HS_CNTL | 32 | draw | STRIDE_IN_VPC[7:0] uint; PSIZE[8] boolean; LAYER[9] boolean; VIEW[10] boolean; PRIMITIVE_ID[11] boolean; CLIP_MASK[23:16] uint; SHADINGRATE[24] boolean |
| 0x09b04 | 0x026c10 | PC_DS_CNTL | 32 | draw | STRIDE_IN_VPC[7:0] uint; PSIZE[8] boolean; LAYER[9] boolean; VIEW[10] boolean; PRIMITIVE_ID[11] boolean; CLIP_MASK[23:16] uint; SHADINGRATE[24] boolean |
| 0x09b05 | 0x026c14 | PC_GS_PARAM_0 | 32 | draw | GS_VERTICES_OUT[7:0] uint; GS_INVOCATIONS[14:10] uint; LINELENGTHEN[15] boolean; GS_OUTPUT[17:16] enum a6xx_tess_output; UNK18[18] boolean |
| 0x09b07 | 0x026c1c | PC_STEREO_RENDERING_CNTL | 32 | draw | ENABLE[0] boolean; DISABLEMULTIPOS[1] boolean; VIEWS[6:2] uint |
| 0x09b08 | 0x026c20 | PC_STEREO_RENDERING_VIEWMASK | 32 | draw | value: hex |
| 0x09b09 | 0x026c24 | PC_ATTR_BUF_GMEM_SIZE | 32 | cmd | value: uint |
| 0x09b0a | 0x026c28 | PC_PA_CNTL | 32 | cmd | MESH_PRIMIDEN[0] boolean |
| 0x09c00 | 0x027000 | PC_2D_EVENT_CMD | 32 |  | EVENT[6:0] enum vgt_event_type; STATE_ID[15:8] uint |
| 0x09e00 | 0x027800 | PC_DBG_ECO_CNTL | 32 |  |  |
| 0x09e04 | 0x027810 | PC_DMA_BASE | 64 |  | value: address |
| 0x09e06 | 0x027818 | PC_DMA_OFFSET | 32 |  | value: uint |
| 0x09e07 | 0x02781c | PC_DMA_SIZE | 32 |  | value: uint |
| 0x09e0a | 0x027828 | PC_AUTO_VERTEX_STRIDE | 32 |  | value: uint |
| 0x09e0b | 0x02782c | PC_DRAWCALL_CNTL | 32 |  | PRIM_TYPE[5:0] enum pc_di_primtype; SOURCE_SELECT[7:6] enum pc_di_src_sel; VIS_CULL[9:8] enum pc_di_vis_cull_mode; INDEX_SIZE[11:10] enum a4xx_index_size; PATCH_TYPE[13:12] enum a6xx_patch_type; GS_ENABLE[16] boolean; TESS_ENABLE[17] boolean |
| 0x09e0c | 0x027830 | PC_DRAWCALL_INSTANCE_NUM | 32 |  | value: uint |
| 0x09e0d | 0x027834 | PC_DRAWCALL_SIZE | 32 |  | value: uint |
| 0x09e11 | 0x027844 | PC_VIS_STREAM_CNTL | 32 |  | UNK0[15:0] uint; VSC_SIZE[21:16] uint; VSC_N[26:22] uint |
| 0x09e12 | 0x027848 | PC_PVIS_STREAM_BIN_BASE | 64 |  | value: waddress |
| 0x09e14 | 0x027850 | PC_DVIS_STREAM_BIN_BASE | 64 |  | value: waddress |
| 0x09e1c | 0x027870 | PC_DRAWCALL_CNTL_OVERRIDE | 32 |  | OVERRIDE[0] boolean |
| 0x09e24 | 0x027890 | PC_UNKNOWN_9E24 | 32 | init |  |
| 0x09e42 | 0x027908 | PC_PERFCTR_PC_SEL(0..15) (stride 1) | 32 |  |  |
| 0x09e72 | 0x0279c8 | PC_CONTEXT_SWITCH_GFX_PREEMPTION_MODE | 32 | init |  |

### VFD

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x0a000 | 0x028000 | VFD_CNTL_0 | 32 | draw | FETCH_CNT[5:0] uint; DECODE_CNT[13:8] uint |
| 0x0a001 | 0x028004 | VFD_CNTL_1 | 32 | draw | REGID4VTX[7:0] a3xx_regid; REGID4INST[15:8] a3xx_regid; REGID4PRIMID[23:16] a3xx_regid; REGID4VIEWID[31:24] a3xx_regid |
| 0x0a002 | 0x028008 | VFD_CNTL_2 | 32 | draw | REGID_HSRELPATCHID[7:0] a3xx_regid; REGID_INVOCATIONID[15:8] a3xx_regid |
| 0x0a003 | 0x02800c | VFD_CNTL_3 | 32 | draw | REGID_DSPRIMID[7:0] a3xx_regid; REGID_DSRELPATCHID[15:8] a3xx_regid; REGID_TESSX[23:16] a3xx_regid; REGID_TESSY[31:24] a3xx_regid |
| 0x0a004 | 0x028010 | VFD_CNTL_4 | 32 | draw | REGID_DSVIEWID[7:0] a3xx_regid |
| 0x0a005 | 0x028014 | VFD_CNTL_5 | 32 | draw | REGID_GSHEADER[7:0] a3xx_regid; REGID_GSVIEWID[15:8] a3xx_regid |
| 0x0a006 | 0x028018 | VFD_CNTL_6 | 32 | draw | PRIMID4PSEN[0] boolean |
| 0x0a007 | 0x02801c | VFD_RENDER_MODE | 32 | cmd | RENDER_MODE[2:0] enum a6xx_render_mode |
| 0x0a008 | 0x028020 | VFD_STEREO_RENDERING_CNTL | 32 | draw | ENABLE[0] boolean; DISABLEMULTIPOS[1] boolean; VIEWS[6:2] uint |
| 0x0a009 | 0x028024 | VFD_MODE_CNTL | 32 | cmd | VERTEX[0] boolean; INSTANCE[1] boolean |
| 0x0a00e | 0x028038 | VFD_INDEX_OFFSET | 32 | draw |  |
| 0x0a00f | 0x02803c | VFD_INSTANCE_START_OFFSET | 32 | draw |  |
| 0x0a010 | 0x028040 | VFD_VERTEX_BUFFER(0..31)_BASE (stride 4) | 64 | draw | value: address |
| 0x0a012 | 0x028048 | VFD_VERTEX_BUFFER(0..31)_SIZE (stride 4) | 32 | draw | value: uint |
| 0x0a013 | 0x02804c | VFD_VERTEX_BUFFER(0..31)_STRIDE (stride 4) | 32 | draw | value: uint |
| 0x0a090 | 0x028240 | VFD_FETCH_INSTR(0..31)_INSTR (stride 2) | 32 | draw | IDX[4:0] uint; OFFSET[16:5] uint; INSTANCED[17] boolean; FORMAT[27:20] enum a6xx_format; SWAP[29:28] enum a3xx_color_swap; UNK30[30] boolean; FLOAT[31] boolean |
| 0x0a091 | 0x028244 | VFD_FETCH_INSTR(0..31)_STEP_RATE (stride 2) | 32 | draw | value: uint |
| 0x0a0d0 | 0x028340 | VFD_DEST_CNTL(0..31)_INSTR (stride 1) | 32 | draw | WRITEMASK[3:0] hex; REGID[11:4] a3xx_regid |
| 0x0a600 | 0x029800 | VFD_DBG_ECO_CNTL | 32 | init |  |
| 0x0a610 | 0x029840 | VFD_PERFCTR_VFD_SEL(0..15) (stride 1) | 32 |  |  |

### TPL1

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x0b180 | 0x02c600 | TPL1_CS_BORDER_COLOR_BASE | 64 | cmd | value: address |
| 0x0b182 | 0x02c608 | TPL1_PS_ROTATION_CNTL | 32 | cmd |  |
| 0x0b183 | 0x02c60c | TPL1_PS_SWIZZLE_CNTL | 32 | cmd |  |
| 0x0b2c0 | 0x02cb00 | TPL1_A2D_SRC_TEXTURE_INFO | 32 | blit | COLOR_FORMAT[7:0] enum a6xx_format; TILE_MODE[9:8] enum a6xx_tile_mode; COLOR_SWAP[11:10] enum a3xx_color_swap; FLAGS[12] boolean; SRGB[13] boolean; SAMPLES[15:14] enum a3xx_msaa_samples; FILTER[16] boolean; UNK17[17] boolean; SAMPLES_AVERAGE[18] boolean; UNK19[19] boolean; UNK20[20] boolean; UNK21[21] boolean; UNK22[22] boolean; UNK23[26:23] uint; UNK28[28] boolean; MUTABLEEN[29] boolean |
| 0x0b2c1 | 0x02cb04 | TPL1_A2D_SRC_TEXTURE_SIZE | 32 | blit | WIDTH[14:0] uint; HEIGHT[29:15] uint |
| 0x0b2c2 | 0x02cb08 | TPL1_A2D_SRC_TEXTURE_BASE | 64 | blit | value: address |
| 0x0b2c4 | 0x02cb10 | TPL1_A2D_SRC_TEXTURE_PITCH | 32 | blit | PITCH[23:3] uint |
| 0x0b2c5 | 0x02cb14 | TPL1_A2D_SRC_TEXTURE_BASE_1 | 64 | blit | value: address |
| 0x0b2c7 | 0x02cb1c | TPL1_A2D_SRC_TEXTURE_PITCH_1 | 32 | blit | value: uint (value>>6) |
| 0x0b2c8 | 0x02cb20 | TPL1_A2D_SRC_TEXTURE_BASE_2 | 64 | blit | value: address |
| 0x0b2ca | 0x02cb28 | TPL1_A2D_SRC_TEXTURE_FLAG_BASE | 64 | blit | value: address |
| 0x0b2cc | 0x02cb30 | TPL1_A2D_SRC_TEXTURE_FLAG_PITCH | 32 | blit | value: uint (value>>6) |
| 0x0b2d1 | 0x02cb44 | TPL1_A2D_WINDOW_OFFSET | 32 | cmd | X[13:0] uint; Y[29:16] uint |
| 0x0b2d2 | 0x02cb48 | TPL1_A2D_BLT_CNTL | 32 | blit | RAW_COPY[0] boolean; TYPE[31:29] enum a6xx_tex_type; START_OFFSET_TEXELS[21:16] uint |
| 0x0b300 | 0x02cc00 | TPL1_RAS_MSAA_CNTL | 32 | draw | SAMPLES[1:0] enum a3xx_msaa_samples; UNK2[3:2] uint |
| 0x0b301 | 0x02cc04 | TPL1_DEST_MSAA_CNTL | 32 | draw | SAMPLES[1:0] enum a3xx_msaa_samples; MSAA_DISABLE[2] boolean |
| 0x0b302 | 0x02cc08 | TPL1_GFX_BORDER_COLOR_BASE | 64 | cmd | value: address |
| 0x0b304 | 0x02cc10 | TPL1_MSAA_SAMPLE_POS_CNTL | 32 | draw | UNK0[0] boolean; LOCATION_ENABLE[1] boolean |
| 0x0b305 | 0x02cc14 | TPL1_PROGRAMMABLE_MSAA_POS_0 | 32 | draw | SAMPLE_0_X[3:0] fixed (radix 4); SAMPLE_0_Y[7:4] fixed (radix 4); SAMPLE_1_X[11:8] fixed (radix 4); SAMPLE_1_Y[15:12] fixed (radix 4); SAMPLE_2_X[19:16] fixed (radix 4); SAMPLE_2_Y[23:20] fixed (radix 4); SAMPLE_3_X[27:24] fixed (radix 4); SAMPLE_3_Y[31:28] fixed (radix 4) |
| 0x0b306 | 0x02cc18 | TPL1_PROGRAMMABLE_MSAA_POS_1 | 32 | draw | SAMPLE_0_X[3:0] fixed (radix 4); SAMPLE_0_Y[7:4] fixed (radix 4); SAMPLE_1_X[11:8] fixed (radix 4); SAMPLE_1_Y[15:12] fixed (radix 4); SAMPLE_2_X[19:16] fixed (radix 4); SAMPLE_2_Y[23:20] fixed (radix 4); SAMPLE_3_X[27:24] fixed (radix 4); SAMPLE_3_Y[31:28] fixed (radix 4) |
| 0x0b307 | 0x02cc1c | TPL1_WINDOW_OFFSET | 32 | cmd | X[13:0] uint; Y[29:16] uint |
| 0x0b309 | 0x02cc24 | TPL1_MODE_CNTL | 32 | cmd | ISAMMODE[1:0] enum a6xx_isam_mode; TEXCOORDROUNDMODE[2] enum a6xx_coord_round; ARRAYCOORDROUNDMODE[4:3] enum a6xx_coord_round; NEARESTMIPSNAP[5] enum a6xx_nearest_mode; SAMPLEREPLICATE[6] boolean; DESTDATATYPEOVERRIDE[7] boolean; PACK_SAMP_REDUCED_PRECISION[8] boolean |
| 0x0b600 | 0x02d800 | TPL1_DBG_ECO_CNTL | 32 | init | LINEAR_MIPMAP_FALLBACK_IN_BLOCKS[25] boolean |
| 0x0b602 | 0x02d808 | TPL1_DBG_ECO_CNTL1 | 32 | init | TP_UBWC_FLAG_HINT[18] boolean |
| 0x0b604 | 0x02d810 | TPL1_NC_MODE_CNTL | 32 |  | MODE[0] boolean; LOWER_BIT[2:1] uint; MIN_ACCESS_LENGTH[3] boolean; UPPER_BIT[4] uint; UNK6[7:6] uint |
| 0x0b608 | 0x02d820 | TPL1_BICUBIC_WEIGHTS_TABLE(0..4) (stride 1) | 32 | cmd |  |
| 0x0b610 | 0x02d840 | TPL1_PERFCTR_TP_SEL(0..17) (stride 1) | 32 |  |  |

### HLSQ

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x0b820 | 0x02e080 | HLSQ_LOAD_STATE_GEOM_CMD | 32 |  |  |
| 0x0b821 | 0x02e084 | HLSQ_LOAD_STATE_GEOM_EXT_SRC_ADDR | 64 |  | value: address |
| 0x0b823 | 0x02e08c | HLSQ_LOAD_STATE_GEOM_DATA | 32 |  |  |
| 0x0b9a0 | 0x02e680 | HLSQ_LOAD_STATE_FRAG_CMD | 32 |  |  |
| 0x0b9a1 | 0x02e684 | HLSQ_LOAD_STATE_FRAG_EXT_SRC_ADDR | 64 |  | value: address |
| 0x0b9a3 | 0x02e68c | HLSQ_LOAD_STATE_FRAG_DATA | 32 |  |  |
| 0x0bd80 | 0x02f600 | HLSQ_2D_EVENT_CMD | 32 |  | STATE_ID[15:8] uint; EVENT[6:0] enum vgt_event_type |
| 0x0be08 | 0x02f820 | HLSQ_UNKNOWN_BE08 | 32 |  |  |
| 0x0be10 | 0x02f840 | HLSQ_PERFCTR_HLSQ_SEL(0..5) (stride 1) | 32 |  |  |
| 0x0c800 | 0x032000 | HLSQ_DBG_AHB_READ_APERTURE | 32 |  |  |
| 0x0d000 | 0x034000 | HLSQ_DBG_READ_SEL | 32 |  |  |

## GMU registers (offsets from the GPU base, window "gmu")

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x1a880 | 0x06a200 | GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL | 32 |  |  |
| 0x1a881 | 0x06a204 | GMU_GX_SPTPRAC_POWER_CONTROL | 32 |  |  |
| 0x1b400 | 0x06d000 | GMU_CM3_ITCM_START | 32 |  |  |
| 0x1c400 | 0x071000 | GMU_CM3_DTCM_START | 32 |  |  |
| 0x1cbf0 | 0x072fc0 | GMU_NMI_CONTROL_STATUS | 32 |  |  |
| 0x1cbf8 | 0x072fe0 | GMU_BOOT_SLUMBER_OPTION | 32 |  |  |
| 0x1cbf9 | 0x072fe4 | GMU_GX_VOTE_IDX | 32 |  |  |
| 0x1cbfa | 0x072fe8 | GMU_MX_VOTE_IDX | 32 |  |  |
| 0x1cbfc | 0x072ff0 | GMU_DCVS_ACK_OPTION | 32 |  |  |
| 0x1cbfd | 0x072ff4 | GMU_DCVS_PERF_SETTING | 32 |  |  |
| 0x1cbfe | 0x072ff8 | GMU_DCVS_BW_SETTING | 32 |  |  |
| 0x1cbff | 0x072ffc | GMU_DCVS_RETURN | 32 |  |  |
| 0x1d3f8 | 0x074fe0 | GMU_CORE_FW_VERSION | 32 |  | MAJOR[31:28] uint; MINOR[27:16] uint; STEP[15:0] uint |
| 0x1f400 | 0x07d000 | GMU_ICACHE_CONFIG | 32 |  |  |
| 0x1f401 | 0x07d004 | GMU_DCACHE_CONFIG | 32 |  |  |
| 0x1f40f | 0x07d03c | GMU_SYS_BUS_CONFIG | 32 |  |  |
| 0x1f50b | 0x07d42c | GMU_MRC_GBIF_QOS_CTRL | 32 |  |  |
| 0x1f800 | 0x07e000 | GMU_CM3_SYSRESET | 32 |  |  |
| 0x1f801 | 0x07e004 | GMU_CM3_BOOT_CONFIG | 32 |  |  |
| 0x1f81a | 0x07e068 | GMU_CM3_FW_BUSY | 32 |  |  |
| 0x1f81c | 0x07e070 | GMU_CM3_FW_INIT_RESULT | 32 |  |  |
| 0x1f82d | 0x07e0b4 | GMU_CM3_CFG | 32 |  |  |
| 0x1f840 | 0x07e100 | GMU_CX_GMU_POWER_COUNTER_ENABLE | 32 |  |  |
| 0x1f841 | 0x07e104 | GMU_CX_GMU_POWER_COUNTER_SELECT_0 | 32 |  |  |
| 0x1f842 | 0x07e108 | GMU_CX_GMU_POWER_COUNTER_SELECT_1 | 32 |  |  |
| 0x1f844 | 0x07e110 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L | 32 |  |  |
| 0x1f845 | 0x07e114 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H | 32 |  |  |
| 0x1f846 | 0x07e118 | GMU_CX_GMU_POWER_COUNTER_XOCLK_1_L | 32 |  |  |
| 0x1f847 | 0x07e11c | GMU_CX_GMU_POWER_COUNTER_XOCLK_1_H | 32 |  |  |
| 0x1f848 | 0x07e120 | GMU_CX_GMU_POWER_COUNTER_XOCLK_2_L | 32 |  |  |
| 0x1f849 | 0x07e124 | GMU_CX_GMU_POWER_COUNTER_XOCLK_2_H | 32 |  |  |
| 0x1f84a | 0x07e128 | GMU_CX_GMU_POWER_COUNTER_XOCLK_3_L | 32 |  |  |
| 0x1f84b | 0x07e12c | GMU_CX_GMU_POWER_COUNTER_XOCLK_3_H | 32 |  |  |
| 0x1f84c | 0x07e130 | GMU_CX_GMU_POWER_COUNTER_XOCLK_4_L | 32 |  |  |
| 0x1f84d | 0x07e134 | GMU_CX_GMU_POWER_COUNTER_XOCLK_4_H | 32 |  |  |
| 0x1f84e | 0x07e138 | GMU_CX_GMU_POWER_COUNTER_XOCLK_5_L | 32 |  |  |
| 0x1f84f | 0x07e13c | GMU_CX_GMU_POWER_COUNTER_XOCLK_5_H | 32 |  |  |
| 0x1f880 | 0x07e200 | GMU_CX_AO_COUNTER_L | 32 |  |  |
| 0x1f881 | 0x07e204 | GMU_CX_AO_COUNTER_H | 32 |  |  |
| 0x1f888 | 0x07e220 | GMU_ALWAYS_ON_COUNTER_L | 32 |  |  |
| 0x1f889 | 0x07e224 | GMU_ALWAYS_ON_COUNTER_H | 32 |  |  |
| 0x1f8c0 | 0x07e300 | GMU_PWR_COL_INTER_FRAME_CTRL | 32 |  | IFPC_ENABLE[0] boolean; HM_POWER_COLLAPSE_ENABLE[1] boolean; SPTPRAC_POWER_CONTROL_ENABLE[2] boolean; NUM_PASS_SKIPS[13:10] uint; MIN_PASS_LENGTH[31:14] uint |
| 0x1f8c1 | 0x07e304 | GMU_PWR_COL_INTER_FRAME_HYST | 32 |  |  |
| 0x1f8c2 | 0x07e308 | GMU_PWR_COL_SPTPRAC_HYST | 32 |  |  |
| 0x1f8c3 | 0x07e30c | GMU_GMU_PWR_COL_KEEPALIVE | 32 |  |  |
| 0x1f8c4 | 0x07e310 | GMU_PWR_COL_PREEMPT_KEEPALIVE | 32 |  |  |
| 0x1f8d0 | 0x07e340 | GMU_SPTPRAC_PWR_CLK_STATUS | 32 |  | GX_HM_GDSC_POWER_OFF[0] boolean; GX_HM_CLK_OFF[1] boolean |
| 0x1f8e4 | 0x07e390 | GMU_GPU_NAP_CTRL | 32 |  | HW_NAP_ENABLE[0] boolean; SID[8:4] uint |
| 0x1f8e8 | 0x07e3a0 | GMU_RPMH_CTRL | 32 |  | RPMH_INTERFACE_ENABLE[0] boolean; LLC_VOTE_ENABLE[4] boolean; DDR_VOTE_ENABLE[8] boolean; MX_VOTE_ENABLE[9] boolean; CX_VOTE_ENABLE[10] boolean; GFX_VOTE_ENABLE[11] boolean; DDR_MIN_VOTE_ENABLE[12] boolean; MX_MIN_VOTE_ENABLE[13] boolean; CX_MIN_VOTE_ENABLE[14] boolean; GFX_MIN_VOTE_ENABLE[15] boolean |
| 0x1f8e9 | 0x07e3a4 | GMU_RPMH_HYST_CTRL | 32 |  |  |
| 0x1f900 | 0x07e400 | GPU_GMU_CX_GMU_PWR_COL_CP_MSG | 32 |  |  |
| 0x1f901 | 0x07e404 | GPU_GMU_CX_GMU_PWR_COL_CP_RESP | 32 |  |  |
| 0x1f94d | 0x07e534 | GPU_GMU_CX_GMU_PWR_THRESHOLD | 32 |  |  |
| 0x1f957 | 0x07e55c | GMU_LLM_GLM_SLEEP_CTRL | 32 |  |  |
| 0x1f958 | 0x07e560 | GMU_LLM_GLM_SLEEP_STATUS | 32 |  |  |
| 0x1f95d | 0x07e574 | GMU_ISENSE_CTRL | 32 |  |  |
| 0x1f95d | 0x07e574 | GPU_GMU_CX_GMU_ISENSE_CTRL | 32 |  |  |
| 0x1f980 | 0x07e600 | GMU_HFI_CTRL_STATUS | 32 |  |  |
| 0x1f981 | 0x07e604 | GMU_HFI_VERSION_INFO | 32 |  |  |
| 0x1f982 | 0x07e608 | GMU_HFI_SFR_ADDR | 32 |  |  |
| 0x1f983 | 0x07e60c | GMU_HFI_MMAP_ADDR | 32 |  |  |
| 0x1f984 | 0x07e610 | GMU_HFI_QTBL_INFO | 32 |  |  |
| 0x1f985 | 0x07e614 | GMU_HFI_QTBL_ADDR | 32 |  |  |
| 0x1f986 | 0x07e618 | GMU_HFI_CTRL_INIT | 32 |  |  |
| 0x1f990 | 0x07e640 | GMU_GMU2HOST_INTR_SET | 32 |  |  |
| 0x1f991 | 0x07e644 | GMU_GMU2HOST_INTR_CLR | 32 |  |  |
| 0x1f992 | 0x07e648 | GMU_GMU2HOST_INTR_INFO | 32 |  | MSGQ[0] boolean; CM3_FAULT[23] boolean |
| 0x1f993 | 0x07e64c | GMU_GMU2HOST_INTR_MASK | 32 |  |  |
| 0x1f994 | 0x07e650 | GMU_HOST2GMU_INTR_SET | 32 |  |  |
| 0x1f995 | 0x07e654 | GMU_HOST2GMU_INTR_CLR | 32 |  |  |
| 0x1f996 | 0x07e658 | GMU_HOST2GMU_INTR_RAW_INFO | 32 |  |  |
| 0x1f997 | 0x07e65c | GMU_HOST2GMU_INTR_EN_0 | 32 |  |  |
| 0x1f998 | 0x07e660 | GMU_HOST2GMU_INTR_EN_1 | 32 |  |  |
| 0x1f999 | 0x07e664 | GMU_HOST2GMU_INTR_EN_2 | 32 |  |  |
| 0x1f99a | 0x07e668 | GMU_HOST2GMU_INTR_EN_3 | 32 |  |  |
| 0x1f99b | 0x07e66c | GMU_HOST2GMU_INTR_INFO_0 | 32 |  |  |
| 0x1f99c | 0x07e670 | GMU_HOST2GMU_INTR_INFO_1 | 32 |  |  |
| 0x1f99d | 0x07e674 | GMU_HOST2GMU_INTR_INFO_2 | 32 |  |  |
| 0x1f99e | 0x07e678 | GMU_HOST2GMU_INTR_INFO_3 | 32 |  |  |
| 0x1f9c5 | 0x07e714 | GMU_GENERAL_0 | 32 |  |  |
| 0x1f9c6 | 0x07e718 | GMU_GENERAL_1 | 32 |  |  |
| 0x1f9cb | 0x07e72c | GMU_GENERAL_6 | 32 |  |  |
| 0x1f9cc | 0x07e730 | GMU_GENERAL_7 | 32 |  |  |
| 0x1f9cd | 0x07e734 | GMU_GENERAL_8 | 32 |  |  |
| 0x1f9ce | 0x07e738 | GMU_GENERAL_9 | 32 |  |  |
| 0x1f9cf | 0x07e73c | GMU_GENERAL_10 | 32 |  |  |
| 0x1f9f0 | 0x07e7c0 | GMU_BOOT_KMD_LM_HANDSHAKE | 32 |  |  |
| 0x22d58 | 0x08b560 | GPU_CS_AMP_CALIBRATION_CONTROL2 | 32 |  |  |
| 0x22d78 | 0x08b5e0 | GPU_CS_AMP_CALIBRATION_CONTROL3 | 32 |  |  |
| 0x22d80 | 0x08b600 | GPU_CS_A_SENSOR_CTRL_0 | 32 |  |  |
| 0x2301a | 0x08c068 | GPU_CS_SENSOR_GENERAL_STATUS | 32 |  |  |
| 0x2301a | 0x08c068 | GPU_CS_SENSOR_GENERAL_STATUS | 32 |  |  |
| 0x2301d | 0x08c074 | GPU_CS_AMP_CALIBRATION_STATUS1_0 | 32 |  |  |
| 0x2301f | 0x08c07c | GPU_CS_AMP_CALIBRATION_STATUS1_2 | 32 |  |  |
| 0x23021 | 0x08c084 | GPU_CS_AMP_CALIBRATION_STATUS1_4 | 32 |  |  |
| 0x23120 | 0x08c480 | GPU_CS_ENABLE_REG | 32 |  |  |
| 0x23157 | 0x08c55c | GPU_CS_AMP_CALIBRATION_CONTROL1 | 32 |  |  |
| 0x23165 | 0x08c594 | GPU_CS_AMP_CALIBRATION_DONE | 32 |  |  |
| 0x23165 | 0x08c594 | GPU_CS_AMP_CALIBRATION_DONE | 32 |  |  |
| 0x2316d | 0x08c5b4 | GPU_CS_AMP_PERIOD_CTRL | 32 |  |  |
| 0x23b03 | 0x08ec0c | GMU_AO_INTERRUPT_EN | 32 |  |  |
| 0x23b04 | 0x08ec10 | GMU_AO_HOST_INTERRUPT_CLR | 32 |  |  |
| 0x23b05 | 0x08ec14 | GMU_AO_HOST_INTERRUPT_STATUS | 32 |  | WDOG_BITE[0] boolean; RSCC_COMP[1] boolean; VDROOP[2] boolean; FENCE_ERR[3] boolean; DBD_WAKEUP[4] boolean; HOST_AHB_BUS_ERROR[5] boolean |
| 0x23b06 | 0x08ec18 | GMU_AO_HOST_INTERRUPT_MASK | 32 |  |  |
| 0x23b07 | 0x08ec1c | GMU_RSCC_CONTROL_REQ | 32 |  |  |
| 0x23b08 | 0x08ec20 | GMU_RSCC_CONTROL_ACK | 32 |  |  |
| 0x23b09 | 0x08ec24 | GPU_GMU_AO_GMU_CGC_MODE_CNTL | 32 |  |  |
| 0x23b0a | 0x08ec28 | GPU_GMU_AO_GMU_CGC_DELAY_CNTL | 32 |  |  |
| 0x23b0b | 0x08ec2c | GPU_GMU_AO_GMU_CGC_HYST_CNTL | 32 |  |  |
| 0x23b0c | 0x08ec30 | GPU_GMU_AO_GPU_CX_BUSY_STATUS | 32 |  | GPUBUSYIGNAHB[23] boolean |
| 0x23b0d | 0x08ec34 | GPU_GMU_AO_GPU_CX_BUSY_STATUS2 | 32 |  |  |
| 0x23b0e | 0x08ec38 | GPU_GMU_AO_GPU_CX_BUSY_MASK | 32 |  |  |
| 0x23b10 | 0x08ec40 | GMU_AO_AHB_FENCE_CTRL | 32 |  |  |
| 0x23b11 | 0x08ec44 | GMU_AHB_FENCE_RANGE_0 | 32 |  |  |
| 0x23b12 | 0x08ec48 | GMU_AHB_FENCE_RANGE_1 | 32 |  |  |
| 0x23b13 | 0x08ec4c | GMU_AHB_FENCE_STATUS | 32 |  |  |
| 0x23b14 | 0x08ec50 | GMU_AHB_FENCE_STATUS_CLR | 32 |  |  |
| 0x23b15 | 0x08ec54 | GMU_RBBM_INT_UNMASKED_STATUS | 32 |  |  |
| 0x23b16 | 0x08ec58 | GMU_AO_SPARE_CNTL | 32 |  |  |
| 0x24403 | 0x09100c | GPU_CC_GX_GDSCR | 32 |  |  |
| 0x24542 | 0x091508 | GPU_CC_GX_DOMAIN_MISC | 32 |  |  |
| 0x26801 | 0x09a004 | GPU_CPR_FSM_CTL | 32 |  |  |
| 0x422da | 0x108b68 | GPU_CS_A_SENSOR_CTRL_2 | 32 |  |  |

## RSCC registers (window "rscc")

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x0004 | 0x00010 | GPU_RSCC_RSC_STATUS0_DRV0 | 32 |  |  |
| 0x0008 | 0x00020 | RSCC_PDC_SEQ_START_ADDR | 32 |  |  |
| 0x0009 | 0x00024 | RSCC_PDC_MATCH_VALUE_LO | 32 |  |  |
| 0x000a | 0x00028 | RSCC_PDC_MATCH_VALUE_HI | 32 |  |  |
| 0x000b | 0x0002c | RSCC_PDC_SLAVE_ID_DRV0 | 32 |  |  |
| 0x000d | 0x00034 | RSCC_HIDDEN_TCS_CMD0_ADDR | 32 |  |  |
| 0x000e | 0x00038 | RSCC_HIDDEN_TCS_CMD0_DATA | 32 |  |  |
| 0x0082 | 0x00208 | RSCC_TIMESTAMP_UNIT0_TIMESTAMP_L_DRV0 | 32 |  |  |
| 0x0083 | 0x0020c | RSCC_TIMESTAMP_UNIT0_TIMESTAMP_H_DRV0 | 32 |  |  |
| 0x0089 | 0x00224 | RSCC_TIMESTAMP_UNIT1_EN_DRV0 | 32 |  |  |
| 0x008c | 0x00230 | RSCC_TIMESTAMP_UNIT1_OUTPUT_DRV0 | 32 |  |  |
| 0x0100 | 0x00400 | RSCC_OVERRIDE_START_ADDR | 32 |  |  |
| 0x0101 | 0x00404 | RSCC_SEQ_BUSY_DRV0 | 32 |  |  |
| 0x0154 | 0x00550 | RSCC_SEQ_MEM_0_DRV0_A740 | 32 |  |  |
| 0x0180 | 0x00600 | RSCC_SEQ_MEM_0_DRV0 | 32 |  |  |
| 0x0346 | 0x00d18 | RSCC_TCS0_DRV0_STATUS | 32 |  |  |
| 0x03ee | 0x00fb8 | RSCC_TCS1_DRV0_STATUS | 32 |  |  |
| 0x0496 | 0x01258 | RSCC_TCS2_DRV0_STATUS | 32 |  |  |
| 0x053e | 0x014f8 | RSCC_TCS3_DRV0_STATUS | 32 |  |  |
| 0x05e6 | 0x01798 | RSCC_TCS4_DRV0_STATUS | 32 |  |  |
| 0x068e | 0x01a38 | RSCC_TCS5_DRV0_STATUS | 32 |  |  |
| 0x0736 | 0x01cd8 | RSCC_TCS6_DRV0_STATUS | 32 |  |  |
| 0x07de | 0x01f78 | RSCC_TCS7_DRV0_STATUS | 32 |  |  |
| 0x0886 | 0x02218 | RSCC_TCS8_DRV0_STATUS | 32 |  |  |
| 0x092e | 0x024b8 | RSCC_TCS9_DRV0_STATUS | 32 |  |  |

## GPU PDC registers (window "gmu_pdc"; on A7xx only ENABLE_PDC and SEQ_START_ADDR are written)

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x1140 | 0x04500 | GPU_ENABLE_PDC | 32 |  |  |
| 0x1148 | 0x04520 | GPU_SEQ_START_ADDR | 32 |  |  |
| 0x1540 | 0x05500 | GPU_TCS0_CONTROL | 32 |  |  |
| 0x1541 | 0x05504 | GPU_TCS0_CMD_ENABLE_BANK | 32 |  |  |
| 0x1542 | 0x05508 | GPU_TCS0_CMD_WAIT_FOR_CMPL_BANK | 32 |  |  |
| 0x1543 | 0x0550c | GPU_TCS0_CMD0_MSGID | 32 |  |  |
| 0x1544 | 0x05510 | GPU_TCS0_CMD0_ADDR | 32 |  |  |
| 0x1545 | 0x05514 | GPU_TCS0_CMD0_DATA | 32 |  |  |
| 0x1572 | 0x055c8 | GPU_TCS1_CONTROL | 32 |  |  |
| 0x1573 | 0x055cc | GPU_TCS1_CMD_ENABLE_BANK | 32 |  |  |
| 0x1574 | 0x055d0 | GPU_TCS1_CMD_WAIT_FOR_CMPL_BANK | 32 |  |  |
| 0x1575 | 0x055d4 | GPU_TCS1_CMD0_MSGID | 32 |  |  |
| 0x1576 | 0x055d8 | GPU_TCS1_CMD0_ADDR | 32 |  |  |
| 0x1577 | 0x055dc | GPU_TCS1_CMD0_DATA | 32 |  |  |
| 0x15a4 | 0x05690 | GPU_TCS2_CONTROL | 32 |  |  |
| 0x15a5 | 0x05694 | GPU_TCS2_CMD_ENABLE_BANK | 32 |  |  |
| 0x15a6 | 0x05698 | GPU_TCS2_CMD_WAIT_FOR_CMPL_BANK | 32 |  |  |
| 0x15a7 | 0x0569c | GPU_TCS2_CMD0_MSGID | 32 |  |  |
| 0x15a8 | 0x056a0 | GPU_TCS2_CMD0_ADDR | 32 |  |  |
| 0x15a9 | 0x056a4 | GPU_TCS2_CMD0_DATA | 32 |  |  |
| 0x15d6 | 0x05758 | GPU_TCS3_CONTROL | 32 |  |  |
| 0x15d7 | 0x0575c | GPU_TCS3_CMD_ENABLE_BANK | 32 |  |  |
| 0x15d8 | 0x05760 | GPU_TCS3_CMD_WAIT_FOR_CMPL_BANK | 32 |  |  |
| 0x15d9 | 0x05764 | GPU_TCS3_CMD0_MSGID | 32 |  |  |
| 0x15da | 0x05768 | GPU_TCS3_CMD0_ADDR | 32 |  |  |
| 0x15db | 0x0576c | GPU_TCS3_CMD0_DATA | 32 |  |  |

## PDC sequencer memory

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x0000 | 0x00000 | MEM_0 | 32 |  |  |

## CX debug controller (window "cx_dbgc")

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x0000 | 0x00000 | CFG_DBGBUS_SEL_A | 32 |  | PING_INDEX[7:0] uint; PING_BLK_SEL[15:8] uint |
| 0x0001 | 0x00004 | CFG_DBGBUS_SEL_B | 32 |  |  |
| 0x0002 | 0x00008 | CFG_DBGBUS_SEL_C | 32 |  |  |
| 0x0003 | 0x0000c | CFG_DBGBUS_SEL_D | 32 |  |  |
| 0x0004 | 0x00010 | CFG_DBGBUS_CNTLT | 32 |  | TRACEEN[5:0] uint; GRANU[14:12] uint; SEGT[31:28] uint |
| 0x0005 | 0x00014 | CFG_DBGBUS_CNTLM | 32 |  | ENABLE[27:24] uint |
| 0x0006 | 0x00018 | CFG_DBGBUS_OPL | 32 |  |  |
| 0x0008 | 0x00020 | CFG_DBGBUS_IVTL_0 | 32 |  |  |
| 0x0009 | 0x00024 | CFG_DBGBUS_IVTL_1 | 32 |  |  |
| 0x000a | 0x00028 | CFG_DBGBUS_IVTL_2 | 32 |  |  |
| 0x000b | 0x0002c | CFG_DBGBUS_IVTL_3 | 32 |  |  |
| 0x000c | 0x00030 | CFG_DBGBUS_MASKL_0 | 32 |  |  |
| 0x000d | 0x00034 | CFG_DBGBUS_MASKL_1 | 32 |  |  |
| 0x000e | 0x00038 | CFG_DBGBUS_MASKL_2 | 32 |  |  |
| 0x000f | 0x0003c | CFG_DBGBUS_MASKL_3 | 32 |  |  |
| 0x0010 | 0x00040 | CFG_DBGBUS_BYTEL_0 | 32 |  | BYTEL0[3:0] uint; BYTEL1[7:4] uint; BYTEL2[11:8] uint; BYTEL3[15:12] uint; BYTEL4[19:16] uint; BYTEL5[23:20] uint; BYTEL6[27:24] uint; BYTEL7[31:28] uint |
| 0x0011 | 0x00044 | CFG_DBGBUS_BYTEL_1 | 32 |  | BYTEL8[3:0] uint; BYTEL9[7:4] uint; BYTEL10[11:8] uint; BYTEL11[15:12] uint; BYTEL12[19:16] uint; BYTEL13[23:20] uint; BYTEL14[27:24] uint; BYTEL15[31:28] uint |
| 0x001e | 0x00078 | CFG_DBGBUS_IDX | 32 |  |  |
| 0x0026 | 0x00098 | CFG_DBGBUS_OVER | 32 |  |  |
| 0x002f | 0x000bc | CFG_DBGBUS_TRACE_BUF1 | 32 |  |  |
| 0x0030 | 0x000c0 | CFG_DBGBUS_TRACE_BUF2 | 32 |  |  |
| 0x0031 | 0x000c4 | CFG_DBGBUS_TRACE_BUF3 | 32 |  |  |

## CX debug controller, A7XX field layout

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x0000 | 0x00000 | CFG_DBGBUS_SEL_A | 32 |  | PING_INDEX[7:0] uint; PING_BLK_SEL[24:16] uint |

## CX MISC block (window "cx_mem")

| Offset | Byte offset | Register | Width | Usage | Fields |
|---|---|---|---|---|---|
| 0x0001 | 0x00004 | SYSTEM_CACHE_CNTL_0 | 32 |  |  |
| 0x0002 | 0x00008 | SYSTEM_CACHE_CNTL_1 | 32 |  |  |
| 0x0039 | 0x000e4 | CX_MISC_TCM_RET_CNTL | 32 |  |  |
| 0x0400 | 0x01000 | CX_MISC_SW_FUSE_VALUE | 32 |  | FASTBLEND[0] boolean; LPAC[1] boolean; RAYTRACING[2] boolean |

## Enumerations

### adreno_pipe

| Value | Name |
|---|---|
| 0 | PIPE_NONE |
| 1 | PIPE_BR |
| 2 | PIPE_BV |
| 3 | PIPE_LPAC |
| 4 | PIPE_AQE0 |
| 5 | PIPE_AQE1 |
| 6 | PIPE_DDE_BR |
| 7 | PIPE_DDE_BV |

### a7xx_cluster

| Value | Name |
|---|---|
| 0 | A7XX_CLUSTER_NONE |
| 1 | A7XX_CLUSTER_FE |
| 2 | A7XX_CLUSTER_SP_VS |
| 3 | A7XX_CLUSTER_PC_VS |
| 4 | A7XX_CLUSTER_GRAS |
| 5 | A7XX_CLUSTER_SP_PS |
| 6 | A7XX_CLUSTER_VPC_PS |
| 7 | A7XX_CLUSTER_PS |

### a5xx_line_mode

| Value | Name |
|---|---|
| 0x0 | BRESENHAM |
| 0x1 | RECTANGULAR |

### a6xx_ztest_mode

| Value | Name |
|---|---|
| 0x0 | A6XX_EARLY_Z |
| 0x1 | A6XX_LATE_Z |
| 0x2 | A6XX_EARLY_Z_LATE_Z |
| 0x3 | A6XX_INVALID_ZTEST |

### a6xx_depth_format

| Value | Name |
|---|---|
| 0 | DEPTH6_NONE |
| 1 | DEPTH6_16 |
| 2 | DEPTH6_24_8 |
| 4 | DEPTH6_32 |

### a6xx_single_prim_mode

| Value | Name |
|---|---|
| 0x0 | NO_FLUSH |
| 0x1 | FLUSH_PER_OVERLAP_AND_OVERWRITE |
| 0x3 | FLUSH_PER_OVERLAP |

### a6xx_raster_mode

| Value | Name |
|---|---|
| 0x0 | TYPE_TILED |
| 0x1 | TYPE_WRITER |

### a6xx_raster_direction

| Value | Name |
|---|---|
| 0x0 | LR_TB |
| 0x1 | RL_TB |
| 0x2 | LR_BT |
| 0x3 | RB_BT |

### a6xx_sequenced_thread_dist

| Value | Name |
|---|---|
| 0x0 | DIST_SCREEN_COORD |
| 0x1 | DIST_ALL_TO_RB0 |

### a6xx_render_mode

| Value | Name |
|---|---|
| 0x0 | RENDERING_PASS |
| 0x1 | BINNING_PASS |

### a6xx_lrz_feedback_mask

| Value | Name |
|---|---|
| 0x0 | LRZ_FEEDBACK_NONE |
| 0x1 | LRZ_FEEDBACK_EARLY_Z |
| 0x2 | LRZ_FEEDBACK_EARLY_Z_LATE_Z |
| 0x3 | LRZ_FEEDBACK_EARLY_Z_OR_EARLY_Z_LATE_Z |
| 0x4 | LRZ_FEEDBACK_LATE_Z |

### a3xx_msaa_samples

| Value | Name |
|---|---|
| 0 | MSAA_ONE |
| 1 | MSAA_TWO |
| 2 | MSAA_FOUR |
| 3 | MSAA_EIGHT |

### a6xx_fsr_combiner

| Value | Name |
|---|---|
| 0 | FSR_COMBINER_OP_KEEP |
| 1 | FSR_COMBINER_OP_REPLACE |
| 2 | FSR_COMBINER_OP_MIN |
| 3 | FSR_COMBINER_OP_MAX |
| 4 | FSR_COMBINER_OP_MUL |

### a6xx_fsr_combiner_clamp_mode

| Value | Name |
|---|---|
| 0 | FSR_COMBINER_CLAMP_4x4 |
| 1 | FSR_COMBINER_CLAMP_2x2 |
| 2 | FSR_COMBINER_CLAMP_16_SAMP |

### a6xx_tile_mode

| Value | Name |
|---|---|
| 0 | TILE6_LINEAR |
| 2 | TILE6_2 |
| 3 | TILE6_3 |

### a6xx_lrz_dir_status

| Value | Name |
|---|---|
| 0x1 | LRZ_DIR_LE |
| 0x2 | LRZ_DIR_GE |
| 0x3 | LRZ_DIR_INVALID |

### adreno_compare_func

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

### a6xx_fragcoord_sample_mode

| Value | Name |
|---|---|
| 0 | FRAGCOORD_CENTER |
| 3 | FRAGCOORD_SAMPLE |

### a6xx_format

| Value | Name |
|---|---|
| 0x02 | FMT6_A8_UNORM |
| 0x03 | FMT6_8_UNORM |
| 0x04 | FMT6_8_SNORM |
| 0x05 | FMT6_8_UINT |
| 0x06 | FMT6_8_SINT |
| 0x08 | FMT6_4_4_4_4_UNORM |
| 0x0a | FMT6_5_5_5_1_UNORM |
| 0x0c | FMT6_1_5_5_5_UNORM |
| 0x0e | FMT6_5_6_5_UNORM |
| 0x0f | FMT6_8_8_UNORM |
| 0x10 | FMT6_8_8_SNORM |
| 0x11 | FMT6_8_8_UINT |
| 0x12 | FMT6_8_8_SINT |
| 0x13 | FMT6_L8_A8_UNORM |
| 0x15 | FMT6_16_UNORM |
| 0x16 | FMT6_16_SNORM |
| 0x17 | FMT6_16_FLOAT |
| 0x18 | FMT6_16_UINT |
| 0x19 | FMT6_16_SINT |
| 0x21 | FMT6_8_8_8_UNORM |
| 0x22 | FMT6_8_8_8_SNORM |
| 0x23 | FMT6_8_8_8_UINT |
| 0x24 | FMT6_8_8_8_SINT |
| 0x30 | FMT6_8_8_8_8_UNORM |
| 0x31 | FMT6_8_8_8_X8_UNORM |
| 0x32 | FMT6_8_8_8_8_SNORM |
| 0x33 | FMT6_8_8_8_8_UINT |
| 0x34 | FMT6_8_8_8_8_SINT |
| 0x35 | FMT6_9_9_9_E5_FLOAT |
| 0x36 | FMT6_10_10_10_2_UNORM |
| 0x37 | FMT6_10_10_10_2_UNORM_DEST |
| 0x39 | FMT6_10_10_10_2_SNORM |
| 0x3a | FMT6_10_10_10_2_UINT |
| 0x3b | FMT6_10_10_10_2_SINT |
| 0x42 | FMT6_11_11_10_FLOAT |
| 0x43 | FMT6_16_16_UNORM |
| 0x44 | FMT6_16_16_SNORM |
| 0x45 | FMT6_16_16_FLOAT |
| 0x46 | FMT6_16_16_UINT |
| 0x47 | FMT6_16_16_SINT |
| 0x48 | FMT6_32_UNORM |
| 0x49 | FMT6_32_SNORM |
| 0x4a | FMT6_32_FLOAT |
| 0x4b | FMT6_32_UINT |
| 0x4c | FMT6_32_SINT |
| 0x4d | FMT6_32_FIXED |
| 0x58 | FMT6_16_16_16_UNORM |
| 0x59 | FMT6_16_16_16_SNORM |
| 0x5a | FMT6_16_16_16_FLOAT |
| 0x5b | FMT6_16_16_16_UINT |
| 0x5c | FMT6_16_16_16_SINT |
| 0x60 | FMT6_16_16_16_16_UNORM |
| 0x61 | FMT6_16_16_16_16_SNORM |
| 0x62 | FMT6_16_16_16_16_FLOAT |
| 0x63 | FMT6_16_16_16_16_UINT |
| 0x64 | FMT6_16_16_16_16_SINT |
| 0x65 | FMT6_32_32_UNORM |
| 0x66 | FMT6_32_32_SNORM |
| 0x67 | FMT6_32_32_FLOAT |
| 0x68 | FMT6_32_32_UINT |
| 0x69 | FMT6_32_32_SINT |
| 0x6a | FMT6_32_32_FIXED |
| 0x70 | FMT6_32_32_32_UNORM |
| 0x71 | FMT6_32_32_32_SNORM |
| 0x72 | FMT6_32_32_32_UINT |
| 0x73 | FMT6_32_32_32_SINT |
| 0x74 | FMT6_32_32_32_FLOAT |
| 0x75 | FMT6_32_32_32_FIXED |
| 0x80 | FMT6_32_32_32_32_UNORM |
| 0x81 | FMT6_32_32_32_32_SNORM |
| 0x82 | FMT6_32_32_32_32_FLOAT |
| 0x83 | FMT6_32_32_32_32_UINT |
| 0x84 | FMT6_32_32_32_32_SINT |
| 0x85 | FMT6_32_32_32_32_FIXED |
| 0x8c | FMT6_G8R8B8R8_422_UNORM |
| 0x8d | FMT6_R8G8R8B8_422_UNORM |
| 0x8e | FMT6_R8_G8B8_2PLANE_420_UNORM |
| 0x8f | FMT6_NV21 |
| 0x90 | FMT6_R8_G8_B8_3PLANE_420_UNORM |
| 0x91 | FMT6_Z24_UNORM_S8_UINT_AS_R8G8B8A8 |
| 0x94 | FMT6_NV12_Y |
| 0x95 | FMT6_NV12_UV |
| 0x96 | FMT6_NV12_VU |
| 0x97 | FMT6_NV12_4R |
| 0x98 | FMT6_NV12_4R_Y |
| 0x99 | FMT6_NV12_4R_UV |
| 0x9a | FMT6_P010 |
| 0x9b | FMT6_P010_Y |
| 0x9c | FMT6_P010_UV |
| 0x9d | FMT6_TP10 |
| 0x9e | FMT6_TP10_Y |
| 0x9f | FMT6_TP10_UV |
| 0xa0 | FMT6_Z24_UNORM_S8_UINT |
| 0xab | FMT6_ETC2_RG11_UNORM |
| 0xac | FMT6_ETC2_RG11_SNORM |
| 0xad | FMT6_ETC2_R11_UNORM |
| 0xae | FMT6_ETC2_R11_SNORM |
| 0xaf | FMT6_ETC1 |
| 0xb0 | FMT6_ETC2_RGB8 |
| 0xb1 | FMT6_ETC2_RGBA8 |
| 0xb2 | FMT6_ETC2_RGB8A1 |
| 0xb3 | FMT6_DXT1 |
| 0xb4 | FMT6_DXT3 |
| 0xb5 | FMT6_DXT5 |
| 0xb6 | FMT6_RGTC1_UNORM |
| 0xb7 | FMT6_RGTC1_UNORM_FAST |
| 0xb8 | FMT6_RGTC1_SNORM |
| 0xb9 | FMT6_RGTC1_SNORM_FAST |
| 0xba | FMT6_RGTC2_UNORM |
| 0xbb | FMT6_RGTC2_UNORM_FAST |
| 0xbc | FMT6_RGTC2_SNORM |
| 0xbd | FMT6_RGTC2_SNORM_FAST |
| 0xbe | FMT6_BPTC_UFLOAT |
| 0xbf | FMT6_BPTC_FLOAT |
| 0xc0 | FMT6_BPTC |
| 0xc1 | FMT6_ASTC_4x4 |
| 0xc2 | FMT6_ASTC_5x4 |
| 0xc3 | FMT6_ASTC_5x5 |
| 0xc4 | FMT6_ASTC_6x5 |
| 0xc5 | FMT6_ASTC_6x6 |
| 0xc6 | FMT6_ASTC_8x5 |
| 0xc7 | FMT6_ASTC_8x6 |
| 0xc8 | FMT6_ASTC_8x8 |
| 0xc9 | FMT6_ASTC_10x5 |
| 0xca | FMT6_ASTC_10x6 |
| 0xcb | FMT6_ASTC_10x8 |
| 0xcc | FMT6_ASTC_10x10 |
| 0xcd | FMT6_ASTC_12x10 |
| 0xce | FMT6_ASTC_12x12 |
| 0xea | FMT6_Z24_UINT_S8_UINT |
| 0xff | FMT6_NONE |

### a6xx_rotation

| Value | Name |
|---|---|
| 0x0 | ROTATE_0 |
| 0x1 | ROTATE_90 |
| 0x2 | ROTATE_180 |
| 0x3 | ROTATE_270 |
| 0x4 | ROTATE_HFLIP |
| 0x5 | ROTATE_VFLIP |

### adreno_2d_ifmt

| Value | Name |
|---|---|
| 0x7 | R2D_INT32 |
| 0x6 | R2D_INT16 |
| 0x5 | R2D_INT8 |
| 0x4 | R2D_FLOAT32 |
| 0x3 | R2D_FLOAT16 |
| 0x2 | R2D_SNORM8 |
| 0x1 | R2D_UNORM8_SRGB |
| 0x0 | R2D_UNORM8 |
| 0xff | R2D_NONE |

### adreno_rb_dither_mode

| Value | Name |
|---|---|
| 0 | DITHER_DISABLE |
| 1 | DITHER_ALWAYS |
| 2 | DITHER_IF_ALPHA_OFF |

### a3xx_rop_code

| Value | Name |
|---|---|
| 0 | ROP_CLEAR |
| 1 | ROP_NOR |
| 2 | ROP_AND_INVERTED |
| 3 | ROP_COPY_INVERTED |
| 4 | ROP_AND_REVERSE |
| 5 | ROP_INVERT |
| 6 | ROP_XOR |
| 7 | ROP_NAND |
| 8 | ROP_AND |
| 9 | ROP_EQUIV |
| 10 | ROP_NOOP |
| 11 | ROP_OR_INVERTED |
| 12 | ROP_COPY |
| 13 | ROP_OR_REVERSE |
| 14 | ROP_OR |
| 15 | ROP_SET |

### adreno_rb_blend_factor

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

### a3xx_rb_blend_opcode

| Value | Name |
|---|---|
| 0 | BLEND_DST_PLUS_SRC |
| 1 | BLEND_SRC_MINUS_DST |
| 2 | BLEND_DST_MINUS_SRC |
| 3 | BLEND_MIN_DST_SRC |
| 4 | BLEND_MAX_DST_SRC |

### a3xx_color_swap

| Value | Name |
|---|---|
| 0 | WZYX |
| 1 | WXYZ |
| 2 | ZYXW |
| 3 | XYZW |

### adreno_stencil_op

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

### a6xx_blit_event_type

| Value | Name |
|---|---|
| 0x0 | BLIT_EVENT_STORE |
| 0x1 | BLIT_EVENT_STORE_AND_CLEAR |
| 0x2 | BLIT_EVENT_CLEAR |
| 0x3 | BLIT_EVENT_LOAD |

### a7xx_blit_clear_mode

| Value | Name |
|---|---|
| 0x0 | CLEAR_MODE_SYSMEM |
| 0x1 | CLEAR_MODE_GMEM |

### a6xx_ccu_cache_size

| Value | Name |
|---|---|
| 0x0 | CCU_CACHE_SIZE_FULL |
| 0x1 | CCU_CACHE_SIZE_HALF |
| 0x2 | CCU_CACHE_SIZE_QUARTER |
| 0x3 | CCU_CACHE_SIZE_EIGHTH |
| 0x3 | CCU_CACHE_SIZE_THREE_QUARTER |

### a6xx_a2d_pixel_op

| Value | Name |
|---|---|
| 0 | PIXEL_OP_DISABLED |
| 1 | PIXEL_OP_BLENDING |
| 3 | PIXEL_OP_ROP |

### a7xx_concurrent_resolve_mode

| Value | Name |
|---|---|
| 0x0 | CONCURRENT_RESOLVE_MODE_DISABLED |
| 0x1 | CONCURRENT_RESOLVE_MODE_1 |
| 0x2 | CONCURRENT_RESOLVE_MODE_2 |

### a7xx_concurrent_unresolve_mode

| Value | Name |
|---|---|
| 0x0 | CONCURRENT_UNRESOLVE_MODE_DISABLED |
| 0x1 | CONCURRENT_UNRESOLVE_MODE_PARTIAL |
| 0x3 | CONCURRENT_UNRESOLVE_MODE_FULL |

### a6xx_polygon_mode

| Value | Name |
|---|---|
| 1 | POLYMODE6_POINTS |
| 2 | POLYMODE6_LINES |
| 3 | POLYMODE6_TRIANGLES |

### a6xx_tess_output

| Value | Name |
|---|---|
| 0x0 | TESS_POINTS |
| 0x1 | TESS_LINES |
| 0x2 | TESS_CW_TRIS |
| 0x3 | TESS_CCW_TRIS |

### a6xx_tess_spacing

| Value | Name |
|---|---|
| 0x0 | TESS_EQUAL |
| 0x2 | TESS_FRACTIONAL_ODD |
| 0x3 | TESS_FRACTIONAL_EVEN |

### vgt_event_type

| Value | Name |
|---|---|
| 0x04 | CACHE_FLUSH_TS |
| 0x05 | CONTEXT_DONE |
| 0x09 | WRITE_PRIMITIVE_COUNTS |
| 0x0b | START_PRIMITIVE_CTRS |
| 0x0c | STOP_PRIMITIVE_CTRS |
| 0x15 | ZPASS_DONE |
| 0x16 | RB_DONE_TS |
| 0x0d | START_FRAGMENT_CTRS |
| 0x0e | STOP_FRAGMENT_CTRS |
| 0x0f | START_COMPUTE_CTRS |
| 0x10 | STOP_COMPUTE_CTRS |
| 0x11 | FLUSH_SO_0 |
| 0x12 | FLUSH_SO_1 |
| 0x13 | FLUSH_SO_2 |
| 0x14 | FLUSH_SO_3 |
| 0x1e | CCU_RESOLVE |
| 0x24 | LRZ_FLIP_BUFFER |
| 0x25 | LRZ_CLEAR |
| 0x26 | LRZ_CACHE_FLUSH |
| 0x28 | LRZ_CACHE_INVALIDATE |
| 0x29 | LRZ_Q_CACHE_INVALIDATE |
| 0x2a | BLIT_OP_SCALE_2D |
| 0x2b | CONTEXT_DONE_2D |
| 0x2c | VSC_BINNING_START |
| 0x2d | VSC_BINNING_END |
| 0x3f | DEBUG_LABEL |
| 0x01 | DUMMY_EVENT |
| 0x18 | CCU_INVALIDATE_DEPTH |
| 0x19 | CCU_INVALIDATE_COLOR |
| 0x1a | CCU_RESOLVE_CLEAN |
| 0x1c | CCU_FLUSH_DEPTH |
| 0x1d | CCU_FLUSH_COLOR |
| 0x1f | CCU_END_RESOLVE_GROUP |
| 0x20 | CCU_CLEAN_DEPTH |
| 0x21 | CCU_CLEAN_COLOR |
| 0x30 | CACHE_RESET |
| 0x31 | CACHE_CLEAN |
| 0x32 | CACHE_FLUSH7 |
| 0x33 | CACHE_INVALIDATE7 |
| 0x35 | SUBPASS_FENCE |

### pc_di_primtype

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
| 0x1f | DI_PT_PATCHES0 |
| 0x20 | DI_PT_PATCHES1 |
| 0x21 | DI_PT_PATCHES2 |
| 0x22 | DI_PT_PATCHES3 |
| 0x23 | DI_PT_PATCHES4 |
| 0x24 | DI_PT_PATCHES5 |
| 0x25 | DI_PT_PATCHES6 |
| 0x26 | DI_PT_PATCHES7 |
| 0x27 | DI_PT_PATCHES8 |
| 0x28 | DI_PT_PATCHES9 |
| 0x29 | DI_PT_PATCHES10 |
| 0x2a | DI_PT_PATCHES11 |
| 0x2b | DI_PT_PATCHES12 |
| 0x2c | DI_PT_PATCHES13 |
| 0x2d | DI_PT_PATCHES14 |
| 0x2e | DI_PT_PATCHES15 |
| 0x2f | DI_PT_PATCHES16 |
| 0x30 | DI_PT_PATCHES17 |
| 0x31 | DI_PT_PATCHES18 |
| 0x32 | DI_PT_PATCHES19 |
| 0x33 | DI_PT_PATCHES20 |
| 0x34 | DI_PT_PATCHES21 |
| 0x35 | DI_PT_PATCHES22 |
| 0x36 | DI_PT_PATCHES23 |
| 0x37 | DI_PT_PATCHES24 |
| 0x38 | DI_PT_PATCHES25 |
| 0x39 | DI_PT_PATCHES26 |
| 0x3a | DI_PT_PATCHES27 |
| 0x3b | DI_PT_PATCHES28 |
| 0x3c | DI_PT_PATCHES29 |
| 0x3d | DI_PT_PATCHES30 |
| 0x3e | DI_PT_PATCHES31 |

### pc_di_src_sel

| Value | Name |
|---|---|
| 0 | DI_SRC_SEL_DMA |
| 1 | DI_SRC_SEL_IMMEDIATE |
| 2 | DI_SRC_SEL_AUTO_INDEX |
| 3 | DI_SRC_SEL_AUTO_XFB |

### pc_di_vis_cull_mode

| Value | Name |
|---|---|
| 0 | IGNORE_VISIBILITY |
| 1 | USE_VISIBILITY |

### a4xx_index_size

| Value | Name |
|---|---|
| 0 | INDEX4_SIZE_8_BIT |
| 1 | INDEX4_SIZE_16_BIT |
| 2 | INDEX4_SIZE_32_BIT |

### a6xx_patch_type

| Value | Name |
|---|---|
| 0 | TESS_QUADS |
| 1 | TESS_TRIANGLES |
| 2 | TESS_ISOLINES |

### a3xx_threadmode

| Value | Name |
|---|---|
| 0 | MULTI |
| 1 | SINGLE |

### a6xx_threadsize

| Value | Name |
|---|---|
| 0 | THREAD64 |
| 1 | THREAD128 |

### a6xx_tex_prefetch_cmd

| Value | Name |
|---|---|
| 0x0 | TEX_PREFETCH_UNK0 |
| 0x1 | TEX_PREFETCH_SAM |
| 0x2 | TEX_PREFETCH_GATHER4R |
| 0x3 | TEX_PREFETCH_GATHER4G |
| 0x4 | TEX_PREFETCH_GATHER4B |
| 0x5 | TEX_PREFETCH_GATHER4A |
| 0x6 | TEX_PREFETCH_UNK6 |
| 0x7 | TEX_PREFETCH_UNK7 |

### a6xx_const_ram_mode

| Value | Name |
|---|---|
| 0x0 | CONSTLEN_128 |
| 0x1 | CONSTLEN_192 |
| 0x2 | CONSTLEN_256 |
| 0x3 | CONSTLEN_512 |

### a7xx_workitem_rast_order

| Value | Name |
|---|---|
| 0x0 | WORKITEMRASTORDER_LINEAR |
| 0x1 | WORKITEMRASTORDER_TILED |

### a6xx_bindless_descriptor_size

| Value | Name |
|---|---|
| 1 | BINDLESS_DESCRIPTOR_16B |
| 3 | BINDLESS_DESCRIPTOR_64B |

### a6xx_isam_mode

| Value | Name |
|---|---|
| 0x1 | ISAMMODE_CL |
| 0x2 | ISAMMODE_GL |

### adreno_2d_output_ifmt_type

| Value | Name |
|---|---|
| 0 | OUTPUT_IFMT_2D_FLOAT |
| 1 | OUTPUT_IFMT_2D_SINT |
| 2 | OUTPUT_IFMT_2D_UINT |

### a7xx_state_location

| Value | Name |
|---|---|
| 0 | A7XX_HLSQ_STATE |
| 1 | A7XX_HLSQ_DP |
| 2 | A7XX_SP_TOP |
| 3 | A7XX_USPTP |
| 4 | A7XX_HLSQ_DP_STR |

### a7xx_statetype_id

| Value | Name |
|---|---|
| 0 | A7XX_TP0_NCTX_REG |
| 1 | A7XX_TP0_CTX0_3D_CVS_REG |
| 2 | A7XX_TP0_CTX0_3D_CPS_REG |
| 3 | A7XX_TP0_CTX1_3D_CVS_REG |
| 4 | A7XX_TP0_CTX1_3D_CPS_REG |
| 5 | A7XX_TP0_CTX2_3D_CPS_REG |
| 6 | A7XX_TP0_CTX3_3D_CPS_REG |
| 9 | A7XX_TP0_TMO_DATA |
| 10 | A7XX_TP0_SMO_DATA |
| 11 | A7XX_TP0_MIPMAP_BASE_DATA |
| 32 | A7XX_SP_NCTX_REG |
| 33 | A7XX_SP_CTX0_3D_CVS_REG |
| 34 | A7XX_SP_CTX0_3D_CPS_REG |
| 35 | A7XX_SP_CTX1_3D_CVS_REG |
| 36 | A7XX_SP_CTX1_3D_CPS_REG |
| 37 | A7XX_SP_CTX2_3D_CPS_REG |
| 38 | A7XX_SP_CTX3_3D_CPS_REG |
| 39 | A7XX_SP_INST_DATA |
| 40 | A7XX_SP_INST_DATA_1 |
| 41 | A7XX_SP_LB_0_DATA |
| 42 | A7XX_SP_LB_1_DATA |
| 43 | A7XX_SP_LB_2_DATA |
| 44 | A7XX_SP_LB_3_DATA |
| 45 | A7XX_SP_LB_4_DATA |
| 46 | A7XX_SP_LB_5_DATA |
| 47 | A7XX_SP_LB_6_DATA |
| 48 | A7XX_SP_LB_7_DATA |
| 49 | A7XX_SP_CB_RAM |
| 50 | A7XX_SP_LB_13_DATA |
| 51 | A7XX_SP_LB_14_DATA |
| 52 | A7XX_SP_INST_TAG |
| 53 | A7XX_SP_INST_DATA_2 |
| 54 | A7XX_SP_TMO_TAG |
| 55 | A7XX_SP_SMO_TAG |
| 56 | A7XX_SP_STATE_DATA |
| 57 | A7XX_SP_HWAVE_RAM |
| 58 | A7XX_SP_L0_INST_BUF |
| 59 | A7XX_SP_LB_8_DATA |
| 60 | A7XX_SP_LB_9_DATA |
| 61 | A7XX_SP_LB_10_DATA |
| 62 | A7XX_SP_LB_11_DATA |
| 63 | A7XX_SP_LB_12_DATA |
| 64 | A7XX_HLSQ_DATAPATH_DSTR_META |
| 67 | A7XX_HLSQ_L2STC_TAG_RAM |
| 68 | A7XX_HLSQ_L2STC_INFO_CMD |
| 69 | A7XX_HLSQ_CVS_BE_CTXT_BUF_RAM_TAG |
| 70 | A7XX_HLSQ_CPS_BE_CTXT_BUF_RAM_TAG |
| 71 | A7XX_HLSQ_GFX_CVS_BE_CTXT_BUF_RAM |
| 72 | A7XX_HLSQ_GFX_CPS_BE_CTXT_BUF_RAM |
| 73 | A7XX_HLSQ_CHUNK_CVS_RAM |
| 74 | A7XX_HLSQ_CHUNK_CPS_RAM |
| 75 | A7XX_HLSQ_CHUNK_CVS_RAM_TAG |
| 76 | A7XX_HLSQ_CHUNK_CPS_RAM_TAG |
| 77 | A7XX_HLSQ_ICB_CVS_CB_BASE_TAG |
| 78 | A7XX_HLSQ_ICB_CPS_CB_BASE_TAG |
| 79 | A7XX_HLSQ_CVS_MISC_RAM |
| 80 | A7XX_HLSQ_CPS_MISC_RAM |
| 81 | A7XX_HLSQ_CPS_MISC_RAM_1 |
| 82 | A7XX_HLSQ_INST_RAM |
| 83 | A7XX_HLSQ_GFX_CVS_CONST_RAM |
| 84 | A7XX_HLSQ_GFX_CPS_CONST_RAM |
| 85 | A7XX_HLSQ_CVS_MISC_RAM_TAG |
| 86 | A7XX_HLSQ_CPS_MISC_RAM_TAG |
| 87 | A7XX_HLSQ_INST_RAM_TAG |
| 88 | A7XX_HLSQ_GFX_CVS_CONST_RAM_TAG |
| 89 | A7XX_HLSQ_GFX_CPS_CONST_RAM_TAG |
| 90 | A7XX_HLSQ_GFX_LOCAL_MISC_RAM |
| 91 | A7XX_HLSQ_GFX_LOCAL_MISC_RAM_TAG |
| 92 | A7XX_HLSQ_INST_RAM_1 |
| 93 | A7XX_HLSQ_STPROC_META |
| 94 | A7XX_HLSQ_BV_BE_META |
| 95 | A7XX_HLSQ_INST_RAM_2 |
| 96 | A7XX_HLSQ_DATAPATH_META |
| 97 | A7XX_HLSQ_FRONTEND_META |
| 98 | A7XX_HLSQ_INDIRECT_META |
| 99 | A7XX_HLSQ_BACKEND_META |

### a6xx_coord_round

| Value | Name |
|---|---|
| 0 | COORD_TRUNCATE |
| 1 | COORD_ROUND_NEAREST_EVEN |
| 2 | ROUND_FLOAT_TO_INT |

### a6xx_nearest_mode

| Value | Name |
|---|---|
| 0 | ROUND_CLAMP_TRUNCATE |
| 1 | CLAMP_ROUND_TRUNCATE |

### a6xx_tex_type

| Value | Name |
|---|---|
| 0 | A6XX_TEX_1D |
| 1 | A6XX_TEX_2D |
| 2 | A6XX_TEX_CUBE |
| 3 | A6XX_TEX_3D |
| 4 | A6XX_TEX_BUFFER |
| 5 | A6XX_TEX_IMG_BUFFER |
