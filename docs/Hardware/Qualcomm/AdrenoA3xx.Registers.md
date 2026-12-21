# Qualcomm Adreno A3xx: register reference

Companion to [AdrenoA3xx.md](AdrenoA3xx.md). Generated from the freedreno register database (a3xx.xml, the AXXX domain
of adreno_common.xml). Offsets are dword offsets from the start of the GPU register region (byte address = offset * 4). Array
registers list the address of entry 0; entry n is at base + n * stride. Field types name an enum (listed at the end), `boolean`,
`uint`/`int`/`hex`, `fixed`/`ufixed` (fixed point, fraction bits in the notes), `float` (IEEE half or single according to the width),
or `address`/`waddress` (a GPU virtual address, 32-bit on A3xx). `value >> n` means the field holds the value shifted right by n.
Register and field names come from reverse engineering; the semantics of names marked UNKNOWN are not known.

## 1. A3XX domain

| Dword offset | Byte offset | Name | Width | Array | Type |
|---|---|---|---|---|---|
| 0x0000 | 0x00000 | RBBM_HW_VERSION | 32 |  |  |
| 0x0001 | 0x00004 | RBBM_HW_RELEASE | 32 |  |  |
| 0x0002 | 0x00008 | RBBM_HW_CONFIGURATION | 32 |  |  |
| 0x0010 | 0x00040 | RBBM_CLOCK_CTL | 32 |  |  |
| 0x0012 | 0x00048 | RBBM_SP_HYST_CNT | 32 |  |  |
| 0x0018 | 0x00060 | RBBM_SW_RESET_CMD | 32 |  |  |
| 0x0020 | 0x00080 | RBBM_AHB_CTL0 | 32 |  |  |
| 0x0021 | 0x00084 | RBBM_AHB_CTL1 | 32 |  |  |
| 0x0022 | 0x00088 | RBBM_AHB_CMD | 32 |  |  |
| 0x0027 | 0x0009c | RBBM_AHB_ERROR_STATUS | 32 |  |  |
| 0x002e | 0x000b8 | RBBM_GPR0_CTL | 32 |  |  |
| 0x0030 | 0x000c0 | RBBM_STATUS | 32 |  |  |
| 0x0033 | 0x000cc | RBBM_WAIT_IDLE_CLOCKS_CTL | 32 |  |  |
| 0x0040 | 0x00100 | RBBM_NQWAIT_UNTIL | 32 |  |  |
| 0x0050 | 0x00140 | RBBM_INTERFACE_HANG_INT_CTL | 32 |  |  |
| 0x0051 | 0x00144 | RBBM_INTERFACE_HANG_MASK_CTL0 | 32 |  |  |
| 0x0054 | 0x00150 | RBBM_INTERFACE_HANG_MASK_CTL1 | 32 |  |  |
| 0x0057 | 0x0015c | RBBM_INTERFACE_HANG_MASK_CTL2 | 32 |  |  |
| 0x005a | 0x00168 | RBBM_INTERFACE_HANG_MASK_CTL3 | 32 |  |  |
| 0x0060 | 0x00180 | RBBM_INT_SET_CMD | 32 |  |  |
| 0x0061 | 0x00184 | RBBM_INT_CLEAR_CMD | 32 |  |  |
| 0x0063 | 0x0018c | RBBM_INT_0_MASK | 32 |  |  |
| 0x0064 | 0x00190 | RBBM_INT_0_STATUS | 32 |  |  |
| 0x0080 | 0x00200 | RBBM_PERFCTR_CTL | 32 |  |  |
| 0x0081 | 0x00204 | RBBM_PERFCTR_LOAD_CMD0 | 32 |  |  |
| 0x0082 | 0x00208 | RBBM_PERFCTR_LOAD_CMD1 | 32 |  |  |
| 0x0084 | 0x00210 | RBBM_PERFCTR_LOAD_VALUE_LO | 32 |  |  |
| 0x0085 | 0x00214 | RBBM_PERFCTR_LOAD_VALUE_HI | 32 |  |  |
| 0x0086 | 0x00218 | RBBM_PERFCOUNTER0_SELECT | 32 |  | a3xx_rbbm_perfcounter_select |
| 0x0087 | 0x0021c | RBBM_PERFCOUNTER1_SELECT | 32 |  | a3xx_rbbm_perfcounter_select |
| 0x0088 | 0x00220 | RBBM_GPU_BUSY_MASKED | 32 |  |  |
| 0x0090 | 0x00240 | RBBM_PERFCTR_CP_0_LO | 32 |  |  |
| 0x0091 | 0x00244 | RBBM_PERFCTR_CP_0_HI | 32 |  |  |
| 0x0092 | 0x00248 | RBBM_PERFCTR_RBBM_0_LO | 32 |  |  |
| 0x0093 | 0x0024c | RBBM_PERFCTR_RBBM_0_HI | 32 |  |  |
| 0x0094 | 0x00250 | RBBM_PERFCTR_RBBM_1_LO | 32 |  |  |
| 0x0095 | 0x00254 | RBBM_PERFCTR_RBBM_1_HI | 32 |  |  |
| 0x0096 | 0x00258 | RBBM_PERFCTR_PC_0_LO | 32 |  |  |
| 0x0097 | 0x0025c | RBBM_PERFCTR_PC_0_HI | 32 |  |  |
| 0x0098 | 0x00260 | RBBM_PERFCTR_PC_1_LO | 32 |  |  |
| 0x0099 | 0x00264 | RBBM_PERFCTR_PC_1_HI | 32 |  |  |
| 0x009a | 0x00268 | RBBM_PERFCTR_PC_2_LO | 32 |  |  |
| 0x009b | 0x0026c | RBBM_PERFCTR_PC_2_HI | 32 |  |  |
| 0x009c | 0x00270 | RBBM_PERFCTR_PC_3_LO | 32 |  |  |
| 0x009d | 0x00274 | RBBM_PERFCTR_PC_3_HI | 32 |  |  |
| 0x009e | 0x00278 | RBBM_PERFCTR_VFD_0_LO | 32 |  |  |
| 0x009f | 0x0027c | RBBM_PERFCTR_VFD_0_HI | 32 |  |  |
| 0x00a0 | 0x00280 | RBBM_PERFCTR_VFD_1_LO | 32 |  |  |
| 0x00a1 | 0x00284 | RBBM_PERFCTR_VFD_1_HI | 32 |  |  |
| 0x00a2 | 0x00288 | RBBM_PERFCTR_HLSQ_0_LO | 32 |  |  |
| 0x00a3 | 0x0028c | RBBM_PERFCTR_HLSQ_0_HI | 32 |  |  |
| 0x00a4 | 0x00290 | RBBM_PERFCTR_HLSQ_1_LO | 32 |  |  |
| 0x00a5 | 0x00294 | RBBM_PERFCTR_HLSQ_1_HI | 32 |  |  |
| 0x00a6 | 0x00298 | RBBM_PERFCTR_HLSQ_2_LO | 32 |  |  |
| 0x00a7 | 0x0029c | RBBM_PERFCTR_HLSQ_2_HI | 32 |  |  |
| 0x00a8 | 0x002a0 | RBBM_PERFCTR_HLSQ_3_LO | 32 |  |  |
| 0x00a9 | 0x002a4 | RBBM_PERFCTR_HLSQ_3_HI | 32 |  |  |
| 0x00aa | 0x002a8 | RBBM_PERFCTR_HLSQ_4_LO | 32 |  |  |
| 0x00ab | 0x002ac | RBBM_PERFCTR_HLSQ_4_HI | 32 |  |  |
| 0x00ac | 0x002b0 | RBBM_PERFCTR_HLSQ_5_LO | 32 |  |  |
| 0x00ad | 0x002b4 | RBBM_PERFCTR_HLSQ_5_HI | 32 |  |  |
| 0x00ae | 0x002b8 | RBBM_PERFCTR_VPC_0_LO | 32 |  |  |
| 0x00af | 0x002bc | RBBM_PERFCTR_VPC_0_HI | 32 |  |  |
| 0x00b0 | 0x002c0 | RBBM_PERFCTR_VPC_1_LO | 32 |  |  |
| 0x00b1 | 0x002c4 | RBBM_PERFCTR_VPC_1_HI | 32 |  |  |
| 0x00b2 | 0x002c8 | RBBM_PERFCTR_TSE_0_LO | 32 |  |  |
| 0x00b3 | 0x002cc | RBBM_PERFCTR_TSE_0_HI | 32 |  |  |
| 0x00b4 | 0x002d0 | RBBM_PERFCTR_TSE_1_LO | 32 |  |  |
| 0x00b5 | 0x002d4 | RBBM_PERFCTR_TSE_1_HI | 32 |  |  |
| 0x00b6 | 0x002d8 | RBBM_PERFCTR_RAS_0_LO | 32 |  |  |
| 0x00b7 | 0x002dc | RBBM_PERFCTR_RAS_0_HI | 32 |  |  |
| 0x00b8 | 0x002e0 | RBBM_PERFCTR_RAS_1_LO | 32 |  |  |
| 0x00b9 | 0x002e4 | RBBM_PERFCTR_RAS_1_HI | 32 |  |  |
| 0x00ba | 0x002e8 | RBBM_PERFCTR_UCHE_0_LO | 32 |  |  |
| 0x00bb | 0x002ec | RBBM_PERFCTR_UCHE_0_HI | 32 |  |  |
| 0x00bc | 0x002f0 | RBBM_PERFCTR_UCHE_1_LO | 32 |  |  |
| 0x00bd | 0x002f4 | RBBM_PERFCTR_UCHE_1_HI | 32 |  |  |
| 0x00be | 0x002f8 | RBBM_PERFCTR_UCHE_2_LO | 32 |  |  |
| 0x00bf | 0x002fc | RBBM_PERFCTR_UCHE_2_HI | 32 |  |  |
| 0x00c0 | 0x00300 | RBBM_PERFCTR_UCHE_3_LO | 32 |  |  |
| 0x00c1 | 0x00304 | RBBM_PERFCTR_UCHE_3_HI | 32 |  |  |
| 0x00c2 | 0x00308 | RBBM_PERFCTR_UCHE_4_LO | 32 |  |  |
| 0x00c3 | 0x0030c | RBBM_PERFCTR_UCHE_4_HI | 32 |  |  |
| 0x00c4 | 0x00310 | RBBM_PERFCTR_UCHE_5_LO | 32 |  |  |
| 0x00c5 | 0x00314 | RBBM_PERFCTR_UCHE_5_HI | 32 |  |  |
| 0x00c6 | 0x00318 | RBBM_PERFCTR_TP_0_LO | 32 |  |  |
| 0x00c7 | 0x0031c | RBBM_PERFCTR_TP_0_HI | 32 |  |  |
| 0x00c8 | 0x00320 | RBBM_PERFCTR_TP_1_LO | 32 |  |  |
| 0x00c9 | 0x00324 | RBBM_PERFCTR_TP_1_HI | 32 |  |  |
| 0x00ca | 0x00328 | RBBM_PERFCTR_TP_2_LO | 32 |  |  |
| 0x00cb | 0x0032c | RBBM_PERFCTR_TP_2_HI | 32 |  |  |
| 0x00cc | 0x00330 | RBBM_PERFCTR_TP_3_LO | 32 |  |  |
| 0x00cd | 0x00334 | RBBM_PERFCTR_TP_3_HI | 32 |  |  |
| 0x00ce | 0x00338 | RBBM_PERFCTR_TP_4_LO | 32 |  |  |
| 0x00cf | 0x0033c | RBBM_PERFCTR_TP_4_HI | 32 |  |  |
| 0x00d0 | 0x00340 | RBBM_PERFCTR_TP_5_LO | 32 |  |  |
| 0x00d1 | 0x00344 | RBBM_PERFCTR_TP_5_HI | 32 |  |  |
| 0x00d2 | 0x00348 | RBBM_PERFCTR_SP_0_LO | 32 |  |  |
| 0x00d3 | 0x0034c | RBBM_PERFCTR_SP_0_HI | 32 |  |  |
| 0x00d4 | 0x00350 | RBBM_PERFCTR_SP_1_LO | 32 |  |  |
| 0x00d5 | 0x00354 | RBBM_PERFCTR_SP_1_HI | 32 |  |  |
| 0x00d6 | 0x00358 | RBBM_PERFCTR_SP_2_LO | 32 |  |  |
| 0x00d7 | 0x0035c | RBBM_PERFCTR_SP_2_HI | 32 |  |  |
| 0x00d8 | 0x00360 | RBBM_PERFCTR_SP_3_LO | 32 |  |  |
| 0x00d9 | 0x00364 | RBBM_PERFCTR_SP_3_HI | 32 |  |  |
| 0x00da | 0x00368 | RBBM_PERFCTR_SP_4_LO | 32 |  |  |
| 0x00db | 0x0036c | RBBM_PERFCTR_SP_4_HI | 32 |  |  |
| 0x00dc | 0x00370 | RBBM_PERFCTR_SP_5_LO | 32 |  |  |
| 0x00dd | 0x00374 | RBBM_PERFCTR_SP_5_HI | 32 |  |  |
| 0x00de | 0x00378 | RBBM_PERFCTR_SP_6_LO | 32 |  |  |
| 0x00df | 0x0037c | RBBM_PERFCTR_SP_6_HI | 32 |  |  |
| 0x00e0 | 0x00380 | RBBM_PERFCTR_SP_7_LO | 32 |  |  |
| 0x00e1 | 0x00384 | RBBM_PERFCTR_SP_7_HI | 32 |  |  |
| 0x00e2 | 0x00388 | RBBM_PERFCTR_RB_0_LO | 32 |  |  |
| 0x00e3 | 0x0038c | RBBM_PERFCTR_RB_0_HI | 32 |  |  |
| 0x00e4 | 0x00390 | RBBM_PERFCTR_RB_1_LO | 32 |  |  |
| 0x00e5 | 0x00394 | RBBM_PERFCTR_RB_1_HI | 32 |  |  |
| 0x00ea | 0x003a8 | RBBM_PERFCTR_PWR_0_LO | 32 |  |  |
| 0x00eb | 0x003ac | RBBM_PERFCTR_PWR_0_HI | 32 |  |  |
| 0x00ec | 0x003b0 | RBBM_PERFCTR_PWR_1_LO | 32 |  |  |
| 0x00ed | 0x003b4 | RBBM_PERFCTR_PWR_1_HI | 32 |  |  |
| 0x0100 | 0x00400 | RBBM_RBBM_CTL | 32 |  |  |
| 0x0111 | 0x00444 | RBBM_DEBUG_BUS_CTL | 32 |  |  |
| 0x0112 | 0x00448 | RBBM_DEBUG_BUS_DATA_STATUS | 32 |  |  |
| 0x01c9 | 0x00724 | CP_PFP_UCODE_ADDR | 32 |  |  |
| 0x01ca | 0x00728 | CP_PFP_UCODE_DATA | 32 |  |  |
| 0x01cc | 0x00730 | CP_ROQ_ADDR | 32 |  |  |
| 0x01cd | 0x00734 | CP_ROQ_DATA | 32 |  |  |
| 0x01d1 | 0x00744 | CP_MERCIU_ADDR | 32 |  |  |
| 0x01d2 | 0x00748 | CP_MERCIU_DATA | 32 |  |  |
| 0x01d3 | 0x0074c | CP_MERCIU_DATA2 | 32 |  |  |
| 0x01da | 0x00768 | CP_MEQ_ADDR | 32 |  |  |
| 0x01db | 0x0076c | CP_MEQ_DATA | 32 |  |  |
| 0x01f5 | 0x007d4 | CP_WFI_PEND_CTR | 32 |  |  |
| 0x039d | 0x00e74 | RBBM_PM_OVERRIDE2 | 32 |  |  |
| 0x0445 | 0x01114 | CP_PERFCOUNTER_SELECT | 32 |  | a3xx_cp_perfcounter_select |
| 0x045c | 0x01170 | CP_HW_FAULT | 32 |  |  |
| 0x045e | 0x01178 | CP_PROTECT_CTRL | 32 |  |  |
| 0x045f | 0x0117c | CP_PROTECT_STATUS | 32 |  |  |
| 0x0460 | 0x01180 | CP_PROTECT[n].REG | 32 | CP_PROTECT: base 0x0460, 16 entries, stride 1 |  |
| 0x054d | 0x01534 | CP_AHB_FAULT | 32 |  |  |
| 0x0c01 | 0x03004 | VSC_BIN_SIZE | 32 |  |  |
| 0x0c02 | 0x03008 | VSC_SIZE_ADDRESS | 32 |  |  |
| 0x0c06 | 0x03018 | VSC_PIPE[n].CONFIG | 32 | VSC_PIPE: base 0x0c06, 8 entries, stride 3 |  |
| 0x0c07 | 0x0301c | VSC_PIPE[n].DATA_ADDRESS | 32 | VSC_PIPE: base 0x0c06, 8 entries, stride 3 |  |
| 0x0c08 | 0x03020 | VSC_PIPE[n].DATA_LENGTH | 32 | VSC_PIPE: base 0x0c06, 8 entries, stride 3 |  |
| 0x0c3c | 0x030f0 | VSC_BIN_CONTROL | 32 |  |  |
| 0x0c3d | 0x030f4 | UNKNOWN_0C3D | 32 |  |  |
| 0x0c48 | 0x03120 | PC_PERFCOUNTER0_SELECT | 32 |  | a3xx_pc_perfcounter_select |
| 0x0c49 | 0x03124 | PC_PERFCOUNTER1_SELECT | 32 |  | a3xx_pc_perfcounter_select |
| 0x0c4a | 0x03128 | PC_PERFCOUNTER2_SELECT | 32 |  | a3xx_pc_perfcounter_select |
| 0x0c4b | 0x0312c | PC_PERFCOUNTER3_SELECT | 32 |  | a3xx_pc_perfcounter_select |
| 0x0c81 | 0x03204 | GRAS_TSE_DEBUG_ECO | 32 |  |  |
| 0x0c88 | 0x03220 | GRAS_PERFCOUNTER0_SELECT | 32 |  | a3xx_gras_tse_perfcounter_select |
| 0x0c89 | 0x03224 | GRAS_PERFCOUNTER1_SELECT | 32 |  | a3xx_gras_tse_perfcounter_select |
| 0x0c8a | 0x03228 | GRAS_PERFCOUNTER2_SELECT | 32 |  | a3xx_gras_ras_perfcounter_select |
| 0x0c8b | 0x0322c | GRAS_PERFCOUNTER3_SELECT | 32 |  | a3xx_gras_ras_perfcounter_select |
| 0x0ca0 | 0x03280 | GRAS_CL_USER_PLANE[n].X | 32 | GRAS_CL_USER_PLANE: base 0x0ca0, 6 entries, stride 4 |  |
| 0x0ca1 | 0x03284 | GRAS_CL_USER_PLANE[n].Y | 32 | GRAS_CL_USER_PLANE: base 0x0ca0, 6 entries, stride 4 |  |
| 0x0ca2 | 0x03288 | GRAS_CL_USER_PLANE[n].Z | 32 | GRAS_CL_USER_PLANE: base 0x0ca0, 6 entries, stride 4 |  |
| 0x0ca3 | 0x0328c | GRAS_CL_USER_PLANE[n].W | 32 | GRAS_CL_USER_PLANE: base 0x0ca0, 6 entries, stride 4 |  |
| 0x0cc0 | 0x03300 | RB_GMEM_BASE_ADDR | 32 |  |  |
| 0x0cc1 | 0x03304 | RB_DEBUG_ECO_CONTROLS_ADDR | 32 |  |  |
| 0x0cc6 | 0x03318 | RB_PERFCOUNTER0_SELECT | 32 |  | a3xx_rb_perfcounter_select |
| 0x0cc7 | 0x0331c | RB_PERFCOUNTER1_SELECT | 32 |  | a3xx_rb_perfcounter_select |
| 0x0ce0 | 0x03380 | RB_FRAME_BUFFER_DIMENSION | 32 |  |  |
| 0x0d00 | 0x03400 | SQ_GPR_MANAGEMENT | 32 |  |  |
| 0x0d02 | 0x03408 | SQ_INST_STORE_MANAGMENT | 32 |  |  |
| 0x0e00 | 0x03800 | HLSQ_PERFCOUNTER0_SELECT | 32 |  | a3xx_hlsq_perfcounter_select |
| 0x0e01 | 0x03804 | HLSQ_PERFCOUNTER1_SELECT | 32 |  | a3xx_hlsq_perfcounter_select |
| 0x0e02 | 0x03808 | HLSQ_PERFCOUNTER2_SELECT | 32 |  | a3xx_hlsq_perfcounter_select |
| 0x0e03 | 0x0380c | HLSQ_PERFCOUNTER3_SELECT | 32 |  | a3xx_hlsq_perfcounter_select |
| 0x0e04 | 0x03810 | HLSQ_PERFCOUNTER4_SELECT | 32 |  | a3xx_hlsq_perfcounter_select |
| 0x0e05 | 0x03814 | HLSQ_PERFCOUNTER5_SELECT | 32 |  | a3xx_hlsq_perfcounter_select |
| 0x0e1e | 0x03878 | TP0_CHICKEN | 32 |  |  |
| 0x0e22 | 0x03888 | SP_GLOBAL_MEM_SIZE | 32 |  | uint |
| 0x0e23 | 0x0388c | SP_GLOBAL_MEM_ADDR | 32 |  |  |
| 0x0e43 | 0x0390c | UNKNOWN_0E43 | 32 |  |  |
| 0x0e44 | 0x03910 | VFD_PERFCOUNTER0_SELECT | 32 |  | a3xx_vfd_perfcounter_select |
| 0x0e45 | 0x03914 | VFD_PERFCOUNTER1_SELECT | 32 |  | a3xx_vfd_perfcounter_select |
| 0x0e61 | 0x03984 | VPC_VPC_DEBUG_RAM_SEL | 32 |  |  |
| 0x0e62 | 0x03988 | VPC_VPC_DEBUG_RAM_READ | 32 |  |  |
| 0x0e64 | 0x03990 | VPC_PERFCOUNTER0_SELECT | 32 |  | a3xx_vpc_perfcounter_select |
| 0x0e65 | 0x03994 | VPC_PERFCOUNTER1_SELECT | 32 |  | a3xx_vpc_perfcounter_select |
| 0x0e82 | 0x03a08 | UCHE_CACHE_MODE_CONTROL_REG | 32 |  |  |
| 0x0e84 | 0x03a10 | UCHE_PERFCOUNTER0_SELECT | 32 |  | a3xx_uche_perfcounter_select |
| 0x0e85 | 0x03a14 | UCHE_PERFCOUNTER1_SELECT | 32 |  | a3xx_uche_perfcounter_select |
| 0x0e86 | 0x03a18 | UCHE_PERFCOUNTER2_SELECT | 32 |  | a3xx_uche_perfcounter_select |
| 0x0e87 | 0x03a1c | UCHE_PERFCOUNTER3_SELECT | 32 |  | a3xx_uche_perfcounter_select |
| 0x0e88 | 0x03a20 | UCHE_PERFCOUNTER4_SELECT | 32 |  | a3xx_uche_perfcounter_select |
| 0x0e89 | 0x03a24 | UCHE_PERFCOUNTER5_SELECT | 32 |  | a3xx_uche_perfcounter_select |
| 0x0ea0 | 0x03a80 | UCHE_CACHE_INVALIDATE0_REG | 32 |  |  |
| 0x0ea1 | 0x03a84 | UCHE_CACHE_INVALIDATE1_REG | 32 |  |  |
| 0x0ea6 | 0x03a98 | UNKNOWN_0EA6 | 32 |  |  |
| 0x0ec4 | 0x03b10 | SP_PERFCOUNTER0_SELECT | 32 |  | a3xx_sp_perfcounter_select |
| 0x0ec5 | 0x03b14 | SP_PERFCOUNTER1_SELECT | 32 |  | a3xx_sp_perfcounter_select |
| 0x0ec6 | 0x03b18 | SP_PERFCOUNTER2_SELECT | 32 |  | a3xx_sp_perfcounter_select |
| 0x0ec7 | 0x03b1c | SP_PERFCOUNTER3_SELECT | 32 |  | a3xx_sp_perfcounter_select |
| 0x0ec8 | 0x03b20 | SP_PERFCOUNTER4_SELECT | 32 |  | a3xx_sp_perfcounter_select |
| 0x0ec9 | 0x03b24 | SP_PERFCOUNTER5_SELECT | 32 |  | a3xx_sp_perfcounter_select |
| 0x0eca | 0x03b28 | SP_PERFCOUNTER6_SELECT | 32 |  | a3xx_sp_perfcounter_select |
| 0x0ecb | 0x03b2c | SP_PERFCOUNTER7_SELECT | 32 |  | a3xx_sp_perfcounter_select |
| 0x0ee0 | 0x03b80 | UNKNOWN_0EE0 | 32 |  |  |
| 0x0f03 | 0x03c0c | UNKNOWN_0F03 | 32 |  |  |
| 0x0f04 | 0x03c10 | TP_PERFCOUNTER0_SELECT | 32 |  | a3xx_tp_perfcounter_select |
| 0x0f05 | 0x03c14 | TP_PERFCOUNTER1_SELECT | 32 |  | a3xx_tp_perfcounter_select |
| 0x0f06 | 0x03c18 | TP_PERFCOUNTER2_SELECT | 32 |  | a3xx_tp_perfcounter_select |
| 0x0f07 | 0x03c1c | TP_PERFCOUNTER3_SELECT | 32 |  | a3xx_tp_perfcounter_select |
| 0x0f08 | 0x03c20 | TP_PERFCOUNTER4_SELECT | 32 |  | a3xx_tp_perfcounter_select |
| 0x0f09 | 0x03c24 | TP_PERFCOUNTER5_SELECT | 32 |  | a3xx_tp_perfcounter_select |
| 0x2040 | 0x08100 | GRAS_CL_CLIP_CNTL | 32 |  |  |
| 0x2044 | 0x08110 | GRAS_CL_GB_CLIP_ADJ | 32 |  |  |
| 0x2048 | 0x08120 | GRAS_CL_VPORT_XOFFSET | 32 |  | float |
| 0x2049 | 0x08124 | GRAS_CL_VPORT_XSCALE | 32 |  | float |
| 0x204a | 0x08128 | GRAS_CL_VPORT_YOFFSET | 32 |  | float |
| 0x204b | 0x0812c | GRAS_CL_VPORT_YSCALE | 32 |  | float |
| 0x204c | 0x08130 | GRAS_CL_VPORT_ZOFFSET | 32 |  | float |
| 0x204d | 0x08134 | GRAS_CL_VPORT_ZSCALE | 32 |  | float |
| 0x2068 | 0x081a0 | GRAS_SU_POINT_MINMAX | 32 |  |  |
| 0x2069 | 0x081a4 | GRAS_SU_POINT_SIZE | 32 |  | fixed; 4 fraction bits |
| 0x206c | 0x081b0 | GRAS_SU_POLY_OFFSET_SCALE | 32 |  |  |
| 0x206d | 0x081b4 | GRAS_SU_POLY_OFFSET_OFFSET | 32 |  | fixed; 6 fraction bits |
| 0x2070 | 0x081c0 | GRAS_SU_MODE_CONTROL | 32 |  |  |
| 0x2072 | 0x081c8 | GRAS_SC_CONTROL | 32 |  |  |
| 0x2074 | 0x081d0 | GRAS_SC_SCREEN_SCISSOR_TL | 32 |  |  |
| 0x2075 | 0x081d4 | GRAS_SC_SCREEN_SCISSOR_BR | 32 |  |  |
| 0x2079 | 0x081e4 | GRAS_SC_WINDOW_SCISSOR_TL | 32 |  |  |
| 0x207a | 0x081e8 | GRAS_SC_WINDOW_SCISSOR_BR | 32 |  |  |
| 0x20c0 | 0x08300 | RB_MODE_CONTROL | 32 |  |  |
| 0x20c1 | 0x08304 | RB_RENDER_CONTROL | 32 |  |  |
| 0x20c2 | 0x08308 | RB_MSAA_CONTROL | 32 |  |  |
| 0x20c3 | 0x0830c | RB_ALPHA_REF | 32 |  |  |
| 0x20c4 | 0x08310 | RB_MRT[n].CONTROL | 32 | RB_MRT: base 0x20c4, 4 entries, stride 4 |  |
| 0x20c5 | 0x08314 | RB_MRT[n].BUF_INFO | 32 | RB_MRT: base 0x20c4, 4 entries, stride 4 |  |
| 0x20c6 | 0x08318 | RB_MRT[n].BUF_BASE | 32 | RB_MRT: base 0x20c4, 4 entries, stride 4 |  |
| 0x20c7 | 0x0831c | RB_MRT[n].BLEND_CONTROL | 32 | RB_MRT: base 0x20c4, 4 entries, stride 4 |  |
| 0x20e4 | 0x08390 | RB_BLEND_RED | 32 |  |  |
| 0x20e5 | 0x08394 | RB_BLEND_GREEN | 32 |  |  |
| 0x20e6 | 0x08398 | RB_BLEND_BLUE | 32 |  |  |
| 0x20e7 | 0x0839c | RB_BLEND_ALPHA | 32 |  |  |
| 0x20e8 | 0x083a0 | RB_CLEAR_COLOR_DW0 | 32 |  |  |
| 0x20e9 | 0x083a4 | RB_CLEAR_COLOR_DW1 | 32 |  |  |
| 0x20ea | 0x083a8 | RB_CLEAR_COLOR_DW2 | 32 |  |  |
| 0x20eb | 0x083ac | RB_CLEAR_COLOR_DW3 | 32 |  |  |
| 0x20ec | 0x083b0 | RB_COPY_CONTROL | 32 |  |  |
| 0x20ed | 0x083b4 | RB_COPY_DEST_BASE | 32 |  |  |
| 0x20ee | 0x083b8 | RB_COPY_DEST_PITCH | 32 |  |  |
| 0x20ef | 0x083bc | RB_COPY_DEST_INFO | 32 |  |  |
| 0x2100 | 0x08400 | RB_DEPTH_CONTROL | 32 |  |  |
| 0x2101 | 0x08404 | RB_DEPTH_CLEAR | 32 |  |  |
| 0x2102 | 0x08408 | RB_DEPTH_INFO | 32 |  |  |
| 0x2103 | 0x0840c | RB_DEPTH_PITCH | 32 |  | uint; value >> 3 |
| 0x2104 | 0x08410 | RB_STENCIL_CONTROL | 32 |  |  |
| 0x2105 | 0x08414 | RB_STENCIL_CLEAR | 32 |  |  |
| 0x2106 | 0x08418 | RB_STENCIL_INFO | 32 |  |  |
| 0x2107 | 0x0841c | RB_STENCIL_PITCH | 32 |  | uint; value >> 3 |
| 0x2108 | 0x08420 | RB_STENCILREFMASK | 32 |  |  |
| 0x2109 | 0x08424 | RB_STENCILREFMASK_BF | 32 |  |  |
| 0x210c | 0x08430 | RB_LRZ_VSC_CONTROL | 32 |  |  |
| 0x210e | 0x08438 | RB_WINDOW_OFFSET | 32 |  |  |
| 0x2110 | 0x08440 | RB_SAMPLE_COUNT_CONTROL | 32 |  |  |
| 0x2111 | 0x08444 | RB_SAMPLE_COUNT_ADDR | 32 |  |  |
| 0x2114 | 0x08450 | RB_Z_CLAMP_MIN | 32 |  |  |
| 0x2115 | 0x08454 | RB_Z_CLAMP_MAX | 32 |  |  |
| 0x21e1 | 0x08784 | VGT_BIN_BASE | 32 |  |  |
| 0x21e2 | 0x08788 | VGT_BIN_SIZE | 32 |  |  |
| 0x21e4 | 0x08790 | PC_VSTREAM_CONTROL | 32 |  |  |
| 0x21ea | 0x087a8 | PC_VERTEX_REUSE_BLOCK_CNTL | 32 |  |  |
| 0x21ec | 0x087b0 | PC_PRIM_VTX_CNTL | 32 |  |  |
| 0x21ed | 0x087b4 | PC_RESTART_INDEX | 32 |  |  |
| 0x21f0 | 0x087c0 | VGT_CL_INITIATOR | 32 |  |  |
| 0x21f9 | 0x087e4 | VGT_EVENT_INITIATOR | 32 |  |  |
| 0x21fc | 0x087f0 | VGT_DRAW_INITIATOR | 32 |  |  |
| 0x21fd | 0x087f4 | VGT_IMMED_DATA | 32 |  |  |
| 0x2200 | 0x08800 | HLSQ_CONTROL_0_REG | 32 |  |  |
| 0x2201 | 0x08804 | HLSQ_CONTROL_1_REG | 32 |  |  |
| 0x2202 | 0x08808 | HLSQ_CONTROL_2_REG | 32 |  |  |
| 0x2203 | 0x0880c | HLSQ_CONTROL_3_REG | 32 |  |  |
| 0x2204 | 0x08810 | HLSQ_VS_CONTROL_REG | 32 |  |  |
| 0x2205 | 0x08814 | HLSQ_FS_CONTROL_REG | 32 |  |  |
| 0x2206 | 0x08818 | HLSQ_CONST_VSPRESV_RANGE_REG | 32 |  |  |
| 0x2207 | 0x0881c | HLSQ_CONST_FSPRESV_RANGE_REG | 32 |  |  |
| 0x220a | 0x08828 | HLSQ_CL_NDRANGE_0_REG | 32 |  |  |
| 0x220b | 0x0882c | HLSQ_CL_GLOBAL_WORK[n].SIZE | 32 | HLSQ_CL_GLOBAL_WORK: base 0x220b, 3 entries, stride 2 | uint |
| 0x220c | 0x08830 | HLSQ_CL_GLOBAL_WORK[n].OFFSET | 32 | HLSQ_CL_GLOBAL_WORK: base 0x220b, 3 entries, stride 2 | uint |
| 0x2211 | 0x08844 | HLSQ_CL_CONTROL_0_REG | 32 |  |  |
| 0x2212 | 0x08848 | HLSQ_CL_CONTROL_1_REG | 32 |  |  |
| 0x2214 | 0x08850 | HLSQ_CL_KERNEL_CONST_REG | 32 |  |  |
| 0x2215 | 0x08854 | HLSQ_CL_KERNEL_GROUP[n].RATIO | 32 | HLSQ_CL_KERNEL_GROUP: base 0x2215, 3 entries, stride 1 | uint |
| 0x2216 | 0x08858 | HLSQ_CL_KERNEL_GROUP_Y_REG | 32 |  | uint |
| 0x2217 | 0x0885c | HLSQ_CL_KERNEL_GROUP_Z_REG | 32 |  | uint |
| 0x221a | 0x08868 | HLSQ_CL_WG_OFFSET_REG | 32 |  |  |
| 0x2240 | 0x08900 | VFD_CONTROL_0 | 32 |  |  |
| 0x2241 | 0x08904 | VFD_CONTROL_1 | 32 |  |  |
| 0x2242 | 0x08908 | VFD_INDEX_MIN | 32 |  | uint |
| 0x2243 | 0x0890c | VFD_INDEX_MAX | 32 |  | uint |
| 0x2244 | 0x08910 | VFD_INSTANCEID_OFFSET | 32 |  | uint |
| 0x2245 | 0x08914 | VFD_INDEX_OFFSET | 32 |  | uint |
| 0x2246 | 0x08918 | VFD_FETCH[n].INSTR_0 | 32 | VFD_FETCH: base 0x2246, 16 entries, stride 2 |  |
| 0x2247 | 0x0891c | VFD_FETCH[n].INSTR_1 | 32 | VFD_FETCH: base 0x2246, 16 entries, stride 2 |  |
| 0x2266 | 0x08998 | VFD_DECODE[n].INSTR | 32 | VFD_DECODE: base 0x2266, 16 entries, stride 1 |  |
| 0x227e | 0x089f8 | VFD_VS_THREADING_THRESHOLD | 32 |  |  |
| 0x2280 | 0x08a00 | VPC_ATTR | 32 |  |  |
| 0x2281 | 0x08a04 | VPC_PACK | 32 |  |  |
| 0x2282 | 0x08a08 | VPC_VARYING_INTERP[n].MODE | 32 | VPC_VARYING_INTERP: base 0x2282, 4 entries, stride 1 |  |
| 0x2286 | 0x08a18 | VPC_VARYING_PS_REPL[n].MODE | 32 | VPC_VARYING_PS_REPL: base 0x2286, 4 entries, stride 1 |  |
| 0x228a | 0x08a28 | VPC_VARY_CYLWRAP_ENABLE_0 | 32 |  |  |
| 0x228b | 0x08a2c | VPC_VARY_CYLWRAP_ENABLE_1 | 32 |  |  |
| 0x22c0 | 0x08b00 | SP_SP_CTRL_REG | 32 |  |  |
| 0x22c4 | 0x08b10 | SP_VS_CTRL_REG0 | 32 |  |  |
| 0x22c5 | 0x08b14 | SP_VS_CTRL_REG1 | 32 |  |  |
| 0x22c6 | 0x08b18 | SP_VS_PARAM_REG | 32 |  |  |
| 0x22c7 | 0x08b1c | SP_VS_OUT[n].REG | 32 | SP_VS_OUT: base 0x22c7, 8 entries, stride 1 |  |
| 0x22d0 | 0x08b40 | SP_VS_VPC_DST[n].REG | 32 | SP_VS_VPC_DST: base 0x22d0, 4 entries, stride 1 |  |
| 0x22d4 | 0x08b50 | SP_VS_OBJ_OFFSET_REG | 32 |  |  |
| 0x22d5 | 0x08b54 | SP_VS_OBJ_START_REG | 32 |  |  |
| 0x22d6 | 0x08b58 | SP_VS_PVT_MEM_PARAM | 32 |  |  |
| 0x22d7 | 0x08b5c | SP_VS_PVT_MEM_ADDR | 32 |  |  |
| 0x22d8 | 0x08b60 | SP_VS_PVT_MEM_SIZE | 32 |  |  |
| 0x22df | 0x08b7c | SP_VS_LENGTH_REG | 32 |  |  |
| 0x22e0 | 0x08b80 | SP_FS_CTRL_REG0 | 32 |  |  |
| 0x22e1 | 0x08b84 | SP_FS_CTRL_REG1 | 32 |  |  |
| 0x22e2 | 0x08b88 | SP_FS_OBJ_OFFSET_REG | 32 |  |  |
| 0x22e3 | 0x08b8c | SP_FS_OBJ_START_REG | 32 |  |  |
| 0x22e4 | 0x08b90 | SP_FS_PVT_MEM_PARAM | 32 |  |  |
| 0x22e5 | 0x08b94 | SP_FS_PVT_MEM_ADDR | 32 |  |  |
| 0x22e6 | 0x08b98 | SP_FS_PVT_MEM_SIZE | 32 |  |  |
| 0x22e8 | 0x08ba0 | SP_FS_FLAT_SHAD_MODE_REG_0 | 32 |  |  |
| 0x22e9 | 0x08ba4 | SP_FS_FLAT_SHAD_MODE_REG_1 | 32 |  |  |
| 0x22ec | 0x08bb0 | SP_FS_OUTPUT_REG | 32 |  |  |
| 0x22f0 | 0x08bc0 | SP_FS_MRT[n].REG | 32 | SP_FS_MRT: base 0x22f0, 4 entries, stride 1 |  |
| 0x22f4 | 0x08bd0 | SP_FS_IMAGE_OUTPUT[n].REG | 32 | SP_FS_IMAGE_OUTPUT: base 0x22f4, 4 entries, stride 1 |  |
| 0x22ff | 0x08bfc | SP_FS_LENGTH_REG | 32 |  |  |
| 0x2301 | 0x08c04 | PA_SC_AA_CONFIG | 32 |  |  |
| 0x2340 | 0x08d00 | TPL1_TP_VS_TEX_OFFSET | 32 |  |  |
| 0x2341 | 0x08d04 | TPL1_TP_VS_BORDER_COLOR_BASE_ADDR | 32 |  |  |
| 0x2342 | 0x08d08 | TPL1_TP_FS_TEX_OFFSET | 32 |  |  |
| 0x2343 | 0x08d0c | TPL1_TP_FS_BORDER_COLOR_BASE_ADDR | 32 |  |  |
| 0x3001 | 0x0c004 | VBIF_CLKON | 32 |  |  |
| 0x300c | 0x0c030 | VBIF_FIXED_SORT_EN | 32 |  |  |
| 0x300d | 0x0c034 | VBIF_FIXED_SORT_SEL0 | 32 |  |  |
| 0x300e | 0x0c038 | VBIF_FIXED_SORT_SEL1 | 32 |  |  |
| 0x301c | 0x0c070 | VBIF_ABIT_SORT | 32 |  |  |
| 0x301d | 0x0c074 | VBIF_ABIT_SORT_CONF | 32 |  |  |
| 0x302a | 0x0c0a8 | VBIF_GATE_OFF_WRREQ_EN | 32 |  |  |
| 0x302c | 0x0c0b0 | VBIF_IN_RD_LIM_CONF0 | 32 |  |  |
| 0x302d | 0x0c0b4 | VBIF_IN_RD_LIM_CONF1 | 32 |  |  |
| 0x3030 | 0x0c0c0 | VBIF_IN_WR_LIM_CONF0 | 32 |  |  |
| 0x3031 | 0x0c0c4 | VBIF_IN_WR_LIM_CONF1 | 32 |  |  |
| 0x3034 | 0x0c0d0 | VBIF_OUT_RD_LIM_CONF0 | 32 |  |  |
| 0x3035 | 0x0c0d4 | VBIF_OUT_WR_LIM_CONF0 | 32 |  |  |
| 0x3036 | 0x0c0d8 | VBIF_DDR_OUT_MAX_BURST | 32 |  |  |
| 0x303c | 0x0c0f0 | VBIF_ARB_CTL | 32 |  |  |
| 0x3049 | 0x0c124 | VBIF_ROUND_ROBIN_QOS_ARB | 32 |  |  |
| 0x3058 | 0x0c160 | VBIF_OUT_AXI_AMEMTYPE_CONF0 | 32 |  |  |
| 0x305e | 0x0c178 | VBIF_OUT_AXI_AOOO_EN | 32 |  |  |
| 0x305f | 0x0c17c | VBIF_OUT_AXI_AOOO | 32 |  |  |
| 0x3070 | 0x0c1c0 | VBIF_PERF_CNT_EN | 32 |  |  |
| 0x3071 | 0x0c1c4 | VBIF_PERF_CNT_CLR | 32 |  |  |
| 0x3072 | 0x0c1c8 | VBIF_PERF_CNT_SEL | 32 |  |  |
| 0x3073 | 0x0c1cc | VBIF_PERF_CNT0_LO | 32 |  |  |
| 0x3074 | 0x0c1d0 | VBIF_PERF_CNT0_HI | 32 |  |  |
| 0x3075 | 0x0c1d4 | VBIF_PERF_CNT1_LO | 32 |  |  |
| 0x3076 | 0x0c1d8 | VBIF_PERF_CNT1_HI | 32 |  |  |
| 0x3077 | 0x0c1dc | VBIF_PERF_PWR_CNT0_LO | 32 |  |  |
| 0x3078 | 0x0c1e0 | VBIF_PERF_PWR_CNT0_HI | 32 |  |  |
| 0x3079 | 0x0c1e4 | VBIF_PERF_PWR_CNT1_LO | 32 |  |  |
| 0x307a | 0x0c1e8 | VBIF_PERF_PWR_CNT1_HI | 32 |  |  |
| 0x307b | 0x0c1ec | VBIF_PERF_PWR_CNT2_LO | 32 |  |  |
| 0x307c | 0x0c1f0 | VBIF_PERF_PWR_CNT2_HI | 32 |  |  |
| 0x3080 | 0x0c200 | VBIF_XIN_HALT_CTRL0 | 32 |  |  |
| 0x3081 | 0x0c204 | VBIF_XIN_HALT_CTRL1 | 32 |  |  |

