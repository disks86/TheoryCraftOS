# Adreno GMU: register reference

Companion to [AdrenoGmu.md](AdrenoGmu.md). Generated from the msm register database (Linux commit 21eda3ea,
`registers/adreno/a6xx_gmu.xml` and `registers/adreno/a6xx.xml`). The chips column gives the generation range the
register exists on (`A6XX-A7XX` = A6xx and A7xx, `A7XX-` = A7xx and later, `all` = every generation from A6xx).

Offsets in the GPU-relative tables are dword offsets from the start of the GPU register block (`kgsl_3d0_reg_memory`);
the byte offset column is the offset times 4. A driver that maps the GMU block (`gmu` resource) separately reaches a
register at `offset * 4 - (gmu_base - gpu_base)` inside that mapping. The RSCC table uses offsets from the RSCC base,
the PDC tables offsets from the `gmu_pdc` and `gmu_pdc_seq` resources, the CX_MISC table offsets from `cx_mem`.

The tables repeat the database as it is. Where Qualcomm's KGSL driver disagrees (CM3_FAULT at GMU2HOST_INTR_INFO bit 15 rather
than 23; the AHB_FENCE_RANGE_0 and AHB_FENCE_STATUS fields; RGMU-only registers the database does not list), the main
document gives both, in sections 5, 14 and 15.12.

## 1. Bit layouts shared by several registers

| Bitset | Field | Bits |
|---|---|---|
| A6XX_GMU_GPU_IDLE_STATUS | BUSY_IGN_AHB | 23 |
| A6XX_GMU_GPU_IDLE_STATUS | CX_GX_CPU_BUSY_IGN_AHB | 30 |
| A6XX_GMU_OOB | BOOT_SLUMBER_SET_MASK | 22 |
| A6XX_GMU_OOB | BOOT_SLUMBER_CHECK_MASK | 30 |
| A6XX_GMU_OOB | BOOT_SLUMBER_CLEAR_MASK | 30 |
| A6XX_GMU_OOB | DCVS_SET_MASK | 23 |
| A6XX_GMU_OOB | DCVS_CHECK_MASK | 31 |
| A6XX_GMU_OOB | DCVS_CLEAR_MASK | 31 |
| A6XX_GMU_OOB | GPU_SET_MASK | 18 |
| A6XX_GMU_OOB | GPU_CHECK_MASK | 26 |
| A6XX_GMU_OOB | GPU_CLEAR_MASK | 26 |
| A6XX_GMU_OOB | PERFCNTR_SET_MASK | 17 |
| A6XX_GMU_OOB | PERFCNTR_CHECK_MASK | 25 |
| A6XX_GMU_OOB | PERFCNTR_CLEAR_MASK | 25 |
| A6XX_HFI_IRQ | MSGQ_MASK | 0 |
| A6XX_HFI_IRQ | DSGQ_MASK | 1 |
| A6XX_HFI_IRQ | BLOCKED_MSG_MASK | 2 |
| A6XX_HFI_IRQ | CM3_FAULT_MASK | 23 |
| A6XX_HFI_IRQ | GMU_ERR_MASK | 22:16 |
| A6XX_HFI_IRQ | OOB_MASK | 31:24 |
| A6XX_HFI_H2F | IRQ_MASK_BIT | 0 |

`A6XX_GMU_OOB` lists the legacy (HFI v1, A630 family) OOB bit numbers. The OOB bits that later firmware uses
are in section 10.12 of [AdrenoGmu.md](AdrenoGmu.md).

## 2. GMU, AO and GPU clock-controller registers (GPU-relative)

