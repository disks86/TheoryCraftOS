# Qualcomm Adreno A4xx register reference

Companion to [AdrenoA4xx.md](AdrenoA4xx.md). Generated from the freedreno register database (Mesa 3a97c266,
`src/freedreno/registers/adreno/a4xx.xml` with the shared types of `adreno_common.xml` and `adreno_pm4.xml`).
The database comes from reverse engineering. Names and field positions match what the Linux msm driver and Mesa
program, but no vendor documentation backs them.

Conventions:

- **Offset** is the dword index used by PM4 type-0 packets and `CP_REG_RMW`. Multiply by 4 for the byte offset from
  the start of the GPU register window (`kgsl_3d0_reg_memory`, 64 KiB on msm8939).
- Offsets 0x2000 and up are context (banked) registers. They are written from the command stream, not by MMIO, during
  rendering. Offsets below 0x2000 are global registers; the kernel touches the RBBM, CP and VBIF ones by MMIO.
- A field is written `NAME[hi:lo] type`; a single bit as `NAME[n]`. `value >> n` means the field holds the value
  shifted right by n (the value must be a multiple of 2^n). `regid` is an ir3 register id: (register << 2) | component,
  with 0xfc (r63.x) meaning "none".
- "(unverified)" marks a field or register the database itself flags as a guess or as not understood.
  "(meaning unknown)" marks UNKNOWN_* registers and UNK* fields, whose values must be copied from a known-good
  sequence, not derived.
- Array rows give the first instance; the instance list gives every absolute offset.

## Register map (domain A4XX)

### RBBM: bus interface, reset, clocks, interrupts, performance counters

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0000 | 0x00000 | RBBM_HW_VERSION | - |
| 0x0002 | 0x00008 | RBBM_HW_CONFIGURATION | - |
| 0x0004 | 0x00010 | RBBM_CLOCK_CTL_TP[0..3].REG | stride 1; instances at 0x0004, 0x0005, 0x0006, 0x0007 |
| 0x0008 | 0x00020 | RBBM_CLOCK_CTL2_TP[0..3].REG | stride 1; instances at 0x0008, 0x0009, 0x000a, 0x000b |
| 0x000c | 0x00030 | RBBM_CLOCK_HYST_TP[0..3].REG | stride 1; instances at 0x000c, 0x000d, 0x000e, 0x000f |
| 0x0010 | 0x00040 | RBBM_CLOCK_DELAY_TP[0..3].REG | stride 1; instances at 0x0010, 0x0011, 0x0012, 0x0013 |
| 0x0014 | 0x00050 | RBBM_CLOCK_CTL_UCHE | - |
| 0x0015 | 0x00054 | RBBM_CLOCK_CTL2_UCHE | - |
| 0x0016 | 0x00058 | RBBM_CLOCK_CTL3_UCHE | - |
| 0x0017 | 0x0005c | RBBM_CLOCK_CTL4_UCHE | - |
| 0x0018 | 0x00060 | RBBM_CLOCK_HYST_UCHE | - |
| 0x0019 | 0x00064 | RBBM_CLOCK_DELAY_UCHE | - |
| 0x001a | 0x00068 | RBBM_CLOCK_MODE_GPC | - |
| 0x001b | 0x0006c | RBBM_CLOCK_DELAY_GPC | - |
| 0x001c | 0x00070 | RBBM_CLOCK_HYST_GPC | - |
| 0x001d | 0x00074 | RBBM_CLOCK_CTL_TSE_RAS_RBBM | - |
| 0x001e | 0x00078 | RBBM_CLOCK_HYST_TSE_RAS_RBBM | - |
| 0x001f | 0x0007c | RBBM_CLOCK_DELAY_TSE_RAS_RBBM | - |
| 0x0020 | 0x00080 | RBBM_CLOCK_CTL | - |
| 0x0021 | 0x00084 | RBBM_SP_HYST_CNT | - |
| 0x0022 | 0x00088 | RBBM_SW_RESET_CMD | - |
| 0x0023 | 0x0008c | RBBM_AHB_CTL0 | - |
| 0x0024 | 0x00090 | RBBM_AHB_CTL1 | - |
| 0x0025 | 0x00094 | RBBM_AHB_CMD | - |
| 0x0026 | 0x00098 | RBBM_RB_SUB_BLOCK_SEL_CTL | - |
| 0x0028 | 0x000a0 | RBBM_RAM_ACC_63_32 | - |
| 0x002b | 0x000ac | RBBM_WAIT_IDLE_CLOCKS_CTL | - |
| 0x002f | 0x000bc | RBBM_INTERFACE_HANG_INT_CTL | - |
| 0x0034 | 0x000d0 | RBBM_INTERFACE_HANG_MASK_CTL4 | - |
| 0x0036 | 0x000d8 | RBBM_INT_CLEAR_CMD | layout: bitset A4XX_INT0 (write 1 to clear) |
| 0x0037 | 0x000dc | RBBM_INT_0_MASK | layout: bitset A4XX_INT0 (1 = interrupt enabled) |
| 0x003e | 0x000f8 | RBBM_RBBM_CTL | - |
| 0x003f | 0x000fc | RBBM_AHB_DEBUG_CTL | - |
| 0x0041 | 0x00104 | RBBM_VBIF_DEBUG_CTL | - |
| 0x0042 | 0x00108 | RBBM_CLOCK_CTL2 | - |
| 0x0045 | 0x00114 | RBBM_BLOCK_SW_RESET_CMD | - |
| 0x0047 | 0x0011c | RBBM_RESET_CYCLES | - |
| 0x0049 | 0x00124 | RBBM_EXT_TRACE_BUS_CTL | - |
| 0x004a | 0x00128 | RBBM_CFG_DEBBUS_SEL_A | - |
| 0x004b | 0x0012c | RBBM_CFG_DEBBUS_SEL_B | - |
| 0x004c | 0x00130 | RBBM_CFG_DEBBUS_SEL_C | - |
| 0x004d | 0x00134 | RBBM_CFG_DEBBUS_SEL_D | - |
| 0x0068 | 0x001a0 | RBBM_CLOCK_CTL_SP[0..3].REG | stride 1; instances at 0x0068, 0x0069, 0x006a, 0x006b |
| 0x006c | 0x001b0 | RBBM_CLOCK_CTL2_SP[0..3].REG | stride 1; instances at 0x006c, 0x006d, 0x006e, 0x006f |
| 0x0070 | 0x001c0 | RBBM_CLOCK_HYST_SP[0..3].REG | stride 1; instances at 0x0070, 0x0071, 0x0072, 0x0073 |
| 0x0074 | 0x001d0 | RBBM_CLOCK_DELAY_SP[0..3].REG | stride 1; instances at 0x0074, 0x0075, 0x0076, 0x0077 |
| 0x0078 | 0x001e0 | RBBM_CLOCK_CTL_RB[0..3].REG | stride 1; instances at 0x0078, 0x0079, 0x007a, 0x007b |
| 0x007c | 0x001f0 | RBBM_CLOCK_CTL2_RB[0..3].REG | stride 1; instances at 0x007c, 0x007d, 0x007e, 0x007f |
| 0x0080 | 0x00200 | RBBM_CLOCK_HYST_COM_DCOM | - |
| 0x0081 | 0x00204 | RBBM_CLOCK_CTL_COM_DCOM | - |
| 0x0082 | 0x00208 | RBBM_CLOCK_CTL_MARB_CCU[0..3].REG | stride 1; instances at 0x0082, 0x0083, 0x0084, 0x0085 |
| 0x0086 | 0x00218 | RBBM_CLOCK_HYST_RB_MARB_CCU[0..3].REG | stride 1; instances at 0x0086, 0x0087, 0x0088, 0x0089 |
| 0x008a | 0x00228 | RBBM_CLOCK_CTL_HLSQ | - |
| 0x008b | 0x0022c | RBBM_CLOCK_HYST_HLSQ | - |
| 0x008c | 0x00230 | RBBM_CLOCK_DELAY_HLSQ | layout: bitset A4XX_CGC_HLSQ |
| 0x008d | 0x00234 | RBBM_CLOCK_DELAY_COM_DCOM | - |
| 0x008e | 0x00238 | RBBM_CLOCK_DELAY_RB_MARB_CCU_L1[0..3].REG | stride 1; instances at 0x008e, 0x008f, 0x0090, 0x0091 |
| 0x0098 | 0x00260 | RBBM_POWER_CNTL_IP | SW_COLLAPSE[0] bool; SP_TP_PWR_ON[20] bool |
| 0x0099 | 0x00264 | RBBM_SP_REGFILE_SLEEP_CNTL_0 | - |
| 0x009a | 0x00268 | RBBM_SP_REGFILE_SLEEP_CNTL_1 | - |
| 0x009c | 0x00270 | RBBM_PERFCTR_CP_0_LO | - |
| 0x009d | 0x00274 | RBBM_PERFCTR_CP_0_HI | - |
| 0x009e | 0x00278 | RBBM_PERFCTR_CP_1_LO | - |
| 0x009f | 0x0027c | RBBM_PERFCTR_CP_1_HI | - |
| 0x00a0 | 0x00280 | RBBM_PERFCTR_CP_2_LO | - |
| 0x00a1 | 0x00284 | RBBM_PERFCTR_CP_2_HI | - |
| 0x00a2 | 0x00288 | RBBM_PERFCTR_CP_3_LO | - |
| 0x00a3 | 0x0028c | RBBM_PERFCTR_CP_3_HI | - |
| 0x00a4 | 0x00290 | RBBM_PERFCTR_CP_4_LO | - |
| 0x00a5 | 0x00294 | RBBM_PERFCTR_CP_4_HI | - |
| 0x00a6 | 0x00298 | RBBM_PERFCTR_CP_5_LO | - |
| 0x00a7 | 0x0029c | RBBM_PERFCTR_CP_5_HI | - |
| 0x00a8 | 0x002a0 | RBBM_PERFCTR_CP_6_LO | - |
| 0x00a9 | 0x002a4 | RBBM_PERFCTR_CP_6_HI | - |
| 0x00aa | 0x002a8 | RBBM_PERFCTR_CP_7_LO | - |
| 0x00ab | 0x002ac | RBBM_PERFCTR_CP_7_HI | - |
| 0x00ac | 0x002b0 | RBBM_PERFCTR_RBBM_0_LO | - |
| 0x00ad | 0x002b4 | RBBM_PERFCTR_RBBM_0_HI | - |
| 0x00ae | 0x002b8 | RBBM_PERFCTR_RBBM_1_LO | - |
| 0x00af | 0x002bc | RBBM_PERFCTR_RBBM_1_HI | - |
| 0x00b0 | 0x002c0 | RBBM_PERFCTR_RBBM_2_LO | - |
| 0x00b1 | 0x002c4 | RBBM_PERFCTR_RBBM_2_HI | - |
| 0x00b2 | 0x002c8 | RBBM_PERFCTR_RBBM_3_LO | - |
| 0x00b3 | 0x002cc | RBBM_PERFCTR_RBBM_3_HI | - |
| 0x00b4 | 0x002d0 | RBBM_PERFCTR_PC_0_LO | - |
| 0x00b5 | 0x002d4 | RBBM_PERFCTR_PC_0_HI | - |
| 0x00b6 | 0x002d8 | RBBM_PERFCTR_PC_1_LO | - |
| 0x00b7 | 0x002dc | RBBM_PERFCTR_PC_1_HI | - |
| 0x00b8 | 0x002e0 | RBBM_PERFCTR_PC_2_LO | - |
| 0x00b9 | 0x002e4 | RBBM_PERFCTR_PC_2_HI | - |
| 0x00ba | 0x002e8 | RBBM_PERFCTR_PC_3_LO | - |
| 0x00bb | 0x002ec | RBBM_PERFCTR_PC_3_HI | - |
| 0x00bc | 0x002f0 | RBBM_PERFCTR_PC_4_LO | - |
| 0x00bd | 0x002f4 | RBBM_PERFCTR_PC_4_HI | - |
| 0x00be | 0x002f8 | RBBM_PERFCTR_PC_5_LO | - |
| 0x00bf | 0x002fc | RBBM_PERFCTR_PC_5_HI | - |
| 0x00c0 | 0x00300 | RBBM_PERFCTR_PC_6_LO | - |
| 0x00c1 | 0x00304 | RBBM_PERFCTR_PC_6_HI | - |
| 0x00c2 | 0x00308 | RBBM_PERFCTR_PC_7_LO | - |
| 0x00c3 | 0x0030c | RBBM_PERFCTR_PC_7_HI | - |
| 0x00c4 | 0x00310 | RBBM_PERFCTR_VFD_0_LO | - |
| 0x00c5 | 0x00314 | RBBM_PERFCTR_VFD_0_HI | - |
| 0x00c6 | 0x00318 | RBBM_PERFCTR_VFD_1_LO | - |
| 0x00c7 | 0x0031c | RBBM_PERFCTR_VFD_1_HI | - |
| 0x00c8 | 0x00320 | RBBM_PERFCTR_VFD_2_LO | - |
| 0x00c9 | 0x00324 | RBBM_PERFCTR_VFD_2_HI | - |
| 0x00ca | 0x00328 | RBBM_PERFCTR_VFD_3_LO | - |
| 0x00cb | 0x0032c | RBBM_PERFCTR_VFD_3_HI | - |
| 0x00cc | 0x00330 | RBBM_PERFCTR_VFD_4_LO | - |
| 0x00cd | 0x00334 | RBBM_PERFCTR_VFD_4_HI | - |
| 0x00ce | 0x00338 | RBBM_PERFCTR_VFD_5_LO | - |
| 0x00cf | 0x0033c | RBBM_PERFCTR_VFD_5_HI | - |
| 0x00d0 | 0x00340 | RBBM_PERFCTR_VFD_6_LO | - |
| 0x00d1 | 0x00344 | RBBM_PERFCTR_VFD_6_HI | - |
| 0x00d2 | 0x00348 | RBBM_PERFCTR_VFD_7_LO | - |
| 0x00d3 | 0x0034c | RBBM_PERFCTR_VFD_7_HI | - |
| 0x00d4 | 0x00350 | RBBM_PERFCTR_HLSQ_0_LO | - |
| 0x00d5 | 0x00354 | RBBM_PERFCTR_HLSQ_0_HI | - |
| 0x00d6 | 0x00358 | RBBM_PERFCTR_HLSQ_1_LO | - |
| 0x00d7 | 0x0035c | RBBM_PERFCTR_HLSQ_1_HI | - |
| 0x00d8 | 0x00360 | RBBM_PERFCTR_HLSQ_2_LO | - |
| 0x00d9 | 0x00364 | RBBM_PERFCTR_HLSQ_2_HI | - |
| 0x00da | 0x00368 | RBBM_PERFCTR_HLSQ_3_LO | - |
| 0x00db | 0x0036c | RBBM_PERFCTR_HLSQ_3_HI | - |
| 0x00dc | 0x00370 | RBBM_PERFCTR_HLSQ_4_LO | - |
| 0x00dd | 0x00374 | RBBM_PERFCTR_HLSQ_4_HI | - |
| 0x00de | 0x00378 | RBBM_PERFCTR_HLSQ_5_LO | - |
| 0x00df | 0x0037c | RBBM_PERFCTR_HLSQ_5_HI | - |
| 0x00e0 | 0x00380 | RBBM_PERFCTR_HLSQ_6_LO | - |
| 0x00e1 | 0x00384 | RBBM_PERFCTR_HLSQ_6_HI | - |
| 0x00e2 | 0x00388 | RBBM_PERFCTR_HLSQ_7_LO | - |
| 0x00e3 | 0x0038c | RBBM_PERFCTR_HLSQ_7_HI | - |
| 0x00e4 | 0x00390 | RBBM_PERFCTR_VPC_0_LO | - |
| 0x00e5 | 0x00394 | RBBM_PERFCTR_VPC_0_HI | - |
| 0x00e6 | 0x00398 | RBBM_PERFCTR_VPC_1_LO | - |
| 0x00e7 | 0x0039c | RBBM_PERFCTR_VPC_1_HI | - |
| 0x00e8 | 0x003a0 | RBBM_PERFCTR_VPC_2_LO | - |
| 0x00e9 | 0x003a4 | RBBM_PERFCTR_VPC_2_HI | - |
| 0x00ea | 0x003a8 | RBBM_PERFCTR_VPC_3_LO | - |
| 0x00eb | 0x003ac | RBBM_PERFCTR_VPC_3_HI | - |
| 0x00ec | 0x003b0 | RBBM_PERFCTR_CCU_0_LO | - |
| 0x00ed | 0x003b4 | RBBM_PERFCTR_CCU_0_HI | - |
| 0x00ee | 0x003b8 | RBBM_PERFCTR_CCU_1_LO | - |
| 0x00ef | 0x003bc | RBBM_PERFCTR_CCU_1_HI | - |
| 0x00f0 | 0x003c0 | RBBM_PERFCTR_CCU_2_LO | - |
| 0x00f1 | 0x003c4 | RBBM_PERFCTR_CCU_2_HI | - |
| 0x00f2 | 0x003c8 | RBBM_PERFCTR_CCU_3_LO | - |
| 0x00f3 | 0x003cc | RBBM_PERFCTR_CCU_3_HI | - |
| 0x00f4 | 0x003d0 | RBBM_PERFCTR_TSE_0_LO | - |
| 0x00f5 | 0x003d4 | RBBM_PERFCTR_TSE_0_HI | - |
| 0x00f6 | 0x003d8 | RBBM_PERFCTR_TSE_1_LO | - |
| 0x00f7 | 0x003dc | RBBM_PERFCTR_TSE_1_HI | - |
| 0x00f8 | 0x003e0 | RBBM_PERFCTR_TSE_2_LO | - |
| 0x00f9 | 0x003e4 | RBBM_PERFCTR_TSE_2_HI | - |
| 0x00fa | 0x003e8 | RBBM_PERFCTR_TSE_3_LO | - |
| 0x00fb | 0x003ec | RBBM_PERFCTR_TSE_3_HI | - |
| 0x00fc | 0x003f0 | RBBM_PERFCTR_RAS_0_LO | - |
| 0x00fd | 0x003f4 | RBBM_PERFCTR_RAS_0_HI | - |
| 0x00fe | 0x003f8 | RBBM_PERFCTR_RAS_1_LO | - |
| 0x00ff | 0x003fc | RBBM_PERFCTR_RAS_1_HI | - |
| 0x0100 | 0x00400 | RBBM_PERFCTR_RAS_2_LO | - |
| 0x0101 | 0x00404 | RBBM_PERFCTR_RAS_2_HI | - |
| 0x0102 | 0x00408 | RBBM_PERFCTR_RAS_3_LO | - |
| 0x0103 | 0x0040c | RBBM_PERFCTR_RAS_3_HI | - |
| 0x0104 | 0x00410 | RBBM_PERFCTR_UCHE_0_LO | - |
| 0x0105 | 0x00414 | RBBM_PERFCTR_UCHE_0_HI | - |
| 0x0106 | 0x00418 | RBBM_PERFCTR_UCHE_1_LO | - |
| 0x0107 | 0x0041c | RBBM_PERFCTR_UCHE_1_HI | - |
| 0x0108 | 0x00420 | RBBM_PERFCTR_UCHE_2_LO | - |
| 0x0109 | 0x00424 | RBBM_PERFCTR_UCHE_2_HI | - |
| 0x010a | 0x00428 | RBBM_PERFCTR_UCHE_3_LO | - |
| 0x010b | 0x0042c | RBBM_PERFCTR_UCHE_3_HI | - |
| 0x010c | 0x00430 | RBBM_PERFCTR_UCHE_4_LO | - |
| 0x010d | 0x00434 | RBBM_PERFCTR_UCHE_4_HI | - |
| 0x010e | 0x00438 | RBBM_PERFCTR_UCHE_5_LO | - |
| 0x010f | 0x0043c | RBBM_PERFCTR_UCHE_5_HI | - |
| 0x0110 | 0x00440 | RBBM_PERFCTR_UCHE_6_LO | - |
| 0x0111 | 0x00444 | RBBM_PERFCTR_UCHE_6_HI | - |
| 0x0112 | 0x00448 | RBBM_PERFCTR_UCHE_7_LO | - |
| 0x0113 | 0x0044c | RBBM_PERFCTR_UCHE_7_HI | - |
| 0x0114 | 0x00450 | RBBM_PERFCTR_TP_0_LO | - |
| 0x0115 | 0x00454 | RBBM_PERFCTR_TP_0_HI | - |
| 0x0116 | 0x00458 | RBBM_PERFCTR_TP_1_LO | - |
| 0x0117 | 0x0045c | RBBM_PERFCTR_TP_1_HI | - |
| 0x0118 | 0x00460 | RBBM_PERFCTR_TP_2_LO | - |
| 0x0119 | 0x00464 | RBBM_PERFCTR_TP_2_HI | - |
| 0x011a | 0x00468 | RBBM_PERFCTR_TP_3_LO | - |
| 0x011b | 0x0046c | RBBM_PERFCTR_TP_3_HI | - |
| 0x011c | 0x00470 | RBBM_PERFCTR_TP_4_LO | - |
| 0x011d | 0x00474 | RBBM_PERFCTR_TP_4_HI | - |
| 0x011e | 0x00478 | RBBM_PERFCTR_TP_5_LO | - |
| 0x011f | 0x0047c | RBBM_PERFCTR_TP_5_HI | - |
| 0x0120 | 0x00480 | RBBM_PERFCTR_TP_6_LO | - |
| 0x0121 | 0x00484 | RBBM_PERFCTR_TP_6_HI | - |
| 0x0122 | 0x00488 | RBBM_PERFCTR_TP_7_LO | - |
| 0x0123 | 0x0048c | RBBM_PERFCTR_TP_7_HI | - |
| 0x0124 | 0x00490 | RBBM_PERFCTR_SP_0_LO | - |
| 0x0125 | 0x00494 | RBBM_PERFCTR_SP_0_HI | - |
| 0x0126 | 0x00498 | RBBM_PERFCTR_SP_1_LO | - |
| 0x0127 | 0x0049c | RBBM_PERFCTR_SP_1_HI | - |
| 0x0128 | 0x004a0 | RBBM_PERFCTR_SP_2_LO | - |
| 0x0129 | 0x004a4 | RBBM_PERFCTR_SP_2_HI | - |
| 0x012a | 0x004a8 | RBBM_PERFCTR_SP_3_LO | - |
| 0x012b | 0x004ac | RBBM_PERFCTR_SP_3_HI | - |
| 0x012c | 0x004b0 | RBBM_PERFCTR_SP_4_LO | - |
| 0x012d | 0x004b4 | RBBM_PERFCTR_SP_4_HI | - |
| 0x012e | 0x004b8 | RBBM_PERFCTR_SP_5_LO | - |
| 0x012f | 0x004bc | RBBM_PERFCTR_SP_5_HI | - |
| 0x0130 | 0x004c0 | RBBM_PERFCTR_SP_6_LO | - |
| 0x0131 | 0x004c4 | RBBM_PERFCTR_SP_6_HI | - |
| 0x0132 | 0x004c8 | RBBM_PERFCTR_SP_7_LO | - |
| 0x0133 | 0x004cc | RBBM_PERFCTR_SP_7_HI | - |
| 0x0134 | 0x004d0 | RBBM_PERFCTR_SP_8_LO | - |
| 0x0135 | 0x004d4 | RBBM_PERFCTR_SP_8_HI | - |
| 0x0136 | 0x004d8 | RBBM_PERFCTR_SP_9_LO | - |
| 0x0137 | 0x004dc | RBBM_PERFCTR_SP_9_HI | - |
| 0x0138 | 0x004e0 | RBBM_PERFCTR_SP_10_LO | - |
| 0x0139 | 0x004e4 | RBBM_PERFCTR_SP_10_HI | - |
| 0x013a | 0x004e8 | RBBM_PERFCTR_SP_11_LO | - |
| 0x013b | 0x004ec | RBBM_PERFCTR_SP_11_HI | - |
| 0x013c | 0x004f0 | RBBM_PERFCTR_RB_0_LO | - |
| 0x013d | 0x004f4 | RBBM_PERFCTR_RB_0_HI | - |
| 0x013e | 0x004f8 | RBBM_PERFCTR_RB_1_LO | - |
| 0x013f | 0x004fc | RBBM_PERFCTR_RB_1_HI | - |
| 0x0140 | 0x00500 | RBBM_PERFCTR_RB_2_LO | - |
| 0x0141 | 0x00504 | RBBM_PERFCTR_RB_2_HI | - |
| 0x0142 | 0x00508 | RBBM_PERFCTR_RB_3_LO | - |
| 0x0143 | 0x0050c | RBBM_PERFCTR_RB_3_HI | - |
| 0x0144 | 0x00510 | RBBM_PERFCTR_RB_4_LO | - |
| 0x0145 | 0x00514 | RBBM_PERFCTR_RB_4_HI | - |
| 0x0146 | 0x00518 | RBBM_PERFCTR_RB_5_LO | - |
| 0x0147 | 0x0051c | RBBM_PERFCTR_RB_5_HI | - |
| 0x0148 | 0x00520 | RBBM_PERFCTR_RB_6_LO | - |
| 0x0149 | 0x00524 | RBBM_PERFCTR_RB_6_HI | - |
| 0x014a | 0x00528 | RBBM_PERFCTR_RB_7_LO | - |
| 0x014b | 0x0052c | RBBM_PERFCTR_RB_7_HI | - |
| 0x014c | 0x00530 | RBBM_PERFCTR_VSC_0_LO | - |
| 0x014d | 0x00534 | RBBM_PERFCTR_VSC_0_HI | - |
| 0x014e | 0x00538 | RBBM_PERFCTR_VSC_1_LO | - |
| 0x014f | 0x0053c | RBBM_PERFCTR_VSC_1_HI | - |
| 0x0166 | 0x00598 | RBBM_PERFCTR_PWR_0_LO | - |
| 0x0167 | 0x0059c | RBBM_PERFCTR_PWR_0_HI | - |
| 0x0168 | 0x005a0 | RBBM_PERFCTR_PWR_1_LO | - |
| 0x0169 | 0x005a4 | RBBM_PERFCTR_PWR_1_HI | - |
| 0x016e | 0x005b8 | RBBM_ALWAYSON_COUNTER_LO | - |
| 0x016f | 0x005bc | RBBM_ALWAYSON_COUNTER_HI | - |
| 0x0170 | 0x005c0 | RBBM_PERFCTR_CTL | - |
| 0x0171 | 0x005c4 | RBBM_PERFCTR_LOAD_CMD0 | - |
| 0x0172 | 0x005c8 | RBBM_PERFCTR_LOAD_CMD1 | - |
| 0x0173 | 0x005cc | RBBM_PERFCTR_LOAD_CMD2 | - |
| 0x0174 | 0x005d0 | RBBM_PERFCTR_LOAD_VALUE_LO | - |
| 0x0175 | 0x005d4 | RBBM_PERFCTR_LOAD_VALUE_HI | - |
| 0x0176 | 0x005d8 | RBBM_PERFCTR_RBBM_SEL_0 | whole register: enum a4xx_rbbm_perfcounter_select |
| 0x0177 | 0x005dc | RBBM_PERFCTR_RBBM_SEL_1 | whole register: enum a4xx_rbbm_perfcounter_select |
| 0x0178 | 0x005e0 | RBBM_PERFCTR_RBBM_SEL_2 | whole register: enum a4xx_rbbm_perfcounter_select |
| 0x0179 | 0x005e4 | RBBM_PERFCTR_RBBM_SEL_3 | whole register: enum a4xx_rbbm_perfcounter_select |
| 0x017a | 0x005e8 | RBBM_GPU_BUSY_MASKED | - |
| 0x017d | 0x005f4 | RBBM_INT_0_STATUS | layout: bitset A4XX_INT0 (1 = pending) |
| 0x0182 | 0x00608 | RBBM_CLOCK_STATUS | - |
| 0x0189 | 0x00624 | RBBM_AHB_STATUS | - |
| 0x018c | 0x00630 | RBBM_AHB_ME_SPLIT_STATUS | - |
| 0x018d | 0x00634 | RBBM_AHB_PFP_SPLIT_STATUS | - |
| 0x018f | 0x0063c | RBBM_AHB_ERROR_STATUS | - |
| 0x0191 | 0x00644 | RBBM_STATUS | HI_BUSY[0] bool; CP_ME_BUSY[1] bool; CP_PFP_BUSY[2] bool; CP_NRT_BUSY[14] bool; VBIF_BUSY[15] bool; TSE_BUSY[16] bool; RAS_BUSY[17] bool; RB_BUSY[18] bool; PC_DCALL_BUSY[19] bool; PC_VSD_BUSY[20] bool; VFD_BUSY[21] bool; VPC_BUSY[22] bool; UCHE_BUSY[23] bool; SP_BUSY[24] bool; TPL1_BUSY[25] bool; MARB_BUSY[26] bool; VSC_BUSY[27] bool; ARB_BUSY[28] bool; HLSQ_BUSY[29] bool; GPU_BUSY_NOHC[30] bool; GPU_BUSY[31] bool |
| 0x019f | 0x0067c | RBBM_INTERFACE_RRDY_STATUS5 | - |
| 0x01b0 | 0x006c0 | RBBM_POWER_STATUS | SP_TP_PWR_ON[20] bool |
| 0x01b8 | 0x006e0 | RBBM_WAIT_IDLE_CLOCKS_CTL2 | - |