#### RBBM_STATUS (0x0030)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | GPU_BUSY | boolean |  |
| 30 | GPU_BUSY_NOHC | boolean |  |
| 29 | HLSQ_BUSY | boolean |  |
| 28 | ARB_BUSY | boolean |  |
| 27 | VSC_BUSY | boolean |  |
| 26 | MARB_BUSY | boolean |  |
| 25 | TPL1_BUSY | boolean |  |
| 24 | SP_BUSY | boolean |  |
| 23 | UCHE_BUSY | boolean |  |
| 22 | VPC_BUSY | boolean |  |
| 21 | VFD_BUSY | boolean |  |
| 20 | PC_VSD_BUSY | boolean |  |
| 19 | PC_DCALL_BUSY | boolean |  |
| 18 | RB_BUSY | boolean |  |
| 17 | RAS_BUSY | boolean |  |
| 16 | TSE_BUSY | boolean |  |
| 15 | VBIF_BUSY | boolean |  |
| 14 | CP_NRT_BUSY | boolean |  |
| 2 | CP_PFP_BUSY | boolean |  |
| 1 | CP_ME_BUSY | boolean |  |
| 0 | HI_BUSY | boolean |  |

#### RBBM_INT_SET_CMD (0x0060)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 25 | UCHE_OOB_ACCESS | boolean |  |
| 24 | MISC_HANG_DETECT | boolean |  |
| 21 | CP_AHB_ERROR_HALT | boolean |  |
| 20 | CACHE_FLUSH_TS | boolean |  |
| 19 | CP_PS_DONE_TS | boolean |  |
| 18 | CP_VS_DONE_TS | boolean |  |
| 17 | CP_RB_DONE_TS | boolean |  |
| 16 | CP_REG_PROTECT_FAULT | boolean |  |
| 15 | CP_RB_INT | boolean |  |
| 14 | CP_IB1_INT | boolean |  |
| 13 | CP_IB2_INT | boolean |  |
| 12 | CP_DMA | boolean |  |
| 11 | CP_HW_FAULT | boolean |  |
| 10 | CP_RESERVED_BIT_ERROR | boolean |  |
| 9 | CP_OPCODE_ERROR | boolean |  |
| 8 | CP_T0_PACKET_IN_IB | boolean |  |
| 7 | CP_SW_INT | boolean |  |
| 6 | VFD_ERROR | boolean |  |
| 5 | RBBM_ATB_BUS_OVERFLOW | boolean |  |
| 4 | RBBM_PFP_MS_TIMEOUT | boolean |  |
| 3 | RBBM_ME_MS_TIMEOUT | boolean |  |
| 2 | RBBM_REG_TIMEOUT | boolean |  |
| 1 | RBBM_AHB_ERROR | boolean |  |
| 0 | RBBM_GPU_IDLE | boolean |  |