| Offset (dword) | Byte offset | Name | Chips | Fields |
|---|---|---|---|---|
| 0x1a880 | 0x06a200 | GPU_GMU_GX_SPTPRAC_CLOCK_CONTROL | all |  |
| 0x1a881 | 0x06a204 | GMU_GX_SPTPRAC_POWER_CONTROL | all |  |
| 0x1b400 | 0x06d000 | GMU_CM3_ITCM_START | all |  |
| 0x1c400 | 0x071000 | GMU_CM3_DTCM_START | all |  |
| 0x1cbf0 | 0x072fc0 | GMU_NMI_CONTROL_STATUS | all |  |
| 0x1cbf8 | 0x072fe0 | GMU_BOOT_SLUMBER_OPTION | all |  |
| 0x1cbf9 | 0x072fe4 | GMU_GX_VOTE_IDX | all |  |
| 0x1cbfa | 0x072fe8 | GMU_MX_VOTE_IDX | all |  |
| 0x1cbfc | 0x072ff0 | GMU_DCVS_ACK_OPTION | all |  |
| 0x1cbfd | 0x072ff4 | GMU_DCVS_PERF_SETTING | all |  |
| 0x1cbfe | 0x072ff8 | GMU_DCVS_BW_SETTING | all |  |
| 0x1cbff | 0x072ffc | GMU_DCVS_RETURN | all |  |
| 0x1d3f8 | 0x074fe0 | GMU_CORE_FW_VERSION | all | MAJOR [31:28]; MINOR [27:16]; STEP [15:0] |
| 0x1f400 | 0x07d000 | GMU_ICACHE_CONFIG | all |  |
| 0x1f401 | 0x07d004 | GMU_DCACHE_CONFIG | all |  |
| 0x1f40f | 0x07d03c | GMU_SYS_BUS_CONFIG | all |  |
| 0x1f50b | 0x07d42c | GMU_MRC_GBIF_QOS_CTRL | all |  |
| 0x1f7e4 | 0x07df90 | GMU_GMU_PWR_COL_KEEPALIVE | A8XX- |  |
| 0x1f7e5 | 0x07df94 | GMU_PWR_COL_PREEMPT_KEEPALIVE | A8XX- |  |
| 0x1f7e8 | 0x07dfa0 | GMU_PWR_CLK_STATUS | A8XX- | GX_HM_GDSC_POWER_OFF [0]; GX_HM_CLK_OFF [1] |
| 0x1f7e9 | 0x07dfa4 | GPU_GMU_CX_GMU_RPMH_POWER_STATE | A8XX- |  |
| 0x1f7ec | 0x07dfb0 | GPU_GMU_CX_GMU_CX_FAL_INTF | A8XX- |  |
| 0x1f7ed | 0x07dfb4 | GPU_GMU_CX_GMU_CX_FALNEXT_INTF | A8XX- |  |
| 0x1f800 | 0x07e000 | GMU_CM3_SYSRESET | all |  |
| 0x1f801 | 0x07e004 | GMU_CM3_BOOT_CONFIG | all |  |
| 0x1f81a | 0x07e068 | GMU_CM3_FW_BUSY | all |  |
| 0x1f81c | 0x07e070 | GMU_CM3_FW_INIT_RESULT | all |  |
| 0x1f82d | 0x07e0b4 | GMU_CM3_CFG | all |  |
| 0x1f840 | 0x07e100 | GMU_CX_GMU_POWER_COUNTER_ENABLE | all |  |
| 0x1f840 | 0x07e100 | GMU_ALWAYS_ON_COUNTER_L | A8XX- |  |
| 0x1f841 | 0x07e104 | GMU_CX_GMU_POWER_COUNTER_SELECT_0 | all |  |
| 0x1f841 | 0x07e104 | GMU_ALWAYS_ON_COUNTER_H | A8XX- |  |
| 0x1f842 | 0x07e108 | GMU_CX_GMU_POWER_COUNTER_SELECT_1 | all |  |
| 0x1f844 | 0x07e110 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L | all |  |
| 0x1f845 | 0x07e114 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H | all |  |
| 0x1f846 | 0x07e118 | GMU_CX_GMU_POWER_COUNTER_XOCLK_1_L | all |  |
| 0x1f847 | 0x07e11c | GMU_CX_GMU_POWER_COUNTER_XOCLK_1_H | all |  |
| 0x1f848 | 0x07e120 | GMU_CX_GMU_POWER_COUNTER_XOCLK_2_L | all |  |
| 0x1f849 | 0x07e124 | GMU_CX_GMU_POWER_COUNTER_XOCLK_2_H | all |  |
| 0x1f84a | 0x07e128 | GMU_CX_GMU_POWER_COUNTER_XOCLK_3_L | all |  |
| 0x1f84b | 0x07e12c | GMU_CX_GMU_POWER_COUNTER_XOCLK_3_H | all |  |
| 0x1f84c | 0x07e130 | GMU_CX_GMU_POWER_COUNTER_XOCLK_4_L | all |  |
| 0x1f84d | 0x07e134 | GMU_CX_GMU_POWER_COUNTER_XOCLK_4_H | all |  |
| 0x1f84e | 0x07e138 | GMU_CX_GMU_POWER_COUNTER_XOCLK_5_L | all |  |
| 0x1f84f | 0x07e13c | GMU_CX_GMU_POWER_COUNTER_XOCLK_5_H | all |  |
| 0x1f880 | 0x07e200 | GMU_CX_AO_COUNTER_L | A7XX |  |
| 0x1f881 | 0x07e204 | GMU_CX_AO_COUNTER_H | A7XX |  |
| 0x1f888 | 0x07e220 | GMU_ALWAYS_ON_COUNTER_L | A6XX-A7XX |  |
| 0x1f889 | 0x07e224 | GMU_ALWAYS_ON_COUNTER_H | A6XX-A7XX |  |
| 0x1f8c0 | 0x07e300 | GMU_PWR_COL_INTER_FRAME_CTRL | all | IFPC_ENABLE [0]; HM_POWER_COLLAPSE_ENABLE [1]; SPTPRAC_POWER_CONTROL_ENABLE [2]; NUM_PASS_SKIPS [13:10]; MIN_PASS_LENGTH [31:14] |
| 0x1f8c1 | 0x07e304 | GMU_PWR_COL_INTER_FRAME_HYST | all |  |
| 0x1f8c2 | 0x07e308 | GMU_PWR_COL_SPTPRAC_HYST | all |  |
| 0x1f8c3 | 0x07e30c | GMU_GMU_PWR_COL_KEEPALIVE | A6XX-A7XX |  |
| 0x1f8c4 | 0x07e310 | GMU_PWR_COL_PREEMPT_KEEPALIVE | A6XX-A7XX |  |
| 0x1f8d0 | 0x07e340 | GMU_SPTPRAC_PWR_CLK_STATUS | A6XX | SPTPRAC_GDSC_POWERING_OFF [0]; SPTPRAC_GDSC_POWERING_ON [1]; SPTPRAC_GDSC_POWER_OFF [2]; SPTPRAC_GDSC_POWER_ON [3]; SP_CLOCK_OFF [4]; GMU_UP_POWER_STATE [5]; GX_HM_GDSC_POWER_OFF [6]; GX_HM_CLK_OFF [7] |
| 0x1f8d0 | 0x07e340 | GMU_SPTPRAC_PWR_CLK_STATUS | A7XX | GX_HM_GDSC_POWER_OFF [0]; GX_HM_CLK_OFF [1] |
| 0x1f8e4 | 0x07e390 | GMU_GPU_NAP_CTRL | all | HW_NAP_ENABLE [0]; SID [8:4] |
| 0x1f8e8 | 0x07e3a0 | GMU_RPMH_CTRL | all | RPMH_INTERFACE_ENABLE [0]; LLC_VOTE_ENABLE [4]; DDR_VOTE_ENABLE [8]; MX_VOTE_ENABLE [9]; CX_VOTE_ENABLE [10]; GFX_VOTE_ENABLE [11]; DDR_MIN_VOTE_ENABLE [12]; MX_MIN_VOTE_ENABLE [13]; CX_MIN_VOTE_ENABLE [14]; GFX_MIN_VOTE_ENABLE [15] |
| 0x1f8e9 | 0x07e3a4 | GMU_RPMH_HYST_CTRL | all |  |
| 0x1f8ec | 0x07e3b0 | GPU_GMU_CX_GMU_RPMH_POWER_STATE | A6XX |  |
| 0x1f8f0 | 0x07e3c0 | GPU_GMU_CX_GMU_CX_FAL_INTF | A6XX |  |
| 0x1f8f1 | 0x07e3c4 | GPU_GMU_CX_GMU_CX_FALNEXT_INTF | A6XX |  |
| 0x1f900 | 0x07e400 | GPU_GMU_CX_GMU_PWR_COL_CP_MSG | all |  |
| 0x1f901 | 0x07e404 | GPU_GMU_CX_GMU_PWR_COL_CP_RESP | all |  |
| 0x1f94d | 0x07e534 | GPU_GMU_CX_GMU_PWR_THRESHOLD | all |  |
| 0x1f957 | 0x07e55c | GMU_LLM_GLM_SLEEP_CTRL | all |  |
| 0x1f958 | 0x07e560 | GMU_LLM_GLM_SLEEP_STATUS | all |  |
| 0x1f95d | 0x07e574 | GMU_ISENSE_CTRL | all |  |
| 0x1f95d | 0x07e574 | GPU_GMU_CX_GMU_ISENSE_CTRL | all |  |
| 0x1f980 | 0x07e600 | GMU_HFI_CTRL_STATUS | all |  |
| 0x1f981 | 0x07e604 | GMU_HFI_VERSION_INFO | all |  |
| 0x1f982 | 0x07e608 | GMU_HFI_SFR_ADDR | all |  |
| 0x1f983 | 0x07e60c | GMU_HFI_MMAP_ADDR | all |  |
| 0x1f984 | 0x07e610 | GMU_HFI_QTBL_INFO | all |  |
| 0x1f985 | 0x07e614 | GMU_HFI_QTBL_ADDR | all |  |
| 0x1f986 | 0x07e618 | GMU_HFI_CTRL_INIT | all |  |
| 0x1f990 | 0x07e640 | GMU_GMU2HOST_INTR_SET | all |  |
| 0x1f991 | 0x07e644 | GMU_GMU2HOST_INTR_CLR | all |  |
| 0x1f992 | 0x07e648 | GMU_GMU2HOST_INTR_INFO | all | MSGQ [0]; CM3_FAULT [23] |
| 0x1f993 | 0x07e64c | GMU_GMU2HOST_INTR_MASK | all |  |
| 0x1f994 | 0x07e650 | GMU_HOST2GMU_INTR_SET | all |  |
| 0x1f995 | 0x07e654 | GMU_HOST2GMU_INTR_CLR | all |  |
| 0x1f996 | 0x07e658 | GMU_HOST2GMU_INTR_RAW_INFO | all |  |
| 0x1f997 | 0x07e65c | GMU_HOST2GMU_INTR_EN_0 | all |  |
| 0x1f998 | 0x07e660 | GMU_HOST2GMU_INTR_EN_1 | all |  |
| 0x1f999 | 0x07e664 | GMU_HOST2GMU_INTR_EN_2 | all |  |
| 0x1f99a | 0x07e668 | GMU_HOST2GMU_INTR_EN_3 | all |  |
| 0x1f99b | 0x07e66c | GMU_HOST2GMU_INTR_INFO_0 | all |  |
| 0x1f99c | 0x07e670 | GMU_HOST2GMU_INTR_INFO_1 | all |  |
| 0x1f99d | 0x07e674 | GMU_HOST2GMU_INTR_INFO_2 | all |  |
| 0x1f99e | 0x07e678 | GMU_HOST2GMU_INTR_INFO_3 | all |  |
| 0x1f9c0 | 0x07e700 | GMU_GENERAL_0 | A8XX |  |
| 0x1f9c1 | 0x07e704 | GMU_GENERAL_1 | A8XX |  |
| 0x1f9c5 | 0x07e714 | GMU_GENERAL_0 | all |  |
| 0x1f9c6 | 0x07e718 | GMU_GENERAL_1 | all |  |
| 0x1f9c6 | 0x07e718 | GMU_GENERAL_6 | A8XX |  |
| 0x1f9c7 | 0x07e71c | GMU_GENERAL_7 | A8XX |  |
| 0x1f9c8 | 0x07e720 | GMU_GENERAL_8 | A8XX |  |
| 0x1f9c9 | 0x07e724 | GMU_GENERAL_9 | A8XX |  |
| 0x1f9ca | 0x07e728 | GMU_GENERAL_10 | A8XX |  |
| 0x1f9cb | 0x07e72c | GMU_GENERAL_6 | all |  |
| 0x1f9cb | 0x07e72c | GMU_GENERAL_11 | A8XX |  |
| 0x1f9cc | 0x07e730 | GMU_GENERAL_7 | all |  |
| 0x1f9cd | 0x07e734 | GMU_GENERAL_8 | A7XX |  |
| 0x1f9ce | 0x07e738 | GMU_GENERAL_9 | A7XX |  |
| 0x1f9cf | 0x07e73c | GMU_GENERAL_10 | A7XX |  |
| 0x1f9f0 | 0x07e7c0 | GMU_BOOT_KMD_LM_HANDSHAKE | all |  |
| 0x1fc10 | 0x07f040 | GMU_CX_GMU_POWER_COUNTER_ENABLE | A8XX |  |
| 0x1fc40 | 0x07f100 | GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_0 | A8XX- |  |
| 0x1fc41 | 0x07f104 | GMU_CX_GMU_POWER_COUNTER_SELECT_XOCLK_1 | A8XX- |  |
| 0x1fca0 | 0x07f280 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_L | A8XX- |  |
| 0x1fca1 | 0x07f284 | GMU_CX_GMU_POWER_COUNTER_XOCLK_0_H | A8XX- |  |
| 0x22d58 | 0x08b560 | GPU_CS_AMP_CALIBRATION_CONTROL2 | all |  |
| 0x22d78 | 0x08b5e0 | GPU_CS_AMP_CALIBRATION_CONTROL3 | all |  |
| 0x22d80 | 0x08b600 | GPU_CS_A_SENSOR_CTRL_0 | all |  |
| 0x2301a | 0x08c068 | GPU_CS_SENSOR_GENERAL_STATUS | all |  |
| 0x2301a | 0x08c068 | GPU_CS_SENSOR_GENERAL_STATUS | all |  |
| 0x2301d | 0x08c074 | GPU_CS_AMP_CALIBRATION_STATUS1_0 | all |  |
| 0x2301f | 0x08c07c | GPU_CS_AMP_CALIBRATION_STATUS1_2 | all |  |
| 0x23021 | 0x08c084 | GPU_CS_AMP_CALIBRATION_STATUS1_4 | all |  |
| 0x23120 | 0x08c480 | GPU_CS_ENABLE_REG | all |  |
| 0x23157 | 0x08c55c | GPU_CS_AMP_CALIBRATION_CONTROL1 | all |  |
| 0x23165 | 0x08c594 | GPU_CS_AMP_CALIBRATION_DONE | all |  |
| 0x23165 | 0x08c594 | GPU_CS_AMP_CALIBRATION_DONE | all |  |
| 0x2316d | 0x08c5b4 | GPU_CS_AMP_PERIOD_CTRL | all |  |
| 0x23b03 | 0x08ec0c | GMU_AO_INTERRUPT_EN | all |  |
| 0x23b04 | 0x08ec10 | GMU_AO_HOST_INTERRUPT_CLR | all |  |
| 0x23b05 | 0x08ec14 | GMU_AO_HOST_INTERRUPT_STATUS | all | WDOG_BITE [0]; RSCC_COMP [1]; VDROOP [2]; FENCE_ERR [3]; DBD_WAKEUP [4]; HOST_AHB_BUS_ERROR [5] |
| 0x23b06 | 0x08ec18 | GMU_AO_HOST_INTERRUPT_MASK | all |  |
| 0x23b07 | 0x08ec1c | GMU_RSCC_CONTROL_REQ | all |  |
| 0x23b08 | 0x08ec20 | GMU_RSCC_CONTROL_ACK | all |  |
| 0x23b09 | 0x08ec24 | GPU_GMU_AO_GMU_CGC_MODE_CNTL | all |  |
| 0x23b0a | 0x08ec28 | GPU_GMU_AO_GMU_CGC_DELAY_CNTL | all |  |
| 0x23b0b | 0x08ec2c | GPU_GMU_AO_GMU_CGC_HYST_CNTL | all |  |
| 0x23b0c | 0x08ec30 | GPU_GMU_AO_GPU_CX_BUSY_STATUS | all | GPUBUSYIGNAHB [23]; CXGXCPUBUSYIGNAHB [30] |
| 0x23b0d | 0x08ec34 | GPU_GMU_AO_GPU_CX_BUSY_STATUS2 | all |  |
| 0x23b0e | 0x08ec38 | GPU_GMU_AO_GPU_CX_BUSY_MASK | all |  |
| 0x23b10 | 0x08ec40 | GMU_AO_AHB_FENCE_CTRL | all |  |
| 0x23b11 | 0x08ec44 | GMU_AHB_FENCE_RANGE_0 | all |  |
| 0x23b12 | 0x08ec48 | GMU_AHB_FENCE_RANGE_1 | all |  |
| 0x23b13 | 0x08ec4c | GMU_AHB_FENCE_STATUS | all |  |
| 0x23b14 | 0x08ec50 | GMU_AHB_FENCE_STATUS_CLR | all |  |
| 0x23b15 | 0x08ec54 | GMU_RBBM_INT_UNMASKED_STATUS | all |  |
| 0x23b16 | 0x08ec58 | GMU_AO_SPARE_CNTL | all |  |
| 0x24403 | 0x09100c | GPU_CC_GX_GDSCR | all |  |
| 0x24542 | 0x091508 | GPU_CC_GX_DOMAIN_MISC | all |  |
| 0x26801 | 0x09a004 | GPU_CPR_FSM_CTL | all |  |
| 0x422da | 0x108b68 | GPU_CS_A_SENSOR_CTRL_2 | all |  |