### CP: command processor

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0200 | 0x00800 | CP_RB_BASE | GPU address of the ring buffer |
| 0x0201 | 0x00804 | CP_RB_CNTL | BUFSZ[5:0]; BLKSZ[13:8]; BUF_SWAP[17:16]; POLL_EN[20] bool; NO_UPDATE[27] bool; RPTR_WR_EN[31] bool (layout from the shared A2xx/A3xx CP definition) |
| 0x0203 | 0x0080c | CP_RB_RPTR_ADDR | SWAP[1:0] uint; ADDR[31:2], value >> 2 (layout from the shared A2xx/A3xx CP definition) |
| 0x0204 | 0x00810 | CP_RB_RPTR | read pointer, in dwords |
| 0x0205 | 0x00814 | CP_RB_WPTR | write pointer, in dwords |
| 0x0206 | 0x00818 | CP_IB1_BASE | - |
| 0x0207 | 0x0081c | CP_IB1_BUFSZ | - |
| 0x0208 | 0x00820 | CP_IB2_BASE | - |
| 0x0209 | 0x00824 | CP_IB2_BUFSZ | - |
| 0x020c | 0x00830 | CP_ME_NRT_ADDR | - |
| 0x020d | 0x00834 | CP_ME_NRT_DATA | - |
| 0x0217 | 0x0085c | CP_ME_RB_DONE_DATA | - |
| 0x0219 | 0x00864 | CP_QUEUE_THRESH2 | - |
| 0x021b | 0x0086c | CP_MERCIU_SIZE | - |
| 0x021c | 0x00870 | CP_ROQ_ADDR | - |
| 0x021d | 0x00874 | CP_ROQ_DATA | - |
| 0x021e | 0x00878 | CP_MEQ_ADDR | - |
| 0x021f | 0x0087c | CP_MEQ_DATA | - |
| 0x0220 | 0x00880 | CP_MERCIU_ADDR | - |
| 0x0221 | 0x00884 | CP_MERCIU_DATA | - |
| 0x0222 | 0x00888 | CP_MERCIU_DATA2 | - |
| 0x0223 | 0x0088c | CP_PFP_UCODE_ADDR | - |
| 0x0224 | 0x00890 | CP_PFP_UCODE_DATA | - |
| 0x0225 | 0x00894 | CP_ME_RAM_WADDR | - |
| 0x0226 | 0x00898 | CP_ME_RAM_RADDR | - |
| 0x0227 | 0x0089c | CP_ME_RAM_DATA | - |
| 0x0228 | 0x008a0 | CP_SCRATCH_UMASK | - |
| 0x0229 | 0x008a4 | CP_SCRATCH_ADDR | - |
| 0x022a | 0x008a8 | CP_PREEMPT | - |
| 0x022c | 0x008b0 | CP_CNTL | - |
| 0x022d | 0x008b4 | CP_ME_CNTL | BUSY[29] bool; HALT[28] bool (layout from the shared A2xx/A3xx CP definition) |
| 0x022e | 0x008b8 | CP_DEBUG | PREDICATE_DISABLE[23] bool; PROG_END_PTR_ENABLE[24] bool; MIU_128BIT_WRITE_ENABLE[25] bool; PREFETCH_PASS_NOPS[26] bool; DYNAMIC_CLK_DISABLE[27] bool; PREFETCH_MATCH_DISABLE[28] bool; SIMPLE_ME_FLOW_CONTROL[30] bool; MIU_WRITE_PACK_DISABLE[31] bool (layout from the shared A2xx/A3xx CP definition) |
| 0x0231 | 0x008c4 | CP_DEBUG_ECO_CONTROL | - |
| 0x0232 | 0x008c8 | CP_DRAW_STATE_ADDR | - |
| 0x0240 | 0x00900 | CP_PROTECT[0..15].REG | BASE_ADDR[16:0]; MASK_LEN[28:24]; TRAP_WRITE[29]; TRAP_READ[30]<br>stride 1; instances at 0x0240, 0x0241, 0x0242, 0x0243, 0x0244, 0x0245, 0x0246, 0x0247, 0x0248, 0x0249, 0x024a, 0x024b, 0x024c, 0x024d, 0x024e, 0x024f |
| 0x0250 | 0x00940 | CP_PROTECT_CTRL | - |
| 0x04c0 | 0x01300 | CP_ST_BASE | - |
| 0x04ce | 0x01338 | CP_STQ_AVAIL | ST[6:0] uint (layout from the shared A2xx/A3xx CP definition) |
| 0x04d0 | 0x01340 | CP_MERCIU_STAT | - |
| 0x04d2 | 0x01348 | CP_WFI_PEND_CTR | - |
| 0x04d8 | 0x01360 | CP_HW_FAULT | - |
| 0x04da | 0x01368 | CP_PROTECT_STATUS | - |
| 0x04dd | 0x01374 | CP_EVENTS_IN_FLIGHT | - |
| 0x0500 | 0x01400 | CP_PERFCTR_CP_SEL_0 | whole register: enum a4xx_cp_perfcounter_select |
| 0x0501 | 0x01404 | CP_PERFCTR_CP_SEL_1 | whole register: enum a4xx_cp_perfcounter_select |
| 0x0502 | 0x01408 | CP_PERFCTR_CP_SEL_2 | whole register: enum a4xx_cp_perfcounter_select |
| 0x0503 | 0x0140c | CP_PERFCTR_CP_SEL_3 | whole register: enum a4xx_cp_perfcounter_select |
| 0x0504 | 0x01410 | CP_PERFCTR_CP_SEL_4 | whole register: enum a4xx_cp_perfcounter_select |
| 0x0505 | 0x01414 | CP_PERFCTR_CP_SEL_5 | whole register: enum a4xx_cp_perfcounter_select |
| 0x0506 | 0x01418 | CP_PERFCTR_CP_SEL_6 | whole register: enum a4xx_cp_perfcounter_select |
| 0x0507 | 0x0141c | CP_PERFCTR_CP_SEL_7 | whole register: enum a4xx_cp_perfcounter_select |
| 0x050b | 0x0142c | CP_PERFCOMBINER_SELECT | - |
| 0x0578 | 0x015e0 | CP_SCRATCH[0..22].REG | stride 1; instances at 0x0578, 0x0579, 0x057a, 0x057b, 0x057c, 0x057d, 0x057e, 0x057f, 0x0580, 0x0581, 0x0582, 0x0583, 0x0584, 0x0585, 0x0586, 0x0587, 0x0588, 0x0589, 0x058a, 0x058b, 0x058c, 0x058d, 0x058e |

### VBIF: memory bus interface

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x3000 | 0x0c000 | VBIF_VERSION | - |
| 0x3001 | 0x0c004 | VBIF_CLKON | FORCE_ON_TESTBUS[0] bool |
| 0x301c | 0x0c070 | VBIF_ABIT_SORT | - |
| 0x301d | 0x0c074 | VBIF_ABIT_SORT_CONF | - |
| 0x302a | 0x0c0a8 | VBIF_GATE_OFF_WRREQ_EN | - |
| 0x302c | 0x0c0b0 | VBIF_IN_RD_LIM_CONF0 | - |
| 0x302d | 0x0c0b4 | VBIF_IN_RD_LIM_CONF1 | - |
| 0x3030 | 0x0c0c0 | VBIF_IN_WR_LIM_CONF0 | - |
| 0x3031 | 0x0c0c4 | VBIF_IN_WR_LIM_CONF1 | - |
| 0x3049 | 0x0c124 | VBIF_ROUND_ROBIN_QOS_ARB | - |
| 0x30c0 | 0x0c300 | VBIF_PERF_CNT_EN0 | - |
| 0x30c1 | 0x0c304 | VBIF_PERF_CNT_EN1 | - |
| 0x30c2 | 0x0c308 | VBIF_PERF_CNT_EN2 | - |
| 0x30c3 | 0x0c30c | VBIF_PERF_CNT_EN3 | - |
| 0x30d0 | 0x0c340 | VBIF_PERF_CNT_SEL0 | whole register: enum a4xx_vbif_perfcounter_select |
| 0x30d1 | 0x0c344 | VBIF_PERF_CNT_SEL1 | whole register: enum a4xx_vbif_perfcounter_select |
| 0x30d2 | 0x0c348 | VBIF_PERF_CNT_SEL2 | whole register: enum a4xx_vbif_perfcounter_select |
| 0x30d3 | 0x0c34c | VBIF_PERF_CNT_SEL3 | whole register: enum a4xx_vbif_perfcounter_select |
| 0x30d8 | 0x0c360 | VBIF_PERF_CNT_LOW0 | - |
| 0x30d9 | 0x0c364 | VBIF_PERF_CNT_LOW1 | - |
| 0x30da | 0x0c368 | VBIF_PERF_CNT_LOW2 | - |
| 0x30db | 0x0c36c | VBIF_PERF_CNT_LOW3 | - |
| 0x30e0 | 0x0c380 | VBIF_PERF_CNT_HIGH0 | - |
| 0x30e1 | 0x0c384 | VBIF_PERF_CNT_HIGH1 | - |
| 0x30e2 | 0x0c388 | VBIF_PERF_CNT_HIGH2 | - |
| 0x30e3 | 0x0c38c | VBIF_PERF_CNT_HIGH3 | - |
| 0x3100 | 0x0c400 | VBIF_PERF_PWR_CNT_EN0 | - |
| 0x3101 | 0x0c404 | VBIF_PERF_PWR_CNT_EN1 | - |
| 0x3102 | 0x0c408 | VBIF_PERF_PWR_CNT_EN2 | - |