#### RBBM_INT_CLEAR_CMD (0x0061)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 25 | UCHE_OOB_ACCESS | boolean |  |
| 24 | MISC_HANG_DETECT | boolean |  |
| 21 | CP_AHB_ERROR_HALT | boolean |  |
| 20 | CACHE_FLUSH_TS | boolean |  |
| 19 | CP_PS_DONE_TS | boolean |  |
| 18 | CP_VS_DONE_TS | boolean |  |
| 17 | CP_RB_DONE_TS | boolean |  |
| 16 | CP_REG_PROTECT_FAULT | boolean |  |
| 15 | CP_RB_INT | boolean |  |
| 14 | CP_IB1_INT | boolean |  |
| 13 | CP_IB2_INT | boolean |  |
| 12 | CP_DMA | boolean |  |
| 11 | CP_HW_FAULT | boolean |  |
| 10 | CP_RESERVED_BIT_ERROR | boolean |  |
| 9 | CP_OPCODE_ERROR | boolean |  |
| 8 | CP_T0_PACKET_IN_IB | boolean |  |
| 7 | CP_SW_INT | boolean |  |
| 6 | VFD_ERROR | boolean |  |
| 5 | RBBM_ATB_BUS_OVERFLOW | boolean |  |
| 4 | RBBM_PFP_MS_TIMEOUT | boolean |  |
| 3 | RBBM_ME_MS_TIMEOUT | boolean |  |
| 2 | RBBM_REG_TIMEOUT | boolean |  |
| 1 | RBBM_AHB_ERROR | boolean |  |
| 0 | RBBM_GPU_IDLE | boolean |  |

#### RBBM_INT_0_MASK (0x0063)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 25 | UCHE_OOB_ACCESS | boolean |  |
| 24 | MISC_HANG_DETECT | boolean |  |
| 21 | CP_AHB_ERROR_HALT | boolean |  |
| 20 | CACHE_FLUSH_TS | boolean |  |
| 19 | CP_PS_DONE_TS | boolean |  |
| 18 | CP_VS_DONE_TS | boolean |  |
| 17 | CP_RB_DONE_TS | boolean |  |
| 16 | CP_REG_PROTECT_FAULT | boolean |  |
| 15 | CP_RB_INT | boolean |  |
| 14 | CP_IB1_INT | boolean |  |
| 13 | CP_IB2_INT | boolean |  |
| 12 | CP_DMA | boolean |  |
| 11 | CP_HW_FAULT | boolean |  |
| 10 | CP_RESERVED_BIT_ERROR | boolean |  |
| 9 | CP_OPCODE_ERROR | boolean |  |
| 8 | CP_T0_PACKET_IN_IB | boolean |  |
| 7 | CP_SW_INT | boolean |  |
| 6 | VFD_ERROR | boolean |  |
| 5 | RBBM_ATB_BUS_OVERFLOW | boolean |  |
| 4 | RBBM_PFP_MS_TIMEOUT | boolean |  |
| 3 | RBBM_ME_MS_TIMEOUT | boolean |  |
| 2 | RBBM_REG_TIMEOUT | boolean |  |
| 1 | RBBM_AHB_ERROR | boolean |  |
| 0 | RBBM_GPU_IDLE | boolean |  |

#### RBBM_INT_0_STATUS (0x0064)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 25 | UCHE_OOB_ACCESS | boolean |  |
| 24 | MISC_HANG_DETECT | boolean |  |
| 21 | CP_AHB_ERROR_HALT | boolean |  |
| 20 | CACHE_FLUSH_TS | boolean |  |
| 19 | CP_PS_DONE_TS | boolean |  |
| 18 | CP_VS_DONE_TS | boolean |  |
| 17 | CP_RB_DONE_TS | boolean |  |
| 16 | CP_REG_PROTECT_FAULT | boolean |  |
| 15 | CP_RB_INT | boolean |  |
| 14 | CP_IB1_INT | boolean |  |
| 13 | CP_IB2_INT | boolean |  |
| 12 | CP_DMA | boolean |  |
| 11 | CP_HW_FAULT | boolean |  |
| 10 | CP_RESERVED_BIT_ERROR | boolean |  |
| 9 | CP_OPCODE_ERROR | boolean |  |
| 8 | CP_T0_PACKET_IN_IB | boolean |  |
| 7 | CP_SW_INT | boolean |  |
| 6 | VFD_ERROR | boolean |  |
| 5 | RBBM_ATB_BUS_OVERFLOW | boolean |  |
| 4 | RBBM_PFP_MS_TIMEOUT | boolean |  |
| 3 | RBBM_ME_MS_TIMEOUT | boolean |  |
| 2 | RBBM_REG_TIMEOUT | boolean |  |
| 1 | RBBM_AHB_ERROR | boolean |  |
| 0 | RBBM_GPU_IDLE | boolean |  |

#### RBBM_PERFCTR_CTL (0x0080)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 0 | ENABLE | boolean |  |

#### VSC_BIN_SIZE (0x0c01)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 9:5 | HEIGHT | uint | value >> 5 |
| 4:0 | WIDTH | uint | value >> 5 |