## 3. RSCC registers (offsets from the RSCC base)

The RSCC base is the `rscc` resource on the A650 family and A7xx, the GPU base + 0x50000 bytes on A8xx, and the
start of the `gmu` resource + 0x23000 bytes on the others. On the A740 family, A722 and A8xx the sequencer polls
each TCSn status 4 dwords higher than listed (section 15.8 of the main document).

| Offset (dword) | Byte offset | Name | Chips | Fields |
|---|---|---|---|---|
| 0x00004 | 0x000010 | GPU_RSCC_RSC_STATUS0_DRV0 | all |  |
| 0x00008 | 0x000020 | RSCC_PDC_SEQ_START_ADDR | all |  |
| 0x00009 | 0x000024 | RSCC_PDC_MATCH_VALUE_LO | all |  |
| 0x0000a | 0x000028 | RSCC_PDC_MATCH_VALUE_HI | all |  |
| 0x0000b | 0x00002c | RSCC_PDC_SLAVE_ID_DRV0 | all |  |
| 0x0000d | 0x000034 | RSCC_HIDDEN_TCS_CMD0_ADDR | all |  |
| 0x0000e | 0x000038 | RSCC_HIDDEN_TCS_CMD0_DATA | all |  |
| 0x00082 | 0x000208 | RSCC_TIMESTAMP_UNIT0_TIMESTAMP_L_DRV0 | all |  |
| 0x00083 | 0x00020c | RSCC_TIMESTAMP_UNIT0_TIMESTAMP_H_DRV0 | all |  |
| 0x00089 | 0x000224 | RSCC_TIMESTAMP_UNIT1_EN_DRV0 | all |  |
| 0x0008c | 0x000230 | RSCC_TIMESTAMP_UNIT1_OUTPUT_DRV0 | all |  |
| 0x00100 | 0x000400 | RSCC_OVERRIDE_START_ADDR | all |  |
| 0x00101 | 0x000404 | RSCC_SEQ_BUSY_DRV0 | all |  |
| 0x00154 | 0x000550 | RSCC_SEQ_MEM_0_DRV0_A740 | A7XX |  |
| 0x00180 | 0x000600 | RSCC_SEQ_MEM_0_DRV0 | all |  |
| 0x00346 | 0x000d18 | RSCC_TCS0_DRV0_STATUS | all |  |
| 0x003ee | 0x000fb8 | RSCC_TCS1_DRV0_STATUS | all |  |
| 0x00496 | 0x001258 | RSCC_TCS2_DRV0_STATUS | all |  |
| 0x0053e | 0x0014f8 | RSCC_TCS3_DRV0_STATUS | all |  |
| 0x005e6 | 0x001798 | RSCC_TCS4_DRV0_STATUS | A7XX- |  |
| 0x0068e | 0x001a38 | RSCC_TCS5_DRV0_STATUS | A7XX- |  |
| 0x00736 | 0x001cd8 | RSCC_TCS6_DRV0_STATUS | A7XX- |  |
| 0x007de | 0x001f78 | RSCC_TCS7_DRV0_STATUS | A7XX- |  |
| 0x00886 | 0x002218 | RSCC_TCS8_DRV0_STATUS | A7XX- |  |
| 0x0092e | 0x0024b8 | RSCC_TCS9_DRV0_STATUS | A7XX- |  |