### UCHE: unified L2 cache

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0e80 | 0x03a00 | UCHE_CACHE_MODE_CONTROL | - |
| 0x0e83 | 0x03a0c | UCHE_TRAP_BASE_LO | - |
| 0x0e84 | 0x03a10 | UCHE_TRAP_BASE_HI | - |
| 0x0e88 | 0x03a20 | UCHE_CACHE_STATUS | - |
| 0x0e8a | 0x03a28 | UCHE_INVALIDATE0 | - |
| 0x0e8b | 0x03a2c | UCHE_INVALIDATE1 | - |
| 0x0e8c | 0x03a30 | UCHE_CACHE_WAYS_VFD | - |
| 0x0e8e | 0x03a38 | UCHE_PERFCTR_UCHE_SEL_0 | whole register: enum a4xx_uche_perfcounter_select |
| 0x0e8f | 0x03a3c | UCHE_PERFCTR_UCHE_SEL_1 | whole register: enum a4xx_uche_perfcounter_select |
| 0x0e90 | 0x03a40 | UCHE_PERFCTR_UCHE_SEL_2 | whole register: enum a4xx_uche_perfcounter_select |
| 0x0e91 | 0x03a44 | UCHE_PERFCTR_UCHE_SEL_3 | whole register: enum a4xx_uche_perfcounter_select |
| 0x0e92 | 0x03a48 | UCHE_PERFCTR_UCHE_SEL_4 | whole register: enum a4xx_uche_perfcounter_select |
| 0x0e93 | 0x03a4c | UCHE_PERFCTR_UCHE_SEL_5 | whole register: enum a4xx_uche_perfcounter_select |
| 0x0e94 | 0x03a50 | UCHE_PERFCTR_UCHE_SEL_6 | whole register: enum a4xx_uche_perfcounter_select |
| 0x0e95 | 0x03a54 | UCHE_PERFCTR_UCHE_SEL_7 | whole register: enum a4xx_uche_perfcounter_select |

### VSC: visibility stream (binning) control

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0c00 | 0x03000 | VSC_BIN_SIZE | WIDTH[4:0] uint, value >> 5; HEIGHT[9:5] uint, value >> 5 |
| 0x0c01 | 0x03004 | VSC_SIZE_ADDRESS | - |
| 0x0c02 | 0x03008 | VSC_SIZE_ADDRESS2 | - |
| 0x0c03 | 0x0300c | VSC_DEBUG_ECO_CONTROL | - |
| 0x0c08 | 0x03020 | VSC_PIPE_CONFIG[0..7].REG | X[9:0] uint; Y[19:10] uint; W[23:20] uint; H[27:24] uint<br>stride 1; instances at 0x0c08, 0x0c09, 0x0c0a, 0x0c0b, 0x0c0c, 0x0c0d, 0x0c0e, 0x0c0f |
| 0x0c10 | 0x03040 | VSC_PIPE_DATA_ADDRESS[0..7].REG | stride 1; instances at 0x0c10, 0x0c11, 0x0c12, 0x0c13, 0x0c14, 0x0c15, 0x0c16, 0x0c17 |
| 0x0c18 | 0x03060 | VSC_PIPE_DATA_LENGTH[0..7].REG | stride 1; instances at 0x0c18, 0x0c19, 0x0c1a, 0x0c1b, 0x0c1c, 0x0c1d, 0x0c1e, 0x0c1f |
| 0x0c41 | 0x03104 | VSC_PIPE_PARTIAL_POSN_1 | - |
| 0x0c50 | 0x03140 | VSC_PERFCTR_VSC_SEL_0 | whole register: enum a4xx_vsc_perfcounter_select |
| 0x0c51 | 0x03144 | VSC_PERFCTR_VSC_SEL_1 | whole register: enum a4xx_vsc_perfcounter_select |

### RB: render backend, GMEM, resolve

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0cc0 | 0x03300 | RB_GMEM_BASE_ADDR | GPU address of GMEM (OCMEM) >> 14, as the kernel programs it |
| 0x0cc7 | 0x0331c | RB_PERFCTR_RB_SEL_0 | whole register: enum a4xx_rb_perfcounter_select |
| 0x0cc8 | 0x03320 | RB_PERFCTR_RB_SEL_1 | whole register: enum a4xx_rb_perfcounter_select |
| 0x0cc9 | 0x03324 | RB_PERFCTR_RB_SEL_2 | whole register: enum a4xx_rb_perfcounter_select |
| 0x0cca | 0x03328 | RB_PERFCTR_RB_SEL_3 | whole register: enum a4xx_rb_perfcounter_select |
| 0x0ccb | 0x0332c | RB_PERFCTR_RB_SEL_4 | whole register: enum a4xx_rb_perfcounter_select |
| 0x0ccc | 0x03330 | RB_PERFCTR_RB_SEL_5 | whole register: enum a4xx_rb_perfcounter_select |
| 0x0ccd | 0x03334 | RB_PERFCTR_RB_SEL_6 | whole register: enum a4xx_rb_perfcounter_select |
| 0x0cce | 0x03338 | RB_PERFCTR_RB_SEL_7 | whole register: enum a4xx_rb_perfcounter_select |
| 0x0ccf | 0x0333c | RB_PERFCTR_CCU_SEL_0 | whole register: enum a4xx_ccu_perfcounter_select |
| 0x0cd0 | 0x03340 | RB_PERFCTR_CCU_SEL_1 | whole register: enum a4xx_ccu_perfcounter_select |
| 0x0cd1 | 0x03344 | RB_PERFCTR_CCU_SEL_2 | whole register: enum a4xx_ccu_perfcounter_select |
| 0x0cd2 | 0x03348 | RB_PERFCTR_CCU_SEL_3 | whole register: enum a4xx_ccu_perfcounter_select |
| 0x0ce0 | 0x03380 | RB_FRAME_BUFFER_DIMENSION | WIDTH[13:0] uint; HEIGHT[29:16] uint |
| 0x20a0 | 0x08280 | RB_MODE_CONTROL | WIDTH[5:0] uint, value >> 5 (unverified); HEIGHT[13:8] uint, value >> 5; ENABLE_GMEM[16] bool |
| 0x20a1 | 0x08284 | RB_RENDER_CONTROL | BINNING_PASS[0] bool; DISABLE_COLOR_PIPE[5] bool |
| 0x20a2 | 0x08288 | RB_MSAA_CONTROL | DISABLE[12] bool; SAMPLES[15:13] uint |
| 0x20a3 | 0x0828c | RB_RENDER_CONTROL2 | COORD_MASK[3:0] hex; SAMPLEMASK[4] bool; FACENESS[5] bool; SAMPLEID[6] bool; MSAA_SAMPLES[9:7] uint; SAMPLEID_HR[11] bool; IJ_PERSP_PIXEL[12] bool; IJ_PERSP_CENTROID[13] bool (unverified); IJ_PERSP_SAMPLE[14] bool; SIZE[15] bool (unverified) |
| 0x20a4 | 0x08290 | RB_MRT[0..7].CONTROL | READ_DEST_ENABLE[3] bool; BLEND[4] bool; BLEND2[5] bool; ROP_ENABLE[6] bool; ROP_CODE[11:8] enum a3xx_rop_code; COMPONENT_ENABLE[27:24] hex<br>stride 5; instances at 0x20a4, 0x20a9, 0x20ae, 0x20b3, 0x20b8, 0x20bd, 0x20c2, 0x20c7 |
| 0x20a5 | 0x08294 | RB_MRT[0..7].BUF_INFO | COLOR_FORMAT[5:0] enum a4xx_color_fmt; COLOR_TILE_MODE[7:6] enum a4xx_tile_mode; DITHER_MODE[10:9] enum adreno_rb_dither_mode; COLOR_SWAP[12:11] enum a3xx_color_swap; COLOR_SRGB[13] bool; COLOR_BUF_PITCH[31:14] uint, value >> 4 (unverified)<br>stride 5; instances at 0x20a5, 0x20aa, 0x20af, 0x20b4, 0x20b9, 0x20be, 0x20c3, 0x20c8 |
| 0x20a6 | 0x08298 | RB_MRT[0..7].BASE | stride 5; instances at 0x20a6, 0x20ab, 0x20b0, 0x20b5, 0x20ba, 0x20bf, 0x20c4, 0x20c9 |
| 0x20a7 | 0x0829c | RB_MRT[0..7].CONTROL3 | STRIDE[25:3] uint<br>stride 5; instances at 0x20a7, 0x20ac, 0x20b1, 0x20b6, 0x20bb, 0x20c0, 0x20c5, 0x20ca |
| 0x20a8 | 0x082a0 | RB_MRT[0..7].BLEND_CONTROL | RGB_SRC_FACTOR[4:0] enum adreno_rb_blend_factor; RGB_BLEND_OPCODE[7:5] enum a3xx_rb_blend_opcode; RGB_DEST_FACTOR[12:8] enum adreno_rb_blend_factor; ALPHA_SRC_FACTOR[20:16] enum adreno_rb_blend_factor; ALPHA_BLEND_OPCODE[23:21] enum a3xx_rb_blend_opcode; ALPHA_DEST_FACTOR[28:24] enum adreno_rb_blend_factor<br>stride 5; instances at 0x20a8, 0x20ad, 0x20b2, 0x20b7, 0x20bc, 0x20c1, 0x20c6, 0x20cb |
| 0x20cc | 0x08330 | RB_CLEAR_COLOR_DW0 | - |
| 0x20cd | 0x08334 | RB_CLEAR_COLOR_DW1 | - |
| 0x20ce | 0x08338 | RB_CLEAR_COLOR_DW2 | - |
| 0x20cf | 0x0833c | RB_CLEAR_COLOR_DW3 | - |
| 0x20f0 | 0x083c0 | RB_BLEND_RED | UINT[7:0] hex; SINT[15:8] hex; FLOAT[31:16] float |
| 0x20f1 | 0x083c4 | RB_BLEND_RED_F32 | whole register: float |
| 0x20f2 | 0x083c8 | RB_BLEND_GREEN | UINT[7:0] hex; SINT[15:8] hex; FLOAT[31:16] float |
| 0x20f3 | 0x083cc | RB_BLEND_GREEN_F32 | whole register: float |
| 0x20f4 | 0x083d0 | RB_BLEND_BLUE | UINT[7:0] hex; SINT[15:8] hex; FLOAT[31:16] float |
| 0x20f5 | 0x083d4 | RB_BLEND_BLUE_F32 | whole register: float |
| 0x20f6 | 0x083d8 | RB_BLEND_ALPHA | UINT[7:0] hex; SINT[15:8] hex; FLOAT[31:16] float |
| 0x20f7 | 0x083dc | RB_BLEND_ALPHA_F32 | whole register: float |
| 0x20f8 | 0x083e0 | RB_ALPHA_CONTROL | ALPHA_REF[7:0] hex; ALPHA_TEST[8] bool; ALPHA_TEST_FUNC[11:9] enum adreno_compare_func |
| 0x20f9 | 0x083e4 | RB_FS_OUTPUT | ENABLE_BLEND[7:0]; INDEPENDENT_BLEND[8] bool; SAMPLE_MASK[31:16] (unverified) |
| 0x20fa | 0x083e8 | RB_SAMPLE_COUNT_CONTROL | COPY[1] bool; ADDR[31:2], value >> 2 |
| 0x20fb | 0x083ec | RB_RENDER_COMPONENTS | RT0[3:0]; RT1[7:4]; RT2[11:8]; RT3[15:12]; RT4[19:16]; RT5[23:20]; RT6[27:24]; RT7[31:28] |
| 0x20fc | 0x083f0 | RB_COPY_CONTROL | MSAA_RESOLVE[1:0] enum a3xx_msaa_samples (unverified); MODE[6:4] enum adreno_rb_copy_control_mode; FASTCLEAR[11:8] hex; GMEM_BASE[31:14] hex, value >> 14 |
| 0x20fd | 0x083f4 | RB_COPY_DEST_BASE | BASE[31:5] hex, value >> 5 |
| 0x20fe | 0x083f8 | RB_COPY_DEST_PITCH | PITCH[31:0] uint, value >> 5 |
| 0x20ff | 0x083fc | RB_COPY_DEST_INFO | FORMAT[7:2] enum a4xx_color_fmt; SWAP[9:8] enum a3xx_color_swap; DITHER_MODE[11:10] enum adreno_rb_dither_mode; COMPONENT_ENABLE[17:14] hex; ENDIAN[20:18] enum adreno_rb_surface_endian; TILE[25:24] enum a4xx_tile_mode |
| 0x2100 | 0x08400 | RB_FS_OUTPUT_REG | MRT[3:0] uint; FRAG_WRITES_Z[5] bool |
| 0x2101 | 0x08404 | RB_DEPTH_CONTROL | FRAG_WRITES_Z[0] bool (unverified); Z_TEST_ENABLE[1] bool; Z_WRITE_ENABLE[2] bool; ZFUNC[6:4] enum adreno_compare_func; Z_CLAMP_ENABLE[7] bool; EARLY_Z_DISABLE[16] bool; FORCE_FRAGZ_TO_FS[17] bool; Z_READ_ENABLE[31] bool |
| 0x2102 | 0x08408 | RB_DEPTH_CLEAR | - |
| 0x2103 | 0x0840c | RB_DEPTH_INFO | DEPTH_FORMAT[1:0] enum a4xx_depth_format; DEPTH_BASE[31:12] hex, value >> 12 |
| 0x2104 | 0x08410 | RB_DEPTH_PITCH | whole register: uint |
| 0x2105 | 0x08414 | RB_DEPTH_PITCH2 | whole register: uint |
| 0x2106 | 0x08418 | RB_STENCIL_CONTROL | STENCIL_ENABLE[0] bool; STENCIL_ENABLE_BF[1] bool; STENCIL_READ[2] bool (unverified); FUNC[10:8] enum adreno_compare_func; FAIL[13:11] enum adreno_stencil_op; ZPASS[16:14] enum adreno_stencil_op; ZFAIL[19:17] enum adreno_stencil_op; FUNC_BF[22:20] enum adreno_compare_func; FAIL_BF[25:23] enum adreno_stencil_op; ZPASS_BF[28:26] enum adreno_stencil_op; ZFAIL_BF[31:29] enum adreno_stencil_op |
| 0x2107 | 0x0841c | RB_STENCIL_CONTROL2 | STENCIL_BUFFER[0] bool (unverified) |
| 0x2108 | 0x08420 | RB_STENCIL_INFO | SEPARATE_STENCIL[0] bool; STENCIL_BASE[31:12] hex, value >> 12 |
| 0x2109 | 0x08424 | RB_STENCIL_PITCH | whole register: uint |
| 0x210b | 0x0842c | RB_STENCILREFMASK | STENCILREF[7:0] hex; STENCILMASK[15:8] hex; STENCILWRITEMASK[23:16] hex |
| 0x210c | 0x08430 | RB_STENCILREFMASK_BF | STENCILREF[7:0] hex; STENCILMASK[15:8] hex; STENCILWRITEMASK[23:16] hex |
| 0x210d | 0x08434 | RB_BIN_OFFSET | WINDOW_OFFSET_DISABLE[31] bool; X[14:0] uint; Y[30:16] uint |
| 0x2120 | 0x08480 | RB_VPORT_Z_CLAMP[0..15].MIN | stride 2; instances at 0x2120, 0x2122, 0x2124, 0x2126, 0x2128, 0x212a, 0x212c, 0x212e, 0x2130, 0x2132, 0x2134, 0x2136, 0x2138, 0x213a, 0x213c, 0x213e |
| 0x2121 | 0x08484 | RB_VPORT_Z_CLAMP[0..15].MAX | stride 2; instances at 0x2121, 0x2123, 0x2125, 0x2127, 0x2129, 0x212b, 0x212d, 0x212f, 0x2131, 0x2133, 0x2135, 0x2137, 0x2139, 0x213b, 0x213d, 0x213f |