#### VSC_PIPE[n].CONFIG (0x0c06)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 27:24 | H | uint |  |
| 23:20 | W | uint |  |
| 19:10 | Y | uint |  |
| 9:0 | X | uint |  |

#### VSC_BIN_CONTROL (0x0c3c)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 0 | BINNING_ENABLE | boolean |  |

#### RB_FRAME_BUFFER_DIMENSION (0x0ce0)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 27:14 | HEIGHT | uint |  |
| 13:0 | WIDTH | uint |  |

#### UCHE_CACHE_INVALIDATE0_REG (0x0ea0)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 27:0 | ADDR | hex |  |

#### UCHE_CACHE_INVALIDATE1_REG (0x0ea1)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | ENTIRE_CACHE | boolean |  |
| 29:28 | OPCODE | a3xx_cache_opcode |  |
| 27:0 | ADDR | hex |  |

#### GRAS_CL_CLIP_CNTL (0x2040)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 28:26 | NUM_USER_CLIP_PLANES | uint |  |
| 25 | ZCLIP_DISABLE | boolean |  |
| 24 | WCOORD | boolean |  |
| 23 | ZCOORD | boolean |  |
| 22 | ZERO_GB_SCALE_Z | boolean |  |
| 21 | PERSP_DIVISION_DISABLE | boolean |  |
| 20 | VP_XFORM_DISABLE | boolean |  |
| 19 | VP_CLIP_CODE_IGNORE | boolean |  |
| 17 | ZFAR_CLIP_DISABLE | boolean |  |
| 16 | CLIP_DISABLE | boolean |  |
| 15 | IJ_NON_PERSP_CENTROID | boolean |  |
| 14 | IJ_PERSP_CENTROID | boolean |  |
| 13 | IJ_NON_PERSP_CENTER | boolean |  |
| 12 | IJ_PERSP_CENTER | boolean |  |

#### GRAS_CL_GB_CLIP_ADJ (0x2044)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 19:10 | VERT | uint |  |
| 9:0 | HORZ | uint |  |

#### GRAS_SU_POINT_MINMAX (0x2068)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | MAX | ufixed | fixed point, 4 fraction bits |
| 15:0 | MIN | ufixed | fixed point, 4 fraction bits |

#### GRAS_SU_POLY_OFFSET_SCALE (0x206c)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 23:0 | VAL | fixed | fixed point, 20 fraction bits |

#### GRAS_SU_MODE_CONTROL (0x2070)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 11 | POLY_OFFSET | boolean |  |
| 10:3 | LINEHALFWIDTH | fixed | fixed point, 2 fraction bits |
| 2 | FRONT_CW | boolean |  |
| 1 | CULL_BACK | boolean |  |
| 0 | CULL_FRONT | boolean |  |

#### GRAS_SC_CONTROL (0x2072)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 15:12 | RASTER_MODE |  |  |
| 11:8 | MSAA_SAMPLES | a3xx_msaa_samples |  |
| 7:4 | RENDER_MODE | a3xx_render_mode |  |

#### GRAS_SC_SCREEN_SCISSOR_TL (0x2074)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | WINDOW_OFFSET_DISABLE | boolean |  |
| 30:16 | Y | uint |  |
| 14:0 | X | uint |  |

#### GRAS_SC_SCREEN_SCISSOR_BR (0x2075)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | WINDOW_OFFSET_DISABLE | boolean |  |
| 30:16 | Y | uint |  |
| 14:0 | X | uint |  |

#### GRAS_SC_WINDOW_SCISSOR_TL (0x2079)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | WINDOW_OFFSET_DISABLE | boolean |  |
| 30:16 | Y | uint |  |
| 14:0 | X | uint |  |

#### GRAS_SC_WINDOW_SCISSOR_BR (0x207a)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | WINDOW_OFFSET_DISABLE | boolean |  |
| 30:16 | Y | uint |  |
| 14:0 | X | uint |  |

#### RB_MODE_CONTROL (0x20c0)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 16 | PACKER_TIMER_ENABLE | boolean |  |
| 15 | MARB_CACHE_SPLIT_MODE | boolean |  |
| 13:12 | MRT | uint |  |
| 10:8 | RENDER_MODE | a3xx_render_mode |  |
| 7 | GMEM_BYPASS | boolean |  |

#### RB_RENDER_CONTROL (0x20c1)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | ALPHA_TO_ONE | boolean |  |
| 30 | ALPHA_TO_COVERAGE | boolean |  |
| 26:24 | ALPHA_TEST_FUNC | adreno_compare_func |  |
| 22 | ALPHA_TEST | boolean |  |
| 20 | COV_VALUE_OUTPUT_ENABLE | boolean |  |
| 19 | I_CLAMP_ENABLE | boolean |  |
| 17:14 | COORD_MASK | hex |  |
| 13 | ENABLE_GMEM | boolean |  |
| 12 | DISABLE_COLOR_PIPE | boolean |  |
| 11:4 | BIN_WIDTH | uint | value >> 5 |
| 3 | FACENESS | boolean |  |
| 2 | COV_VALUE_INPUT_ENABLE | boolean |  |
| 1 | YUV_IN_ENABLE | boolean |  |
| 0 | DUAL_COLOR_IN_ENABLE | boolean |  |

#### RB_MSAA_CONTROL (0x20c2)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | SAMPLE_MASK | hex |  |
| 15:12 | SAMPLES | a3xx_msaa_samples |  |
| 10 | DISABLE | boolean |  |

#### RB_ALPHA_REF (0x20c3)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | FLOAT | float |  |
| 15:8 | UINT | hex |  |

#### RB_MRT[n].CONTROL (0x20c4)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 27:24 | COMPONENT_ENABLE | hex |  |
| 13:12 | DITHER_MODE | adreno_rb_dither_mode |  |
| 11:8 | ROP_CODE | a3xx_rop_code |  |
| 5 | BLEND2 | boolean |  |
| 4 | BLEND | boolean |  |
| 3 | READ_DEST_ENABLE | boolean |  |

#### RB_MRT[n].BUF_INFO (0x20c5)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:17 | COLOR_BUF_PITCH | uint | value >> 5 |
| 14 | COLOR_SRGB | boolean |  |
| 11:10 | COLOR_SWAP | a3xx_color_swap |  |
| 7:6 | COLOR_TILE_MODE | a3xx_tile_mode |  |
| 5:0 | COLOR_FORMAT | a3xx_color_fmt |  |

#### RB_MRT[n].BUF_BASE (0x20c6)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:4 | COLOR_BUF_BASE | hex | value >> 5 |

#### RB_MRT[n].BLEND_CONTROL (0x20c7)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 29 | CLAMP_ENABLE | boolean |  |
| 28:24 | ALPHA_DEST_FACTOR | adreno_rb_blend_factor |  |
| 23:21 | ALPHA_BLEND_OPCODE | a3xx_rb_blend_opcode |  |
| 20:16 | ALPHA_SRC_FACTOR | adreno_rb_blend_factor |  |
| 12:8 | RGB_DEST_FACTOR | adreno_rb_blend_factor |  |
| 7:5 | RGB_BLEND_OPCODE | a3xx_rb_blend_opcode |  |
| 4:0 | RGB_SRC_FACTOR | adreno_rb_blend_factor |  |

#### RB_BLEND_RED (0x20e4)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | FLOAT | float |  |
| 7:0 | UINT | hex |  |

#### RB_BLEND_GREEN (0x20e5)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | FLOAT | float |  |
| 7:0 | UINT | hex |  |

#### RB_BLEND_BLUE (0x20e6)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | FLOAT | float |  |
| 7:0 | UINT | hex |  |

#### RB_BLEND_ALPHA (0x20e7)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | FLOAT | float |  |
| 7:0 | UINT | hex |  |

#### RB_COPY_CONTROL (0x20ec)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:14 | GMEM_BASE | hex | value >> 14 |
| 12 | DEPTH32_RESOLVE | boolean |  |
| 11:8 | FASTCLEAR | hex |  |
| 7 | MSAA_SRGB_DOWNSAMPLE | boolean |  |
| 6:4 | MODE | adreno_rb_copy_control_mode |  |
| 3 | DEPTHCLEAR | boolean |  |
| 1:0 | MSAA_RESOLVE | a3xx_msaa_samples |  |

#### RB_COPY_DEST_BASE (0x20ed)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:4 | BASE | hex | value >> 5 |

#### RB_COPY_DEST_PITCH (0x20ee)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:0 | PITCH | uint | value >> 5 |

#### RB_COPY_DEST_INFO (0x20ef)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 20:18 | ENDIAN | adreno_rb_surface_endian |  |
| 17:14 | COMPONENT_ENABLE | hex |  |
| 11:10 | DITHER_MODE | adreno_rb_dither_mode |  |
| 9:8 | SWAP | a3xx_color_swap |  |
| 7:2 | FORMAT | a3xx_color_fmt |  |
| 1:0 | TILE | a3xx_tile_mode |  |

#### RB_DEPTH_CONTROL (0x2100)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | Z_READ_ENABLE | boolean |  |
| 7 | Z_CLAMP_ENABLE | boolean |  |
| 6:4 | ZFUNC | adreno_compare_func |  |
| 3 | EARLY_Z_DISABLE | boolean |  |
| 2 | Z_WRITE_ENABLE | boolean |  |
| 1 | Z_TEST_ENABLE | boolean |  |
| 0 | FRAG_WRITES_Z | boolean |  |

#### RB_DEPTH_INFO (0x2102)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:11 | DEPTH_BASE | hex | value >> 12 |
| 1:0 | DEPTH_FORMAT | adreno_rb_depth_format |  |

#### RB_STENCIL_CONTROL (0x2104)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:29 | ZFAIL_BF | adreno_stencil_op |  |
| 28:26 | ZPASS_BF | adreno_stencil_op |  |
| 25:23 | FAIL_BF | adreno_stencil_op |  |
| 22:20 | FUNC_BF | adreno_compare_func |  |
| 19:17 | ZFAIL | adreno_stencil_op |  |
| 16:14 | ZPASS | adreno_stencil_op |  |
| 13:11 | FAIL | adreno_stencil_op |  |
| 10:8 | FUNC | adreno_compare_func |  |
| 2 | STENCIL_READ | boolean |  |
| 1 | STENCIL_ENABLE_BF | boolean |  |
| 0 | STENCIL_ENABLE | boolean |  |

#### RB_STENCIL_INFO (0x2106)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:11 | STENCIL_BASE | hex | value >> 12 |

#### RB_STENCILREFMASK (0x2108)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 23:16 | STENCILWRITEMASK | hex |  |
| 15:8 | STENCILMASK | hex |  |
| 7:0 | STENCILREF | hex |  |

#### RB_STENCILREFMASK_BF (0x2109)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 23:16 | STENCILWRITEMASK | hex |  |
| 15:8 | STENCILMASK | hex |  |
| 7:0 | STENCILREF | hex |  |

#### RB_LRZ_VSC_CONTROL (0x210c)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 1 | BINNING_ENABLE | boolean |  |

#### RB_WINDOW_OFFSET (0x210e)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | Y | uint |  |
| 15:0 | X | uint |  |

#### RB_SAMPLE_COUNT_CONTROL (0x2110)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 1 | COPY | boolean |  |
| 0 | RESET | boolean |  |

#### PC_VSTREAM_CONTROL (0x21e4)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 26:22 | N | uint |  |
| 21:16 | SIZE | uint |  |

#### PC_PRIM_VTX_CNTL (0x21ec)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 26 | PSIZE | boolean |  |
| 25 | PROVOKING_VTX_LAST | boolean |  |
| 20 | PRIMITIVE_RESTART | boolean |  |
| 12 | POLYMODE_ENABLE | boolean |  |
| 10:8 | POLYMODE_BACK_PTYPE | adreno_pa_su_sc_draw |  |
| 7:5 | POLYMODE_FRONT_PTYPE | adreno_pa_su_sc_draw |  |
| 4:0 | STRIDE_IN_VPC | uint |  |

#### VGT_DRAW_INITIATOR (0x21fc)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | NUM_INSTANCES | uint |  |
| 14 | PRE_DRAW_INITIATOR_ENABLE | boolean |  |
| 13 | SMALL_INDEX | boolean |  |
| 12 | NOT_EOP | boolean |  |
| 11 | INDEX_SIZE | pc_di_index_size |  |
| 10:9 | VIS_CULL | pc_di_vis_cull_mode |  |
| 7:6 | SOURCE_SELECT | pc_di_src_sel |  |
| 5:0 | PRIM_TYPE | pc_di_primtype |  |

#### HLSQ_CONTROL_0_REG (0x2200)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | SINGLECONTEXT | boolean |  |
| 30 | TPFULLUPDATE | boolean |  |
| 29 | SPCONSTFULLUPDATE | boolean |  |
| 28 | LAZYUPDATEDISABLE | boolean |  |
| 27 | CONSTMODE | uint |  |
| 26 | CHUNKDISABLE | boolean |  |
| 25 | FSONLYTEX | boolean |  |
| 23:12 | CYCLETIMEOUTLIMITVPC | uint |  |
| 10 | RESERVED2 | boolean |  |
| 9 | SPSHADERRESTART | boolean |  |
| 8 | COMPUTEMODE | boolean |  |
| 6 | FSSUPERTHREADENABLE | boolean |  |
| 5:4 | FSTHREADSIZE | a3xx_threadsize |  |

#### HLSQ_CONTROL_1_REG (0x2201)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | FRAGCOORDZWREGID | a3xx_regid |  |
| 23:16 | FRAGCOORDXYREGID | a3xx_regid |  |
| 8 | VSSUPERTHREADENABLE | boolean |  |
| 7:6 | VSTHREADSIZE | a3xx_threadsize |  |

#### HLSQ_CONTROL_2_REG (0x2202)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:26 | PRIMALLOCTHRESHOLD | uint |  |
| 25:18 | COVVALUEREGID | a3xx_regid |  |
| 9:2 | FACENESSREGID | a3xx_regid |  |

#### HLSQ_CONTROL_3_REG (0x2203)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | IJNONPERSPCENTROIDREGID | a3xx_regid |  |
| 23:16 | IJPERSPCENTROIDREGID | a3xx_regid |  |
| 15:8 | IJNONPERSPCENTERREGID | a3xx_regid |  |
| 7:0 | IJPERSPCENTERREGID | a3xx_regid |  |

#### HLSQ_VS_CONTROL_REG (0x2204)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | INSTRLENGTH | uint |  |
| 20:12 | CONSTSTARTOFFSET | uint |  |
| 9:0 | CONSTLENGTH | uint |  |

#### HLSQ_FS_CONTROL_REG (0x2205)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | INSTRLENGTH | uint |  |
| 20:12 | CONSTSTARTOFFSET | uint |  |
| 9:0 | CONSTLENGTH | uint |  |

#### HLSQ_CONST_VSPRESV_RANGE_REG (0x2206)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 24:16 | ENDENTRY |  |  |
| 8:0 | STARTENTRY |  |  |

#### HLSQ_CONST_FSPRESV_RANGE_REG (0x2207)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 24:16 | ENDENTRY |  |  |
| 8:0 | STARTENTRY |  |  |

#### HLSQ_CL_NDRANGE_0_REG (0x220a)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:22 | LOCALSIZE2 | uint |  |
| 21:12 | LOCALSIZE1 | uint |  |
| 11:2 | LOCALSIZE0 | uint |  |
| 1:0 | WORKDIM | uint |  |

#### VFD_CONTROL_0 (0x2240)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:27 | STRMFETCHINSTRCNT | uint |  |
| 26:22 | STRMDECINSTRCNT | uint |  |
| 21:18 | PACKETSIZE | uint |  |
| 17:0 | TOTALATTRTOVS | uint |  |

#### VFD_CONTROL_1 (0x2241)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | REGID4INST | a3xx_regid |  |
| 23:16 | REGID4VTX | a3xx_regid |  |
| 11:8 | MINTHRESHOLD | uint |  |
| 7:4 | MAXTHRESHOLD | uint |  |
| 3:0 | MAXSTORAGE | uint |  |

#### VFD_FETCH[n].INSTR_0 (0x2246)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | STEPRATE | uint |  |
| 23:18 | INDEXCODE | uint |  |
| 17 | SWITCHNEXT | boolean |  |
| 16 | INSTANCED | boolean |  |
| 15:7 | BUFSTRIDE | uint |  |
| 6:0 | FETCHSIZE | uint |  |

#### VFD_DECODE[n].INSTR (0x2266)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 30 | SWITCHNEXT | boolean |  |
| 29 | LASTCOMPVALID | boolean |  |
| 28:24 | SHIFTCNT | uint |  |
| 23:22 | SWAP | a3xx_color_swap |  |
| 20 | INT | boolean |  |
| 19:12 | REGID | a3xx_regid |  |
| 11:6 | FORMAT | a3xx_vtx_fmt |  |
| 4 | CONSTFILL | boolean |  |
| 3:0 | WRITEMASK | hex |  |

#### VFD_VS_THREADING_THRESHOLD (0x227e)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 15:8 | REGID_VTXCNT | a3xx_regid |  |
| 3:0 | REGID_THRESHOLD | uint |  |

#### VPC_ATTR (0x2280)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:28 | LMSIZE | uint |  |
| 27:12 | THRDASSIGN | uint |  |
| 9 | PSIZE | boolean |  |
| 8:0 | TOTALATTR | uint |  |