## 4. PDC registers (`gmu_pdc` resource)

Each TCS block holds CONTROL, CMD_ENABLE_BANK, CMD_WAIT_FOR_CMPL_BANK, then commands spaced 4 dwords apart (MSGID, ADDR, DATA, one
dword unused by the host). Command n of TCS t is at CMD0_MSGID + 4n. Only A6xx chips whose PDC is not owned by the AOP program these.

| Offset (dword) | Byte offset | Name | Chips | Fields |
|---|---|---|---|---|
| 0x01140 | 0x004500 | GPU_ENABLE_PDC | all |  |
| 0x01148 | 0x004520 | GPU_SEQ_START_ADDR | all |  |
| 0x01540 | 0x005500 | GPU_TCS0_CONTROL | all |  |
| 0x01541 | 0x005504 | GPU_TCS0_CMD_ENABLE_BANK | all |  |
| 0x01542 | 0x005508 | GPU_TCS0_CMD_WAIT_FOR_CMPL_BANK | all |  |
| 0x01543 | 0x00550c | GPU_TCS0_CMD0_MSGID | all |  |
| 0x01544 | 0x005510 | GPU_TCS0_CMD0_ADDR | all |  |
| 0x01545 | 0x005514 | GPU_TCS0_CMD0_DATA | all |  |
| 0x01572 | 0x0055c8 | GPU_TCS1_CONTROL | all |  |
| 0x01573 | 0x0055cc | GPU_TCS1_CMD_ENABLE_BANK | all |  |
| 0x01574 | 0x0055d0 | GPU_TCS1_CMD_WAIT_FOR_CMPL_BANK | all |  |
| 0x01575 | 0x0055d4 | GPU_TCS1_CMD0_MSGID | all |  |
| 0x01576 | 0x0055d8 | GPU_TCS1_CMD0_ADDR | all |  |
| 0x01577 | 0x0055dc | GPU_TCS1_CMD0_DATA | all |  |
| 0x015a4 | 0x005690 | GPU_TCS2_CONTROL | all |  |
| 0x015a5 | 0x005694 | GPU_TCS2_CMD_ENABLE_BANK | all |  |
| 0x015a6 | 0x005698 | GPU_TCS2_CMD_WAIT_FOR_CMPL_BANK | all |  |
| 0x015a7 | 0x00569c | GPU_TCS2_CMD0_MSGID | all |  |
| 0x015a8 | 0x0056a0 | GPU_TCS2_CMD0_ADDR | all |  |
| 0x015a9 | 0x0056a4 | GPU_TCS2_CMD0_DATA | all |  |
| 0x015d6 | 0x005758 | GPU_TCS3_CONTROL | all |  |
| 0x015d7 | 0x00575c | GPU_TCS3_CMD_ENABLE_BANK | all |  |
| 0x015d8 | 0x005760 | GPU_TCS3_CMD_WAIT_FOR_CMPL_BANK | all |  |
| 0x015d9 | 0x005764 | GPU_TCS3_CMD0_MSGID | all |  |
| 0x015da | 0x005768 | GPU_TCS3_CMD0_ADDR | all |  |
| 0x015db | 0x00576c | GPU_TCS3_CMD0_DATA | all |  |