### GRAS: rasterizer, clipper, scissor, depth

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0c80 | 0x03200 | GRAS_TSE_STATUS | - |
| 0x0c81 | 0x03204 | GRAS_DEBUG_ECO_CONTROL | - |
| 0x0c88 | 0x03220 | GRAS_PERFCTR_TSE_SEL_0 | whole register: enum a4xx_gras_tse_perfcounter_select |
| 0x0c89 | 0x03224 | GRAS_PERFCTR_TSE_SEL_1 | whole register: enum a4xx_gras_tse_perfcounter_select |
| 0x0c8a | 0x03228 | GRAS_PERFCTR_TSE_SEL_2 | whole register: enum a4xx_gras_tse_perfcounter_select |
| 0x0c8b | 0x0322c | GRAS_PERFCTR_TSE_SEL_3 | whole register: enum a4xx_gras_tse_perfcounter_select |
| 0x0c8c | 0x03230 | GRAS_PERFCTR_RAS_SEL_0 | whole register: enum a4xx_gras_ras_perfcounter_select |
| 0x0c8d | 0x03234 | GRAS_PERFCTR_RAS_SEL_1 | whole register: enum a4xx_gras_ras_perfcounter_select |
| 0x0c8e | 0x03238 | GRAS_PERFCTR_RAS_SEL_2 | whole register: enum a4xx_gras_ras_perfcounter_select |
| 0x0c8f | 0x0323c | GRAS_PERFCTR_RAS_SEL_3 | whole register: enum a4xx_gras_ras_perfcounter_select |
| 0x2000 | 0x08000 | GRAS_CL_CLIP_CNTL | CLIP_DISABLE[15] bool; ZNEAR_CLIP_DISABLE[16] bool; ZFAR_CLIP_DISABLE[17] bool; ZERO_GB_SCALE_Z[22] bool |
| 0x2003 | 0x0800c | GRAS_CNTL | IJ_PERSP[0] bool; IJ_LINEAR[1] bool |
| 0x2004 | 0x08010 | GRAS_CL_GB_CLIP_ADJ | HORZ[9:0] uint; VERT[19:10] uint |
| 0x2008 | 0x08020 | GRAS_CL_VPORT_XOFFSET_0 | whole register: float |
| 0x2009 | 0x08024 | GRAS_CL_VPORT_XSCALE_0 | whole register: float |
| 0x200a | 0x08028 | GRAS_CL_VPORT_YOFFSET_0 | whole register: float |
| 0x200b | 0x0802c | GRAS_CL_VPORT_YSCALE_0 | whole register: float |
| 0x200c | 0x08030 | GRAS_CL_VPORT_ZOFFSET_0 | whole register: float |
| 0x200d | 0x08034 | GRAS_CL_VPORT_ZSCALE_0 | whole register: float |
| 0x2070 | 0x081c0 | GRAS_SU_POINT_MINMAX | MIN[15:0] unsigned fixed point, 4 fraction bits; MAX[31:16] unsigned fixed point, 4 fraction bits |
| 0x2071 | 0x081c4 | GRAS_SU_POINT_SIZE | whole register: signed fixed point, 4 fraction bits |
| 0x2073 | 0x081cc | GRAS_ALPHA_CONTROL | ALPHA_TEST_ENABLE[2] bool; FORCE_FRAGZ_TO_FS[3] bool |
| 0x2074 | 0x081d0 | GRAS_SU_POLY_OFFSET_SCALE | whole register: float |
| 0x2075 | 0x081d4 | GRAS_SU_POLY_OFFSET_OFFSET | whole register: float |
| 0x2076 | 0x081d8 | GRAS_SU_POLY_OFFSET_CLAMP | whole register: float |
| 0x2077 | 0x081dc | GRAS_DEPTH_CONTROL | FORMAT[1:0] enum a4xx_depth_format |
| 0x2078 | 0x081e0 | GRAS_SU_MODE_CONTROL | CULL_FRONT[0] bool; CULL_BACK[1] bool; FRONT_CW[2] bool; LINEHALFWIDTH[10:3] signed fixed point, 2 fraction bits; POLY_OFFSET[11] bool; MSAA_ENABLE[13] bool; RENDERING_PASS[20] bool |
| 0x207b | 0x081ec | GRAS_SC_CONTROL | RENDER_MODE[3:2] enum a3xx_render_mode (unverified); MSAA_SAMPLES[9:7] uint; MSAA_DISABLE[11] bool; RASTER_MODE[15:12] |
| 0x207c | 0x081f0 | GRAS_SC_SCREEN_SCISSOR_TL | WINDOW_OFFSET_DISABLE[31] bool; X[14:0] uint; Y[30:16] uint |
| 0x207d | 0x081f4 | GRAS_SC_SCREEN_SCISSOR_BR | WINDOW_OFFSET_DISABLE[31] bool; X[14:0] uint; Y[30:16] uint |
| 0x209c | 0x08270 | GRAS_SC_WINDOW_SCISSOR_BR | WINDOW_OFFSET_DISABLE[31] bool; X[14:0] uint; Y[30:16] uint |
| 0x209d | 0x08274 | GRAS_SC_WINDOW_SCISSOR_TL | WINDOW_OFFSET_DISABLE[31] bool; X[14:0] uint; Y[30:16] uint |
| 0x209e | 0x08278 | GRAS_SC_EXTENT_WINDOW_BR | WINDOW_OFFSET_DISABLE[31] bool; X[14:0] uint; Y[30:16] uint |
| 0x209f | 0x0827c | GRAS_SC_EXTENT_WINDOW_TL | WINDOW_OFFSET_DISABLE[31] bool; X[14:0] uint; Y[30:16] uint |

### PC: primitive control, tessellation

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0d00 | 0x03400 | PC_BINNING_COMMAND | BINNING_ENABLE[0] bool |
| 0x0d08 | 0x03420 | PC_TESSFACTOR_ADDR | - |
| 0x0d0c | 0x03430 | PC_DRAWCALL_SETUP_OVERRIDE | - |
| 0x0d10 | 0x03440 | PC_PERFCTR_PC_SEL_0 | whole register: enum a4xx_pc_perfcounter_select |
| 0x0d11 | 0x03444 | PC_PERFCTR_PC_SEL_1 | whole register: enum a4xx_pc_perfcounter_select |
| 0x0d12 | 0x03448 | PC_PERFCTR_PC_SEL_2 | whole register: enum a4xx_pc_perfcounter_select |
| 0x0d13 | 0x0344c | PC_PERFCTR_PC_SEL_3 | whole register: enum a4xx_pc_perfcounter_select |
| 0x0d14 | 0x03450 | PC_PERFCTR_PC_SEL_4 | whole register: enum a4xx_pc_perfcounter_select |
| 0x0d15 | 0x03454 | PC_PERFCTR_PC_SEL_5 | whole register: enum a4xx_pc_perfcounter_select |
| 0x0d16 | 0x03458 | PC_PERFCTR_PC_SEL_6 | whole register: enum a4xx_pc_perfcounter_select |
| 0x0d17 | 0x0345c | PC_PERFCTR_PC_SEL_7 | whole register: enum a4xx_pc_perfcounter_select |
| 0x21c0 | 0x08700 | PC_BIN_BASE | - |
| 0x21c2 | 0x08708 | PC_VSTREAM_CONTROL | SIZE[21:16] uint; N[26:22] uint |
| 0x21c4 | 0x08710 | PC_PRIM_VTX_CNTL | VAROUT[3:0] uint; PRIMITIVE_RESTART[20] bool; PROVOKING_VTX_LAST[25] bool; PSIZE[26] bool |
| 0x21c5 | 0x08714 | PC_PRIM_VTX_CNTL2 | POLYMODE_FRONT_PTYPE[2:0] enum adreno_pa_su_sc_draw; POLYMODE_BACK_PTYPE[5:3] enum adreno_pa_su_sc_draw; POLYMODE_ENABLE[6] bool |
| 0x21c6 | 0x08718 | PC_RESTART_INDEX | - |
| 0x21e5 | 0x08794 | PC_GS_PARAM | MAX_VERTICES[9:0] uint; INVOCATIONS[15:11] uint; PRIMTYPE[24:23] enum adreno_pa_su_sc_draw; LAYER[31] bool |
| 0x21e7 | 0x0879c | PC_HS_PARAM | VERTICES_OUT[5:0] uint; SPACING[22:21] enum a4xx_tess_spacing; CW[23] bool; CONNECTED[24] bool |

### VFD: vertex fetch and decode

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0e40 | 0x03900 | VFD_DEBUG_CONTROL | - |
| 0x0e43 | 0x0390c | VFD_PERFCTR_VFD_SEL_0 | whole register: enum a4xx_vfd_perfcounter_select |
| 0x0e44 | 0x03910 | VFD_PERFCTR_VFD_SEL_1 | whole register: enum a4xx_vfd_perfcounter_select |
| 0x0e45 | 0x03914 | VFD_PERFCTR_VFD_SEL_2 | whole register: enum a4xx_vfd_perfcounter_select |
| 0x0e46 | 0x03918 | VFD_PERFCTR_VFD_SEL_3 | whole register: enum a4xx_vfd_perfcounter_select |
| 0x0e47 | 0x0391c | VFD_PERFCTR_VFD_SEL_4 | whole register: enum a4xx_vfd_perfcounter_select |
| 0x0e48 | 0x03920 | VFD_PERFCTR_VFD_SEL_5 | whole register: enum a4xx_vfd_perfcounter_select |
| 0x0e49 | 0x03924 | VFD_PERFCTR_VFD_SEL_6 | whole register: enum a4xx_vfd_perfcounter_select |
| 0x0e4a | 0x03928 | VFD_PERFCTR_VFD_SEL_7 | whole register: enum a4xx_vfd_perfcounter_select |
| 0x2200 | 0x08800 | VFD_CONTROL_0 | TOTALATTRTOVS[7:0] uint; BYPASSATTROVS[16:9] uint; STRMDECINSTRCNT[25:20] uint; STRMFETCHINSTRCNT[31:26] uint |
| 0x2201 | 0x08804 | VFD_CONTROL_1 | MAXSTORAGE[15:0] uint; REGID4VTX[23:16] regid; REGID4INST[31:24] regid |
| 0x2202 | 0x08808 | VFD_CONTROL_2 | - |
| 0x2203 | 0x0880c | VFD_CONTROL_3 | REGID_VTXCNT[15:8] regid; REGID_TESSX[23:16] regid; REGID_TESSY[31:24] regid |
| 0x2204 | 0x08810 | VFD_CONTROL_4 | - |
| 0x2208 | 0x08820 | VFD_INDEX_OFFSET | - |
| 0x220a | 0x08828 | VFD_FETCH[0..31].INSTR_0 | FETCHSIZE[6:0] uint; BUFSTRIDE[16:7] uint; SWITCHNEXT[19] bool; INSTANCED[20] bool<br>stride 4; instances at 0x220a, 0x220e, 0x2212, 0x2216, 0x221a, 0x221e, 0x2222, 0x2226, 0x222a, 0x222e, 0x2232, 0x2236, 0x223a, 0x223e, 0x2242, 0x2246, 0x224a, 0x224e, 0x2252, 0x2256, 0x225a, 0x225e, 0x2262, 0x2266, 0x226a, 0x226e, 0x2272, 0x2276, 0x227a, 0x227e, 0x2282, 0x2286 |
| 0x220b | 0x0882c | VFD_FETCH[0..31].INSTR_1 | stride 4; instances at 0x220b, 0x220f, 0x2213, 0x2217, 0x221b, 0x221f, 0x2223, 0x2227, 0x222b, 0x222f, 0x2233, 0x2237, 0x223b, 0x223f, 0x2243, 0x2247, 0x224b, 0x224f, 0x2253, 0x2257, 0x225b, 0x225f, 0x2263, 0x2267, 0x226b, 0x226f, 0x2273, 0x2277, 0x227b, 0x227f, 0x2283, 0x2287 |
| 0x220c | 0x08830 | VFD_FETCH[0..31].INSTR_2 | SIZE[31:0]<br>stride 4; instances at 0x220c, 0x2210, 0x2214, 0x2218, 0x221c, 0x2220, 0x2224, 0x2228, 0x222c, 0x2230, 0x2234, 0x2238, 0x223c, 0x2240, 0x2244, 0x2248, 0x224c, 0x2250, 0x2254, 0x2258, 0x225c, 0x2260, 0x2264, 0x2268, 0x226c, 0x2270, 0x2274, 0x2278, 0x227c, 0x2280, 0x2284, 0x2288 |
| 0x220d | 0x08834 | VFD_FETCH[0..31].INSTR_3 | STEPRATE[8:0] uint<br>stride 4; instances at 0x220d, 0x2211, 0x2215, 0x2219, 0x221d, 0x2221, 0x2225, 0x2229, 0x222d, 0x2231, 0x2235, 0x2239, 0x223d, 0x2241, 0x2245, 0x2249, 0x224d, 0x2251, 0x2255, 0x2259, 0x225d, 0x2261, 0x2265, 0x2269, 0x226d, 0x2271, 0x2275, 0x2279, 0x227d, 0x2281, 0x2285, 0x2289 |
| 0x228a | 0x08a28 | VFD_DECODE[0..31].INSTR | WRITEMASK[3:0] hex; CONSTFILL[4] bool (unverified); FORMAT[11:6] enum a4xx_vtx_fmt; REGID[19:12] regid; INT[20] bool; SWAP[23:22] enum a3xx_color_swap; SHIFTCNT[28:24] uint; LASTCOMPVALID[29] bool; SWITCHNEXT[30] bool<br>stride 1; instances at 0x228a, 0x228b, 0x228c, 0x228d, 0x228e, 0x228f, 0x2290, 0x2291, 0x2292, 0x2293, 0x2294, 0x2295, 0x2296, 0x2297, 0x2298, 0x2299, 0x229a, 0x229b, 0x229c, 0x229d, 0x229e, 0x229f, 0x22a0, 0x22a1, 0x22a2, 0x22a3, 0x22a4, 0x22a5, 0x22a6, 0x22a7, 0x22a8, 0x22a9 |

### VPC: varying packing

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0e60 | 0x03980 | VPC_DEBUG_RAM_SEL | - |
| 0x0e61 | 0x03984 | VPC_DEBUG_RAM_READ | - |
| 0x0e64 | 0x03990 | VPC_DEBUG_ECO_CONTROL | - |
| 0x0e65 | 0x03994 | VPC_PERFCTR_VPC_SEL_0 | whole register: enum a4xx_vpc_perfcounter_select |
| 0x0e66 | 0x03998 | VPC_PERFCTR_VPC_SEL_1 | whole register: enum a4xx_vpc_perfcounter_select |
| 0x0e67 | 0x0399c | VPC_PERFCTR_VPC_SEL_2 | whole register: enum a4xx_vpc_perfcounter_select |
| 0x0e68 | 0x039a0 | VPC_PERFCTR_VPC_SEL_3 | whole register: enum a4xx_vpc_perfcounter_select |
| 0x2140 | 0x08500 | VPC_ATTR | TOTALATTR[8:0] uint; PSIZE[9] bool; THRDASSIGN[13:12] uint; ENABLE[25] bool |
| 0x2141 | 0x08504 | VPC_PACK | NUMBYPASSVAR[7:0] uint; NUMFPNONPOSVAR[15:8] uint; NUMNONPOSVSVAR[23:16] uint |
| 0x2142 | 0x08508 | VPC_VARYING_INTERP[0..7].MODE | stride 1; instances at 0x2142, 0x2143, 0x2144, 0x2145, 0x2146, 0x2147, 0x2148, 0x2149 |
| 0x214a | 0x08528 | VPC_VARYING_PS_REPL[0..7].MODE | stride 1; instances at 0x214a, 0x214b, 0x214c, 0x214d, 0x214e, 0x214f, 0x2150, 0x2151 |
| 0x216e | 0x085b8 | VPC_SO_FLUSH_WADDR_3 | - |