#### VPC_PACK (0x2281)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 23:16 | NUMNONPOSVSVAR | uint |  |
| 15:8 | NUMFPNONPOSVAR | uint |  |

#### VPC_VARYING_INTERP[n].MODE (0x2282)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:30 | CF | a3xx_intp_mode |  |
| 29:28 | CE | a3xx_intp_mode |  |
| 27:26 | CD | a3xx_intp_mode |  |
| 25:24 | CC | a3xx_intp_mode |  |
| 23:22 | CB | a3xx_intp_mode |  |
| 21:20 | CA | a3xx_intp_mode |  |
| 19:18 | C9 | a3xx_intp_mode |  |
| 17:16 | C8 | a3xx_intp_mode |  |
| 15:14 | C7 | a3xx_intp_mode |  |
| 13:12 | C6 | a3xx_intp_mode |  |
| 11:10 | C5 | a3xx_intp_mode |  |
| 9:8 | C4 | a3xx_intp_mode |  |
| 7:6 | C3 | a3xx_intp_mode |  |
| 5:4 | C2 | a3xx_intp_mode |  |
| 3:2 | C1 | a3xx_intp_mode |  |
| 1:0 | C0 | a3xx_intp_mode |  |

#### VPC_VARYING_PS_REPL[n].MODE (0x2286)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:30 | CF | a3xx_repl_mode |  |
| 29:28 | CE | a3xx_repl_mode |  |
| 27:26 | CD | a3xx_repl_mode |  |
| 25:24 | CC | a3xx_repl_mode |  |
| 23:22 | CB | a3xx_repl_mode |  |
| 21:20 | CA | a3xx_repl_mode |  |
| 19:18 | C9 | a3xx_repl_mode |  |
| 17:16 | C8 | a3xx_repl_mode |  |
| 15:14 | C7 | a3xx_repl_mode |  |
| 13:12 | C6 | a3xx_repl_mode |  |
| 11:10 | C5 | a3xx_repl_mode |  |
| 9:8 | C4 | a3xx_repl_mode |  |
| 7:6 | C3 | a3xx_repl_mode |  |
| 5:4 | C2 | a3xx_repl_mode |  |
| 3:2 | C1 | a3xx_repl_mode |  |
| 1:0 | C0 | a3xx_repl_mode |  |

#### SP_SP_CTRL_REG (0x22c0)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 23:22 | L0MODE | uint |  |
| 21:20 | SLEEPMODE | uint |  |
| 19 | BINNING | boolean |  |
| 18 | CONSTMODE | uint |  |
| 16 | RESOLVE | boolean |  |

#### SP_VS_CTRL_REG0 (0x22c4)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | LENGTH | uint |  |
| 21 | SUPERTHREADMODE | boolean |  |
| 20 | THREADSIZE | a3xx_threadsize |  |
| 15:10 | FULLREGFOOTPRINT | uint |  |
| 9:4 | HALFREGFOOTPRINT | uint |  |
| 3 | ALUSCHMODE | boolean |  |
| 2 | CACHEINVALID | boolean |  |
| 1 | INSTRBUFFERMODE | a3xx_instrbuffermode |  |
| 0 | THREADMODE | a3xx_threadmode |  |

#### SP_VS_CTRL_REG1 (0x22c5)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 30:24 | INITIALOUTSTANDING | uint |  |
| 19:10 | CONSTMAXID | uint |  |
| 9:0 | CONSTLENGTH | uint |  |

#### SP_VS_PARAM_REG (0x22c6)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 24:20 | TOTALVSOUTVAR | uint |  |
| 16 | POS2DMODE | boolean |  |
| 15:8 | PSIZEREGID | a3xx_regid |  |
| 7:0 | POSREGID | a3xx_regid |  |

#### SP_VS_OUT[n].REG (0x22c7)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 28:25 | B_COMPMASK | hex |  |
| 24 | B_HALF | boolean |  |
| 23:16 | B_REGID | a3xx_regid |  |
| 12:9 | A_COMPMASK | hex |  |
| 8 | A_HALF | boolean |  |
| 7:0 | A_REGID | a3xx_regid |  |

#### SP_VS_VPC_DST[n].REG (0x22d0)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 30:24 | OUTLOC3 | uint |  |
| 22:16 | OUTLOC2 | uint |  |
| 14:8 | OUTLOC1 | uint |  |
| 6:0 | OUTLOC0 | uint |  |

#### SP_VS_OBJ_OFFSET_REG (0x22d4)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:25 | SHADEROBJOFFSET | uint |  |
| 24:16 | CONSTOBJECTOFFSET | uint |  |
| 15:0 | FIRSTEXECINSTROFFSET | uint |  |

#### SP_VS_PVT_MEM_PARAM (0x22d6)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | HWSTACKSIZEPERTHREAD | uint |  |
| 23:8 | HWSTACKOFFSET | uint | value >> 7 |
| 7:0 | MEMSIZEPERITEM |  | value >> 7 |

#### SP_VS_PVT_MEM_ADDR (0x22d7)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:5 | SHADERSTARTADDRESS |  | value >> 5 |
| 4:0 | BURSTLEN |  |  |

#### SP_VS_PVT_MEM_SIZE (0x22d8)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 14:0 | TOTALPVTMEMSIZE |  | value >> 10 |

#### SP_VS_LENGTH_REG (0x22df)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:0 | SHADERLENGTH | uint |  |

#### SP_FS_CTRL_REG0 (0x22e0)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | LENGTH | uint |  |
| 23 | COMPUTEMODE | boolean |  |
| 22 | PIXLODENABLE | boolean |  |
| 21 | SUPERTHREADMODE | boolean |  |
| 20 | THREADSIZE | a3xx_threadsize |  |
| 19 | OUTORDERED | boolean |  |
| 18 | INOUTREGOVERLAP | boolean |  |
| 17 | FSBYPASSENABLE | boolean |  |
| 15:10 | FULLREGFOOTPRINT | uint |  |
| 9:4 | HALFREGFOOTPRINT | uint |  |
| 3 | ALUSCHMODE | boolean |  |
| 2 | CACHEINVALID | boolean |  |
| 1 | INSTRBUFFERMODE | a3xx_instrbuffermode |  |
| 0 | THREADMODE | a3xx_threadmode |  |

#### SP_FS_CTRL_REG1 (0x22e1)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 30:24 | HALFPRECVAROFFSET | uint |  |
| 23:20 | INITIALOUTSTANDING | uint |  |
| 19:10 | CONSTMAXID | uint |  |
| 9:0 | CONSTLENGTH | uint |  |

#### SP_FS_OBJ_OFFSET_REG (0x22e2)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:25 | SHADEROBJOFFSET | uint |  |
| 24:16 | CONSTOBJECTOFFSET | uint |  |
| 15:0 | FIRSTEXECINSTROFFSET | uint |  |

#### SP_FS_PVT_MEM_PARAM (0x22e4)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:24 | HWSTACKSIZEPERTHREAD | uint |  |
| 23:8 | HWSTACKOFFSET | uint | value >> 7 |
| 7:0 | MEMSIZEPERITEM |  | value >> 7 |

#### SP_FS_PVT_MEM_ADDR (0x22e5)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:5 | SHADERSTARTADDRESS |  | value >> 5 |
| 4:0 | BURSTLEN |  |  |

#### SP_FS_PVT_MEM_SIZE (0x22e6)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 14:0 | TOTALPVTMEMSIZE |  | value >> 10 |

#### SP_FS_OUTPUT_REG (0x22ec)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 15:8 | DEPTH_REGID | a3xx_regid |  |
| 7 | DEPTH_ENABLE | boolean |  |
| 1:0 | MRT | uint |  |

#### SP_FS_MRT[n].REG (0x22f0)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 11 | UINT | boolean |  |
| 10 | SINT | boolean |  |
| 8 | HALF_PRECISION | boolean |  |
| 7:0 | REGID | a3xx_regid |  |

#### SP_FS_IMAGE_OUTPUT[n].REG (0x22f4)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 5:0 | MRTFORMAT | a3xx_color_fmt |  |

#### SP_FS_LENGTH_REG (0x22ff)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:0 | SHADERLENGTH | uint |  |

#### TPL1_TP_VS_TEX_OFFSET (0x2340)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | BASETABLEPTR | uint |  |
| 15:8 | MEMOBJOFFSET | uint |  |
| 7:0 | SAMPLEROFFSET | uint |  |

#### TPL1_TP_FS_TEX_OFFSET (0x2342)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:16 | BASETABLEPTR | uint |  |
| 15:8 | MEMOBJOFFSET | uint |  |
| 7:0 | SAMPLEROFFSET | uint |  |

#### VBIF_PERF_CNT_EN (0x3070)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 4 | PWRCNT2 | boolean |  |
| 3 | PWRCNT1 | boolean |  |
| 2 | PWRCNT0 | boolean |  |
| 1 | CNT1 | boolean |  |
| 0 | CNT0 | boolean |  |

#### VBIF_PERF_CNT_CLR (0x3071)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 4 | PWRCNT2 | boolean |  |
| 3 | PWRCNT1 | boolean |  |
| 2 | PWRCNT0 | boolean |  |
| 1 | CNT1 | boolean |  |
| 0 | CNT0 | boolean |  |

## 2. AXXX domain (CP registers shared with A2xx)

| Dword offset | Byte offset | Name | Width | Array | Type |
|---|---|---|---|---|---|
| 0x01c0 | 0x00700 | CP_RB_BASE | 32 |  |  |
| 0x01c1 | 0x00704 | CP_RB_CNTL | 32 |  |  |
| 0x01c3 | 0x0070c | CP_RB_RPTR_ADDR | 32 |  |  |
| 0x01c4 | 0x00710 | CP_RB_RPTR | 32 |  | uint |
| 0x01c5 | 0x00714 | CP_RB_WPTR | 32 |  | uint |
| 0x01c6 | 0x00718 | CP_RB_WPTR_DELAY | 32 |  |  |
| 0x01c7 | 0x0071c | CP_RB_RPTR_WR | 32 |  |  |
| 0x01c8 | 0x00720 | CP_RB_WPTR_BASE | 32 |  |  |
| 0x01d5 | 0x00754 | CP_QUEUE_THRESHOLDS | 32 |  |  |
| 0x01d6 | 0x00758 | CP_MEQ_THRESHOLDS | 32 |  |  |
| 0x01d7 | 0x0075c | CP_CSQ_AVAIL | 32 |  |  |
| 0x01d8 | 0x00760 | CP_STQ_AVAIL | 32 |  |  |
| 0x01d9 | 0x00764 | CP_MEQ_AVAIL | 32 |  |  |
| 0x01dc | 0x00770 | SCRATCH_UMSK | 32 |  |  |
| 0x01dd | 0x00774 | SCRATCH_ADDR | 32 |  |  |
| 0x01ea | 0x007a8 | CP_ME_RDADDR | 32 |  |  |
| 0x01ec | 0x007b0 | CP_STATE_DEBUG_INDEX | 32 |  |  |
| 0x01ed | 0x007b4 | CP_STATE_DEBUG_DATA | 32 |  |  |
| 0x01f2 | 0x007c8 | CP_INT_CNTL | 32 |  |  |
| 0x01f3 | 0x007cc | CP_INT_STATUS | 32 |  |  |
| 0x01f4 | 0x007d0 | CP_INT_ACK | 32 |  |  |
| 0x01f6 | 0x007d8 | CP_ME_CNTL | 32 |  |  |
| 0x01f7 | 0x007dc | CP_ME_STATUS | 32 |  |  |
| 0x01f8 | 0x007e0 | CP_ME_RAM_WADDR | 32 |  |  |
| 0x01f9 | 0x007e4 | CP_ME_RAM_RADDR | 32 |  |  |
| 0x01fa | 0x007e8 | CP_ME_RAM_DATA | 32 |  |  |
| 0x01fc | 0x007f0 | CP_DEBUG | 32 |  |  |
| 0x01fd | 0x007f4 | CP_CSQ_RB_STAT | 32 |  |  |
| 0x01fe | 0x007f8 | CP_CSQ_IB1_STAT | 32 |  |  |
| 0x01ff | 0x007fc | CP_CSQ_IB2_STAT | 32 |  |  |
| 0x0440 | 0x01100 | CP_NON_PREFETCH_CNTRS | 32 |  |  |
| 0x0443 | 0x0110c | CP_STQ_ST_STAT | 32 |  |  |
| 0x044d | 0x01134 | CP_ST_BASE | 32 |  |  |
| 0x044e | 0x01138 | CP_ST_BUFSZ | 32 |  |  |
| 0x044f | 0x0113c | CP_MEQ_STAT | 32 |  |  |
| 0x0452 | 0x01148 | CP_MIU_TAG_STAT | 32 |  |  |
| 0x0454 | 0x01150 | CP_BIN_MASK_LO | 32 |  |  |
| 0x0455 | 0x01154 | CP_BIN_MASK_HI | 32 |  |  |
| 0x0456 | 0x01158 | CP_BIN_SELECT_LO | 32 |  |  |
| 0x0457 | 0x0115c | CP_BIN_SELECT_HI | 32 |  |  |
| 0x0458 | 0x01160 | CP_IB1_BASE | 32 |  |  |
| 0x0459 | 0x01164 | CP_IB1_BUFSZ | 32 |  |  |
| 0x045a | 0x01168 | CP_IB2_BASE | 32 |  |  |
| 0x045b | 0x0116c | CP_IB2_BUFSZ | 32 |  |  |
| 0x047f | 0x011fc | CP_STAT | 32 |  |  |
| 0x0578 | 0x015e0 | CP_SCRATCH_REG0 | 32 |  | uint |
| 0x0579 | 0x015e4 | CP_SCRATCH_REG1 | 32 |  | uint |
| 0x057a | 0x015e8 | CP_SCRATCH_REG2 | 32 |  | uint |
| 0x057b | 0x015ec | CP_SCRATCH_REG3 | 32 |  | uint |
| 0x057c | 0x015f0 | CP_SCRATCH_REG4 | 32 |  | uint |
| 0x057d | 0x015f4 | CP_SCRATCH_REG5 | 32 |  | uint |
| 0x057e | 0x015f8 | CP_SCRATCH_REG6 | 32 |  | uint |
| 0x057f | 0x015fc | CP_SCRATCH_REG7 | 32 |  | uint |
| 0x0600 | 0x01800 | CP_ME_VS_EVENT_SRC | 32 |  |  |
| 0x0601 | 0x01804 | CP_ME_VS_EVENT_ADDR | 32 |  |  |
| 0x0602 | 0x01808 | CP_ME_VS_EVENT_DATA | 32 |  |  |
| 0x0603 | 0x0180c | CP_ME_VS_EVENT_ADDR_SWM | 32 |  |  |
| 0x0604 | 0x01810 | CP_ME_VS_EVENT_DATA_SWM | 32 |  |  |
| 0x0605 | 0x01814 | CP_ME_PS_EVENT_SRC | 32 |  |  |
| 0x0606 | 0x01818 | CP_ME_PS_EVENT_ADDR | 32 |  |  |
| 0x0607 | 0x0181c | CP_ME_PS_EVENT_DATA | 32 |  |  |
| 0x0608 | 0x01820 | CP_ME_PS_EVENT_ADDR_SWM | 32 |  |  |
| 0x0609 | 0x01824 | CP_ME_PS_EVENT_DATA_SWM | 32 |  |  |
| 0x060a | 0x01828 | CP_ME_CF_EVENT_SRC | 32 |  |  |
| 0x060b | 0x0182c | CP_ME_CF_EVENT_ADDR | 32 |  |  |
| 0x060c | 0x01830 | CP_ME_CF_EVENT_DATA | 32 |  | uint |
| 0x060d | 0x01834 | CP_ME_NRT_ADDR | 32 |  |  |
| 0x060e | 0x01838 | CP_ME_NRT_DATA | 32 |  |  |
| 0x0612 | 0x01848 | CP_ME_VS_FETCH_DONE_SRC | 32 |  |  |
| 0x0613 | 0x0184c | CP_ME_VS_FETCH_DONE_ADDR | 32 |  |  |
| 0x0614 | 0x01850 | CP_ME_VS_FETCH_DONE_DATA | 32 |  |  |

#### CP_RB_CNTL (0x01c1)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | RPTR_WR_EN | boolean |  |
| 27 | NO_UPDATE | boolean |  |
| 20 | POLL_EN | boolean |  |
| 17:16 | BUF_SWAP |  |  |
| 13:8 | BLKSZ |  |  |
| 5:0 | BUFSZ |  |  |

#### CP_RB_RPTR_ADDR (0x01c3)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:2 | ADDR |  | value >> 2 |
| 1:0 | SWAP | uint |  |

#### CP_QUEUE_THRESHOLDS (0x01d5)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 19:16 | CSQ_ST_START | uint |  |
| 11:8 | CSQ_IB2_START | uint |  |
| 3:0 | CSQ_IB1_START | uint |  |

#### CP_MEQ_THRESHOLDS (0x01d6)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 28:24 | ROQ_END | uint |  |
| 20:16 | MEQ_END | uint |  |

#### CP_CSQ_AVAIL (0x01d7)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 22:16 | IB2 | uint |  |
| 14:8 | IB1 | uint |  |
| 6:0 | RING | uint |  |

#### CP_STQ_AVAIL (0x01d8)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 6:0 | ST | uint |  |

#### CP_MEQ_AVAIL (0x01d9)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 4:0 | MEQ | uint |  |