## 5. PDC sequencer memory (`gmu_pdc_seq` resource)

Sequencer microcode words are written from MEM_0 upward.

| Offset (dword) | Byte offset | Name | Chips | Fields |
|---|---|---|---|---|
| 0x00000 | 0x000000 | MEM_0 | all |  |

## 6. CX_MISC registers (`cx_mem` resource)

| Offset (dword) | Byte offset | Name | Chips | Fields |
|---|---|---|---|---|
| 0x00001 | 0x000004 | SYSTEM_CACHE_CNTL_0 | all |  |
| 0x00002 | 0x000008 | SYSTEM_CACHE_CNTL_1 | all |  |
| 0x00039 | 0x0000e4 | CX_MISC_TCM_RET_CNTL | A7XX- |  |
| 0x00083 | 0x00020c | CX_MISC_GFX_PWR_CLK_STATUS | A8XX- | GX_GDSC_POWER_OFF [3]; GX_CLK_OFF [4] |
| 0x00087 | 0x00021c | CX_MISC_SLICE_ENABLE_FINAL | A8XX |  |
| 0x00400 | 0x001000 | CX_MISC_SW_FUSE_VALUE | A7XX- | FASTBLEND [0]; LPAC [1]; RAYTRACING [2] |
| 0x00405 | 0x001014 | CX_MISC_SW_FUSE_FREQ_LIMIT_STATUS | A8XX- | FINALFREQLIMIT [8:0]; SOFTSKUDISABLED [24] |