### SP: shader processors

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0ec0 | 0x03b00 | SP_VS_STATUS | - |
| 0x0ec3 | 0x03b0c | SP_MODE_CONTROL | - |
| 0x0ec4 | 0x03b10 | SP_PERFCTR_SP_SEL_0 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ec5 | 0x03b14 | SP_PERFCTR_SP_SEL_1 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ec6 | 0x03b18 | SP_PERFCTR_SP_SEL_2 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ec7 | 0x03b1c | SP_PERFCTR_SP_SEL_3 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ec8 | 0x03b20 | SP_PERFCTR_SP_SEL_4 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ec9 | 0x03b24 | SP_PERFCTR_SP_SEL_5 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0eca | 0x03b28 | SP_PERFCTR_SP_SEL_6 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ecb | 0x03b2c | SP_PERFCTR_SP_SEL_7 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ecc | 0x03b30 | SP_PERFCTR_SP_SEL_8 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ecd | 0x03b34 | SP_PERFCTR_SP_SEL_9 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ece | 0x03b38 | SP_PERFCTR_SP_SEL_10 | whole register: enum a4xx_sp_perfcounter_select |
| 0x0ecf | 0x03b3c | SP_PERFCTR_SP_SEL_11 | whole register: enum a4xx_sp_perfcounter_select |
| 0x22c0 | 0x08b00 | SP_SP_CTRL_REG | BINNING_PASS[19] bool |
| 0x22c1 | 0x08b04 | SP_INSTR_CACHE_CTRL | VS_BUFFER[7] bool; FS_BUFFER[8] bool; INSTR_BUFFER[10] bool |
| 0x22c4 | 0x08b10 | SP_VS_CTRL_REG0 | THREADMODE[0] enum a3xx_threadmode; VARYING[1] bool (unverified); CACHEINVALID[2] bool (unverified); HALFREGFOOTPRINT[9:4] uint; FULLREGFOOTPRINT[15:10] uint; INOUTREGOVERLAP[19:18] uint (unverified); THREADSIZE[20] enum a3xx_threadsize; SUPERTHREADMODE[21] bool; PIXLODENABLE[22] bool |
| 0x22c5 | 0x08b14 | SP_VS_CTRL_REG1 | CONSTLENGTH[7:0] uint; INITIALOUTSTANDING[30:24] uint |
| 0x22c6 | 0x08b18 | SP_VS_PARAM_REG | POSREGID[7:0] regid; PSIZEREGID[15:8] regid; TOTALVSOUTVAR[31:20] uint |
| 0x22c7 | 0x08b1c | SP_VS_OUT[0..15].REG | A_REGID[8:0] regid; A_COMPMASK[12:9] hex; B_REGID[24:16] regid; B_COMPMASK[28:25] hex<br>stride 1; instances at 0x22c7, 0x22c8, 0x22c9, 0x22ca, 0x22cb, 0x22cc, 0x22cd, 0x22ce, 0x22cf, 0x22d0, 0x22d1, 0x22d2, 0x22d3, 0x22d4, 0x22d5, 0x22d6 |
| 0x22d8 | 0x08b60 | SP_VS_VPC_DST[0..7].REG | OUTLOC0[7:0] uint; OUTLOC1[15:8] uint; OUTLOC2[23:16] uint; OUTLOC3[31:24] uint<br>stride 1; instances at 0x22d8, 0x22d9, 0x22da, 0x22db, 0x22dc, 0x22dd, 0x22de, 0x22df |
| 0x22e0 | 0x08b80 | SP_VS_OBJ_OFFSET_REG | CONSTOBJECTOFFSET[24:16] uint; SHADEROBJOFFSET[31:25] uint |
| 0x22e1 | 0x08b84 | SP_VS_OBJ_START | - |
| 0x22e2 | 0x08b88 | SP_VS_PVT_MEM_PARAM | MEMSIZEPERITEM[7:0], value >> 9; HWSTACKOFFSET[23:8] uint, value >> 9; HWSTACKSIZEPERTHREAD[31:24] |
| 0x22e3 | 0x08b8c | SP_VS_PVT_MEM_ADDR | - |
| 0x22e4 | 0x08b90 | SP_VS_PVT_MEM_SIZE | TOTALPVTMEMSIZE[17:0], value >> 10 |
| 0x22e5 | 0x08b94 | SP_VS_LENGTH_REG | whole register: uint |
| 0x22e8 | 0x08ba0 | SP_FS_CTRL_REG0 | THREADMODE[0] enum a3xx_threadmode; VARYING[1] bool (unverified); CACHEINVALID[2] bool (unverified); HALFREGFOOTPRINT[9:4] uint; FULLREGFOOTPRINT[15:10] uint; INOUTREGOVERLAP[19:18] uint (unverified); THREADSIZE[20] enum a3xx_threadsize; SUPERTHREADMODE[21] bool; PIXLODENABLE[22] bool |
| 0x22e9 | 0x08ba4 | SP_FS_CTRL_REG1 | CONSTLENGTH[7:0] uint; FACENESS[19] bool; VARYING[20] bool; FRAGCOORD[21] bool |
| 0x22ea | 0x08ba8 | SP_FS_OBJ_OFFSET_REG | CONSTOBJECTOFFSET[24:16] uint; SHADEROBJOFFSET[31:25] uint |
| 0x22eb | 0x08bac | SP_FS_OBJ_START | - |
| 0x22ec | 0x08bb0 | SP_FS_PVT_MEM_PARAM | MEMSIZEPERITEM[7:0], value >> 9; HWSTACKOFFSET[23:8] uint, value >> 9; HWSTACKSIZEPERTHREAD[31:24] |
| 0x22ed | 0x08bb4 | SP_FS_PVT_MEM_ADDR | - |
| 0x22ee | 0x08bb8 | SP_FS_PVT_MEM_SIZE | TOTALPVTMEMSIZE[17:0], value >> 10 |
| 0x22ef | 0x08bbc | SP_FS_LENGTH_REG | whole register: uint |
| 0x22f0 | 0x08bc0 | SP_FS_OUTPUT_REG | MRT[3:0] uint; DEPTH_ENABLE[7] bool; DEPTH_REGID[15:8] regid; SAMPLEMASK_REGID[31:24] regid |
| 0x22f1 | 0x08bc4 | SP_FS_MRT[0..7].REG | REGID[7:0] regid; HALF_PRECISION[8] bool; COLOR_SINT[10] bool; COLOR_UINT[11] bool; MRTFORMAT[17:12] enum a4xx_color_fmt; COLOR_SRGB[18] bool<br>stride 1; instances at 0x22f1, 0x22f2, 0x22f3, 0x22f4, 0x22f5, 0x22f6, 0x22f7, 0x22f8 |
| 0x2300 | 0x08c00 | SP_CS_CTRL_REG0 | THREADMODE[0] enum a3xx_threadmode; VARYING[1] bool (unverified); CACHEINVALID[2] bool (unverified); HALFREGFOOTPRINT[9:4] uint; FULLREGFOOTPRINT[15:10] uint; INOUTREGOVERLAP[19:18] uint (unverified); THREADSIZE[20] enum a3xx_threadsize; SUPERTHREADMODE[21] bool; PIXLODENABLE[22] bool |
| 0x2301 | 0x08c04 | SP_CS_OBJ_OFFSET_REG | - |
| 0x2302 | 0x08c08 | SP_CS_OBJ_START | - |
| 0x2303 | 0x08c0c | SP_CS_PVT_MEM_PARAM | MEMSIZEPERITEM[7:0], value >> 9; HWSTACKOFFSET[23:8] uint, value >> 9; HWSTACKSIZEPERTHREAD[31:24] |
| 0x2304 | 0x08c10 | SP_CS_PVT_MEM_ADDR | - |
| 0x2305 | 0x08c14 | SP_CS_PVT_MEM_SIZE | TOTALPVTMEMSIZE[17:0], value >> 10 |
| 0x2306 | 0x08c18 | SP_CS_LENGTH_REG | whole register: uint |
| 0x230d | 0x08c34 | SP_HS_OBJ_OFFSET_REG | CONSTOBJECTOFFSET[24:16] uint; SHADEROBJOFFSET[31:25] uint |
| 0x230e | 0x08c38 | SP_HS_OBJ_START | - |
| 0x230f | 0x08c3c | SP_HS_PVT_MEM_PARAM | MEMSIZEPERITEM[7:0], value >> 9; HWSTACKOFFSET[23:8] uint, value >> 9; HWSTACKSIZEPERTHREAD[31:24] |
| 0x2310 | 0x08c40 | SP_HS_PVT_MEM_ADDR | - |
| 0x2311 | 0x08c44 | SP_HS_PVT_MEM_SIZE | TOTALPVTMEMSIZE[17:0], value >> 10 |
| 0x2312 | 0x08c48 | SP_HS_LENGTH_REG | whole register: uint |
| 0x231a | 0x08c68 | SP_DS_PARAM_REG | POSREGID[7:0] regid; TOTALGSOUTVAR[31:20] uint |
| 0x231b | 0x08c6c | SP_DS_OUT[0..15].REG | A_REGID[8:0] regid; A_COMPMASK[12:9] hex; B_REGID[24:16] regid; B_COMPMASK[28:25] hex<br>stride 1; instances at 0x231b, 0x231c, 0x231d, 0x231e, 0x231f, 0x2320, 0x2321, 0x2322, 0x2323, 0x2324, 0x2325, 0x2326, 0x2327, 0x2328, 0x2329, 0x232a |
| 0x232c | 0x08cb0 | SP_DS_VPC_DST[0..7].REG | OUTLOC0[7:0] uint; OUTLOC1[15:8] uint; OUTLOC2[23:16] uint; OUTLOC3[31:24] uint<br>stride 1; instances at 0x232c, 0x232d, 0x232e, 0x232f, 0x2330, 0x2331, 0x2332, 0x2333 |
| 0x2334 | 0x08cd0 | SP_DS_OBJ_OFFSET_REG | CONSTOBJECTOFFSET[24:16] uint; SHADEROBJOFFSET[31:25] uint |
| 0x2335 | 0x08cd4 | SP_DS_OBJ_START | - |
| 0x2336 | 0x08cd8 | SP_DS_PVT_MEM_PARAM | MEMSIZEPERITEM[7:0], value >> 9; HWSTACKOFFSET[23:8] uint, value >> 9; HWSTACKSIZEPERTHREAD[31:24] |
| 0x2337 | 0x08cdc | SP_DS_PVT_MEM_ADDR | - |
| 0x2338 | 0x08ce0 | SP_DS_PVT_MEM_SIZE | TOTALPVTMEMSIZE[17:0], value >> 10 |
| 0x2339 | 0x08ce4 | SP_DS_LENGTH_REG | whole register: uint |
| 0x2341 | 0x08d04 | SP_GS_PARAM_REG | POSREGID[7:0] regid; PRIMREGID[15:8] regid; TOTALGSOUTVAR[31:20] uint |
| 0x2342 | 0x08d08 | SP_GS_OUT[0..15].REG | A_REGID[8:0] regid; A_COMPMASK[12:9] hex; B_REGID[24:16] regid; B_COMPMASK[28:25] hex<br>stride 1; instances at 0x2342, 0x2343, 0x2344, 0x2345, 0x2346, 0x2347, 0x2348, 0x2349, 0x234a, 0x234b, 0x234c, 0x234d, 0x234e, 0x234f, 0x2350, 0x2351 |
| 0x2353 | 0x08d4c | SP_GS_VPC_DST[0..7].REG | OUTLOC0[7:0] uint; OUTLOC1[15:8] uint; OUTLOC2[23:16] uint; OUTLOC3[31:24] uint<br>stride 1; instances at 0x2353, 0x2354, 0x2355, 0x2356, 0x2357, 0x2358, 0x2359, 0x235a |
| 0x235b | 0x08d6c | SP_GS_OBJ_OFFSET_REG | CONSTOBJECTOFFSET[24:16] uint; SHADEROBJOFFSET[31:25] uint |
| 0x235c | 0x08d70 | SP_GS_OBJ_START | - |
| 0x235d | 0x08d74 | SP_GS_PVT_MEM_PARAM | MEMSIZEPERITEM[7:0], value >> 9; HWSTACKOFFSET[23:8] uint, value >> 9; HWSTACKSIZEPERTHREAD[31:24] |
| 0x235e | 0x08d78 | SP_GS_PVT_MEM_ADDR | - |
| 0x235f | 0x08d7c | SP_GS_PVT_MEM_SIZE | TOTALPVTMEMSIZE[17:0], value >> 10 |
| 0x2360 | 0x08d80 | SP_GS_LENGTH_REG | whole register: uint |

### TPL1: texture pipe

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0f00 | 0x03c00 | TPL1_DEBUG_ECO_CONTROL | - |
| 0x0f03 | 0x03c0c | TPL1_TP_MODE_CONTROL | - |
| 0x0f04 | 0x03c10 | TPL1_PERFCTR_TP_SEL_0 | whole register: enum a4xx_tp_perfcounter_select |
| 0x0f05 | 0x03c14 | TPL1_PERFCTR_TP_SEL_1 | whole register: enum a4xx_tp_perfcounter_select |
| 0x0f06 | 0x03c18 | TPL1_PERFCTR_TP_SEL_2 | whole register: enum a4xx_tp_perfcounter_select |
| 0x0f07 | 0x03c1c | TPL1_PERFCTR_TP_SEL_3 | whole register: enum a4xx_tp_perfcounter_select |
| 0x0f08 | 0x03c20 | TPL1_PERFCTR_TP_SEL_4 | whole register: enum a4xx_tp_perfcounter_select |
| 0x0f09 | 0x03c24 | TPL1_PERFCTR_TP_SEL_5 | whole register: enum a4xx_tp_perfcounter_select |
| 0x0f0a | 0x03c28 | TPL1_PERFCTR_TP_SEL_6 | whole register: enum a4xx_tp_perfcounter_select |
| 0x0f0b | 0x03c2c | TPL1_PERFCTR_TP_SEL_7 | whole register: enum a4xx_tp_perfcounter_select |
| 0x2380 | 0x08e00 | TPL1_TP_TEX_OFFSET | - |
| 0x2381 | 0x08e04 | TPL1_TP_TEX_COUNT | VS[7:0] uint; HS[15:8] uint; DS[23:16] uint; GS[31:24] uint |
| 0x2384 | 0x08e10 | TPL1_TP_VS_BORDER_COLOR_BASE_ADDR | - |
| 0x2387 | 0x08e1c | TPL1_TP_HS_BORDER_COLOR_BASE_ADDR | - |
| 0x238a | 0x08e28 | TPL1_TP_DS_BORDER_COLOR_BASE_ADDR | - |
| 0x238d | 0x08e34 | TPL1_TP_GS_BORDER_COLOR_BASE_ADDR | - |
| 0x23a0 | 0x08e80 | TPL1_TP_FS_TEX_COUNT | FS[7:0] uint; CS[15:8] uint |
| 0x23a1 | 0x08e84 | TPL1_TP_FS_BORDER_COLOR_BASE_ADDR | - |
| 0x23a4 | 0x08e90 | TPL1_TP_CS_BORDER_COLOR_BASE_ADDR | - |
| 0x23a5 | 0x08e94 | TPL1_TP_CS_SAMPLER_BASE_ADDR | - |
| 0x23a6 | 0x08e98 | TPL1_TP_CS_TEXMEMOBJ_BASE_ADDR | - |

### HLSQ: shader sequencer and compute dispatch

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0e00 | 0x03800 | HLSQ_TIMEOUT_THRESHOLD | - |
| 0x0e04 | 0x03810 | HLSQ_DEBUG_ECO_CONTROL | - |
| 0x0e05 | 0x03814 | HLSQ_MODE_CONTROL | - |
| 0x0e06 | 0x03818 | HLSQ_PERFCTR_HLSQ_SEL_0 | whole register: enum a4xx_hlsq_perfcounter_select |
| 0x0e07 | 0x0381c | HLSQ_PERFCTR_HLSQ_SEL_1 | whole register: enum a4xx_hlsq_perfcounter_select |
| 0x0e08 | 0x03820 | HLSQ_PERFCTR_HLSQ_SEL_2 | whole register: enum a4xx_hlsq_perfcounter_select |
| 0x0e09 | 0x03824 | HLSQ_PERFCTR_HLSQ_SEL_3 | whole register: enum a4xx_hlsq_perfcounter_select |
| 0x0e0a | 0x03828 | HLSQ_PERFCTR_HLSQ_SEL_4 | whole register: enum a4xx_hlsq_perfcounter_select |
| 0x0e0b | 0x0382c | HLSQ_PERFCTR_HLSQ_SEL_5 | whole register: enum a4xx_hlsq_perfcounter_select |
| 0x0e0c | 0x03830 | HLSQ_PERFCTR_HLSQ_SEL_6 | whole register: enum a4xx_hlsq_perfcounter_select |
| 0x0e0d | 0x03834 | HLSQ_PERFCTR_HLSQ_SEL_7 | whole register: enum a4xx_hlsq_perfcounter_select |
| 0x0e0e | 0x03838 | HLSQ_PERF_PIPE_MASK | - |
| 0x23c0 | 0x08f00 | HLSQ_CONTROL_0_REG | FSTHREADSIZE[4] enum a3xx_threadsize (unverified); FSSUPERTHREADENABLE[6] bool; SPSHADERRESTART[9] bool; RESERVED2[10] bool; CHUNKDISABLE[26] bool; CONSTMODE[27] uint; LAZYUPDATEDISABLE[28] bool; SPCONSTFULLUPDATE[29] bool; TPFULLUPDATE[30] bool; SINGLECONTEXT[31] bool |
| 0x23c1 | 0x08f04 | HLSQ_CONTROL_1_REG | VSTHREADSIZE[6] enum a3xx_threadsize; VSSUPERTHREADENABLE[8] bool; RESERVED1[9] bool; COORDREGID[23:16] regid; ZWCOORDREGID[31:24] regid |
| 0x23c2 | 0x08f08 | HLSQ_CONTROL_2_REG | PRIMALLOCTHRESHOLD[31:26] uint; FACEREGID[9:2] regid; SAMPLEID_REGID[17:10] regid; SAMPLEMASK_REGID[25:18] regid |
| 0x23c3 | 0x08f0c | HLSQ_CONTROL_3_REG | IJ_PERSP_PIXEL[7:0] regid; IJ_LINEAR_PIXEL[15:8] regid; IJ_PERSP_CENTROID[23:16] regid; IJ_LINEAR_CENTROID[31:24] regid |
| 0x23c4 | 0x08f10 | HLSQ_CONTROL_4_REG | IJ_PERSP_SAMPLE[7:0] regid; IJ_LINEAR_SAMPLE[15:8] regid |
| 0x23c5 | 0x08f14 | HLSQ_VS_CONTROL_REG | CONSTLENGTH[7:0] uint; CONSTOBJECTOFFSET[14:8] uint; SSBO_ENABLE[15] bool; ENABLED[16] bool; SHADEROBJOFFSET[23:17] uint; INSTRLENGTH[31:24] uint |
| 0x23c6 | 0x08f18 | HLSQ_FS_CONTROL_REG | CONSTLENGTH[7:0] uint; CONSTOBJECTOFFSET[14:8] uint; SSBO_ENABLE[15] bool; ENABLED[16] bool; SHADEROBJOFFSET[23:17] uint; INSTRLENGTH[31:24] uint |
| 0x23c7 | 0x08f1c | HLSQ_HS_CONTROL_REG | CONSTLENGTH[7:0] uint; CONSTOBJECTOFFSET[14:8] uint; SSBO_ENABLE[15] bool; ENABLED[16] bool; SHADEROBJOFFSET[23:17] uint; INSTRLENGTH[31:24] uint |
| 0x23c8 | 0x08f20 | HLSQ_DS_CONTROL_REG | CONSTLENGTH[7:0] uint; CONSTOBJECTOFFSET[14:8] uint; SSBO_ENABLE[15] bool; ENABLED[16] bool; SHADEROBJOFFSET[23:17] uint; INSTRLENGTH[31:24] uint |
| 0x23c9 | 0x08f24 | HLSQ_GS_CONTROL_REG | CONSTLENGTH[7:0] uint; CONSTOBJECTOFFSET[14:8] uint; SSBO_ENABLE[15] bool; ENABLED[16] bool; SHADEROBJOFFSET[23:17] uint; INSTRLENGTH[31:24] uint |
| 0x23ca | 0x08f28 | HLSQ_CS_CONTROL_REG | CONSTLENGTH[7:0] uint; CONSTOBJECTOFFSET[14:8] uint; SSBO_ENABLE[15] bool; ENABLED[16] bool; SHADEROBJOFFSET[23:17] uint; INSTRLENGTH[31:24] uint |
| 0x23cd | 0x08f34 | HLSQ_CL_NDRANGE_0 | KERNELDIM[1:0] uint; LOCALSIZEX[11:2] uint; LOCALSIZEY[21:12] uint; LOCALSIZEZ[31:22] uint |
| 0x23ce | 0x08f38 | HLSQ_CL_NDRANGE_1 | SIZE_X[31:0] uint |
| 0x23cf | 0x08f3c | HLSQ_CL_NDRANGE_2 | - |
| 0x23d0 | 0x08f40 | HLSQ_CL_NDRANGE_3 | SIZE_Y[31:0] uint |
| 0x23d1 | 0x08f44 | HLSQ_CL_NDRANGE_4 | - |
| 0x23d2 | 0x08f48 | HLSQ_CL_NDRANGE_5 | SIZE_Z[31:0] uint |
| 0x23d3 | 0x08f4c | HLSQ_CL_NDRANGE_6 | - |
| 0x23d4 | 0x08f50 | HLSQ_CL_CONTROL_0 | WGIDCONSTID[11:0] regid; KERNELDIMCONSTID[23:12] regid; LOCALIDREGID[31:24] regid |
| 0x23d5 | 0x08f54 | HLSQ_CL_CONTROL_1 | UNK0CONSTID[11:0] regid (meaning unknown, unverified); WORKGROUPSIZECONSTID[23:12] regid |
| 0x23d6 | 0x08f58 | HLSQ_CL_KERNEL_CONST | UNK0CONSTID[11:0] regid (meaning unknown); NUMWGCONSTID[23:12] regid |
| 0x23d7 | 0x08f5c | HLSQ_CL_KERNEL_GROUP_X | - |
| 0x23d8 | 0x08f60 | HLSQ_CL_KERNEL_GROUP_Y | - |
| 0x23d9 | 0x08f64 | HLSQ_CL_KERNEL_GROUP_Z | - |
| 0x23da | 0x08f68 | HLSQ_CL_WG_OFFSET | UNK0CONSTID[11:0] regid (meaning unknown) |
| 0x23db | 0x08f6c | HLSQ_UPDATE_CONTROL | - |

### Registers of unknown function

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x0cc5 | 0x03314 | UNKNOWN_0CC5 (meaning unknown) | - |
| 0x0cc6 | 0x03318 | UNKNOWN_0CC6 (meaning unknown) | - |
| 0x0d01 | 0x03404 | UNKNOWN_0D01 (meaning unknown) | - |
| 0x0e42 | 0x03908 | UNKNOWN_0E42 (meaning unknown) | - |
| 0x0ec2 | 0x03b08 | UNKNOWN_0EC2 (meaning unknown) | - |
| 0x2001 | 0x08004 | UNKNOWN_2001 (meaning unknown) | - |
| 0x209b | 0x0826c | UNKNOWN_209B (meaning unknown) | - |
| 0x20ef | 0x083bc | UNKNOWN_20EF (meaning unknown) | - |
| 0x2152 | 0x08548 | UNKNOWN_2152 (meaning unknown) | - |
| 0x2153 | 0x0854c | UNKNOWN_2153 (meaning unknown) | - |
| 0x2154 | 0x08550 | UNKNOWN_2154 (meaning unknown) | - |
| 0x2155 | 0x08554 | UNKNOWN_2155 (meaning unknown) | - |
| 0x2156 | 0x08558 | UNKNOWN_2156 (meaning unknown) | - |
| 0x2157 | 0x0855c | UNKNOWN_2157 (meaning unknown) | - |
| 0x21c3 | 0x0870c | UNKNOWN_21C3 (meaning unknown) | - |
| 0x21e6 | 0x08798 | UNKNOWN_21E6 (meaning unknown) | - |
| 0x2209 | 0x08824 | UNKNOWN_2209 (meaning unknown) | - |
| 0x22d7 | 0x08b5c | UNKNOWN_22D7 (meaning unknown) | - |
| 0x2352 | 0x08d48 | UNKNOWN_2352 (meaning unknown) | - |