#### SCRATCH_UMSK (0x01dc)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 17:16 | SWAP | uint |  |
| 7:0 | UMSK | uint |  |

#### CP_INT_CNTL (0x01f2)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | RB_INT_MASK | boolean |  |
| 30 | IB1_INT_MASK | boolean |  |
| 29 | IB2_INT_MASK | boolean |  |
| 27 | IB_ERROR_MASK | boolean |  |
| 26 | RESERVED_BIT_ERROR_MASK | boolean |  |
| 25 | PROTECTED_MODE_ERROR_MASK | boolean |  |
| 24 | OPCODE_ERROR_MASK | boolean |  |
| 23 | T0_PACKET_IN_IB_MASK | boolean |  |
| 19 | SW_INT_MASK | boolean |  |

#### CP_ME_CNTL (0x01f6)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 29 | BUSY | boolean |  |
| 28 | HALT | boolean |  |

#### CP_DEBUG (0x01fc)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | MIU_WRITE_PACK_DISABLE | boolean |  |
| 30 | SIMPLE_ME_FLOW_CONTROL | boolean |  |
| 28 | PREFETCH_MATCH_DISABLE | boolean |  |
| 27 | DYNAMIC_CLK_DISABLE | boolean |  |
| 26 | PREFETCH_PASS_NOPS | boolean |  |
| 25 | MIU_128BIT_WRITE_ENABLE | boolean |  |
| 24 | PROG_END_PTR_ENABLE | boolean |  |
| 23 | PREDICATE_DISABLE | boolean |  |

#### CP_CSQ_RB_STAT (0x01fd)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 22:16 | WPTR | uint |  |
| 6:0 | RPTR | uint |  |

#### CP_CSQ_IB1_STAT (0x01fe)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 22:16 | WPTR | uint |  |
| 6:0 | RPTR | uint |  |

#### CP_CSQ_IB2_STAT (0x01ff)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 22:16 | WPTR | uint |  |
| 6:0 | RPTR | uint |  |

#### CP_STAT (0x047f)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | CP_BUSY |  |  |
| 30 | VS_EVENT_FIFO_BUSY |  |  |
| 29 | PS_EVENT_FIFO_BUSY |  |  |
| 28 | CF_EVENT_FIFO_BUSY |  |  |
| 27 | RB_EVENT_FIFO_BUSY |  |  |
| 26 | ME_BUSY |  |  |
| 25 | MIU_WR_C_BUSY |  |  |
| 23 | CP_3D_BUSY |  |  |
| 22 | CP_NRT_BUSY |  |  |
| 21 | RBIU_SCRATCH_BUSY |  |  |
| 20 | RCIU_ME_BUSY |  |  |
| 19 | RCIU_PFP_BUSY |  |  |
| 18 | MEQ_RING_BUSY |  |  |
| 17 | PFP_BUSY |  |  |
| 16 | ST_QUEUE_BUSY |  |  |
| 13 | INDIRECT2_QUEUE_BUSY |  |  |
| 12 | INDIRECTS_QUEUE_BUSY |  |  |
| 11 | RING_QUEUE_BUSY |  |  |
| 10 | CSF_BUSY |  |  |
| 9 | CSF_ST_BUSY |  |  |
| 8 | EVENT_BUSY |  |  |
| 7 | CSF_INDIRECT2_BUSY |  |  |
| 6 | CSF_INDIRECTS_BUSY |  |  |
| 5 | CSF_RING_BUSY |  |  |
| 4 | RCIU_BUSY |  |  |
| 3 | RBIU_BUSY |  |  |
| 2 | MIU_RD_RETURN_BUSY |  |  |
| 1 | MIU_RD_REQ_BUSY |  |  |
| 0 | MIU_WR_BUSY |  |  |

## 3. Texture sampler descriptor (A3XX_TEX_SAMP, 2 dwords)

Loaded with CP_LOAD_STATE STATE_TYPE=ST_SHADER into SB_VERT_TEX / SB_FRAG_TEX.

| Dword | Byte offset | Name | Width | Array | Type |
|---|---|---|---|---|---|
| 0x0000 | 0x00000 | 0 | 32 |  |  |
| 0x0001 | 0x00004 | 1 | 32 |  |  |

#### A3XX_TEX_SAMP dword 0 (0x0000)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31 | UNNORM_COORDS | boolean |  |
| 24 | CUBEMAPSEAMLESSFILTOFF | boolean |  |
| 22:20 | COMPARE_FUNC | adreno_compare_func |  |
| 17:15 | ANISO | a3xx_tex_aniso |  |
| 14:12 | WRAP_R | a3xx_tex_clamp |  |
| 11:9 | WRAP_T | a3xx_tex_clamp |  |
| 8:6 | WRAP_S | a3xx_tex_clamp |  |
| 5:4 | XY_MIN | a3xx_tex_filter |  |
| 3:2 | XY_MAG | a3xx_tex_filter |  |
| 1 | MIPFILTER_LINEAR | boolean |  |
| 0 | CLAMPENABLE | boolean |  |

#### A3XX_TEX_SAMP dword 1 (0x0001)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:22 | MIN_LOD | ufixed | fixed point, 6 fraction bits |
| 21:12 | MAX_LOD | ufixed | fixed point, 6 fraction bits |
| 10:0 | LOD_BIAS | fixed | fixed point, 6 fraction bits |

## 4. Texture view descriptor (A3XX_TEX_CONST, 4 dwords)

Loaded with CP_LOAD_STATE STATE_TYPE=ST_CONSTANTS into SB_VERT_TEX / SB_FRAG_TEX.

| Dword | Byte offset | Name | Width | Array | Type |
|---|---|---|---|---|---|
| 0x0000 | 0x00000 | 0 | 32 |  |  |
| 0x0001 | 0x00004 | 1 | 32 |  |  |
| 0x0002 | 0x00008 | 2 | 32 |  |  |
| 0x0003 | 0x0000c | 3 | 32 |  |  |

#### A3XX_TEX_CONST dword 0 (0x0000)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:30 | TYPE | a3xx_tex_type |  |
| 29 | NOCONVERT | boolean |  |
| 28:22 | FMT | a3xx_tex_fmt |  |
| 21:20 | MSAATEX | a3xx_tex_msaa |  |
| 19:16 | MIPLVLS | uint |  |
| 15:13 | SWIZ_W | a3xx_tex_swiz |  |
| 12:10 | SWIZ_Z | a3xx_tex_swiz |  |
| 9:7 | SWIZ_Y | a3xx_tex_swiz |  |
| 6:4 | SWIZ_X | a3xx_tex_swiz |  |
| 2 | SRGB | boolean |  |
| 1:0 | TILE_MODE | a3xx_tile_mode |  |

#### A3XX_TEX_CONST dword 1 (0x0001)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:28 | PITCHALIGN | uint |  |
| 27:14 | WIDTH | uint |  |
| 13:0 | HEIGHT | uint |  |

#### A3XX_TEX_CONST dword 2 (0x0002)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:30 | SWAP | a3xx_color_swap |  |
| 29:12 | PITCH | uint |  |
| 8:0 | INDX | uint |  |

#### A3XX_TEX_CONST dword 3 (0x0003)

| Bits | Field | Type | Notes |
|---|---|---|---|
| 31:28 | LAYERSZ2 | uint | value >> 12 |
| 27:17 | DEPTH | uint |  |
| 16:0 | LAYERSZ1 | uint | value >> 12 |

## 5. Enums

### a3xx_tile_mode

| Value | Name |
|---|---|
| 0 (0x0) | LINEAR |
| 1 (0x1) | TILE_4X4 |
| 2 (0x2) | TILE_32X32 |
| 3 (0x3) | TILE_4X2 |

### a3xx_state_block_id

| Value | Name |
|---|---|
| 2 (0x2) | HLSQ_BLOCK_ID_TP_TEX |
| 3 (0x3) | HLSQ_BLOCK_ID_TP_MIPMAP |
| 4 (0x4) | HLSQ_BLOCK_ID_SP_VS |
| 6 (0x6) | HLSQ_BLOCK_ID_SP_FS |

### a3xx_cache_opcode

| Value | Name |
|---|---|
| 1 (0x1) | INVALIDATE |

### a3xx_vtx_fmt

| Value | Name |
|---|---|
| 0 (0x0) | VFMT_32_FLOAT |
| 1 (0x1) | VFMT_32_32_FLOAT |
| 2 (0x2) | VFMT_32_32_32_FLOAT |
| 3 (0x3) | VFMT_32_32_32_32_FLOAT |
| 4 (0x4) | VFMT_16_FLOAT |
| 5 (0x5) | VFMT_16_16_FLOAT |
| 6 (0x6) | VFMT_16_16_16_FLOAT |
| 7 (0x7) | VFMT_16_16_16_16_FLOAT |
| 8 (0x8) | VFMT_32_FIXED |
| 9 (0x9) | VFMT_32_32_FIXED |
| 10 (0xa) | VFMT_32_32_32_FIXED |
| 11 (0xb) | VFMT_32_32_32_32_FIXED |
| 16 (0x10) | VFMT_16_SINT |
| 17 (0x11) | VFMT_16_16_SINT |
| 18 (0x12) | VFMT_16_16_16_SINT |
| 19 (0x13) | VFMT_16_16_16_16_SINT |
| 20 (0x14) | VFMT_16_UINT |
| 21 (0x15) | VFMT_16_16_UINT |
| 22 (0x16) | VFMT_16_16_16_UINT |
| 23 (0x17) | VFMT_16_16_16_16_UINT |
| 24 (0x18) | VFMT_16_SNORM |
| 25 (0x19) | VFMT_16_16_SNORM |
| 26 (0x1a) | VFMT_16_16_16_SNORM |
| 27 (0x1b) | VFMT_16_16_16_16_SNORM |
| 28 (0x1c) | VFMT_16_UNORM |
| 29 (0x1d) | VFMT_16_16_UNORM |
| 30 (0x1e) | VFMT_16_16_16_UNORM |
| 31 (0x1f) | VFMT_16_16_16_16_UNORM |
| 32 (0x20) | VFMT_32_UINT |
| 33 (0x21) | VFMT_32_32_UINT |
| 34 (0x22) | VFMT_32_32_32_UINT |
| 35 (0x23) | VFMT_32_32_32_32_UINT |
| 36 (0x24) | VFMT_32_SINT |
| 37 (0x25) | VFMT_32_32_SINT |
| 38 (0x26) | VFMT_32_32_32_SINT |
| 39 (0x27) | VFMT_32_32_32_32_SINT |
| 40 (0x28) | VFMT_8_UINT |
| 41 (0x29) | VFMT_8_8_UINT |
| 42 (0x2a) | VFMT_8_8_8_UINT |
| 43 (0x2b) | VFMT_8_8_8_8_UINT |
| 44 (0x2c) | VFMT_8_UNORM |
| 45 (0x2d) | VFMT_8_8_UNORM |
| 46 (0x2e) | VFMT_8_8_8_UNORM |
| 47 (0x2f) | VFMT_8_8_8_8_UNORM |
| 48 (0x30) | VFMT_8_SINT |
| 49 (0x31) | VFMT_8_8_SINT |
| 50 (0x32) | VFMT_8_8_8_SINT |
| 51 (0x33) | VFMT_8_8_8_8_SINT |
| 52 (0x34) | VFMT_8_SNORM |
| 53 (0x35) | VFMT_8_8_SNORM |
| 54 (0x36) | VFMT_8_8_8_SNORM |
| 55 (0x37) | VFMT_8_8_8_8_SNORM |
| 56 (0x38) | VFMT_10_10_10_2_UINT |
| 57 (0x39) | VFMT_10_10_10_2_UNORM |
| 58 (0x3a) | VFMT_10_10_10_2_SINT |
| 59 (0x3b) | VFMT_10_10_10_2_SNORM |
| 60 (0x3c) | VFMT_2_10_10_10_UINT |
| 61 (0x3d) | VFMT_2_10_10_10_UNORM |
| 62 (0x3e) | VFMT_2_10_10_10_SINT |
| 63 (0x3f) | VFMT_2_10_10_10_SNORM |
| 255 (0xff) | VFMT_NONE |

### a3xx_tex_fmt

| Value | Name |
|---|---|
| 4 (0x4) | TFMT_5_6_5_UNORM |
| 5 (0x5) | TFMT_5_5_5_1_UNORM |
| 7 (0x7) | TFMT_4_4_4_4_UNORM |
| 9 (0x9) | TFMT_Z16_UNORM |
| 10 (0xa) | TFMT_X8Z24_UNORM |
| 11 (0xb) | TFMT_Z32_FLOAT |
| 16 (0x10) | TFMT_UV_64X32 |
| 17 (0x11) | TFMT_VU_64X32 |
| 18 (0x12) | TFMT_Y_64X32 |
| 19 (0x13) | TFMT_NV12_64X32 |
| 20 (0x14) | TFMT_UV_LINEAR |
| 21 (0x15) | TFMT_VU_LINEAR |
| 22 (0x16) | TFMT_Y_LINEAR |
| 23 (0x17) | TFMT_NV12_LINEAR |
| 24 (0x18) | TFMT_I420_Y |
| 26 (0x1a) | TFMT_I420_U |
| 27 (0x1b) | TFMT_I420_V |
| 32 (0x20) | TFMT_ATC_RGB |
| 33 (0x21) | TFMT_ATC_RGBA_EXPLICIT |
| 34 (0x22) | TFMT_ETC1 |
| 35 (0x23) | TFMT_ATC_RGBA_INTERPOLATED |
| 36 (0x24) | TFMT_DXT1 |
| 37 (0x25) | TFMT_DXT3 |
| 38 (0x26) | TFMT_DXT5 |
| 40 (0x28) | TFMT_2_10_10_10_UNORM |
| 41 (0x29) | TFMT_10_10_10_2_UNORM |
| 42 (0x2a) | TFMT_9_9_9_E5_FLOAT |
| 43 (0x2b) | TFMT_11_11_10_FLOAT |
| 44 (0x2c) | TFMT_A8_UNORM |
| 45 (0x2d) | TFMT_L8_UNORM |
| 47 (0x2f) | TFMT_L8_A8_UNORM |
| 48 (0x30) | TFMT_8_UNORM |
| 49 (0x31) | TFMT_8_8_UNORM |
| 50 (0x32) | TFMT_8_8_8_UNORM |
| 51 (0x33) | TFMT_8_8_8_8_UNORM |
| 52 (0x34) | TFMT_8_SNORM |
| 53 (0x35) | TFMT_8_8_SNORM |
| 54 (0x36) | TFMT_8_8_8_SNORM |
| 55 (0x37) | TFMT_8_8_8_8_SNORM |
| 56 (0x38) | TFMT_8_UINT |
| 57 (0x39) | TFMT_8_8_UINT |
| 58 (0x3a) | TFMT_8_8_8_UINT |
| 59 (0x3b) | TFMT_8_8_8_8_UINT |
| 60 (0x3c) | TFMT_8_SINT |
| 61 (0x3d) | TFMT_8_8_SINT |
| 62 (0x3e) | TFMT_8_8_8_SINT |
| 63 (0x3f) | TFMT_8_8_8_8_SINT |
| 64 (0x40) | TFMT_16_FLOAT |
| 65 (0x41) | TFMT_16_16_FLOAT |
| 67 (0x43) | TFMT_16_16_16_16_FLOAT |
| 68 (0x44) | TFMT_16_UINT |
| 69 (0x45) | TFMT_16_16_UINT |
| 71 (0x47) | TFMT_16_16_16_16_UINT |
| 72 (0x48) | TFMT_16_SINT |
| 73 (0x49) | TFMT_16_16_SINT |
| 75 (0x4b) | TFMT_16_16_16_16_SINT |
| 76 (0x4c) | TFMT_16_UNORM |
| 77 (0x4d) | TFMT_16_16_UNORM |
| 79 (0x4f) | TFMT_16_16_16_16_UNORM |
| 80 (0x50) | TFMT_16_SNORM |
| 81 (0x51) | TFMT_16_16_SNORM |
| 83 (0x53) | TFMT_16_16_16_16_SNORM |
| 84 (0x54) | TFMT_32_FLOAT |
| 85 (0x55) | TFMT_32_32_FLOAT |
| 87 (0x57) | TFMT_32_32_32_32_FLOAT |
| 88 (0x58) | TFMT_32_UINT |
| 89 (0x59) | TFMT_32_32_UINT |
| 91 (0x5b) | TFMT_32_32_32_32_UINT |
| 92 (0x5c) | TFMT_32_SINT |
| 93 (0x5d) | TFMT_32_32_SINT |
| 95 (0x5f) | TFMT_32_32_32_32_SINT |
| 96 (0x60) | TFMT_2_10_10_10_UINT |
| 97 (0x61) | TFMT_10_10_10_2_UINT |
| 112 (0x70) | TFMT_ETC2_RG11_SNORM |
| 113 (0x71) | TFMT_ETC2_RG11_UNORM |
| 114 (0x72) | TFMT_ETC2_R11_SNORM |
| 115 (0x73) | TFMT_ETC2_R11_UNORM |
| 116 (0x74) | TFMT_ETC2_RGBA8 |
| 117 (0x75) | TFMT_ETC2_RGB8A1 |
| 118 (0x76) | TFMT_ETC2_RGB8 |
| 255 (0xff) | TFMT_NONE |

### a3xx_color_fmt