## 7. CX debug-bus controller (`cx_dbgc` resource)

Used by the crash dumper to read the CX debug buses; listed for completeness.

| Offset (dword) | Byte offset | Name | Chips | Fields |
|---|---|---|---|---|
| 0x00000 | 0x000000 | CFG_DBGBUS_SEL_A | all | PING_INDEX [7:0]; PING_BLK_SEL [15:8] |
| 0x00001 | 0x000004 | CFG_DBGBUS_SEL_B | all |  |
| 0x00002 | 0x000008 | CFG_DBGBUS_SEL_C | all |  |
| 0x00003 | 0x00000c | CFG_DBGBUS_SEL_D | all |  |
| 0x00004 | 0x000010 | CFG_DBGBUS_CNTLT | all | TRACEEN [5:0]; GRANU [14:12]; SEGT [31:28] |
| 0x00005 | 0x000014 | CFG_DBGBUS_CNTLM | all | ENABLE [27:24] |
| 0x00008 | 0x000020 | CFG_DBGBUS_IVTL_0 | all |  |
| 0x00009 | 0x000024 | CFG_DBGBUS_IVTL_1 | all |  |
| 0x0000a | 0x000028 | CFG_DBGBUS_IVTL_2 | all |  |
| 0x0000b | 0x00002c | CFG_DBGBUS_IVTL_3 | all |  |
| 0x0000c | 0x000030 | CFG_DBGBUS_MASKL_0 | all |  |
| 0x0000d | 0x000034 | CFG_DBGBUS_MASKL_1 | all |  |
| 0x0000e | 0x000038 | CFG_DBGBUS_MASKL_2 | all |  |
| 0x0000f | 0x00003c | CFG_DBGBUS_MASKL_3 | all |  |
| 0x00010 | 0x000040 | CFG_DBGBUS_BYTEL_0 | all | BYTEL0 [3:0]; BYTEL1 [7:4]; BYTEL2 [11:8]; BYTEL3 [15:12]; BYTEL4 [19:16]; BYTEL5 [23:20]; BYTEL6 [27:24]; BYTEL7 [31:28] |
| 0x00011 | 0x000044 | CFG_DBGBUS_BYTEL_1 | all | BYTEL8 [3:0]; BYTEL9 [7:4]; BYTEL10 [11:8]; BYTEL11 [15:12]; BYTEL12 [19:16]; BYTEL13 [23:20]; BYTEL14 [27:24]; BYTEL15 [31:28] |
| 0x0002f | 0x0000bc | CFG_DBGBUS_TRACE_BUF1 | all |  |
| 0x00030 | 0x0000c0 | CFG_DBGBUS_TRACE_BUF2 | all |  |

## 8. GPU registers used by the firmware, power and dump sequences

These live in the GPU register block and are documented in full in [AdrenoA6xx.md](AdrenoA6xx.md),
[AdrenoA7xx.md](AdrenoA7xx.md) and [AdrenoA8xx.md](AdrenoA8xx.md); they are repeated here with every
generation's offset because the sequences in the main document use them.