### Other

| Offset | Byte offset | Register | Fields |
|---|---|---|---|
| 0x21d0 | 0x08740 | VGT_CL_INITIATOR | - |
| 0x21d9 | 0x08764 | VGT_EVENT_INITIATOR | - |

## Descriptor layouts

These are not registers. They are dword layouts in memory (or inline in `CP_LOAD_STATE4` payloads) that the texture
and storage units read. Offset is the dword index inside one descriptor.

### Sampler state (TEX_SAMP), 2 dwords per sampler

| Dword | Fields |
|---|---|
| 0 | MIPFILTER_LINEAR_NEAR[0] bool; XY_MAG[2:1] enum a4xx_tex_filter; XY_MIN[4:3] enum a4xx_tex_filter; WRAP_S[7:5] enum a4xx_tex_clamp; WRAP_T[10:8] enum a4xx_tex_clamp; WRAP_R[13:11] enum a4xx_tex_clamp; ANISO[16:14] enum a4xx_tex_aniso; LOD_BIAS[31:19] signed fixed point, 8 fraction bits |
| 1 | COMPARE_FUNC[3:1] enum adreno_compare_func; CUBEMAPSEAMLESSFILTOFF[4] bool; UNNORM_COORDS[5] bool; MIPFILTER_LINEAR_FAR[6] bool; MAX_LOD[19:8] unsigned fixed point, 8 fraction bits; MIN_LOD[31:20] unsigned fixed point, 8 fraction bits |

### Texture descriptor (TEX_CONST), 8 dwords per texture or image

| Dword | Fields |
|---|---|
| 0 | TILED[0] bool; SRGB[2] bool; SWIZ_X[6:4] enum a4xx_tex_swiz; SWIZ_Y[9:7] enum a4xx_tex_swiz; SWIZ_Z[12:10] enum a4xx_tex_swiz; SWIZ_W[15:13] enum a4xx_tex_swiz; MIPLVLS[19:16] uint; FMT[28:22] enum a4xx_tex_fmt; TYPE[31:29] enum a4xx_tex_type |
| 1 | HEIGHT[14:0] uint; WIDTH[29:15] uint |
| 2 | PITCHALIGN[3:0] uint; BUFFER[6] bool; PITCH[29:9] uint; SWAP[31:30] enum a3xx_color_swap |
| 3 | LAYERSZ[13:0] uint, value >> 12; DEPTH[30:18] uint |
| 4 | LAYERSZ[3:0] uint, value >> 12 (unverified); BASE[31:5], value >> 5 |
| 5 | - |
| 6 | - |
| 7 | - |

### SSBO/image descriptor part 0 (SSBO_0), 4 dwords

| Dword | Fields |
|---|---|
| 0 | BASE[31:5], value >> 5 |
| 1 | PITCH[21:0] uint |
| 2 | ARRAY_PITCH[25:12] uint, value >> 12 |
| 3 | CPP[5:0] uint |

### SSBO/image descriptor part 1 (SSBO_1), 2 dwords

| Dword | Fields |
|---|---|
| 0 | CPP[4:0] uint; FMT[15:8] enum a4xx_color_fmt; WIDTH[31:16] uint |
| 1 | HEIGHT[15:0] uint; DEPTH[31:16] uint |

## Shared bitsets

Bit layouts that are not tied to one register: A4XX_INT0 is the layout of RBBM_INT_0_MASK, RBBM_INT_0_STATUS and
RBBM_INT_CLEAR_CMD; A4XX_CGC_HLSQ is the layout of RBBM_CLOCK_DELAY_HLSQ.

### A4XX_CGC_HLSQ

| Field | Bits | Type |
|---|---|---|
| EARLY_CYC | 22:20 | uint |

### A4XX_INT0

| Field | Bits | Type |
|---|---|---|
| RBBM_GPU_IDLE | 0 | bool |
| RBBM_AHB_ERROR | 1 | bool |
| RBBM_REG_TIMEOUT | 2 | bool |
| RBBM_ME_MS_TIMEOUT | 3 | bool |
| RBBM_PFP_MS_TIMEOUT | 4 | bool |
| RBBM_ATB_BUS_OVERFLOW | 5 | bool |
| VFD_ERROR | 6 | bool |
| CP_SW_INT | 7 | bool |
| CP_T0_PACKET_IN_IB | 8 | bool |
| CP_OPCODE_ERROR | 9 | bool |
| CP_RESERVED_BIT_ERROR | 10 | bool |
| CP_HW_FAULT | 11 | bool |
| CP_DMA | 12 | bool |
| CP_IB2_INT | 13 | bool |
| CP_IB1_INT | 14 | bool |
| CP_RB_INT | 15 | bool |
| CP_REG_PROTECT_FAULT | 16 | bool |
| CP_RB_DONE_TS | 17 | bool |
| CP_VS_DONE_TS | 18 | bool |
| CP_PS_DONE_TS | 19 | bool |
| CACHE_FLUSH_TS | 20 | bool |
| CP_AHB_ERROR_HALT | 21 | bool |
| MISC_HANG_DETECT | 24 | bool |
| UCHE_OOB_ACCESS | 25 | bool |

## Enumerations

Enumerations used by the fields above. Enums from `adreno_common.xml` are shared with A3xx/A5xx and are listed whole.

### a3xx_rop_code

| Value | Name |
|---|---|
| 0x00 | ROP_CLEAR |
| 0x01 | ROP_NOR |
| 0x02 | ROP_AND_INVERTED |
| 0x03 | ROP_COPY_INVERTED |
| 0x04 | ROP_AND_REVERSE |
| 0x05 | ROP_INVERT |
| 0x06 | ROP_XOR |
| 0x07 | ROP_NAND |
| 0x08 | ROP_AND |
| 0x09 | ROP_EQUIV |
| 0x0a | ROP_NOOP |
| 0x0b | ROP_OR_INVERTED |
| 0x0c | ROP_COPY |
| 0x0d | ROP_OR_REVERSE |
| 0x0e | ROP_OR |
| 0x0f | ROP_SET |

### a4xx_color_fmt

| Value | Name |
|---|---|
| 0x01 | RB4_A8_UNORM |
| 0x02 | RB4_R8_UNORM |
| 0x03 | RB4_R8_SNORM |
| 0x04 | RB4_R8_UINT |
| 0x05 | RB4_R8_SINT |
| 0x08 | RB4_R4G4B4A4_UNORM |
| 0x0a | RB4_R5G5B5A1_UNORM |
| 0x0e | RB4_R5G6B5_UNORM |
| 0x0f | RB4_R8G8_UNORM |
| 0x10 | RB4_R8G8_SNORM |
| 0x11 | RB4_R8G8_UINT |
| 0x12 | RB4_R8G8_SINT |
| 0x13 | RB4_R16_UNORM |
| 0x14 | RB4_R16_SNORM |
| 0x15 | RB4_R16_FLOAT |
| 0x16 | RB4_R16_UINT |
| 0x17 | RB4_R16_SINT |
| 0x19 | RB4_R8G8B8_UNORM |
| 0x1a | RB4_R8G8B8A8_UNORM |
| 0x1c | RB4_R8G8B8A8_SNORM |
| 0x1d | RB4_R8G8B8A8_UINT |
| 0x1e | RB4_R8G8B8A8_SINT |
| 0x1f | RB4_R10G10B10A2_UNORM |
| 0x22 | RB4_R10G10B10A2_UINT |
| 0x27 | RB4_R11G11B10_FLOAT |
| 0x28 | RB4_R16G16_UNORM |
| 0x29 | RB4_R16G16_SNORM |
| 0x2a | RB4_R16G16_FLOAT |
| 0x2b | RB4_R16G16_UINT |
| 0x2c | RB4_R16G16_SINT |
| 0x2d | RB4_R32_FLOAT |
| 0x2e | RB4_R32_UINT |
| 0x2f | RB4_R32_SINT |
| 0x34 | RB4_R16G16B16A16_UNORM |
| 0x35 | RB4_R16G16B16A16_SNORM |
| 0x36 | RB4_R16G16B16A16_FLOAT |
| 0x37 | RB4_R16G16B16A16_UINT |
| 0x38 | RB4_R16G16B16A16_SINT |
| 0x39 | RB4_R32G32_FLOAT |
| 0x3a | RB4_R32G32_UINT |
| 0x3b | RB4_R32G32_SINT |
| 0x3c | RB4_R32G32B32A32_FLOAT |
| 0x3d | RB4_R32G32B32A32_UINT |
| 0x3e | RB4_R32G32B32A32_SINT |
| 0xff | RB4_NONE |

### a4xx_tile_mode

| Value | Name |
|---|---|
| 0x00 | TILE4_LINEAR |
| 0x02 | TILE4_2 |
| 0x03 | TILE4_3 |

### adreno_rb_dither_mode

| Value | Name |
|---|---|
| 0x00 | DITHER_DISABLE |
| 0x01 | DITHER_ALWAYS |
| 0x02 | DITHER_IF_ALPHA_OFF |

### a3xx_color_swap

| Value | Name |
|---|---|
| 0x00 | WZYX |
| 0x01 | WXYZ |
| 0x02 | ZYXW |
| 0x03 | XYZW |

### adreno_rb_blend_factor

| Value | Name |
|---|---|
| 0x00 | FACTOR_ZERO |
| 0x01 | FACTOR_ONE |
| 0x04 | FACTOR_SRC_COLOR |
| 0x05 | FACTOR_ONE_MINUS_SRC_COLOR |
| 0x06 | FACTOR_SRC_ALPHA |
| 0x07 | FACTOR_ONE_MINUS_SRC_ALPHA |
| 0x08 | FACTOR_DST_COLOR |
| 0x09 | FACTOR_ONE_MINUS_DST_COLOR |
| 0x0a | FACTOR_DST_ALPHA |
| 0x0b | FACTOR_ONE_MINUS_DST_ALPHA |
| 0x0c | FACTOR_CONSTANT_COLOR |
| 0x0d | FACTOR_ONE_MINUS_CONSTANT_COLOR |
| 0x0e | FACTOR_CONSTANT_ALPHA |
| 0x0f | FACTOR_ONE_MINUS_CONSTANT_ALPHA |
| 0x10 | FACTOR_SRC_ALPHA_SATURATE |
| 0x14 | FACTOR_SRC1_COLOR |
| 0x15 | FACTOR_ONE_MINUS_SRC1_COLOR |
| 0x16 | FACTOR_SRC1_ALPHA |
| 0x17 | FACTOR_ONE_MINUS_SRC1_ALPHA |

### a3xx_rb_blend_opcode

| Value | Name |
|---|---|
| 0x00 | BLEND_DST_PLUS_SRC |
| 0x01 | BLEND_SRC_MINUS_DST |
| 0x02 | BLEND_DST_MINUS_SRC |
| 0x03 | BLEND_MIN_DST_SRC |
| 0x04 | BLEND_MAX_DST_SRC |

### adreno_compare_func

| Value | Name |
|---|---|
| 0x00 | FUNC_NEVER |
| 0x01 | FUNC_LESS |
| 0x02 | FUNC_EQUAL |
| 0x03 | FUNC_LEQUAL |
| 0x04 | FUNC_GREATER |
| 0x05 | FUNC_NOTEQUAL |
| 0x06 | FUNC_GEQUAL |
| 0x07 | FUNC_ALWAYS |

### a3xx_msaa_samples

| Value | Name |
|---|---|
| 0x00 | MSAA_ONE |
| 0x01 | MSAA_TWO |
| 0x02 | MSAA_FOUR |
| 0x03 | MSAA_EIGHT |

### adreno_rb_copy_control_mode

| Value | Name |
|---|---|
| 0x01 | RB_COPY_RESOLVE |
| 0x02 | RB_COPY_CLEAR |
| 0x05 | RB_COPY_DEPTH_STENCIL |

### adreno_rb_surface_endian

| Value | Name |
|---|---|
| 0x00 | ENDIAN_NONE |
| 0x01 | ENDIAN_8IN16 |
| 0x02 | ENDIAN_8IN32 |
| 0x03 | ENDIAN_16IN32 |
| 0x04 | ENDIAN_8IN64 |
| 0x05 | ENDIAN_8IN128 |

### a4xx_depth_format

| Value | Name |
|---|---|
| 0x00 | DEPTH4_NONE |
| 0x01 | DEPTH4_16 |
| 0x02 | DEPTH4_24_8 |
| 0x03 | DEPTH4_32 |

### adreno_stencil_op

| Value | Name |
|---|---|
| 0x00 | STENCIL_KEEP |
| 0x01 | STENCIL_ZERO |
| 0x02 | STENCIL_REPLACE |
| 0x03 | STENCIL_INCR_CLAMP |
| 0x04 | STENCIL_DECR_CLAMP |
| 0x05 | STENCIL_INVERT |
| 0x06 | STENCIL_INCR_WRAP |
| 0x07 | STENCIL_DECR_WRAP |

### a3xx_threadmode

| Value | Name |
|---|---|
| 0x00 | MULTI |
| 0x01 | SINGLE |

### a3xx_threadsize

| Value | Name |
|---|---|
| 0x00 | TWO_QUADS |
| 0x01 | FOUR_QUADS |

### a4xx_vtx_fmt

| Value | Name |
|---|---|
| 0x01 | VFMT4_32_FLOAT |
| 0x02 | VFMT4_32_32_FLOAT |
| 0x03 | VFMT4_32_32_32_FLOAT |
| 0x04 | VFMT4_32_32_32_32_FLOAT |
| 0x05 | VFMT4_16_FLOAT |
| 0x06 | VFMT4_16_16_FLOAT |
| 0x07 | VFMT4_16_16_16_FLOAT |
| 0x08 | VFMT4_16_16_16_16_FLOAT |
| 0x09 | VFMT4_32_FIXED |
| 0x0a | VFMT4_32_32_FIXED |
| 0x0b | VFMT4_32_32_32_FIXED |
| 0x0c | VFMT4_32_32_32_32_FIXED |
| 0x0d | VFMT4_11_11_10_FLOAT |
| 0x10 | VFMT4_16_SINT |
| 0x11 | VFMT4_16_16_SINT |
| 0x12 | VFMT4_16_16_16_SINT |
| 0x13 | VFMT4_16_16_16_16_SINT |
| 0x14 | VFMT4_16_UINT |
| 0x15 | VFMT4_16_16_UINT |
| 0x16 | VFMT4_16_16_16_UINT |
| 0x17 | VFMT4_16_16_16_16_UINT |
| 0x18 | VFMT4_16_SNORM |
| 0x19 | VFMT4_16_16_SNORM |
| 0x1a | VFMT4_16_16_16_SNORM |
| 0x1b | VFMT4_16_16_16_16_SNORM |
| 0x1c | VFMT4_16_UNORM |
| 0x1d | VFMT4_16_16_UNORM |
| 0x1e | VFMT4_16_16_16_UNORM |
| 0x1f | VFMT4_16_16_16_16_UNORM |
| 0x20 | VFMT4_32_UINT |
| 0x21 | VFMT4_32_32_UINT |
| 0x22 | VFMT4_32_32_32_UINT |
| 0x23 | VFMT4_32_32_32_32_UINT |
| 0x24 | VFMT4_32_SINT |
| 0x25 | VFMT4_32_32_SINT |
| 0x26 | VFMT4_32_32_32_SINT |
| 0x27 | VFMT4_32_32_32_32_SINT |
| 0x28 | VFMT4_8_UINT |
| 0x29 | VFMT4_8_8_UINT |
| 0x2a | VFMT4_8_8_8_UINT |
| 0x2b | VFMT4_8_8_8_8_UINT |
| 0x2c | VFMT4_8_UNORM |
| 0x2d | VFMT4_8_8_UNORM |
| 0x2e | VFMT4_8_8_8_UNORM |
| 0x2f | VFMT4_8_8_8_8_UNORM |
| 0x30 | VFMT4_8_SINT |
| 0x31 | VFMT4_8_8_SINT |
| 0x32 | VFMT4_8_8_8_SINT |
| 0x33 | VFMT4_8_8_8_8_SINT |
| 0x34 | VFMT4_8_SNORM |
| 0x35 | VFMT4_8_8_SNORM |
| 0x36 | VFMT4_8_8_8_SNORM |
| 0x37 | VFMT4_8_8_8_8_SNORM |
| 0x38 | VFMT4_10_10_10_2_UINT |
| 0x39 | VFMT4_10_10_10_2_UNORM |
| 0x3a | VFMT4_10_10_10_2_SINT |
| 0x3b | VFMT4_10_10_10_2_SNORM |
| 0x3c | VFMT4_2_10_10_10_UINT |
| 0x3d | VFMT4_2_10_10_10_UNORM |
| 0x3e | VFMT4_2_10_10_10_SINT |
| 0x3f | VFMT4_2_10_10_10_SNORM |
| 0xff | VFMT4_NONE |

### a3xx_render_mode

| Value | Name |
|---|---|
| 0x00 | RB_RENDERING_PASS |
| 0x01 | RB_TILING_PASS |
| 0x02 | RB_RESOLVE_PASS |
| 0x03 | RB_COMPUTE_PASS |

### adreno_pa_su_sc_draw

| Value | Name |
|---|---|
| 0x00 | PC_DRAW_POINTS |
| 0x01 | PC_DRAW_LINES |
| 0x02 | PC_DRAW_TRIANGLES |

### a4xx_tess_spacing

| Value | Name |
|---|---|
| 0x00 | EQUAL_SPACING |
| 0x02 | ODD_SPACING |
| 0x03 | EVEN_SPACING |

### a4xx_tex_filter

| Value | Name |
|---|---|
| 0x00 | A4XX_TEX_NEAREST |
| 0x01 | A4XX_TEX_LINEAR |
| 0x02 | A4XX_TEX_ANISO |

### a4xx_tex_clamp

| Value | Name |
|---|---|
| 0x00 | A4XX_TEX_REPEAT |
| 0x01 | A4XX_TEX_CLAMP_TO_EDGE |
| 0x02 | A4XX_TEX_MIRROR_REPEAT |
| 0x03 | A4XX_TEX_CLAMP_TO_BORDER |
| 0x04 | A4XX_TEX_MIRROR_CLAMP |

### a4xx_tex_aniso

| Value | Name |
|---|---|
| 0x00 | A4XX_TEX_ANISO_1 |
| 0x01 | A4XX_TEX_ANISO_2 |
| 0x02 | A4XX_TEX_ANISO_4 |
| 0x03 | A4XX_TEX_ANISO_8 |
| 0x04 | A4XX_TEX_ANISO_16 |

### a4xx_tex_swiz

| Value | Name |
|---|---|
| 0x00 | A4XX_TEX_X |
| 0x01 | A4XX_TEX_Y |
| 0x02 | A4XX_TEX_Z |
| 0x03 | A4XX_TEX_W |
| 0x04 | A4XX_TEX_ZERO |
| 0x05 | A4XX_TEX_ONE |