| Value | Name |
|---|---|
| 0 (0x0) | RB_R5G6B5_UNORM |
| 1 (0x1) | RB_R5G5B5A1_UNORM |
| 3 (0x3) | RB_R4G4B4A4_UNORM |
| 4 (0x4) | RB_R8G8B8_UNORM |
| 8 (0x8) | RB_R8G8B8A8_UNORM |
| 9 (0x9) | RB_R8G8B8A8_SNORM |
| 10 (0xa) | RB_R8G8B8A8_UINT |
| 11 (0xb) | RB_R8G8B8A8_SINT |
| 12 (0xc) | RB_R8G8_UNORM |
| 13 (0xd) | RB_R8G8_SNORM |
| 14 (0xe) | RB_R8G8_UINT |
| 15 (0xf) | RB_R8G8_SINT |
| 16 (0x10) | RB_R10G10B10A2_UNORM |
| 17 (0x11) | RB_A2R10G10B10_UNORM |
| 18 (0x12) | RB_R10G10B10A2_UINT |
| 19 (0x13) | RB_A2R10G10B10_UINT |
| 20 (0x14) | RB_A8_UNORM |
| 21 (0x15) | RB_R8_UNORM |
| 24 (0x18) | RB_R16_FLOAT |
| 25 (0x19) | RB_R16G16_FLOAT |
| 27 (0x1b) | RB_R16G16B16A16_FLOAT |
| 28 (0x1c) | RB_R11G11B10_FLOAT |
| 32 (0x20) | RB_R16_SNORM |
| 33 (0x21) | RB_R16G16_SNORM |
| 35 (0x23) | RB_R16G16B16A16_SNORM |
| 36 (0x24) | RB_R16_UNORM |
| 37 (0x25) | RB_R16G16_UNORM |
| 39 (0x27) | RB_R16G16B16A16_UNORM |
| 40 (0x28) | RB_R16_SINT |
| 41 (0x29) | RB_R16G16_SINT |
| 43 (0x2b) | RB_R16G16B16A16_SINT |
| 44 (0x2c) | RB_R16_UINT |
| 45 (0x2d) | RB_R16G16_UINT |
| 47 (0x2f) | RB_R16G16B16A16_UINT |
| 48 (0x30) | RB_R32_FLOAT |
| 49 (0x31) | RB_R32G32_FLOAT |
| 51 (0x33) | RB_R32G32B32A32_FLOAT |
| 52 (0x34) | RB_R32_SINT |
| 53 (0x35) | RB_R32G32_SINT |
| 55 (0x37) | RB_R32G32B32A32_SINT |
| 56 (0x38) | RB_R32_UINT |
| 57 (0x39) | RB_R32G32_UINT |
| 59 (0x3b) | RB_R32G32B32A32_UINT |
| 255 (0xff) | RB_NONE |

### a3xx_cp_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | CP_ALWAYS_COUNT |
| 3 (0x3) | CP_AHB_PFPTRANS_WAIT |
| 6 (0x6) | CP_AHB_NRTTRANS_WAIT |
| 8 (0x8) | CP_CSF_NRT_READ_WAIT |
| 9 (0x9) | CP_CSF_I1_FIFO_FULL |
| 10 (0xa) | CP_CSF_I2_FIFO_FULL |
| 11 (0xb) | CP_CSF_ST_FIFO_FULL |
| 12 (0xc) | CP_RESERVED_12 |
| 13 (0xd) | CP_CSF_RING_ROQ_FULL |
| 14 (0xe) | CP_CSF_I1_ROQ_FULL |
| 15 (0xf) | CP_CSF_I2_ROQ_FULL |
| 16 (0x10) | CP_CSF_ST_ROQ_FULL |
| 17 (0x11) | CP_RESERVED_17 |
| 18 (0x12) | CP_MIU_TAG_MEM_FULL |
| 22 (0x16) | CP_MIU_NRT_WRITE_STALLED |
| 23 (0x17) | CP_MIU_NRT_READ_STALLED |
| 26 (0x1a) | CP_ME_REGS_RB_DONE_FIFO_FULL |
| 27 (0x1b) | CP_ME_REGS_VS_EVENT_FIFO_FULL |
| 28 (0x1c) | CP_ME_REGS_PS_EVENT_FIFO_FULL |
| 29 (0x1d) | CP_ME_REGS_CF_EVENT_FIFO_FULL |
| 30 (0x1e) | CP_ME_MICRO_RB_STARVED |
| 40 (0x28) | CP_AHB_RBBM_DWORD_SENT |
| 41 (0x29) | CP_ME_BUSY_CLOCKS |
| 42 (0x2a) | CP_ME_WAIT_CONTEXT_AVAIL |
| 43 (0x2b) | CP_PFP_TYPE0_PACKET |
| 44 (0x2c) | CP_PFP_TYPE3_PACKET |
| 45 (0x2d) | CP_CSF_RB_WPTR_NEQ_RPTR |
| 46 (0x2e) | CP_CSF_I1_SIZE_NEQ_ZERO |
| 47 (0x2f) | CP_CSF_I2_SIZE_NEQ_ZERO |
| 48 (0x30) | CP_CSF_RBI1I2_FETCHING |

### a3xx_gras_tse_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | GRAS_TSEPERF_INPUT_PRIM |
| 1 (0x1) | GRAS_TSEPERF_INPUT_NULL_PRIM |
| 2 (0x2) | GRAS_TSEPERF_TRIVAL_REJ_PRIM |
| 3 (0x3) | GRAS_TSEPERF_CLIPPED_PRIM |
| 4 (0x4) | GRAS_TSEPERF_NEW_PRIM |
| 5 (0x5) | GRAS_TSEPERF_ZERO_AREA_PRIM |
| 6 (0x6) | GRAS_TSEPERF_FACENESS_CULLED_PRIM |
| 7 (0x7) | GRAS_TSEPERF_ZERO_PIXEL_PRIM |
| 8 (0x8) | GRAS_TSEPERF_OUTPUT_NULL_PRIM |
| 9 (0x9) | GRAS_TSEPERF_OUTPUT_VISIBLE_PRIM |
| 10 (0xa) | GRAS_TSEPERF_PRE_CLIP_PRIM |
| 11 (0xb) | GRAS_TSEPERF_POST_CLIP_PRIM |
| 12 (0xc) | GRAS_TSEPERF_WORKING_CYCLES |
| 13 (0xd) | GRAS_TSEPERF_PC_STARVE |
| 14 (0xe) | GRAS_TSERASPERF_STALL |

### a3xx_gras_ras_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | GRAS_RASPERF_16X16_TILES |
| 1 (0x1) | GRAS_RASPERF_8X8_TILES |
| 2 (0x2) | GRAS_RASPERF_4X4_TILES |
| 3 (0x3) | GRAS_RASPERF_WORKING_CYCLES |
| 4 (0x4) | GRAS_RASPERF_STALL_CYCLES_BY_RB |
| 5 (0x5) | GRAS_RASPERF_STALL_CYCLES_BY_VSC |
| 6 (0x6) | GRAS_RASPERF_STARVE_CYCLES_BY_TSE |

### a3xx_hlsq_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | HLSQ_PERF_SP_VS_CONSTANT |
| 1 (0x1) | HLSQ_PERF_SP_VS_INSTRUCTIONS |
| 2 (0x2) | HLSQ_PERF_SP_FS_CONSTANT |
| 3 (0x3) | HLSQ_PERF_SP_FS_INSTRUCTIONS |
| 4 (0x4) | HLSQ_PERF_TP_STATE |
| 5 (0x5) | HLSQ_PERF_QUADS |
| 6 (0x6) | HLSQ_PERF_PIXELS |
| 7 (0x7) | HLSQ_PERF_VERTICES |
| 8 (0x8) | HLSQ_PERF_FS8_THREADS |
| 9 (0x9) | HLSQ_PERF_FS16_THREADS |
| 10 (0xa) | HLSQ_PERF_FS32_THREADS |
| 11 (0xb) | HLSQ_PERF_VS8_THREADS |
| 12 (0xc) | HLSQ_PERF_VS16_THREADS |
| 13 (0xd) | HLSQ_PERF_SP_VS_DATA_BYTES |
| 14 (0xe) | HLSQ_PERF_SP_FS_DATA_BYTES |
| 15 (0xf) | HLSQ_PERF_ACTIVE_CYCLES |
| 16 (0x10) | HLSQ_PERF_STALL_CYCLES_SP_STATE |
| 17 (0x11) | HLSQ_PERF_STALL_CYCLES_SP_VS |
| 18 (0x12) | HLSQ_PERF_STALL_CYCLES_SP_FS |
| 19 (0x13) | HLSQ_PERF_STALL_CYCLES_UCHE |
| 20 (0x14) | HLSQ_PERF_RBBM_LOAD_CYCLES |
| 21 (0x15) | HLSQ_PERF_DI_TO_VS_START_SP0 |
| 22 (0x16) | HLSQ_PERF_DI_TO_FS_START_SP0 |
| 23 (0x17) | HLSQ_PERF_VS_START_TO_DONE_SP0 |
| 24 (0x18) | HLSQ_PERF_FS_START_TO_DONE_SP0 |
| 25 (0x19) | HLSQ_PERF_SP_STATE_COPY_CYCLES_VS |
| 26 (0x1a) | HLSQ_PERF_SP_STATE_COPY_CYCLES_FS |
| 27 (0x1b) | HLSQ_PERF_UCHE_LATENCY_CYCLES |
| 28 (0x1c) | HLSQ_PERF_UCHE_LATENCY_COUNT |

### a3xx_pc_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | PC_PCPERF_VISIBILITY_STREAMS |
| 1 (0x1) | PC_PCPERF_TOTAL_INSTANCES |
| 2 (0x2) | PC_PCPERF_PRIMITIVES_PC_VPC |
| 3 (0x3) | PC_PCPERF_PRIMITIVES_KILLED_BY_VS |
| 4 (0x4) | PC_PCPERF_PRIMITIVES_VISIBLE_BY_VS |
| 5 (0x5) | PC_PCPERF_DRAWCALLS_KILLED_BY_VS |
| 6 (0x6) | PC_PCPERF_DRAWCALLS_VISIBLE_BY_VS |
| 7 (0x7) | PC_PCPERF_VERTICES_TO_VFD |
| 8 (0x8) | PC_PCPERF_REUSED_VERTICES |
| 9 (0x9) | PC_PCPERF_CYCLES_STALLED_BY_VFD |
| 10 (0xa) | PC_PCPERF_CYCLES_STALLED_BY_TSE |
| 11 (0xb) | PC_PCPERF_CYCLES_STALLED_BY_VBIF |
| 12 (0xc) | PC_PCPERF_CYCLES_IS_WORKING |

### a3xx_rb_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | RB_RBPERF_ACTIVE_CYCLES_ANY |
| 1 (0x1) | RB_RBPERF_ACTIVE_CYCLES_ALL |
| 2 (0x2) | RB_RBPERF_STARVE_CYCLES_BY_SP |
| 3 (0x3) | RB_RBPERF_STARVE_CYCLES_BY_RAS |
| 4 (0x4) | RB_RBPERF_STARVE_CYCLES_BY_MARB |
| 5 (0x5) | RB_RBPERF_STALL_CYCLES_BY_MARB |
| 6 (0x6) | RB_RBPERF_STALL_CYCLES_BY_HLSQ |
| 7 (0x7) | RB_RBPERF_RB_MARB_DATA |
| 8 (0x8) | RB_RBPERF_SP_RB_QUAD |
| 9 (0x9) | RB_RBPERF_RAS_EARLY_Z_QUADS |
| 10 (0xa) | RB_RBPERF_GMEM_CH0_READ |
| 11 (0xb) | RB_RBPERF_GMEM_CH1_READ |
| 12 (0xc) | RB_RBPERF_GMEM_CH0_WRITE |
| 13 (0xd) | RB_RBPERF_GMEM_CH1_WRITE |
| 14 (0xe) | RB_RBPERF_CP_CONTEXT_DONE |
| 15 (0xf) | RB_RBPERF_CP_CACHE_FLUSH |
| 16 (0x10) | RB_RBPERF_CP_ZPASS_DONE |

### a3xx_rbbm_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | RBBM_ALAWYS_ON |
| 1 (0x1) | RBBM_VBIF_BUSY |
| 2 (0x2) | RBBM_TSE_BUSY |
| 3 (0x3) | RBBM_RAS_BUSY |
| 4 (0x4) | RBBM_PC_DCALL_BUSY |
| 5 (0x5) | RBBM_PC_VSD_BUSY |
| 6 (0x6) | RBBM_VFD_BUSY |
| 7 (0x7) | RBBM_VPC_BUSY |
| 8 (0x8) | RBBM_UCHE_BUSY |
| 9 (0x9) | RBBM_VSC_BUSY |
| 10 (0xa) | RBBM_HLSQ_BUSY |
| 11 (0xb) | RBBM_ANY_RB_BUSY |
| 12 (0xc) | RBBM_ANY_TEX_BUSY |
| 13 (0xd) | RBBM_ANY_USP_BUSY |
| 14 (0xe) | RBBM_ANY_MARB_BUSY |
| 15 (0xf) | RBBM_ANY_ARB_BUSY |
| 16 (0x10) | RBBM_AHB_STATUS_BUSY |
| 17 (0x11) | RBBM_AHB_STATUS_STALLED |
| 18 (0x12) | RBBM_AHB_STATUS_TXFR |
| 19 (0x13) | RBBM_AHB_STATUS_TXFR_SPLIT |
| 20 (0x14) | RBBM_AHB_STATUS_TXFR_ERROR |
| 21 (0x15) | RBBM_AHB_STATUS_LONG_STALL |
| 22 (0x16) | RBBM_RBBM_STATUS_MASKED |

### a3xx_sp_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | SP_LM_LOAD_INSTRUCTIONS |
| 1 (0x1) | SP_LM_STORE_INSTRUCTIONS |
| 2 (0x2) | SP_LM_ATOMICS |
| 3 (0x3) | SP_UCHE_LOAD_INSTRUCTIONS |
| 4 (0x4) | SP_UCHE_STORE_INSTRUCTIONS |
| 5 (0x5) | SP_UCHE_ATOMICS |
| 6 (0x6) | SP_VS_TEX_INSTRUCTIONS |
| 7 (0x7) | SP_VS_CFLOW_INSTRUCTIONS |
| 8 (0x8) | SP_VS_EFU_INSTRUCTIONS |
| 9 (0x9) | SP_VS_FULL_ALU_INSTRUCTIONS |
| 10 (0xa) | SP_VS_HALF_ALU_INSTRUCTIONS |
| 11 (0xb) | SP_FS_TEX_INSTRUCTIONS |
| 12 (0xc) | SP_FS_CFLOW_INSTRUCTIONS |
| 13 (0xd) | SP_FS_EFU_INSTRUCTIONS |
| 14 (0xe) | SP_FS_FULL_ALU_INSTRUCTIONS |
| 15 (0xf) | SP_FS_HALF_ALU_INSTRUCTIONS |
| 16 (0x10) | SP_FS_BARY_INSTRUCTIONS |
| 17 (0x11) | SP_VS_INSTRUCTIONS |
| 18 (0x12) | SP_FS_INSTRUCTIONS |
| 19 (0x13) | SP_ADDR_LOCK_COUNT |
| 20 (0x14) | SP_UCHE_READ_TRANS |
| 21 (0x15) | SP_UCHE_WRITE_TRANS |
| 22 (0x16) | SP_EXPORT_VPC_TRANS |
| 23 (0x17) | SP_EXPORT_RB_TRANS |
| 24 (0x18) | SP_PIXELS_KILLED |
| 25 (0x19) | SP_ICL1_REQUESTS |
| 26 (0x1a) | SP_ICL1_MISSES |
| 27 (0x1b) | SP_ICL0_REQUESTS |
| 28 (0x1c) | SP_ICL0_MISSES |
| 29 (0x1d) | SP_ALU_ACTIVE_CYCLES |
| 30 (0x1e) | SP_EFU_ACTIVE_CYCLES |
| 31 (0x1f) | SP_STALL_CYCLES_BY_VPC |
| 32 (0x20) | SP_STALL_CYCLES_BY_TP |
| 33 (0x21) | SP_STALL_CYCLES_BY_UCHE |
| 34 (0x22) | SP_STALL_CYCLES_BY_RB |
| 35 (0x23) | SP_ACTIVE_CYCLES_ANY |
| 36 (0x24) | SP_ACTIVE_CYCLES_ALL |