| Offset (dword) | Byte offset | Name | Chips | Fields |
|---|---|---|---|---|
| 0x0000a | 0x000028 | RBBM_GBIF_HALT | A8XX- |  |
| 0x0000b | 0x00002c | RBBM_GBIF_HALT_ACK | A8XX- |  |
| 0x00012 | 0x000048 | RBBM_STATUS | A8XX- | GPU_BUSY_IGN_AHB [23]; GPU_BUSY_IGN_AHB_CP [22]; SLICE_BUSY_IGN_CP [21]; CP_SLICE_BUSY [20]; UNSLICE_BUSY_IGN_AHB [19]; UNSLICE_BUSY_IGN_AHB_CP [18]; CP_SLICE_RL_BUSY [17]; UNSLICE_TOP_BUSY [14]; UFC_BUSY [13]; HLSQ_BUSY [12]; VSC_BUSY [11]; UCHE_BUSY [10]; VPC_BUSY [9]; PC_BUSY [8]; CMP_BUSY [7]; DCMP_BUSY [6]; VBIF_GX_BUSY [5]; DBGC_PERF_BUSY [4]; GFX_DBGC_BUSY [3]; CP_BUSY [2]; CP_AHB_BUSY_CP_MASTER [1]; CP_AHB_BUSY_CX_MASTER [0] |
| 0x00016 | 0x000058 | RBBM_GBIF_HALT | A6XX-A7XX |  |
| 0x00017 | 0x00005c | RBBM_GBIF_HALT_ACK | A6XX-A7XX |  |
| 0x00018 | 0x000060 | RBBM_GPR0_CNTL | A6XX |  |
| 0x00043 | 0x00010c | RBBM_SW_RESET_CMD | A6XX-A7XX |  |
| 0x0006a | 0x0001a8 | RBBM_INT_0_STATUS | A8XX- | bit layout `A6XX_RBBM_INT_0_MASK` |
| 0x00071 | 0x0001c4 | RBBM_SW_FUSE_INT_STATUS | A8XX- |  |
| 0x00072 | 0x0001c8 | RBBM_SW_FUSE_INT_MASK | A8XX- |  |
| 0x00073 | 0x0001cc | RBBM_SW_RESET_CMD | A8XX- |  |
| 0x0009a | 0x000268 | RBBM_CLOCK_CNTL_GLOBAL | A8XX- |  |
| 0x0009b | 0x00026c | RBBM_CGC_GLOBAL_LOAD_CMD | A8XX- |  |
| 0x0009c | 0x000270 | RBBM_CGC_P2S_TRIG_CMD | A8XX- |  |
| 0x0009d | 0x000274 | RBBM_CGC_P2S_CNTL | A8XX- |  |
| 0x0009f | 0x00027c | RBBM_CGC_P2S_STATUS | A8XX- | TXDONE [0] |
| 0x000ad | 0x0002b4 | RBBM_CLOCK_CNTL_GLOBAL | A7XX |  |
| 0x000ae | 0x0002b8 | RBBM_CLOCK_CNTL | A6XX-A7XX |  |
| 0x0010b | 0x00042c | RBBM_CGC_0_PC | A8XX- |  |
| 0x0011e | 0x000478 | RBBM_CGC_GLOBAL_LOAD_CMD | A7XX |  |
| 0x0011f | 0x00047c | RBBM_CGC_P2S_TRIG_CMD | A7XX |  |
| 0x00120 | 0x000480 | RBBM_CGC_P2S_CNTL | A7XX |  |
| 0x00122 | 0x000488 | RBBM_CGC_P2S_STATUS | A7XX | TXDONE [0] |
| 0x00195 | 0x000654 | RBBM_CGC_0_PC | A7XX |  |
| 0x00201 | 0x000804 | RBBM_INT_0_STATUS | A6XX-A7XX | bit layout `A6XX_RBBM_INT_0_MASK` |
| 0x00210 | 0x000840 | RBBM_STATUS | A6XX-A7XX | GPU_BUSY_IGN_AHB [23]; GPU_BUSY_IGN_AHB_CP [22]; HLSQ_BUSY [21]; VSC_BUSY [20]; TPL1_BUSY [19]; SP_BUSY [18]; UCHE_BUSY [17]; VPC_BUSY [16]; VFD_BUSY [15]; TESS_BUSY [14]; PC_VSD_BUSY [13]; PC_DCALL_BUSY [12]; COM_DCOM_BUSY [11]; LRZ_BUSY [10]; A2D_BUSY [9]; CCU_BUSY [8]; RB_BUSY [7]; RAS_BUSY [6]; TSE_BUSY [5]; VBIF_BUSY [4]; GFX_DBGC_BUSY [3]; CP_BUSY [2]; CP_AHB_BUSY_CP_MASTER [1]; CP_AHB_BUSY_CX_MASTER [0] |
| 0x00213 | 0x00084c | RBBM_STATUS3 | A6XX-A7XX | SMMU_STALLED_ON_FAULT [24] |
| 0x00215 | 0x000854 | RBBM_VBIF_GX_RESET_STATUS | A6XX |  |
| 0x002c0 | 0x000b00 | RBBM_SW_FUSE_INT_STATUS | A7XX |  |
| 0x002c1 | 0x000b04 | RBBM_SW_FUSE_INT_MASK | A7XX |  |
| 0x00808 | 0x002020 | CP_SQE_CNTL | A6XX-A7XX |  |
| 0x00815 | 0x002054 | CP_SQE_CNTL | A8XX- |  |
| 0x00816 | 0x002058 | CP_SQE_INSTR_BASE | A8XX- | 64-bit |
| 0x00818 | 0x002060 | CP_AQE_INSTR_BASE_0 | A8XX- | 64-bit |
| 0x0081a | 0x002068 | CP_AQE_INSTR_BASE_1 | A8XX- | 64-bit |
| 0x0081c | 0x002070 | CP_APERTURE_CNTL_HOST | A8XX- | bit layout `a8xx_aperture_cntl` |
| 0x00830 | 0x0020c0 | CP_SQE_INSTR_BASE | A6XX-A7XX | 64-bit |
| 0x00841 | 0x002104 | CP_CHICKEN_DBG | A6XX-A7XX |  |
| 0x00842 | 0x002108 | CP_CRASH_DUMP_SCRIPT_BASE | A8XX- | 64-bit |
| 0x00844 | 0x002110 | CP_CRASH_DUMP_CNTL | A8XX- |  |
| 0x00845 | 0x002114 | CP_CRASH_DUMP_STATUS | A8XX- |  |
| 0x008c3 | 0x00230c | CP_MEM_POOL_SIZE | A6XX |  |
| 0x00900 | 0x002400 | CP_CRASH_DUMP_SCRIPT_BASE | A6XX-A7XX | 64-bit |
| 0x00902 | 0x002408 | CP_CRASH_DUMP_CNTL | A6XX-A7XX |  |
| 0x00903 | 0x00240c | CP_CRASH_DUMP_STATUS | A6XX-A7XX |  |
| 0x00908 | 0x002420 | CP_SQE_STAT_ADDR | A6XX-A7XX |  |
| 0x00909 | 0x002424 | CP_SQE_STAT_DATA | A6XX-A7XX |  |
| 0x0090c | 0x002430 | CP_ROQ_DBG_ADDR | A6XX-A7XX |  |
| 0x0090d | 0x002434 | CP_ROQ_DBG_DATA | A6XX-A7XX |  |
| 0x0090e | 0x002438 | CP_MEM_POOL_DBG_ADDR | A6XX-A7XX |  |
| 0x0090f | 0x00243c | CP_MEM_POOL_DBG_DATA | A6XX-A7XX |  |
| 0x00910 | 0x002440 | CP_SQE_UCODE_DBG_ADDR | A6XX-A7XX |  |
| 0x00911 | 0x002444 | CP_SQE_UCODE_DBG_DATA | A6XX-A7XX |  |
| 0x00a00 | 0x002800 | CP_APERTURE_CNTL_HOST | A6XX |  |
| 0x00a00 | 0x002800 | CP_APERTURE_CNTL_HOST | A7XX | bit layout `a7xx_aperture_cntl` |
| 0x00a85 | 0x002a14 | CP_BV_SQE_UCODE_DBG_ADDR | A7XX |  |
| 0x00a86 | 0x002a18 | CP_BV_SQE_UCODE_DBG_DATA | A7XX |  |
| 0x00a87 | 0x002a1c | CP_BV_SQE_STAT_ADDR | A7XX |  |
| 0x00a88 | 0x002a20 | CP_BV_SQE_STAT_DATA | A7XX |  |
| 0x00b27 | 0x002c9c | CP_SQE_AC_UCODE_DBG_ADDR | A7XX |  |
| 0x00b28 | 0x002ca0 | CP_SQE_AC_UCODE_DBG_DATA | A7XX |  |
| 0x00b29 | 0x002ca4 | CP_SQE_AC_STAT_ADDR | A7XX |  |
| 0x00b2a | 0x002ca8 | CP_SQE_AC_STAT_DATA | A7XX |  |
| 0x00b70 | 0x002dc0 | CP_AQE_INSTR_BASE_0 | A7XX | 64-bit |
| 0x00b72 | 0x002dc8 | CP_AQE_INSTR_BASE_1 | A7XX | 64-bit |
| 0x00b82 | 0x002e08 | CP_LPAC_SQE_INSTR_BASE | A6XX-A7XX | 64-bit |
| 0x03080 | 0x00c200 | VBIF_XIN_HALT_CTRL0 | A6XX |  |
| 0x03081 | 0x00c204 | VBIF_XIN_HALT_CTRL1 | A6XX |  |
| 0x03c00 | 0x00f000 | GBIF_CX_CONFIG | A6XX- |  |
| 0x03c01 | 0x00f004 | GBIF_SCACHE_CNTL0 | all |  |
| 0x03c02 | 0x00f008 | GBIF_SCACHE_CNTL1 | all |  |
| 0x03c03 | 0x00f00c | GBIF_QSB_SIDE0 | all |  |
| 0x03c04 | 0x00f010 | GBIF_QSB_SIDE1 | all |  |
| 0x03c05 | 0x00f014 | GBIF_QSB_SIDE2 | all |  |
| 0x03c06 | 0x00f018 | GBIF_QSB_SIDE3 | all |  |
| 0x03c45 | 0x00f114 | GBIF_HALT | all |  |
| 0x03c46 | 0x00f118 | GBIF_HALT_ACK | all |  |
| 0x0f400 | 0x03d000 | RBBM_SECVID_TRUST_CNTL | all |  |
| 0x0f800 | 0x03e000 | RBBM_SECVID_TSB_TRUSTED_BASE | all | 64-bit |
| 0x0f802 | 0x03e008 | RBBM_SECVID_TSB_TRUSTED_SIZE | all |  |
| 0x0f803 | 0x03e00c | RBBM_SECVID_TSB_CNTL | all |  |

Not present in the register database under these names: CP_THREAD_CONTROL.