### a4xx_tex_fmt

| Value | Name |
|---|---|
| 0x03 | TFMT4_A8_UNORM |
| 0x04 | TFMT4_8_UNORM |
| 0x05 | TFMT4_8_SNORM |
| 0x06 | TFMT4_8_UINT |
| 0x07 | TFMT4_8_SINT |
| 0x08 | TFMT4_4_4_4_4_UNORM |
| 0x09 | TFMT4_5_5_5_1_UNORM |
| 0x0b | TFMT4_5_6_5_UNORM |
| 0x0d | TFMT4_L8_A8_UNORM |
| 0x0e | TFMT4_8_8_UNORM |
| 0x0f | TFMT4_8_8_SNORM |
| 0x10 | TFMT4_8_8_UINT |
| 0x11 | TFMT4_8_8_SINT |
| 0x12 | TFMT4_16_UNORM |
| 0x13 | TFMT4_16_SNORM |
| 0x14 | TFMT4_16_FLOAT |
| 0x15 | TFMT4_16_UINT |
| 0x16 | TFMT4_16_SINT |
| 0x1c | TFMT4_8_8_8_8_UNORM |
| 0x1d | TFMT4_8_8_8_8_SNORM |
| 0x1e | TFMT4_8_8_8_8_UINT |
| 0x1f | TFMT4_8_8_8_8_SINT |
| 0x20 | TFMT4_9_9_9_E5_FLOAT |
| 0x21 | TFMT4_10_10_10_2_UNORM |
| 0x22 | TFMT4_10_10_10_2_UINT |
| 0x25 | TFMT4_11_11_10_FLOAT |
| 0x26 | TFMT4_16_16_UNORM |
| 0x27 | TFMT4_16_16_SNORM |
| 0x28 | TFMT4_16_16_FLOAT |
| 0x29 | TFMT4_16_16_UINT |
| 0x2a | TFMT4_16_16_SINT |
| 0x2b | TFMT4_32_FLOAT |
| 0x2c | TFMT4_32_UINT |
| 0x2d | TFMT4_32_SINT |
| 0x33 | TFMT4_16_16_16_16_UNORM |
| 0x34 | TFMT4_16_16_16_16_SNORM |
| 0x35 | TFMT4_16_16_16_16_FLOAT |
| 0x36 | TFMT4_16_16_16_16_UINT |
| 0x37 | TFMT4_16_16_16_16_SINT |
| 0x38 | TFMT4_32_32_FLOAT |
| 0x39 | TFMT4_32_32_UINT |
| 0x3a | TFMT4_32_32_SINT |
| 0x3b | TFMT4_32_32_32_FLOAT |
| 0x3c | TFMT4_32_32_32_UINT |
| 0x3d | TFMT4_32_32_32_SINT |
| 0x3f | TFMT4_32_32_32_32_FLOAT |
| 0x40 | TFMT4_32_32_32_32_UINT |
| 0x41 | TFMT4_32_32_32_32_SINT |
| 0x47 | TFMT4_X8Z24_UNORM |
| 0x56 | TFMT4_DXT1 |
| 0x57 | TFMT4_DXT3 |
| 0x58 | TFMT4_DXT5 |
| 0x5a | TFMT4_RGTC1_UNORM |
| 0x5b | TFMT4_RGTC1_SNORM |
| 0x5e | TFMT4_RGTC2_UNORM |
| 0x5f | TFMT4_RGTC2_SNORM |
| 0x61 | TFMT4_BPTC_UFLOAT |
| 0x62 | TFMT4_BPTC_FLOAT |
| 0x63 | TFMT4_BPTC |
| 0x64 | TFMT4_ATC_RGB |
| 0x65 | TFMT4_ATC_RGBA_EXPLICIT |
| 0x66 | TFMT4_ATC_RGBA_INTERPOLATED |
| 0x67 | TFMT4_ETC2_RG11_UNORM |
| 0x68 | TFMT4_ETC2_RG11_SNORM |
| 0x69 | TFMT4_ETC2_R11_UNORM |
| 0x6a | TFMT4_ETC2_R11_SNORM |
| 0x6b | TFMT4_ETC1 |
| 0x6c | TFMT4_ETC2_RGB8 |
| 0x6d | TFMT4_ETC2_RGBA8 |
| 0x6e | TFMT4_ETC2_RGB8A1 |
| 0x6f | TFMT4_ASTC_4x4 |
| 0x70 | TFMT4_ASTC_5x4 |
| 0x71 | TFMT4_ASTC_5x5 |
| 0x72 | TFMT4_ASTC_6x5 |
| 0x73 | TFMT4_ASTC_6x6 |
| 0x74 | TFMT4_ASTC_8x5 |
| 0x75 | TFMT4_ASTC_8x6 |
| 0x76 | TFMT4_ASTC_8x8 |
| 0x77 | TFMT4_ASTC_10x5 |
| 0x78 | TFMT4_ASTC_10x6 |
| 0x79 | TFMT4_ASTC_10x8 |
| 0x7a | TFMT4_ASTC_10x10 |
| 0x7b | TFMT4_ASTC_12x10 |
| 0x7c | TFMT4_ASTC_12x12 |
| 0xff | TFMT4_NONE |

### a4xx_tex_type

| Value | Name |
|---|---|
| 0x00 | A4XX_TEX_1D |
| 0x01 | A4XX_TEX_2D |
| 0x02 | A4XX_TEX_CUBE |
| 0x03 | A4XX_TEX_3D |
| 0x04 | A4XX_TEX_BUFFER |

## Performance counter selects

Countables for the `*_PERFCTR_*_SEL_n` registers. Each select register picks one countable for the matching
`RBBM_PERFCTR_<block>_n_LO/HI` counter pair. `CP_ALWAYS_COUNT` (0 in the CP list) counts every GPU clock and is
what the kernel uses for its timestamp.

### a4xx_rb_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | RB_BUSY_CYCLES |
| 0x01 | RB_BUSY_CYCLES_BINNING |
| 0x02 | RB_BUSY_CYCLES_RENDERING |
| 0x03 | RB_BUSY_CYCLES_RESOLVE |
| 0x04 | RB_STARVE_CYCLES_BY_SP |
| 0x05 | RB_STARVE_CYCLES_BY_RAS |
| 0x06 | RB_STARVE_CYCLES_BY_MARB |
| 0x07 | RB_STALL_CYCLES_BY_MARB |
| 0x08 | RB_STALL_CYCLES_BY_HLSQ |
| 0x09 | RB_RB_RB_MARB_DATA |
| 0x0a | RB_SP_RB_QUAD |
| 0x0b | RB_RAS_RB_Z_QUADS |
| 0x0c | RB_GMEM_CH0_READ |
| 0x0d | RB_GMEM_CH1_READ |
| 0x0e | RB_GMEM_CH0_WRITE |
| 0x0f | RB_GMEM_CH1_WRITE |
| 0x10 | RB_CP_CONTEXT_DONE |
| 0x11 | RB_CP_CACHE_FLUSH |
| 0x12 | RB_CP_ZPASS_DONE |
| 0x13 | RB_STALL_FIFO0_FULL |
| 0x14 | RB_STALL_FIFO1_FULL |
| 0x15 | RB_STALL_FIFO2_FULL |
| 0x16 | RB_STALL_FIFO3_FULL |
| 0x17 | RB_RB_HLSQ_TRANSACTIONS |
| 0x18 | RB_Z_READ |
| 0x19 | RB_Z_WRITE |
| 0x1a | RB_C_READ |
| 0x1b | RB_C_WRITE |
| 0x1c | RB_C_READ_LATENCY |
| 0x1d | RB_Z_READ_LATENCY |
| 0x1e | RB_STALL_BY_UCHE |
| 0x1f | RB_MARB_UCHE_TRANSACTIONS |
| 0x20 | RB_CACHE_STALL_MISS |
| 0x21 | RB_CACHE_STALL_FIFO_FULL |
| 0x22 | RB_8BIT_BLENDER_UNITS_ACTIVE |
| 0x23 | RB_16BIT_BLENDER_UNITS_ACTIVE |
| 0x24 | RB_SAMPLER_UNITS_ACTIVE |
| 0x26 | RB_TOTAL_PASS |
| 0x27 | RB_Z_PASS |
| 0x28 | RB_Z_FAIL |
| 0x29 | RB_S_FAIL |
| 0x2a | RB_POWER0 |
| 0x2b | RB_POWER1 |
| 0x2c | RB_POWER2 |
| 0x2d | RB_POWER3 |
| 0x2e | RB_POWER4 |
| 0x2f | RB_POWER5 |
| 0x30 | RB_POWER6 |
| 0x31 | RB_POWER7 |

### a4xx_ccu_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | CCU_BUSY_CYCLES |
| 0x02 | CCU_RB_DEPTH_RETURN_STALL |
| 0x03 | CCU_RB_COLOR_RETURN_STALL |
| 0x06 | CCU_DEPTH_BLOCKS |
| 0x07 | CCU_COLOR_BLOCKS |
| 0x08 | CCU_DEPTH_BLOCK_HIT |
| 0x09 | CCU_COLOR_BLOCK_HIT |
| 0x0a | CCU_DEPTH_FLAG1_COUNT |
| 0x0b | CCU_DEPTH_FLAG2_COUNT |
| 0x0c | CCU_DEPTH_FLAG3_COUNT |
| 0x0d | CCU_DEPTH_FLAG4_COUNT |
| 0x0e | CCU_COLOR_FLAG1_COUNT |
| 0x0f | CCU_COLOR_FLAG2_COUNT |
| 0x10 | CCU_COLOR_FLAG3_COUNT |
| 0x11 | CCU_COLOR_FLAG4_COUNT |
| 0x12 | CCU_PARTIAL_BLOCK_READ |

### a4xx_rbbm_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | RBBM_ALWAYS_ON |
| 0x01 | RBBM_VBIF_BUSY |
| 0x02 | RBBM_TSE_BUSY |
| 0x03 | RBBM_RAS_BUSY |
| 0x04 | RBBM_PC_DCALL_BUSY |
| 0x05 | RBBM_PC_VSD_BUSY |
| 0x06 | RBBM_VFD_BUSY |
| 0x07 | RBBM_VPC_BUSY |
| 0x08 | RBBM_UCHE_BUSY |
| 0x09 | RBBM_VSC_BUSY |
| 0x0a | RBBM_HLSQ_BUSY |
| 0x0b | RBBM_ANY_RB_BUSY |
| 0x0c | RBBM_ANY_TPL1_BUSY |
| 0x0d | RBBM_ANY_SP_BUSY |
| 0x0e | RBBM_ANY_MARB_BUSY |
| 0x0f | RBBM_ANY_ARB_BUSY |
| 0x10 | RBBM_AHB_STATUS_BUSY |
| 0x11 | RBBM_AHB_STATUS_STALLED |
| 0x12 | RBBM_AHB_STATUS_TXFR |
| 0x13 | RBBM_AHB_STATUS_TXFR_SPLIT |
| 0x14 | RBBM_AHB_STATUS_TXFR_ERROR |
| 0x15 | RBBM_AHB_STATUS_LONG_STALL |
| 0x16 | RBBM_STATUS_MASKED |
| 0x17 | RBBM_CP_BUSY_GFX_CORE_IDLE |
| 0x18 | RBBM_TESS_BUSY |
| 0x19 | RBBM_COM_BUSY |
| 0x20 | RBBM_DCOM_BUSY |
| 0x21 | RBBM_ANY_CCU_BUSY |
| 0x22 | RBBM_DPM_BUSY |

### a4xx_cp_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | CP_ALWAYS_COUNT |
| 0x01 | CP_BUSY |
| 0x02 | CP_PFP_IDLE |
| 0x03 | CP_PFP_BUSY_WORKING |
| 0x04 | CP_PFP_STALL_CYCLES_ANY |
| 0x05 | CP_PFP_STARVE_CYCLES_ANY |
| 0x06 | CP_PFP_STARVED_PER_LOAD_ADDR |
| 0x07 | CP_PFP_STALLED_PER_STORE_ADDR |
| 0x08 | CP_PFP_PC_PROFILE |
| 0x09 | CP_PFP_MATCH_PM4_PKT_PROFILE |
| 0x0a | CP_PFP_COND_INDIRECT_DISCARDED |
| 0x0b | CP_LONG_RESUMPTIONS |
| 0x0c | CP_RESUME_CYCLES |
| 0x0d | CP_RESUME_TO_BOUNDARY_CYCLES |
| 0x0e | CP_LONG_PREEMPTIONS |
| 0x0f | CP_PREEMPT_CYCLES |
| 0x10 | CP_PREEMPT_TO_BOUNDARY_CYCLES |
| 0x11 | CP_ME_FIFO_EMPTY_PFP_IDLE |
| 0x12 | CP_ME_FIFO_EMPTY_PFP_BUSY |
| 0x13 | CP_ME_FIFO_NOT_EMPTY_NOT_FULL |
| 0x14 | CP_ME_FIFO_FULL_ME_BUSY |
| 0x15 | CP_ME_FIFO_FULL_ME_NON_WORKING |
| 0x16 | CP_ME_WAITING_FOR_PACKETS |
| 0x17 | CP_ME_BUSY_WORKING |
| 0x18 | CP_ME_STARVE_CYCLES_ANY |
| 0x19 | CP_ME_STARVE_CYCLES_PER_PROFILE |
| 0x1a | CP_ME_STALL_CYCLES_PER_PROFILE |
| 0x1b | CP_ME_PC_PROFILE |
| 0x1c | CP_RCIU_FIFO_EMPTY |
| 0x1d | CP_RCIU_FIFO_NOT_EMPTY_NOT_FULL |
| 0x1e | CP_RCIU_FIFO_FULL |
| 0x1f | CP_RCIU_FIFO_FULL_NO_CONTEXT |
| 0x20 | CP_RCIU_FIFO_FULL_AHB_MASTER |
| 0x21 | CP_RCIU_FIFO_FULL_OTHER |
| 0x22 | CP_AHB_IDLE |
| 0x23 | CP_AHB_STALL_ON_GRANT_NO_SPLIT |
| 0x24 | CP_AHB_STALL_ON_GRANT_SPLIT |
| 0x25 | CP_AHB_STALL_ON_GRANT_SPLIT_PROFILE |
| 0x26 | CP_AHB_BUSY_WORKING |
| 0x27 | CP_AHB_BUSY_STALL_ON_HRDY |
| 0x28 | CP_AHB_BUSY_STALL_ON_HRDY_PROFILE |

### a4xx_sp_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | SP_LM_LOAD_INSTRUCTIONS |
| 0x01 | SP_LM_STORE_INSTRUCTIONS |
| 0x02 | SP_LM_ATOMICS |
| 0x03 | SP_GM_LOAD_INSTRUCTIONS |
| 0x04 | SP_GM_STORE_INSTRUCTIONS |
| 0x05 | SP_GM_ATOMICS |
| 0x06 | SP_VS_STAGE_TEX_INSTRUCTIONS |
| 0x07 | SP_VS_STAGE_CFLOW_INSTRUCTIONS |
| 0x08 | SP_VS_STAGE_EFU_INSTRUCTIONS |
| 0x09 | SP_VS_STAGE_FULL_ALU_INSTRUCTIONS |
| 0x0a | SP_VS_STAGE_HALF_ALU_INSTRUCTIONS |
| 0x0b | SP_FS_STAGE_TEX_INSTRUCTIONS |
| 0x0c | SP_FS_STAGE_CFLOW_INSTRUCTIONS |
| 0x0d | SP_FS_STAGE_EFU_INSTRUCTIONS |
| 0x0e | SP_FS_STAGE_FULL_ALU_INSTRUCTIONS |
| 0x0f | SP_FS_STAGE_HALF_ALU_INSTRUCTIONS |
| 0x11 | SP_VS_INSTRUCTIONS |
| 0x12 | SP_FS_INSTRUCTIONS |
| 0x13 | SP_ADDR_LOCK_COUNT |
| 0x14 | SP_UCHE_READ_TRANS |
| 0x15 | SP_UCHE_WRITE_TRANS |
| 0x16 | SP_EXPORT_VPC_TRANS |
| 0x17 | SP_EXPORT_RB_TRANS |
| 0x18 | SP_PIXELS_KILLED |
| 0x19 | SP_ICL1_REQUESTS |
| 0x1a | SP_ICL1_MISSES |
| 0x1b | SP_ICL0_REQUESTS |
| 0x1c | SP_ICL0_MISSES |
| 0x1d | SP_ALU_WORKING_CYCLES |
| 0x1e | SP_EFU_WORKING_CYCLES |
| 0x1f | SP_STALL_CYCLES_BY_VPC |
| 0x20 | SP_STALL_CYCLES_BY_TP |
| 0x21 | SP_STALL_CYCLES_BY_UCHE |
| 0x22 | SP_STALL_CYCLES_BY_RB |
| 0x23 | SP_BUSY_CYCLES |
| 0x24 | SP_HS_INSTRUCTIONS |
| 0x25 | SP_DS_INSTRUCTIONS |
| 0x26 | SP_GS_INSTRUCTIONS |
| 0x27 | SP_CS_INSTRUCTIONS |
| 0x28 | SP_SCHEDULER_NON_WORKING |
| 0x29 | SP_WAVE_CONTEXTS |
| 0x2a | SP_WAVE_CONTEXT_CYCLES |
| 0x2b | SP_POWER0 |
| 0x2c | SP_POWER1 |
| 0x2d | SP_POWER2 |
| 0x2e | SP_POWER3 |
| 0x2f | SP_POWER4 |
| 0x30 | SP_POWER5 |
| 0x31 | SP_POWER6 |
| 0x32 | SP_POWER7 |
| 0x33 | SP_POWER8 |
| 0x34 | SP_POWER9 |
| 0x35 | SP_POWER10 |
| 0x36 | SP_POWER11 |
| 0x37 | SP_POWER12 |
| 0x38 | SP_POWER13 |
| 0x39 | SP_POWER14 |
| 0x3a | SP_POWER15 |

### a4xx_vpc_perfcounter_select

| Value | Name |
|---|---|
| 0x02 | VPC_SP_LM_COMPONENTS |
| 0x03 | VPC_SP0_LM_BYTES |
| 0x04 | VPC_SP1_LM_BYTES |
| 0x05 | VPC_SP2_LM_BYTES |
| 0x06 | VPC_SP3_LM_BYTES |
| 0x07 | VPC_WORKING_CYCLES |
| 0x08 | VPC_STALL_CYCLES_LM |
| 0x09 | VPC_STARVE_CYCLES_RAS |
| 0x0a | VPC_STREAMOUT_CYCLES |
| 0x0c | VPC_UCHE_TRANSACTIONS |
| 0x0d | VPC_STALL_CYCLES_UCHE |
| 0x0e | VPC_BUSY_CYCLES |
| 0x0f | VPC_STARVE_CYCLES_SP |