### a3xx_tp_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | TPL1_TPPERF_L1_REQUESTS |
| 1 (0x1) | TPL1_TPPERF_TP0_L1_REQUESTS |
| 2 (0x2) | TPL1_TPPERF_TP0_L1_MISSES |
| 3 (0x3) | TPL1_TPPERF_TP1_L1_REQUESTS |
| 4 (0x4) | TPL1_TPPERF_TP1_L1_MISSES |
| 5 (0x5) | TPL1_TPPERF_TP2_L1_REQUESTS |
| 6 (0x6) | TPL1_TPPERF_TP2_L1_MISSES |
| 7 (0x7) | TPL1_TPPERF_TP3_L1_REQUESTS |
| 8 (0x8) | TPL1_TPPERF_TP3_L1_MISSES |
| 9 (0x9) | TPL1_TPPERF_OUTPUT_TEXELS_POINT |
| 10 (0xa) | TPL1_TPPERF_OUTPUT_TEXELS_BILINEAR |
| 11 (0xb) | TPL1_TPPERF_OUTPUT_TEXELS_MIP |
| 12 (0xc) | TPL1_TPPERF_OUTPUT_TEXELS_ANISO |
| 13 (0xd) | TPL1_TPPERF_BILINEAR_OPS |
| 14 (0xe) | TPL1_TPPERF_QUADSQUADS_OFFSET |
| 15 (0xf) | TPL1_TPPERF_QUADQUADS_SHADOW |
| 16 (0x10) | TPL1_TPPERF_QUADS_ARRAY |
| 17 (0x11) | TPL1_TPPERF_QUADS_PROJECTION |
| 18 (0x12) | TPL1_TPPERF_QUADS_GRADIENT |
| 19 (0x13) | TPL1_TPPERF_QUADS_1D2D |
| 20 (0x14) | TPL1_TPPERF_QUADS_3DCUBE |
| 21 (0x15) | TPL1_TPPERF_ZERO_LOD |
| 22 (0x16) | TPL1_TPPERF_OUTPUT_TEXELS |
| 23 (0x17) | TPL1_TPPERF_ACTIVE_CYCLES_ANY |
| 24 (0x18) | TPL1_TPPERF_ACTIVE_CYCLES_ALL |
| 25 (0x19) | TPL1_TPPERF_STALL_CYCLES_BY_ARB |
| 26 (0x1a) | TPL1_TPPERF_LATENCY |
| 27 (0x1b) | TPL1_TPPERF_LATENCY_TRANS |

### a3xx_vfd_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | VFD_PERF_UCHE_BYTE_FETCHED |
| 1 (0x1) | VFD_PERF_UCHE_TRANS |
| 2 (0x2) | VFD_PERF_VPC_BYPASS_COMPONENTS |
| 3 (0x3) | VFD_PERF_FETCH_INSTRUCTIONS |
| 4 (0x4) | VFD_PERF_DECODE_INSTRUCTIONS |
| 5 (0x5) | VFD_PERF_ACTIVE_CYCLES |
| 6 (0x6) | VFD_PERF_STALL_CYCLES_UCHE |
| 7 (0x7) | VFD_PERF_STALL_CYCLES_HLSQ |
| 8 (0x8) | VFD_PERF_STALL_CYCLES_VPC_BYPASS |
| 9 (0x9) | VFD_PERF_STALL_CYCLES_VPC_ALLOC |

### a3xx_vpc_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | VPC_PERF_SP_LM_PRIMITIVES |
| 1 (0x1) | VPC_PERF_COMPONENTS_FROM_SP |
| 2 (0x2) | VPC_PERF_SP_LM_COMPONENTS |
| 3 (0x3) | VPC_PERF_ACTIVE_CYCLES |
| 4 (0x4) | VPC_PERF_STALL_CYCLES_LM |
| 5 (0x5) | VPC_PERF_STALL_CYCLES_RAS |

### a3xx_uche_perfcounter_select

| Value | Name |
|---|---|
| 0 (0x0) | UCHE_UCHEPERF_VBIF_READ_BEATS_TP |
| 1 (0x1) | UCHE_UCHEPERF_VBIF_READ_BEATS_VFD |
| 2 (0x2) | UCHE_UCHEPERF_VBIF_READ_BEATS_HLSQ |
| 3 (0x3) | UCHE_UCHEPERF_VBIF_READ_BEATS_MARB |
| 4 (0x4) | UCHE_UCHEPERF_VBIF_READ_BEATS_SP |
| 8 (0x8) | UCHE_UCHEPERF_READ_REQUESTS_TP |
| 9 (0x9) | UCHE_UCHEPERF_READ_REQUESTS_VFD |
| 10 (0xa) | UCHE_UCHEPERF_READ_REQUESTS_HLSQ |
| 11 (0xb) | UCHE_UCHEPERF_READ_REQUESTS_MARB |
| 12 (0xc) | UCHE_UCHEPERF_READ_REQUESTS_SP |
| 13 (0xd) | UCHE_UCHEPERF_WRITE_REQUESTS_MARB |
| 14 (0xe) | UCHE_UCHEPERF_WRITE_REQUESTS_SP |
| 15 (0xf) | UCHE_UCHEPERF_TAG_CHECK_FAILS |
| 16 (0x10) | UCHE_UCHEPERF_EVICTS |
| 17 (0x11) | UCHE_UCHEPERF_FLUSHES |
| 18 (0x12) | UCHE_UCHEPERF_VBIF_LATENCY_CYCLES |
| 19 (0x13) | UCHE_UCHEPERF_VBIF_LATENCY_SAMPLES |
| 20 (0x14) | UCHE_UCHEPERF_ACTIVE_CYCLES |

### a3xx_intp_mode

| Value | Name |
|---|---|
| 0 (0x0) | SMOOTH |
| 1 (0x1) | FLAT |
| 2 (0x2) | ZERO |
| 3 (0x3) | ONE |

### a3xx_repl_mode

| Value | Name |
|---|---|
| 1 (0x1) | S |
| 2 (0x2) | T |
| 3 (0x3) | ONE_T |

### a3xx_tex_filter

| Value | Name |
|---|---|
| 0 (0x0) | A3XX_TEX_NEAREST |
| 1 (0x1) | A3XX_TEX_LINEAR |
| 2 (0x2) | A3XX_TEX_ANISO |

### a3xx_tex_clamp

| Value | Name |
|---|---|
| 0 (0x0) | A3XX_TEX_REPEAT |
| 1 (0x1) | A3XX_TEX_CLAMP_TO_EDGE |
| 2 (0x2) | A3XX_TEX_MIRROR_REPEAT |
| 3 (0x3) | A3XX_TEX_CLAMP_TO_BORDER |
| 4 (0x4) | A3XX_TEX_MIRROR_CLAMP |

### a3xx_tex_aniso

| Value | Name |
|---|---|
| 0 (0x0) | A3XX_TEX_ANISO_1 |
| 1 (0x1) | A3XX_TEX_ANISO_2 |
| 2 (0x2) | A3XX_TEX_ANISO_4 |
| 3 (0x3) | A3XX_TEX_ANISO_8 |
| 4 (0x4) | A3XX_TEX_ANISO_16 |

### a3xx_tex_swiz

| Value | Name |
|---|---|
| 0 (0x0) | A3XX_TEX_X |
| 1 (0x1) | A3XX_TEX_Y |
| 2 (0x2) | A3XX_TEX_Z |
| 3 (0x3) | A3XX_TEX_W |
| 4 (0x4) | A3XX_TEX_ZERO |
| 5 (0x5) | A3XX_TEX_ONE |

### a3xx_tex_type

| Value | Name |
|---|---|
| 0 (0x0) | A3XX_TEX_1D |
| 1 (0x1) | A3XX_TEX_2D |
| 2 (0x2) | A3XX_TEX_CUBE |
| 3 (0x3) | A3XX_TEX_3D |

### a3xx_tex_msaa

| Value | Name |
|---|---|
| 0 (0x0) | A3XX_TPL1_MSAA1X |
| 1 (0x1) | A3XX_TPL1_MSAA2X |
| 2 (0x2) | A3XX_TPL1_MSAA4X |
| 3 (0x3) | A3XX_TPL1_MSAA8X |

### a3xx_color_swap

| Value | Name |
|---|---|
| 0 (0x0) | WZYX |
| 1 (0x1) | WXYZ |
| 2 (0x2) | ZYXW |
| 3 (0x3) | XYZW |

### a3xx_instrbuffermode

| Value | Name |
|---|---|
| 0 (0x0) | CACHE |
| 1 (0x1) | BUFFER |

### a3xx_msaa_samples

| Value | Name |
|---|---|
| 0 (0x0) | MSAA_ONE |
| 1 (0x1) | MSAA_TWO |
| 2 (0x2) | MSAA_FOUR |
| 3 (0x3) | MSAA_EIGHT |

### a3xx_rb_blend_opcode

| Value | Name |
|---|---|
| 0 (0x0) | BLEND_DST_PLUS_SRC |
| 1 (0x1) | BLEND_SRC_MINUS_DST |
| 2 (0x2) | BLEND_DST_MINUS_SRC |
| 3 (0x3) | BLEND_MIN_DST_SRC |
| 4 (0x4) | BLEND_MAX_DST_SRC |

### a3xx_render_mode

| Value | Name |
|---|---|
| 0 (0x0) | RB_RENDERING_PASS |
| 1 (0x1) | RB_TILING_PASS |
| 2 (0x2) | RB_RESOLVE_PASS |
| 3 (0x3) | RB_COMPUTE_PASS |

### a3xx_rop_code

| Value | Name |
|---|---|
| 0 (0x0) | ROP_CLEAR |
| 1 (0x1) | ROP_NOR |
| 2 (0x2) | ROP_AND_INVERTED |
| 3 (0x3) | ROP_COPY_INVERTED |
| 4 (0x4) | ROP_AND_REVERSE |
| 5 (0x5) | ROP_INVERT |
| 6 (0x6) | ROP_XOR |
| 7 (0x7) | ROP_NAND |
| 8 (0x8) | ROP_AND |
| 9 (0x9) | ROP_EQUIV |
| 10 (0xa) | ROP_NOOP |
| 11 (0xb) | ROP_OR_INVERTED |
| 12 (0xc) | ROP_COPY |
| 13 (0xd) | ROP_OR_REVERSE |
| 14 (0xe) | ROP_OR |
| 15 (0xf) | ROP_SET |

### a3xx_threadmode

| Value | Name |
|---|---|
| 0 (0x0) | MULTI |
| 1 (0x1) | SINGLE |

### a3xx_threadsize

| Value | Name |
|---|---|
| 0 (0x0) | TWO_QUADS |
| 1 (0x1) | FOUR_QUADS |

### adreno_compare_func

| Value | Name |
|---|---|
| 0 (0x0) | FUNC_NEVER |
| 1 (0x1) | FUNC_LESS |
| 2 (0x2) | FUNC_EQUAL |
| 3 (0x3) | FUNC_LEQUAL |
| 4 (0x4) | FUNC_GREATER |
| 5 (0x5) | FUNC_NOTEQUAL |
| 6 (0x6) | FUNC_GEQUAL |
| 7 (0x7) | FUNC_ALWAYS |

### adreno_pa_su_sc_draw

| Value | Name |
|---|---|
| 0 (0x0) | PC_DRAW_POINTS |
| 1 (0x1) | PC_DRAW_LINES |
| 2 (0x2) | PC_DRAW_TRIANGLES |

### adreno_rb_blend_factor

| Value | Name |
|---|---|
| 0 (0x0) | FACTOR_ZERO |
| 1 (0x1) | FACTOR_ONE |
| 4 (0x4) | FACTOR_SRC_COLOR |
| 5 (0x5) | FACTOR_ONE_MINUS_SRC_COLOR |
| 6 (0x6) | FACTOR_SRC_ALPHA |
| 7 (0x7) | FACTOR_ONE_MINUS_SRC_ALPHA |
| 8 (0x8) | FACTOR_DST_COLOR |
| 9 (0x9) | FACTOR_ONE_MINUS_DST_COLOR |
| 10 (0xa) | FACTOR_DST_ALPHA |
| 11 (0xb) | FACTOR_ONE_MINUS_DST_ALPHA |
| 12 (0xc) | FACTOR_CONSTANT_COLOR |
| 13 (0xd) | FACTOR_ONE_MINUS_CONSTANT_COLOR |
| 14 (0xe) | FACTOR_CONSTANT_ALPHA |
| 15 (0xf) | FACTOR_ONE_MINUS_CONSTANT_ALPHA |
| 16 (0x10) | FACTOR_SRC_ALPHA_SATURATE |
| 20 (0x14) | FACTOR_SRC1_COLOR |
| 21 (0x15) | FACTOR_ONE_MINUS_SRC1_COLOR |
| 22 (0x16) | FACTOR_SRC1_ALPHA |
| 23 (0x17) | FACTOR_ONE_MINUS_SRC1_ALPHA |

### adreno_rb_copy_control_mode

| Value | Name |
|---|---|
| 1 (0x1) | RB_COPY_RESOLVE |
| 2 (0x2) | RB_COPY_CLEAR |
| 5 (0x5) | RB_COPY_DEPTH_STENCIL |

### adreno_rb_depth_format

| Value | Name |
|---|---|
| 0 (0x0) | DEPTHX_16 |
| 1 (0x1) | DEPTHX_24_8 |
| 2 (0x2) | DEPTHX_32 |

### adreno_rb_dither_mode

| Value | Name |
|---|---|
| 0 (0x0) | DITHER_DISABLE |
| 1 (0x1) | DITHER_ALWAYS |
| 2 (0x2) | DITHER_IF_ALPHA_OFF |

### adreno_rb_surface_endian

| Value | Name |
|---|---|
| 0 (0x0) | ENDIAN_NONE |
| 1 (0x1) | ENDIAN_8IN16 |
| 2 (0x2) | ENDIAN_8IN32 |
| 3 (0x3) | ENDIAN_16IN32 |
| 4 (0x4) | ENDIAN_8IN64 |
| 5 (0x5) | ENDIAN_8IN128 |

### adreno_stencil_op

| Value | Name |
|---|---|
| 0 (0x0) | STENCIL_KEEP |
| 1 (0x1) | STENCIL_ZERO |
| 2 (0x2) | STENCIL_REPLACE |
| 3 (0x3) | STENCIL_INCR_CLAMP |
| 4 (0x4) | STENCIL_DECR_CLAMP |
| 5 (0x5) | STENCIL_INVERT |
| 6 (0x6) | STENCIL_INCR_WRAP |
| 7 (0x7) | STENCIL_DECR_WRAP |

### pc_di_index_size

| Value | Name |
|---|---|
| 0 (0x0) | INDEX_SIZE_IGN |
| 0 (0x0) | INDEX_SIZE_16_BIT |
| 1 (0x1) | INDEX_SIZE_32_BIT |
| 2 (0x2) | INDEX_SIZE_8_BIT |

### pc_di_primtype

| Value | Name |
|---|---|
| 0 (0x0) | DI_PT_NONE |
| 1 (0x1) | DI_PT_POINTLIST_PSIZE |
| 2 (0x2) | DI_PT_LINELIST |
| 3 (0x3) | DI_PT_LINESTRIP |
| 4 (0x4) | DI_PT_TRILIST |
| 5 (0x5) | DI_PT_TRIFAN |
| 6 (0x6) | DI_PT_TRISTRIP |
| 7 (0x7) | DI_PT_LINELOOP |
| 8 (0x8) | DI_PT_RECTLIST |
| 9 (0x9) | DI_PT_POINTLIST |
| 10 (0xa) | DI_PT_LINE_ADJ |
| 11 (0xb) | DI_PT_LINESTRIP_ADJ |
| 12 (0xc) | DI_PT_TRI_ADJ |
| 13 (0xd) | DI_PT_TRISTRIP_ADJ |
| 31 (0x1f) | DI_PT_PATCHES0 |
| 32 (0x20) | DI_PT_PATCHES1 |
| 33 (0x21) | DI_PT_PATCHES2 |
| 34 (0x22) | DI_PT_PATCHES3 |
| 35 (0x23) | DI_PT_PATCHES4 |
| 36 (0x24) | DI_PT_PATCHES5 |
| 37 (0x25) | DI_PT_PATCHES6 |
| 38 (0x26) | DI_PT_PATCHES7 |
| 39 (0x27) | DI_PT_PATCHES8 |
| 40 (0x28) | DI_PT_PATCHES9 |
| 41 (0x29) | DI_PT_PATCHES10 |
| 42 (0x2a) | DI_PT_PATCHES11 |
| 43 (0x2b) | DI_PT_PATCHES12 |
| 44 (0x2c) | DI_PT_PATCHES13 |
| 45 (0x2d) | DI_PT_PATCHES14 |
| 46 (0x2e) | DI_PT_PATCHES15 |
| 47 (0x2f) | DI_PT_PATCHES16 |
| 48 (0x30) | DI_PT_PATCHES17 |
| 49 (0x31) | DI_PT_PATCHES18 |
| 50 (0x32) | DI_PT_PATCHES19 |
| 51 (0x33) | DI_PT_PATCHES20 |
| 52 (0x34) | DI_PT_PATCHES21 |
| 53 (0x35) | DI_PT_PATCHES22 |
| 54 (0x36) | DI_PT_PATCHES23 |
| 55 (0x37) | DI_PT_PATCHES24 |
| 56 (0x38) | DI_PT_PATCHES25 |
| 57 (0x39) | DI_PT_PATCHES26 |
| 58 (0x3a) | DI_PT_PATCHES27 |
| 59 (0x3b) | DI_PT_PATCHES28 |
| 60 (0x3c) | DI_PT_PATCHES29 |
| 61 (0x3d) | DI_PT_PATCHES30 |
| 62 (0x3e) | DI_PT_PATCHES31 |

### pc_di_src_sel

| Value | Name |
|---|---|
| 0 (0x0) | DI_SRC_SEL_DMA |
| 1 (0x1) | DI_SRC_SEL_IMMEDIATE |
| 2 (0x2) | DI_SRC_SEL_AUTO_INDEX |
| 3 (0x3) | DI_SRC_SEL_AUTO_XFB |

### pc_di_vis_cull_mode

| Value | Name |
|---|---|
| 0 (0x0) | IGNORE_VISIBILITY |
| 1 (0x1) | USE_VISIBILITY |