### a4xx_vsc_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | VSC_BUSY_CYCLES |
| 0x01 | VSC_WORKING_CYCLES |
| 0x02 | VSC_STALL_CYCLES_UCHE |
| 0x03 | VSC_STARVE_CYCLES_RAS |
| 0x04 | VSC_EOT_NUM |

### a4xx_vfd_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | VFD_UCHE_BYTE_FETCHED |
| 0x01 | VFD_UCHE_TRANS |
| 0x03 | VFD_FETCH_INSTRUCTIONS |
| 0x05 | VFD_BUSY_CYCLES |
| 0x06 | VFD_STALL_CYCLES_UCHE |
| 0x07 | VFD_STALL_CYCLES_HLSQ |
| 0x08 | VFD_STALL_CYCLES_VPC_BYPASS |
| 0x09 | VFD_STALL_CYCLES_VPC_ALLOC |
| 0x0d | VFD_MODE_0_FIBERS |
| 0x0e | VFD_MODE_1_FIBERS |
| 0x0f | VFD_MODE_2_FIBERS |
| 0x10 | VFD_MODE_3_FIBERS |
| 0x11 | VFD_MODE_4_FIBERS |
| 0x12 | VFD_BFIFO_STALL |
| 0x13 | VFD_NUM_VERTICES_TOTAL |
| 0x14 | VFD_PACKER_FULL |
| 0x15 | VFD_UCHE_REQUEST_FIFO_FULL |
| 0x16 | VFD_STARVE_CYCLES_PC |
| 0x17 | VFD_STARVE_CYCLES_UCHE |

### a4xx_tp_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | TP_L1_REQUESTS |
| 0x01 | TP_L1_MISSES |
| 0x08 | TP_QUADS_OFFSET |
| 0x09 | TP_QUAD_SHADOW |
| 0x0a | TP_QUADS_ARRAY |
| 0x0b | TP_QUADS_GRADIENT |
| 0x0c | TP_QUADS_1D2D |
| 0x0d | TP_QUADS_3DCUBE |
| 0x10 | TP_BUSY_CYCLES |
| 0x11 | TP_STALL_CYCLES_BY_ARB |
| 0x14 | TP_STATE_CACHE_REQUESTS |
| 0x15 | TP_STATE_CACHE_MISSES |
| 0x16 | TP_POWER0 |
| 0x17 | TP_POWER1 |
| 0x18 | TP_POWER2 |
| 0x19 | TP_POWER3 |
| 0x1a | TP_POWER4 |
| 0x1b | TP_POWER5 |
| 0x1c | TP_POWER6 |
| 0x1d | TP_POWER7 |

### a4xx_gras_tse_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | TSE_INPUT_PRIM |
| 0x01 | TSE_INPUT_NULL_PRIM |
| 0x02 | TSE_TRIVAL_REJ_PRIM |
| 0x03 | TSE_CLIPPED_PRIM |
| 0x04 | TSE_NEW_PRIM |
| 0x05 | TSE_ZERO_AREA_PRIM |
| 0x06 | TSE_FACENESS_CULLED_PRIM |
| 0x07 | TSE_ZERO_PIXEL_PRIM |
| 0x08 | TSE_OUTPUT_NULL_PRIM |
| 0x09 | TSE_OUTPUT_VISIBLE_PRIM |
| 0x0a | TSE_PRE_CLIP_PRIM |
| 0x0b | TSE_POST_CLIP_PRIM |
| 0x0c | TSE_BUSY_CYCLES |
| 0x0d | TSE_PC_STARVE |
| 0x0e | TSE_RAS_STALL |
| 0x0f | TSE_STALL_BARYPLANE_FIFO_FULL |
| 0x10 | TSE_STALL_ZPLANE_FIFO_FULL |

### a4xx_gras_ras_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | RAS_SUPER_TILES |
| 0x01 | RAS_8X8_TILES |
| 0x02 | RAS_4X4_TILES |
| 0x03 | RAS_BUSY_CYCLES |
| 0x04 | RAS_STALL_CYCLES_BY_RB |
| 0x05 | RAS_STALL_CYCLES_BY_VSC |
| 0x06 | RAS_STARVE_CYCLES_BY_TSE |
| 0x07 | RAS_SUPERTILE_CYCLES |
| 0x08 | RAS_TILE_CYCLES |
| 0x09 | RAS_FULLY_COVERED_SUPER_TILES |
| 0x0a | RAS_FULLY_COVERED_8X8_TILES |
| 0x0b | RAS_4X4_PRIM |
| 0x0c | RAS_8X4_4X8_PRIM |
| 0x0d | RAS_8X8_PRIM |

### a4xx_uche_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | UCHE_VBIF_READ_BEATS_TP |
| 0x01 | UCHE_VBIF_READ_BEATS_VFD |
| 0x02 | UCHE_VBIF_READ_BEATS_HLSQ |
| 0x03 | UCHE_VBIF_READ_BEATS_MARB |
| 0x04 | UCHE_VBIF_READ_BEATS_SP |
| 0x05 | UCHE_READ_REQUESTS_TP |
| 0x06 | UCHE_READ_REQUESTS_VFD |
| 0x07 | UCHE_READ_REQUESTS_HLSQ |
| 0x08 | UCHE_READ_REQUESTS_MARB |
| 0x09 | UCHE_READ_REQUESTS_SP |
| 0x0a | UCHE_WRITE_REQUESTS_MARB |
| 0x0b | UCHE_WRITE_REQUESTS_SP |
| 0x0c | UCHE_TAG_CHECK_FAILS |
| 0x0d | UCHE_EVICTS |
| 0x0e | UCHE_FLUSHES |
| 0x0f | UCHE_VBIF_LATENCY_CYCLES |
| 0x10 | UCHE_VBIF_LATENCY_SAMPLES |
| 0x11 | UCHE_BUSY_CYCLES |
| 0x12 | UCHE_VBIF_READ_BEATS_PC |
| 0x13 | UCHE_READ_REQUESTS_PC |
| 0x14 | UCHE_WRITE_REQUESTS_VPC |
| 0x15 | UCHE_STALL_BY_VBIF |
| 0x16 | UCHE_WRITE_REQUESTS_VSC |
| 0x17 | UCHE_POWER0 |
| 0x18 | UCHE_POWER1 |
| 0x19 | UCHE_POWER2 |
| 0x1a | UCHE_POWER3 |
| 0x1b | UCHE_POWER4 |
| 0x1c | UCHE_POWER5 |
| 0x1d | UCHE_POWER6 |
| 0x1e | UCHE_POWER7 |

### a4xx_hlsq_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | HLSQ_SP_VS_STAGE_CONSTANT |
| 0x01 | HLSQ_SP_VS_STAGE_INSTRUCTIONS |
| 0x02 | HLSQ_SP_FS_STAGE_CONSTANT |
| 0x03 | HLSQ_SP_FS_STAGE_INSTRUCTIONS |
| 0x04 | HLSQ_TP_STATE |
| 0x05 | HLSQ_QUADS |
| 0x06 | HLSQ_PIXELS |
| 0x07 | HLSQ_VERTICES |
| 0x0d | HLSQ_SP_VS_STAGE_DATA_BYTES |
| 0x0e | HLSQ_SP_FS_STAGE_DATA_BYTES |
| 0x0f | HLSQ_BUSY_CYCLES |
| 0x10 | HLSQ_STALL_CYCLES_SP_STATE |
| 0x11 | HLSQ_STALL_CYCLES_SP_VS_STAGE |
| 0x12 | HLSQ_STALL_CYCLES_SP_FS_STAGE |
| 0x13 | HLSQ_STALL_CYCLES_UCHE |
| 0x14 | HLSQ_RBBM_LOAD_CYCLES |
| 0x15 | HLSQ_DI_TO_VS_START_SP |
| 0x16 | HLSQ_DI_TO_FS_START_SP |
| 0x17 | HLSQ_VS_STAGE_START_TO_DONE_SP |
| 0x18 | HLSQ_FS_STAGE_START_TO_DONE_SP |
| 0x19 | HLSQ_SP_STATE_COPY_CYCLES_VS_STAGE |
| 0x1a | HLSQ_SP_STATE_COPY_CYCLES_FS_STAGE |
| 0x1b | HLSQ_UCHE_LATENCY_CYCLES |
| 0x1c | HLSQ_UCHE_LATENCY_COUNT |
| 0x1d | HLSQ_STARVE_CYCLES_VFD |

### a4xx_pc_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | PC_VIS_STREAMS_LOADED |
| 0x02 | PC_VPC_PRIMITIVES |
| 0x03 | PC_DEAD_PRIM |
| 0x04 | PC_LIVE_PRIM |
| 0x05 | PC_DEAD_DRAWCALLS |
| 0x06 | PC_LIVE_DRAWCALLS |
| 0x07 | PC_VERTEX_MISSES |
| 0x09 | PC_STALL_CYCLES_VFD |
| 0x0a | PC_STALL_CYCLES_TSE |
| 0x0b | PC_STALL_CYCLES_UCHE |
| 0x0c | PC_WORKING_CYCLES |
| 0x0d | PC_IA_VERTICES |
| 0x0e | PC_GS_PRIMITIVES |
| 0x0f | PC_HS_INVOCATIONS |
| 0x10 | PC_DS_INVOCATIONS |
| 0x11 | PC_DS_PRIMITIVES |
| 0x14 | PC_STARVE_CYCLES_FOR_INDEX |
| 0x15 | PC_STARVE_CYCLES_FOR_TESS_FACTOR |
| 0x16 | PC_STARVE_CYCLES_FOR_VIZ_STREAM |
| 0x17 | PC_STALL_CYCLES_TESS |
| 0x18 | PC_STARVE_CYCLES_FOR_POSITION |
| 0x19 | PC_MODE0_DRAWCALL |
| 0x1a | PC_MODE1_DRAWCALL |
| 0x1b | PC_MODE2_DRAWCALL |
| 0x1c | PC_MODE3_DRAWCALL |
| 0x1d | PC_MODE4_DRAWCALL |
| 0x1e | PC_PREDICATED_DEAD_DRAWCALL |
| 0x1f | PC_STALL_CYCLES_BY_TSE_ONLY |
| 0x20 | PC_STALL_CYCLES_BY_VPC_ONLY |
| 0x21 | PC_VPC_POS_DATA_TRANSACTION |
| 0x22 | PC_BUSY_CYCLES |
| 0x23 | PC_STARVE_CYCLES_DI |
| 0x24 | PC_STALL_CYCLES_VPC |
| 0x25 | TESS_WORKING_CYCLES |
| 0x26 | TESS_NUM_CYCLES_SETUP_WORKING |
| 0x27 | TESS_NUM_CYCLES_PTGEN_WORKING |
| 0x28 | TESS_NUM_CYCLES_CONNGEN_WORKING |
| 0x29 | TESS_BUSY_CYCLES |
| 0x2a | TESS_STARVE_CYCLES_PC |
| 0x2b | TESS_STALL_CYCLES_PC |

### a4xx_vbif_perfcounter_select

| Value | Name |
|---|---|
| 0x00 | AXI_READ_REQUESTS_ID_0 |
| 0x01 | AXI_READ_REQUESTS_ID_1 |
| 0x02 | AXI_READ_REQUESTS_ID_2 |
| 0x03 | AXI_READ_REQUESTS_ID_3 |
| 0x04 | AXI_READ_REQUESTS_ID_4 |
| 0x05 | AXI_READ_REQUESTS_ID_5 |
| 0x06 | AXI_READ_REQUESTS_ID_6 |
| 0x07 | AXI_READ_REQUESTS_ID_7 |
| 0x08 | AXI_READ_REQUESTS_ID_8 |
| 0x09 | AXI_READ_REQUESTS_ID_9 |
| 0x0a | AXI_READ_REQUESTS_ID_10 |
| 0x0b | AXI_READ_REQUESTS_ID_11 |
| 0x0c | AXI_READ_REQUESTS_ID_12 |
| 0x0d | AXI_READ_REQUESTS_ID_13 |
| 0x0e | AXI_READ_REQUESTS_ID_14 |
| 0x0f | AXI_READ_REQUESTS_ID_15 |
| 0x10 | AXI0_READ_REQUESTS_TOTAL |
| 0x11 | AXI1_READ_REQUESTS_TOTAL |
| 0x12 | AXI2_READ_REQUESTS_TOTAL |
| 0x13 | AXI3_READ_REQUESTS_TOTAL |
| 0x14 | AXI_READ_REQUESTS_TOTAL |
| 0x15 | AXI_WRITE_REQUESTS_ID_0 |
| 0x16 | AXI_WRITE_REQUESTS_ID_1 |
| 0x17 | AXI_WRITE_REQUESTS_ID_2 |
| 0x18 | AXI_WRITE_REQUESTS_ID_3 |
| 0x19 | AXI_WRITE_REQUESTS_ID_4 |
| 0x1a | AXI_WRITE_REQUESTS_ID_5 |
| 0x1b | AXI_WRITE_REQUESTS_ID_6 |
| 0x1c | AXI_WRITE_REQUESTS_ID_7 |
| 0x1d | AXI_WRITE_REQUESTS_ID_8 |
| 0x1e | AXI_WRITE_REQUESTS_ID_9 |
| 0x1f | AXI_WRITE_REQUESTS_ID_10 |
| 0x20 | AXI_WRITE_REQUESTS_ID_11 |
| 0x21 | AXI_WRITE_REQUESTS_ID_12 |
| 0x22 | AXI_WRITE_REQUESTS_ID_13 |
| 0x23 | AXI_WRITE_REQUESTS_ID_14 |
| 0x24 | AXI_WRITE_REQUESTS_ID_15 |
| 0x25 | AXI0_WRITE_REQUESTS_TOTAL |
| 0x26 | AXI1_WRITE_REQUESTS_TOTAL |
| 0x27 | AXI2_WRITE_REQUESTS_TOTAL |
| 0x28 | AXI3_WRITE_REQUESTS_TOTAL |
| 0x29 | AXI_WRITE_REQUESTS_TOTAL |
| 0x2a | AXI_TOTAL_REQUESTS |
| 0x2b | AXI_READ_DATA_BEATS_ID_0 |
| 0x2c | AXI_READ_DATA_BEATS_ID_1 |
| 0x2d | AXI_READ_DATA_BEATS_ID_2 |
| 0x2e | AXI_READ_DATA_BEATS_ID_3 |
| 0x2f | AXI_READ_DATA_BEATS_ID_4 |
| 0x30 | AXI_READ_DATA_BEATS_ID_5 |
| 0x31 | AXI_READ_DATA_BEATS_ID_6 |
| 0x32 | AXI_READ_DATA_BEATS_ID_7 |
| 0x33 | AXI_READ_DATA_BEATS_ID_8 |
| 0x34 | AXI_READ_DATA_BEATS_ID_9 |
| 0x35 | AXI_READ_DATA_BEATS_ID_10 |
| 0x36 | AXI_READ_DATA_BEATS_ID_11 |
| 0x37 | AXI_READ_DATA_BEATS_ID_12 |
| 0x38 | AXI_READ_DATA_BEATS_ID_13 |
| 0x39 | AXI_READ_DATA_BEATS_ID_14 |
| 0x3a | AXI_READ_DATA_BEATS_ID_15 |
| 0x3b | AXI0_READ_DATA_BEATS_TOTAL |
| 0x3c | AXI1_READ_DATA_BEATS_TOTAL |
| 0x3d | AXI2_READ_DATA_BEATS_TOTAL |
| 0x3e | AXI3_READ_DATA_BEATS_TOTAL |
| 0x3f | AXI_READ_DATA_BEATS_TOTAL |
| 0x40 | AXI_WRITE_DATA_BEATS_ID_0 |
| 0x41 | AXI_WRITE_DATA_BEATS_ID_1 |
| 0x42 | AXI_WRITE_DATA_BEATS_ID_2 |
| 0x43 | AXI_WRITE_DATA_BEATS_ID_3 |
| 0x44 | AXI_WRITE_DATA_BEATS_ID_4 |
| 0x45 | AXI_WRITE_DATA_BEATS_ID_5 |
| 0x46 | AXI_WRITE_DATA_BEATS_ID_6 |
| 0x47 | AXI_WRITE_DATA_BEATS_ID_7 |
| 0x48 | AXI_WRITE_DATA_BEATS_ID_8 |
| 0x49 | AXI_WRITE_DATA_BEATS_ID_9 |
| 0x4a | AXI_WRITE_DATA_BEATS_ID_10 |
| 0x4b | AXI_WRITE_DATA_BEATS_ID_11 |
| 0x4c | AXI_WRITE_DATA_BEATS_ID_12 |
| 0x4d | AXI_WRITE_DATA_BEATS_ID_13 |
| 0x4e | AXI_WRITE_DATA_BEATS_ID_14 |
| 0x4f | AXI_WRITE_DATA_BEATS_ID_15 |
| 0x50 | AXI0_WRITE_DATA_BEATS_TOTAL |
| 0x51 | AXI1_WRITE_DATA_BEATS_TOTAL |
| 0x52 | AXI2_WRITE_DATA_BEATS_TOTAL |
| 0x53 | AXI3_WRITE_DATA_BEATS_TOTAL |
| 0x54 | AXI_WRITE_DATA_BEATS_TOTAL |
| 0x55 | AXI_DATA_BEATS_TOTAL |
| 0x56 | CYCLES_HELD_OFF_ID_0 |
| 0x57 | CYCLES_HELD_OFF_ID_1 |
| 0x58 | CYCLES_HELD_OFF_ID_2 |
| 0x59 | CYCLES_HELD_OFF_ID_3 |
| 0x5a | CYCLES_HELD_OFF_ID_4 |
| 0x5b | CYCLES_HELD_OFF_ID_5 |
| 0x5c | CYCLES_HELD_OFF_ID_6 |
| 0x5d | CYCLES_HELD_OFF_ID_7 |
| 0x5e | CYCLES_HELD_OFF_ID_8 |
| 0x5f | CYCLES_HELD_OFF_ID_9 |
| 0x60 | CYCLES_HELD_OFF_ID_10 |
| 0x61 | CYCLES_HELD_OFF_ID_11 |
| 0x62 | CYCLES_HELD_OFF_ID_12 |
| 0x63 | CYCLES_HELD_OFF_ID_13 |
| 0x64 | CYCLES_HELD_OFF_ID_14 |
| 0x65 | CYCLES_HELD_OFF_ID_15 |
| 0x66 | AXI_READ_REQUEST_HELD_OFF |
| 0x67 | AXI_WRITE_REQUEST_HELD_OFF |
| 0x68 | AXI_REQUEST_HELD_OFF |
| 0x69 | AXI_WRITE_DATA_HELD_OFF |
| 0x6a | OCMEM_AXI_READ_REQUEST_HELD_OFF |
| 0x6b | OCMEM_AXI_WRITE_REQUEST_HELD_OFF |
| 0x6c | OCMEM_AXI_REQUEST_HELD_OFF |
| 0x6d | OCMEM_AXI_WRITE_DATA_HELD_OFF |
| 0x6e | ELAPSED_CYCLES_DDR |
| 0x6f | ELAPSED_CYCLES_OCMEM |
