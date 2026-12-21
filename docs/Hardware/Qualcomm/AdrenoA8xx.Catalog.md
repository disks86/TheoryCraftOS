# Adreno A8xx: per-chip register programming lists

Generated from `drivers/gpu/drm/msm/adreno/a8xx_catalog.c` (Linux 7.4-rc7, commit 21eda3ea) with every register
name resolved to its offset through the register databases of Mesa and Linux. Companion of
[AdrenoA8xx.md](AdrenoA8xx.md), which explains when and how each list is applied. Offsets are in 32-bit words from
the GPU register base. "Pipes" names the pipe aperture(s) through which the value must be written (`NONE` =
aperture cleared, the global copy).

## Which list each chip uses

| Chip ID | Family | CP protect | Non-context registers | Power-up (preemption) list | IFPC list | Dynamic list | GBIF (CX) |
|---|---|---|---|---|---|---|---|
| 0x44050001 | ADRENO_8XX_GEN1 | a830_protect | a830_nonctxt_regs | a830_pwrup_reglist | a830_ifpc_reglist | a830_dyn_pwrup_reglist | a840_gbif |
| 0x44070001 | ADRENO_8XX_GEN2 | x285_protect | x285_nonctxt_regs | a840_pwrup_reglist | a840_ifpc_reglist | x285_dyn_pwrup_reglist | a840_gbif |
| 0x44050a01 | ADRENO_8XX_GEN2 | a840_protect | a840_nonctxt_regs | a840_pwrup_reglist | a840_ifpc_reglist | a840_dyn_pwrup_reglist | a840_gbif |
| 0x44010000 | ADRENO_8XX_GEN1 | a810_protect | a810_nonctxt_regs | a810_pwrup_reglist | a810_ifpc_reglist | a810_dyn_pwrup_reglist | a840_gbif |
| 0x44060000 | ADRENO_8XX_GEN2 | x285_protect | x285_nonctxt_regs | a840_pwrup_reglist | a840_ifpc_reglist | x285_dyn_pwrup_reglist | a840_gbif |
| 0x44041400 | ADRENO_8XX_GEN2 | a850_protect | a845_nonctxt_regs | a850_pwrup_reglist | a850_ifpc_reglist | a850_dyn_pwrup_reglist | a850_gbif |
| 0x44051401 | ADRENO_8XX_GEN2 | a850_protect | a850_nonctxt_regs | a850_pwrup_reglist | a850_ifpc_reglist | a850_dyn_pwrup_reglist | a850_gbif |

## a830_protect

CP protection table (written to `CP_PROTECT_GLOBAL[i]`, 0x00850 + i; hardware has 64 slots).
The last entry is also written to `CP_PROTECT_PIPE[15]` of BR and BV, where its range extends to the end
of the register space.

| Index | Mode | First register | Last register | Count | Encoded value |
|---|---|---|---|---|---|
| 0 | write-protect (reads allowed) | 0x00000 | 0x003a3 | 932 | 0x0e8c0000 |
| 1 | write-protect (reads allowed) | 0x003b4 | 0x0043f | 140 | 0x022c03b4 |
| 2 | read+write protect | 0x00440 | 0x0045f | 32 | 0x807c0440 |
| 3 | write-protect (reads allowed) | 0x00580 | 0x005df | 96 | 0x017c0580 |
| 4 | read+write protect | 0x005e0 | 0x006ff | 288 | 0x847c05e0 |
| 5 | write-protect (reads allowed) | 0x0074a | 0x0074f | 6 | 0x0014074a |
| 6 | write-protect (reads allowed) | 0x00759 | 0x0077f | 39 | 0x00980759 |
| 7 | write-protect (reads allowed) | 0x00789 | 0x00789 | 1 | 0x00000789 |
| 8 | write-protect (reads allowed) | 0x0078c | 0x0079f | 20 | 0x004c078c |
| 9 | read+write protect | 0x00800 | 0x00829 | 42 | 0x80a40800 |
| 10 | read+write protect | 0x00837 | 0x008e6 | 176 | 0x82bc0837 |
| 11 | write-protect (reads allowed) | 0x008e7 | 0x009b0 | 202 | 0x032408e7 |
| 12 | read+write protect | 0x008ec | 0x009af | 196 | 0x830c08ec |
| 13 | read+write protect | 0x009b1 | 0x00c01 | 593 | 0x894009b1 |
| 14 | write-protect (reads allowed) | 0x00ce0 | 0x00ce1 | 2 | 0x00040ce0 |
| 15 | write-protect (reads allowed) | 0x00df0 | 0x00df0 | 1 | 0x00000df0 |
| 16 | read+write protect | 0x00df1 | 0x00df1 | 1 | 0x80000df1 |
| 17 | read+write protect | 0x00e01 | 0x00e01 | 1 | 0x80000e01 |
| 18 | read+write protect | 0x00e03 | 0x02e02 | 8192 | 0xfffc0e03 |
| 19 | read+write protect | 0x03c00 | 0x03cc5 | 198 | 0x83143c00 |
| 20 | write-protect (reads allowed) | 0x03cc6 | 0x05cc5 | 8192 | 0x7ffc3cc6 |
| 21 | read+write protect | 0x08600 | 0x087ff | 512 | 0x87fc8600 |
| 22 | read+write protect | 0x08e00 | 0x08eff | 256 | 0x83fc8e00 |
| 23 | write-protect (reads allowed) | 0x08f00 | 0x08f00 | 1 | 0x00008f00 |
| 24 | read+write protect | 0x08f01 | 0x090bf | 447 | 0x86f88f01 |
| 25 | read+write protect | 0x09600 | 0x097ff | 512 | 0x87fc9600 |
| 26 | write-protect (reads allowed) | 0x0981a | 0x09aff | 742 | 0x0b94981a |
| 27 | read+write protect | 0x09e00 | 0x09fff | 512 | 0x87fc9e00 |
| 28 | read+write protect | 0x0a600 | 0x0a7ff | 512 | 0x87fca600 |
| 29 | read+write protect | 0x0ae00 | 0x0ae00 | 1 | 0x8000ae00 |
| 30 | read+write protect | 0x0ae02 | 0x0ae06 | 5 | 0x8010ae02 |
| 31 | read+write protect | 0x0ae08 | 0x0ae0e | 7 | 0x8018ae08 |
| 32 | read+write protect | 0x0ae10 | 0x0b17f | 880 | 0x8dbcae10 |
| 33 | read+write protect | 0x0b600 | 0x0d5ff | 8192 | 0xfffcb600 |
| 34 | read+write protect | 0x0dc00 | 0x0fbff | 8192 | 0xfffcdc00 |
| 35 | write-protect (reads allowed) | 0x0fc00 | 0x11bff | 8192 | 0x7ffcfc00 |
| 36 | read+write protect | 0x18400 | 0x1843f | 64 | 0x80fd8400 |
| 37 | write-protect (reads allowed) | 0x18440 | 0x1857f | 320 | 0x04fd8440 |
| 38 | read+write protect | 0x18580 | 0x1a57f | 8192 | 0xfffd8580 |
| 39 | read+write protect | 0x1b400 | 0x1d3ff | 8192 | 0xfffdb400 |
| 40 | read+write protect | 0x1f400 | 0x1f877 | 1144 | 0x91ddf400 |
| 41 | write-protect (reads allowed) | 0x1f878 | 0x1ffff | 1928 | 0x1e1df878 |
| 42 | read+write protect | 0x1f930 | 0x1fc59 | 810 | 0x8ca5f930 |
| 43 | read+write protect | 0x20000 | 0x21fff | 8192 | 0xfffe0000 |
| 44 | read+write protect | 0x27800 | 0x2787f | 128 | 0x81fe7800 |
| 45 | write-protect (reads allowed) | 0x27880 | 0x27c01 | 898 | 0x0e067880 |
| 46 | read+write protect | 0x27882 | 0x27883 | 2 | 0x80067882 |
| 47 | read+write protect | 0x27c02 | 0x27c02 | 1 | 0x80027c02 |

## a830_nonctxt_regs

Non-context registers written once at hardware init, through each listed pipe aperture.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00000800 | BR+BV |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BR+BV |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BR+BV |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BR+BV |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BR+BV |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BR+BV |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00400000 | BR+BV |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BR+BV |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 0x00002200 | BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x0c000000 | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae08 | SP_CHICKEN_BITS_1 | 0x44000000 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c00000 | NONE |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10000000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x06000724 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x00080000 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x00e16 | UCHE_HW_DBG_CNTL | 0x00000100 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BR+BV |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BR+BV |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BR+BV |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BR+BV |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00100020 | BR+BV |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BR+BV |
| 0x00df0 | VSC_KMD_DBG_ECO_CNTL | 0x00000800 | NONE |

## a830_pwrup_reglist

IFPC + preemption static list (second part of the power-up buffer, after the IFPC list): stored as
(offset, value) pairs read after init; the CP restores them after IFPC and after a preemption.

| # | Offset | Register |
|---|---|---|
| 0 | 0x00e01 | UCHE_MODE_CNTL |
| 1 | 0x00e10 | UCHE_VARB_IDLE_TIMEOUT |
| 2 | 0x00e12 | UCHE_GBIF_GX_CONFIG |
| 3 | 0x00e04 | UCHE_CACHE_WAYS |
| 4 | 0x00f01 | UCHE_CCHE_MODE_CNTL |
| 5 | 0x00f02 | UCHE_CCHE_CACHE_WAYS |
| 6 | 0x00f08 | UCHE_CCHE_GC_GMEM_RANGE_MIN |
| 7 | 0x00f09 | UCHE_CCHE_GC_GMEM_RANGE_MIN (high word) |
| 8 | 0x00f0a | UCHE_CCHE_LPAC_GMEM_RANGE_MIN |
| 9 | 0x00f0b | UCHE_CCHE_LPAC_GMEM_RANGE_MIN (high word) |
| 10 | 0x00f06 | UCHE_CCHE_TRAP_BASE |
| 11 | 0x00f07 | UCHE_CCHE_TRAP_BASE (high word) |
| 12 | 0x00f04 | UCHE_CCHE_WRITE_THRU_BASE |
| 13 | 0x00f05 | UCHE_CCHE_WRITE_THRU_BASE (high word) |
| 14 | 0x00e16 | UCHE_HW_DBG_CNTL |
| 15 | 0x00e06 | UCHE_WRITE_THRU_BASE |
| 16 | 0x00e07 | UCHE_WRITE_THRU_BASE (high word) |
| 17 | 0x00e08 | UCHE_TRAP_BASE |
| 18 | 0x00e09 | UCHE_TRAP_BASE (high word) |
| 19 | 0x00e11 | UCHE_CLIENT_PF |
| 20 | 0x00df0 | VSC_KMD_DBG_ECO_CNTL |
| 21 | 0x08f00 | RB_CMP_NC_MODE_CNTL |
| 22 | 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP |
| 23 | 0x0ae10 | SP_HLSQ_GC_GMEM_RANGE_MIN |
| 24 | 0x0ae11 | SP_HLSQ_GC_GMEM_RANGE_MIN (high word) |
| 25 | 0x0ae6d | SP_READ_SEL |
| 26 | 0x0b604 | TPL1_NC_MODE_CNTL |
| 27 | 0x0b600 | TPL1_DBG_ECO_CNTL |
| 28 | 0x0b602 | TPL1_DBG_ECO_CNTL1 |
| 29-48 | 0x0b606-0x0b619 | TPL1_BICUBIC_WEIGHTS_TABLE[0..19] |

## a830_ifpc_reglist

IFPC-only static list (first part of the power-up buffer): the driver reads each register after init
and stores (offset, value) pairs; the CP restores them when the GPU leaves IFPC.

| # | Offset | Register |
|---|---|---|
| 0 | 0x00440 | RBBM_NC_MODE_CNTL |
| 1 | 0x0058f | RBBM_SLICE_INTERFACE_HANG_INT_CNTL |
| 2 | 0x005ec | RBBM_SLICE_NC_MODE_CNTL |
| 3 | 0x0ae02 | SP_NC_MODE_CNTL |
| 4 | 0x0ae12 | SP_HLSQ_LPAC_GMEM_RANGE_MIN |
| 5 | 0x0ae13 | SP_HLSQ_LPAC_GMEM_RANGE_MIN (high word) |
| 6 | 0x0ae08 | SP_CHICKEN_BITS_1 |
| 7 | 0x0ae09 | SP_CHICKEN_BITS_2 |
| 8 | 0x0ae0a | SP_CHICKEN_BITS_3 |
| 9 | 0x0ae0f | SP_PERFCTR_SHADER_MASK |
| 10 | 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL |
| 11 | 0x008b6 | CP_INTERRUPT_STATUS_MASK_GLOBAL |
| 12 | 0x00460 | RBBM_PERFCTR_CNTL |
| 13-76 | 0x00850-0x0088f | CP_PROTECT_GLOBAL[0..63] |

## a830_dyn_pwrup_reglist

Dynamic list (third part of the power-up buffer): for each pipe from BR to DDE_BV and each entry whose
pipe set holds that pipe, the driver stores a triplet (PIPEID << 12, offset, value read through that pipe
aperture on the first enabled slice). Perf-counter select registers programmed later are appended as more
triplets.

| Offset | Register | Pipes |
|---|---|---|
| 0x008b4 | CP_HW_FAULT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV |
| 0x008b8 | CP_INTERRUPT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV |
| 0x0084e | CP_PROTECT_CNTL_PIPE | BR+BV+LPAC |
| 0x008af | CP_PROTECT_PIPE[15] | BR+BV+LPAC |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | BV+BR |
| 0x08700 | GRAS_NC_MODE_CNTL | BV+BR |
| 0x08702 | GRAS_DBG_ECO_CNTL | BV+BR |
| 0x08e07 | RB_CCU_CNTL | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | BR |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | BR |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE | BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | BR+BV |
| 0x09e0d | PC_VIS_STREAM_CNTL | BR+BV |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | BR+BV |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BV+BR |
| 0x0a600 | VFD_DBG_ECO_CNTL | BR+BV |

## a840_gbif

GBIF (CX side) registers written before the GMU is started.

| Offset | Register | Value |
|---|---|---|
| 0x03c03 | GBIF_QSB_SIDE0 | 0x00071e20 |
| 0x03c04 | GBIF_QSB_SIDE1 | 0x00071e20 |
| 0x03c05 | GBIF_QSB_SIDE2 | 0x00071e20 |
| 0x03c06 | GBIF_QSB_SIDE3 | 0x00071e20 |
| 0x03c00 | GBIF_CX_CONFIG | 0x20023000 |

## x285_protect

CP protection table (written to `CP_PROTECT_GLOBAL[i]`, 0x00850 + i; hardware has 15 slots).
The last entry is also written to `CP_PROTECT_PIPE[15]` of BR and BV, where its range extends to the end
of the register space.

| Index | Mode | First register | Last register | Count | Encoded value |
|---|---|---|---|---|---|
| 0 | write-protect (reads allowed) | 0x00008 | 0x003a3 | 924 | 0x0e6c0008 |
| 1 | write-protect (reads allowed) | 0x003b4 | 0x0043f | 140 | 0x022c03b4 |
| 2 | read+write protect | 0x00440 | 0x0045f | 32 | 0x807c0440 |
| 3 | write-protect (reads allowed) | 0x00580 | 0x005df | 96 | 0x017c0580 |
| 4 | read+write protect | 0x005e0 | 0x006ff | 288 | 0x847c05e0 |
| 5 | write-protect (reads allowed) | 0x0074a | 0x0074f | 6 | 0x0014074a |
| 6 | write-protect (reads allowed) | 0x00759 | 0x0077f | 39 | 0x00980759 |
| 7 | write-protect (reads allowed) | 0x00789 | 0x00789 | 1 | 0x00000789 |
| 8 | write-protect (reads allowed) | 0x0078c | 0x0079f | 20 | 0x004c078c |
| 9 | read+write protect | 0x00800 | 0x00829 | 42 | 0x80a40800 |
| 10 | read+write protect | 0x0082c | 0x0082c | 1 | 0x8000082c |
| 11 | read+write protect | 0x00837 | 0x008e6 | 176 | 0x82bc0837 |
| 12 | write-protect (reads allowed) | 0x008e7 | 0x009b0 | 202 | 0x032408e7 |
| 13 | read+write protect | 0x008ec | 0x009af | 196 | 0x830c08ec |
| 14 | read+write protect | 0x009b1 | 0x00c01 | 593 | 0x894009b1 |
| 15 | write-protect (reads allowed) | 0x00ce0 | 0x00ce1 | 2 | 0x00040ce0 |
| 16 | write-protect (reads allowed) | 0x00df0 | 0x00df0 | 1 | 0x00000df0 |
| 17 | read+write protect | 0x00df1 | 0x00df1 | 1 | 0x80000df1 |
| 18 | read+write protect | 0x00e01 | 0x00e01 | 1 | 0x80000e01 |
| 19 | read+write protect | 0x00e03 | 0x02e02 | 8192 | 0xfffc0e03 |
| 20 | read+write protect | 0x03c00 | 0x03cc5 | 198 | 0x83143c00 |
| 21 | write-protect (reads allowed) | 0x03cc6 | 0x03cff | 58 | 0x00e43cc6 |
| 22 | read+write protect | 0x03d00 | 0x05cff | 8192 | 0xfffc3d00 |
| 23 | read+write protect | 0x08600 | 0x087ff | 512 | 0x87fc8600 |
| 24 | read+write protect | 0x08e00 | 0x08eff | 256 | 0x83fc8e00 |
| 25 | write-protect (reads allowed) | 0x08f00 | 0x08f00 | 1 | 0x00008f00 |
| 26 | read+write protect | 0x08f01 | 0x090bf | 447 | 0x86f88f01 |
| 27 | read+write protect | 0x09600 | 0x097ff | 512 | 0x87fc9600 |
| 28 | write-protect (reads allowed) | 0x0981a | 0x09aff | 742 | 0x0b94981a |
| 29 | read+write protect | 0x09e00 | 0x09fff | 512 | 0x87fc9e00 |
| 30 | read+write protect | 0x0a600 | 0x0a7ff | 512 | 0x87fca600 |
| 31 | read+write protect | 0x0a82e | 0x0a82e | 1 | 0x8000a82e |
| 32 | read+write protect | 0x0ae00 | 0x0ae06 | 7 | 0x8018ae00 |
| 33 | read+write protect | 0x0ae08 | 0x0ae0e | 7 | 0x8018ae08 |
| 34 | read+write protect | 0x0ae10 | 0x0aecf | 192 | 0x82fcae10 |
| 35 | write-protect (reads allowed) | 0x0aed0 | 0x0aeff | 48 | 0x00bcaed0 |
| 36 | read+write protect | 0x0af00 | 0x0b17f | 640 | 0x89fcaf00 |
| 37 | read+write protect | 0x0b600 | 0x0d5ff | 8192 | 0xfffcb600 |
| 38 | read+write protect | 0x0dc00 | 0x0fbff | 8192 | 0xfffcdc00 |
| 39 | write-protect (reads allowed) | 0x0fc00 | 0x11bff | 8192 | 0x7ffcfc00 |
| 40 | read+write protect | 0x18400 | 0x1843f | 64 | 0x80fd8400 |
| 41 | write-protect (reads allowed) | 0x18440 | 0x1857f | 320 | 0x04fd8440 |
| 42 | read+write protect | 0x18580 | 0x1a57f | 8192 | 0xfffd8580 |
| 43 | read+write protect | 0x1b400 | 0x1d3ff | 8192 | 0xfffdb400 |
| 44 | read+write protect | 0x1f400 | 0x1f877 | 1144 | 0x91ddf400 |
| 45 | write-protect (reads allowed) | 0x1f878 | 0x1fd7f | 1288 | 0x141df878 |
| 46 | read+write protect | 0x1f930 | 0x1fc59 | 810 | 0x8ca5f930 |
| 47 | read+write protect | 0x1fd80 | 0x21d7f | 8192 | 0xfffdfd80 |
| 48 | read+write protect | 0x27800 | 0x2787f | 128 | 0x81fe7800 |
| 49 | write-protect (reads allowed) | 0x27880 | 0x27c05 | 902 | 0x0e167880 |
| 50 | read+write protect | 0x27882 | 0x2788c | 11 | 0x802a7882 |
| 51 | read+write protect | 0x27c06 | 0x27c06 | 1 | 0x80027c06 |

## x285_nonctxt_regs

Non-context registers written once at hardware init, through each listed pipe aperture.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00000800 | BV+BR |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | 0x00200000 | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BV+BR |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BV+BR |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00500000 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BV+BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x15000000 | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x0002f | RBBM_INTERFACE_HANG_INT_CNTL | 0x0fffffff | NONE |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00820800 | NONE |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae74 | SP_HLSQ_DBG_ECO_CNTL_2 | 0x80000000 | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0ae6d | SP_READ_SEL | 0x0001ff00 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10000000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x06000720 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x80080000 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BV+BR |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00000020 | BV+BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BV+BR |

## a840_pwrup_reglist

IFPC + preemption static list (second part of the power-up buffer, after the IFPC list): stored as
(offset, value) pairs read after init; the CP restores them after IFPC and after a preemption.

| # | Offset | Register |
|---|---|---|
| 0 | 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP |
| 1 | 0x0ae6d | SP_READ_SEL |
| 2 | 0x00e01 | UCHE_MODE_CNTL |
| 3 | 0x00e10 | UCHE_VARB_IDLE_TIMEOUT |
| 4 | 0x00e12 | UCHE_GBIF_GX_CONFIG |
| 5 | 0x00f01 | UCHE_CCHE_MODE_CNTL |
| 6 | 0x00f02 | UCHE_CCHE_CACHE_WAYS |
| 7 | 0x00e04 | UCHE_CACHE_WAYS |
| 8 | 0x00f08 | UCHE_CCHE_GC_GMEM_RANGE_MIN |
| 9 | 0x00f09 | UCHE_CCHE_GC_GMEM_RANGE_MIN (high word) |
| 10 | 0x00f0a | UCHE_CCHE_LPAC_GMEM_RANGE_MIN |
| 11 | 0x00f0b | UCHE_CCHE_LPAC_GMEM_RANGE_MIN (high word) |
| 12 | 0x00f06 | UCHE_CCHE_TRAP_BASE |
| 13 | 0x00f07 | UCHE_CCHE_TRAP_BASE (high word) |
| 14 | 0x00f04 | UCHE_CCHE_WRITE_THRU_BASE |
| 15 | 0x00f05 | UCHE_CCHE_WRITE_THRU_BASE (high word) |
| 16 | 0x00e16 | UCHE_HW_DBG_CNTL |
| 17 | 0x00e06 | UCHE_WRITE_THRU_BASE |
| 18 | 0x00e07 | UCHE_WRITE_THRU_BASE (high word) |
| 19 | 0x00e08 | UCHE_TRAP_BASE |
| 20 | 0x00e09 | UCHE_TRAP_BASE (high word) |
| 21 | 0x00e11 | UCHE_CLIENT_PF |
| 22 | 0x08f00 | RB_CMP_NC_MODE_CNTL |
| 23 | 0x0ae10 | SP_HLSQ_GC_GMEM_RANGE_MIN |
| 24 | 0x0ae11 | SP_HLSQ_GC_GMEM_RANGE_MIN (high word) |
| 25 | 0x0b604 | TPL1_NC_MODE_CNTL |
| 26 | 0x0b600 | TPL1_DBG_ECO_CNTL |
| 27 | 0x0b602 | TPL1_DBG_ECO_CNTL1 |
| 28-47 | 0x0b606-0x0b619 | TPL1_BICUBIC_WEIGHTS_TABLE[0..19] |

## a840_ifpc_reglist

IFPC-only static list (first part of the power-up buffer): the driver reads each register after init
and stores (offset, value) pairs; the CP restores them when the GPU leaves IFPC.

| # | Offset | Register |
|---|---|---|
| 0 | 0x00440 | RBBM_NC_MODE_CNTL |
| 1 | 0x005ec | RBBM_SLICE_NC_MODE_CNTL |
| 2 | 0x0ae02 | SP_NC_MODE_CNTL |
| 3 | 0x0ae03 | SP_CHICKEN_BITS |
| 4 | 0x0ae05 | SP_SS_CHICKEN_BITS_0 |
| 5 | 0x0ae08 | SP_CHICKEN_BITS_1 |
| 6 | 0x0ae09 | SP_CHICKEN_BITS_2 |
| 7 | 0x0ae0a | SP_CHICKEN_BITS_3 |
| 8 | 0x0ae0b | SP_CHICKEN_BITS_4 |
| 9 | 0x0ae0f | SP_PERFCTR_SHADER_MASK |
| 10 | 0x00500 | RBBM_SLICE_PERFCTR_CNTL |
| 11 | 0x0058f | RBBM_SLICE_INTERFACE_HANG_INT_CNTL |
| 12 | 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL |
| 13 | 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 |
| 14 | 0x0ae74 | SP_HLSQ_DBG_ECO_CNTL_2 |
| 15 | 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 |
| 16 | 0x0ae12 | SP_HLSQ_LPAC_GMEM_RANGE_MIN |
| 17 | 0x0ae13 | SP_HLSQ_LPAC_GMEM_RANGE_MIN (high word) |
| 18 | 0x008b6 | CP_INTERRUPT_STATUS_MASK_GLOBAL |
| 19 | 0x00460 | RBBM_PERFCTR_CNTL |
| 20-83 | 0x00850-0x0088f | CP_PROTECT_GLOBAL[0..63] |

## x285_dyn_pwrup_reglist

Dynamic list (third part of the power-up buffer): for each pipe from BR to DDE_BV and each entry whose
pipe set holds that pipe, the driver stores a triplet (PIPEID << 12, offset, value read through that pipe
aperture on the first enabled slice). Perf-counter select registers programmed later are appended as more
triplets.

| Offset | Register | Pipes |
|---|---|---|
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | BV+BR |
| 0x08700 | GRAS_NC_MODE_CNTL | BV+BR |
| 0x08702 | GRAS_DBG_ECO_CNTL | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | BV+BR |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | BV+BR |
| 0x09e0d | PC_VIS_STREAM_CNTL | BV+BR |
| 0x08e07 | RB_CCU_CNTL | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | BR |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR |
| 0x08e01 | RB_RBP_CNTL | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR |
| 0x0a600 | VFD_DBG_ECO_CNTL | BV+BR |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BV+BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BV+BR |
| 0x008b4 | CP_HW_FAULT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV |
| 0x008b8 | CP_INTERRUPT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV |
| 0x0084e | CP_PROTECT_CNTL_PIPE | BR+BV+LPAC |
| 0x008af | CP_PROTECT_PIPE[15] | BR+BV+LPAC |
| 0x08e09 | RB_GC_GMEM_PROTECT | BR |
| 0x08e0a | RB_LPAC_GMEM_PROTECT | BR |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE | BR |

## a840_protect

CP protection table (written to `CP_PROTECT_GLOBAL[i]`, 0x00850 + i; hardware has 15 slots).
The last entry is also written to `CP_PROTECT_PIPE[15]` of BR and BV, where its range extends to the end
of the register space.

| Index | Mode | First register | Last register | Count | Encoded value |
|---|---|---|---|---|---|
| 0 | write-protect (reads allowed) | 0x00008 | 0x003a3 | 924 | 0x0e6c0008 |
| 1 | write-protect (reads allowed) | 0x003b4 | 0x0043f | 140 | 0x022c03b4 |
| 2 | read+write protect | 0x00440 | 0x0045f | 32 | 0x807c0440 |
| 3 | write-protect (reads allowed) | 0x00580 | 0x005df | 96 | 0x017c0580 |
| 4 | read+write protect | 0x005e0 | 0x006ff | 288 | 0x847c05e0 |
| 5 | write-protect (reads allowed) | 0x0074a | 0x0074f | 6 | 0x0014074a |
| 6 | write-protect (reads allowed) | 0x00759 | 0x00774 | 28 | 0x006c0759 |
| 7 | read+write protect | 0x00775 | 0x0077f | 11 | 0x80280775 |
| 8 | write-protect (reads allowed) | 0x00789 | 0x00789 | 1 | 0x00000789 |
| 9 | write-protect (reads allowed) | 0x0078c | 0x0079f | 20 | 0x004c078c |
| 10 | read+write protect | 0x00800 | 0x00829 | 42 | 0x80a40800 |
| 11 | read+write protect | 0x00837 | 0x008e6 | 176 | 0x82bc0837 |
| 12 | write-protect (reads allowed) | 0x008e7 | 0x009b0 | 202 | 0x032408e7 |
| 13 | read+write protect | 0x008ec | 0x009af | 196 | 0x830c08ec |
| 14 | read+write protect | 0x009b1 | 0x00c01 | 593 | 0x894009b1 |
| 15 | read+write protect | 0x00c07 | 0x00c0f | 9 | 0x80200c07 |
| 16 | write-protect (reads allowed) | 0x00ce0 | 0x00ce1 | 2 | 0x00040ce0 |
| 17 | write-protect (reads allowed) | 0x00df0 | 0x00df0 | 1 | 0x00000df0 |
| 18 | read+write protect | 0x00df1 | 0x00df1 | 1 | 0x80000df1 |
| 19 | read+write protect | 0x00e01 | 0x00e01 | 1 | 0x80000e01 |
| 20 | read+write protect | 0x00e03 | 0x02e02 | 8192 | 0xfffc0e03 |
| 21 | read+write protect | 0x03c00 | 0x03cc5 | 198 | 0x83143c00 |
| 22 | write-protect (reads allowed) | 0x03cc6 | 0x03cff | 58 | 0x00e43cc6 |
| 23 | read+write protect | 0x03d00 | 0x05cff | 8192 | 0xfffc3d00 |
| 24 | read+write protect | 0x08600 | 0x087ff | 512 | 0x87fc8600 |
| 25 | read+write protect | 0x08e00 | 0x08eff | 256 | 0x83fc8e00 |
| 26 | write-protect (reads allowed) | 0x08f00 | 0x08f00 | 1 | 0x00008f00 |
| 27 | read+write protect | 0x08f01 | 0x090bf | 447 | 0x86f88f01 |
| 28 | read+write protect | 0x09600 | 0x097ff | 512 | 0x87fc9600 |
| 29 | write-protect (reads allowed) | 0x0981a | 0x09aff | 742 | 0x0b94981a |
| 30 | read+write protect | 0x09e00 | 0x09fff | 512 | 0x87fc9e00 |
| 31 | read+write protect | 0x0a600 | 0x0a7ff | 512 | 0x87fca600 |
| 32 | read+write protect | 0x0a82e | 0x0a82e | 1 | 0x8000a82e |
| 33 | read+write protect | 0x0ae00 | 0x0ae00 | 1 | 0x8000ae00 |
| 34 | read+write protect | 0x0ae02 | 0x0ae06 | 5 | 0x8010ae02 |
| 35 | read+write protect | 0x0ae08 | 0x0ae0e | 7 | 0x8018ae08 |
| 36 | read+write protect | 0x0ae10 | 0x0aecf | 192 | 0x82fcae10 |
| 37 | write-protect (reads allowed) | 0x0aed0 | 0x0aeff | 48 | 0x00bcaed0 |
| 38 | read+write protect | 0x0af00 | 0x0b17f | 640 | 0x89fcaf00 |
| 39 | read+write protect | 0x0b600 | 0x0d5ff | 8192 | 0xfffcb600 |
| 40 | read+write protect | 0x0dc00 | 0x0fbff | 8192 | 0xfffcdc00 |
| 41 | write-protect (reads allowed) | 0x0fc00 | 0x11bff | 8192 | 0x7ffcfc00 |
| 42 | read+write protect | 0x18400 | 0x1843f | 64 | 0x80fd8400 |
| 43 | write-protect (reads allowed) | 0x18440 | 0x1857f | 320 | 0x04fd8440 |
| 44 | read+write protect | 0x18580 | 0x1a57f | 8192 | 0xfffd8580 |
| 45 | read+write protect | 0x1b400 | 0x1d3ff | 8192 | 0xfffdb400 |
| 46 | read+write protect | 0x1f400 | 0x1f877 | 1144 | 0x91ddf400 |
| 47 | write-protect (reads allowed) | 0x1f878 | 0x1fd7f | 1288 | 0x141df878 |
| 48 | read+write protect | 0x1f930 | 0x1fc59 | 810 | 0x8ca5f930 |
| 49 | read+write protect | 0x1fd80 | 0x21d7f | 8192 | 0xfffdfd80 |
| 50 | read+write protect | 0x27800 | 0x2787f | 128 | 0x81fe7800 |
| 51 | write-protect (reads allowed) | 0x27880 | 0x27c05 | 902 | 0x0e167880 |
| 52 | read+write protect | 0x27882 | 0x2788b | 10 | 0x80267882 |
| 53 | read+write protect | 0x27c06 | 0x27c06 | 1 | 0x80027c06 |

## a840_nonctxt_regs

Non-context registers written once at hardware init, through each listed pipe aperture.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00000800 | BV+BR |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | 0x00200000 | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BV+BR |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BV+BR |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00500000 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BV+BR |
| 0x08e01 | RB_RBP_CNTL | 0x00000020 | BV+BR |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 0x00002200 | BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x12000000 | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x0007d | RBBM_POWER_UP_RESET_SW_OVERRIDE | 0x70809060 | NONE |
| 0x0007e | RBBM_POWER_UP_RESET_SW_BV_OVERRIDE | 0x30000000 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x0002f | RBBM_INTERFACE_HANG_INT_CNTL | 0x0fffffff | NONE |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae03 | SP_CHICKEN_BITS | 0x05000000 | NONE |
| 0x0ae05 | SP_SS_CHICKEN_BITS_0 | 0x00000008 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c21800 | NONE |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae0b | SP_CHICKEN_BITS_4 | 0x00000002 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | 0x00004000 | NONE |
| 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 | 0x00020000 | NONE |
| 0x0ae74 | SP_HLSQ_DBG_ECO_CNTL_2 | 0x01000000 | NONE |
| 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 | 0x00000080 | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0ae6d | SP_READ_SEL | 0x0001ff00 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10100000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x06000720 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x80080000 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BV+BR |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00000020 | BV+BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BV+BR |

## a840_dyn_pwrup_reglist

Dynamic list (third part of the power-up buffer): for each pipe from BR to DDE_BV and each entry whose
pipe set holds that pipe, the driver stores a triplet (PIPEID << 12, offset, value read through that pipe
aperture on the first enabled slice). Perf-counter select registers programmed later are appended as more
triplets.

| Offset | Register | Pipes |
|---|---|---|
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | BV+BR |
| 0x08700 | GRAS_NC_MODE_CNTL | BV+BR |
| 0x08702 | GRAS_DBG_ECO_CNTL | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | BV+BR |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | BV+BR |
| 0x09e0d | PC_VIS_STREAM_CNTL | BV+BR |
| 0x08e07 | RB_CCU_CNTL | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | BR |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR |
| 0x08e01 | RB_RBP_CNTL | BV+BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR |
| 0x08e04 | RB_DBG_ECO_CNTL | BV+BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR |
| 0x0a600 | VFD_DBG_ECO_CNTL | BV+BR |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BV+BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BV+BR |
| 0x008b4 | CP_HW_FAULT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV |
| 0x008b8 | CP_INTERRUPT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV |
| 0x0084e | CP_PROTECT_CNTL_PIPE | BR+BV+LPAC |
| 0x008af | CP_PROTECT_PIPE[15] | BR+BV+LPAC |
| 0x08e09 | RB_GC_GMEM_PROTECT | BR |
| 0x08e0a | RB_LPAC_GMEM_PROTECT | BR |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE | BR |

## a810_protect

CP protection table (written to `CP_PROTECT_GLOBAL[i]`, 0x00850 + i; hardware has 64 slots).
The last entry is also written to `CP_PROTECT_PIPE[15]` of BR and BV, where its range extends to the end
of the register space.

| Index | Mode | First register | Last register | Count | Encoded value |
|---|---|---|---|---|---|
| 0 | write-protect (reads allowed) | 0x00000 | 0x003a3 | 932 | 0x0e8c0000 |
| 1 | write-protect (reads allowed) | 0x003b4 | 0x0043f | 140 | 0x022c03b4 |
| 2 | read+write protect | 0x00440 | 0x0045f | 32 | 0x807c0440 |
| 3 | write-protect (reads allowed) | 0x00580 | 0x005df | 96 | 0x017c0580 |
| 4 | read+write protect | 0x005e0 | 0x006ff | 288 | 0x847c05e0 |
| 5 | write-protect (reads allowed) | 0x0074a | 0x0074f | 6 | 0x0014074a |
| 6 | write-protect (reads allowed) | 0x00759 | 0x0077f | 39 | 0x00980759 |
| 7 | write-protect (reads allowed) | 0x00789 | 0x00789 | 1 | 0x00000789 |
| 8 | write-protect (reads allowed) | 0x0078c | 0x0079f | 20 | 0x004c078c |
| 9 | read+write protect | 0x00800 | 0x00829 | 42 | 0x80a40800 |
| 10 | read+write protect | 0x00837 | 0x008e6 | 176 | 0x82bc0837 |
| 11 | write-protect (reads allowed) | 0x008e7 | 0x009b0 | 202 | 0x032408e7 |
| 12 | read+write protect | 0x008ec | 0x009af | 196 | 0x830c08ec |
| 13 | read+write protect | 0x009b1 | 0x00c01 | 593 | 0x894009b1 |
| 14 | write-protect (reads allowed) | 0x00ce0 | 0x00ce1 | 2 | 0x00040ce0 |
| 15 | write-protect (reads allowed) | 0x00df0 | 0x00df0 | 1 | 0x00000df0 |
| 16 | read+write protect | 0x00df1 | 0x00df1 | 1 | 0x80000df1 |
| 17 | read+write protect | 0x00e01 | 0x00e01 | 1 | 0x80000e01 |
| 18 | read+write protect | 0x00e03 | 0x02e02 | 8192 | 0xfffc0e03 |
| 19 | read+write protect | 0x03c00 | 0x03cc5 | 198 | 0x83143c00 |
| 20 | write-protect (reads allowed) | 0x03cc6 | 0x05cc5 | 8192 | 0x7ffc3cc6 |
| 21 | read+write protect | 0x08600 | 0x087ff | 512 | 0x87fc8600 |
| 22 | read+write protect | 0x08e00 | 0x08eff | 256 | 0x83fc8e00 |
| 23 | write-protect (reads allowed) | 0x08f00 | 0x08f00 | 1 | 0x00008f00 |
| 24 | read+write protect | 0x08f01 | 0x090bf | 447 | 0x86f88f01 |
| 25 | read+write protect | 0x09600 | 0x097ff | 512 | 0x87fc9600 |
| 26 | write-protect (reads allowed) | 0x0981a | 0x09aff | 742 | 0x0b94981a |
| 27 | read+write protect | 0x09e00 | 0x09fff | 512 | 0x87fc9e00 |
| 28 | read+write protect | 0x0a600 | 0x0a7ff | 512 | 0x87fca600 |
| 29 | read+write protect | 0x0ae00 | 0x0ae06 | 7 | 0x8018ae00 |
| 30 | read+write protect | 0x0ae08 | 0x0ae0e | 7 | 0x8018ae08 |
| 31 | read+write protect | 0x0ae10 | 0x0b17f | 880 | 0x8dbcae10 |
| 32 | read+write protect | 0x0b600 | 0x0d5ff | 8192 | 0xfffcb600 |
| 33 | read+write protect | 0x0dc00 | 0x0fbff | 8192 | 0xfffcdc00 |
| 34 | write-protect (reads allowed) | 0x0fc00 | 0x11bff | 8192 | 0x7ffcfc00 |
| 35 | read+write protect | 0x18400 | 0x1843f | 64 | 0x80fd8400 |
| 36 | write-protect (reads allowed) | 0x18440 | 0x1857f | 320 | 0x04fd8440 |
| 37 | read+write protect | 0x18580 | 0x1a57f | 8192 | 0xfffd8580 |
| 38 | read+write protect | 0x1b400 | 0x1d3ff | 8192 | 0xfffdb400 |
| 39 | read+write protect | 0x1f400 | 0x1f877 | 1144 | 0x91ddf400 |
| 40 | write-protect (reads allowed) | 0x1f878 | 0x1ffff | 1928 | 0x1e1df878 |
| 41 | read+write protect | 0x1f930 | 0x1fc59 | 810 | 0x8ca5f930 |
| 42 | read+write protect | 0x20000 | 0x21fff | 8192 | 0xfffe0000 |
| 43 | read+write protect | 0x27800 | 0x2787f | 128 | 0x81fe7800 |
| 44 | write-protect (reads allowed) | 0x27880 | 0x27c01 | 898 | 0x0e067880 |
| 45 | read+write protect | 0x27882 | 0x27883 | 2 | 0x80067882 |
| 46 | read+write protect | 0x27c02 | 0x27c02 | 1 | 0x80027c02 |

## a810_nonctxt_regs

Non-context registers written once at hardware init, through each listed pipe aperture.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x00f80800 | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BV+BR |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BV+BR |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000023 | BV |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00500000 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BV+BR |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 0x00002200 | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00c00000 | NONE |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10100000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x06000724 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x00020000 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x00e16 | UCHE_HW_DBG_CNTL | 0x00000100 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BV+BR |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00100020 | BV+BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BV+BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x00900000 | BR |

## a810_pwrup_reglist

IFPC + preemption static list (second part of the power-up buffer, after the IFPC list): stored as
(offset, value) pairs read after init; the CP restores them after IFPC and after a preemption.

| # | Offset | Register |
|---|---|---|
| 0 | 0x00e01 | UCHE_MODE_CNTL |
| 1 | 0x00e10 | UCHE_VARB_IDLE_TIMEOUT |
| 2 | 0x00e12 | UCHE_GBIF_GX_CONFIG |
| 3 | 0x00e04 | UCHE_CACHE_WAYS |
| 4 | 0x00f01 | UCHE_CCHE_MODE_CNTL |
| 5 | 0x00f02 | UCHE_CCHE_CACHE_WAYS |
| 6 | 0x00f08 | UCHE_CCHE_GC_GMEM_RANGE_MIN |
| 7 | 0x00f09 | UCHE_CCHE_GC_GMEM_RANGE_MIN (high word) |
| 8 | 0x00f06 | UCHE_CCHE_TRAP_BASE |
| 9 | 0x00f07 | UCHE_CCHE_TRAP_BASE (high word) |
| 10 | 0x00f04 | UCHE_CCHE_WRITE_THRU_BASE |
| 11 | 0x00f05 | UCHE_CCHE_WRITE_THRU_BASE (high word) |
| 12 | 0x00e16 | UCHE_HW_DBG_CNTL |
| 13 | 0x00e06 | UCHE_WRITE_THRU_BASE |
| 14 | 0x00e07 | UCHE_WRITE_THRU_BASE (high word) |
| 15 | 0x00e08 | UCHE_TRAP_BASE |
| 16 | 0x00e09 | UCHE_TRAP_BASE (high word) |
| 17 | 0x00e11 | UCHE_CLIENT_PF |
| 18 | 0x08f00 | RB_CMP_NC_MODE_CNTL |
| 19 | 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP |
| 20 | 0x0ae10 | SP_HLSQ_GC_GMEM_RANGE_MIN |
| 21 | 0x0ae11 | SP_HLSQ_GC_GMEM_RANGE_MIN (high word) |
| 22 | 0x0ae6d | SP_READ_SEL |
| 23 | 0x0b604 | TPL1_NC_MODE_CNTL |
| 24 | 0x0b600 | TPL1_DBG_ECO_CNTL |
| 25 | 0x0b602 | TPL1_DBG_ECO_CNTL1 |
| 26-44 | 0x0b607-0x0b619 | TPL1_BICUBIC_WEIGHTS_TABLE[1..19] |

## a810_ifpc_reglist

IFPC-only static list (first part of the power-up buffer): the driver reads each register after init
and stores (offset, value) pairs; the CP restores them when the GPU leaves IFPC.

| # | Offset | Register |
|---|---|---|
| 0 | 0x00440 | RBBM_NC_MODE_CNTL |
| 1 | 0x00460 | RBBM_PERFCTR_CNTL |
| 2 | 0x0058f | RBBM_SLICE_INTERFACE_HANG_INT_CNTL |
| 3 | 0x005ec | RBBM_SLICE_NC_MODE_CNTL |
| 4 | 0x0ae02 | SP_NC_MODE_CNTL |
| 5 | 0x0ae09 | SP_CHICKEN_BITS_2 |
| 6 | 0x0ae0a | SP_CHICKEN_BITS_3 |
| 7 | 0x0ae0f | SP_PERFCTR_SHADER_MASK |
| 8-71 | 0x00850-0x0088f | CP_PROTECT_GLOBAL[0..63] |

## a810_dyn_pwrup_reglist

Dynamic list (third part of the power-up buffer): for each pipe from BR to DDE_BV and each entry whose
pipe set holds that pipe, the driver stores a triplet (PIPEID << 12, offset, value read through that pipe
aperture on the first enabled slice). Perf-counter select registers programmed later are appended as more
triplets.

| Offset | Register | Pipes |
|---|---|---|
| 0x0084e | CP_PROTECT_CNTL_PIPE | BR+BV |
| 0x008af | CP_PROTECT_PIPE[15] | BR+BV |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | BV+BR |
| 0x08700 | GRAS_NC_MODE_CNTL | BV+BR |
| 0x08702 | GRAS_DBG_ECO_CNTL | BV+BR |
| 0x08e07 | RB_CCU_CNTL | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | BR |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | BR |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE | BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | BR+BV |
| 0x09e0d | PC_VIS_STREAM_CNTL | BR+BV |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | BR+BV |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BV+BR |
| 0x0a600 | VFD_DBG_ECO_CNTL | BR+BV |

## a850_protect

CP protection table (written to `CP_PROTECT_GLOBAL[i]`, 0x00850 + i; hardware has 15 slots).
The last entry is also written to `CP_PROTECT_PIPE[15]` of BR and BV, where its range extends to the end
of the register space.

| Index | Mode | First register | Last register | Count | Encoded value |
|---|---|---|---|---|---|
| 0 | write-protect (reads allowed) | 0x00008 | 0x003a3 | 924 | 0x0e6c0008 |
| 1 | write-protect (reads allowed) | 0x003b4 | 0x0043f | 140 | 0x022c03b4 |
| 2 | read+write protect | 0x00440 | 0x0045f | 32 | 0x807c0440 |
| 3 | write-protect (reads allowed) | 0x00580 | 0x005df | 96 | 0x017c0580 |
| 4 | read+write protect | 0x005e0 | 0x006ff | 288 | 0x847c05e0 |
| 5 | write-protect (reads allowed) | 0x0074a | 0x0074f | 6 | 0x0014074a |
| 6 | write-protect (reads allowed) | 0x00759 | 0x00774 | 28 | 0x006c0759 |
| 7 | read+write protect | 0x00775 | 0x0077f | 11 | 0x80280775 |
| 8 | write-protect (reads allowed) | 0x00789 | 0x00789 | 1 | 0x00000789 |
| 9 | write-protect (reads allowed) | 0x0078c | 0x0079f | 20 | 0x004c078c |
| 10 | read+write protect | 0x00800 | 0x00829 | 42 | 0x80a40800 |
| 11 | read+write protect | 0x00837 | 0x008e6 | 176 | 0x82bc0837 |
| 12 | write-protect (reads allowed) | 0x008e7 | 0x009b0 | 202 | 0x032408e7 |
| 13 | read+write protect | 0x008ec | 0x009af | 196 | 0x830c08ec |
| 14 | read+write protect | 0x009b1 | 0x00c01 | 593 | 0x894009b1 |
| 15 | read+write protect | 0x00c07 | 0x00c0f | 9 | 0x80200c07 |
| 16 | write-protect (reads allowed) | 0x00ce0 | 0x00ce1 | 2 | 0x00040ce0 |
| 17 | write-protect (reads allowed) | 0x00df0 | 0x00df0 | 1 | 0x00000df0 |
| 18 | read+write protect | 0x00df1 | 0x00df1 | 1 | 0x80000df1 |
| 19 | read+write protect | 0x00df5 | 0x00df8 | 4 | 0x800c0df5 |
| 20 | write-protect (reads allowed) | 0x00df9 | 0x00e00 | 8 | 0x001c0df9 |
| 21 | read+write protect | 0x00e01 | 0x00e01 | 1 | 0x80000e01 |
| 22 | read+write protect | 0x00e03 | 0x02e02 | 8192 | 0xfffc0e03 |
| 23 | read+write protect | 0x03c00 | 0x03cc5 | 198 | 0x83143c00 |
| 24 | write-protect (reads allowed) | 0x03cc6 | 0x03cff | 58 | 0x00e43cc6 |
| 25 | read+write protect | 0x03d00 | 0x05cff | 8192 | 0xfffc3d00 |
| 26 | read+write protect | 0x08600 | 0x087ff | 512 | 0x87fc8600 |
| 27 | read+write protect | 0x08e00 | 0x08eff | 256 | 0x83fc8e00 |
| 28 | write-protect (reads allowed) | 0x08f00 | 0x08f00 | 1 | 0x00008f00 |
| 29 | read+write protect | 0x08f01 | 0x090bf | 447 | 0x86f88f01 |
| 30 | read+write protect | 0x09600 | 0x097ff | 512 | 0x87fc9600 |
| 31 | write-protect (reads allowed) | 0x0981a | 0x09aff | 742 | 0x0b94981a |
| 32 | read+write protect | 0x09e00 | 0x09fff | 512 | 0x87fc9e00 |
| 33 | read+write protect | 0x0a600 | 0x0a7ff | 512 | 0x87fca600 |
| 34 | read+write protect | 0x0a82e | 0x0a82e | 1 | 0x8000a82e |
| 35 | read+write protect | 0x0ae00 | 0x0ae00 | 1 | 0x8000ae00 |
| 36 | read+write protect | 0x0ae02 | 0x0ae06 | 5 | 0x8010ae02 |
| 37 | read+write protect | 0x0ae08 | 0x0ae0e | 7 | 0x8018ae08 |
| 38 | read+write protect | 0x0ae10 | 0x0aecf | 192 | 0x82fcae10 |
| 39 | write-protect (reads allowed) | 0x0aed0 | 0x0aeff | 48 | 0x00bcaed0 |
| 40 | read+write protect | 0x0af00 | 0x0b17f | 640 | 0x89fcaf00 |
| 41 | read+write protect | 0x0b600 | 0x0d5ff | 8192 | 0xfffcb600 |
| 42 | read+write protect | 0x0dc00 | 0x0fbff | 8192 | 0xfffcdc00 |
| 43 | write-protect (reads allowed) | 0x0fc00 | 0x11bff | 8192 | 0x7ffcfc00 |
| 44 | read+write protect | 0x18400 | 0x1843f | 64 | 0x80fd8400 |
| 45 | write-protect (reads allowed) | 0x18440 | 0x1857f | 320 | 0x04fd8440 |
| 46 | read+write protect | 0x18580 | 0x1a57f | 8192 | 0xfffd8580 |
| 47 | read+write protect | 0x1ac00 | 0x1cbff | 8192 | 0xfffdac00 |
| 48 | read+write protect | 0x1cc00 | 0x1ebff | 8192 | 0xfffdcc00 |
| 49 | read+write protect | 0x1f400 | 0x1f877 | 1144 | 0x91ddf400 |
| 50 | write-protect (reads allowed) | 0x1f878 | 0x1fd7f | 1288 | 0x141df878 |
| 51 | read+write protect | 0x1f930 | 0x1fc59 | 810 | 0x8ca5f930 |
| 52 | read+write protect | 0x1fd80 | 0x21d7f | 8192 | 0xfffdfd80 |
| 53 | read+write protect | 0x27800 | 0x2787f | 128 | 0x81fe7800 |
| 54 | write-protect (reads allowed) | 0x27880 | 0x27c05 | 902 | 0x0e167880 |
| 55 | read+write protect | 0x27882 | 0x278b7 | 54 | 0x80d67882 |
| 56 | read+write protect | 0x27c06 | 0x27c06 | 1 | 0x80027c06 |

## a845_nonctxt_regs

Non-context registers written once at hardware init, through each listed pipe aperture.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x0084a | CP_MULTIDRAW_CNTL | 0x00000001 | NONE |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x01000800 | BV+BR |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | 0x00200000 | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BV+BR |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BV+BR |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000803 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00400000 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BV+BR |
| 0x09f23 | PC_CHICKEN_BITS_5 | 0x50000000 | BV+BR |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 0x00000600 | BR |
| 0x08e04 | RB_DBG_ECO_CNTL | 0x00020000 | BV+BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x0c000000 | BR |
| 0x08e01 | RB_RBP_CNTL | 0x00000060 | BV+BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x00500 | RBBM_SLICE_PERFCTR_CNTL | 0x00000001 | NONE |
| 0x0007d | RBBM_POWER_UP_RESET_SW_OVERRIDE | 0x70809060 | NONE |
| 0x0007e | RBBM_POWER_UP_RESET_SW_BV_OVERRIDE | 0x30000000 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae03 | SP_CHICKEN_BITS | 0x01000000 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00820800 | NONE |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae14 | SP_CHICKEN_BITS_5 | 0x00000008 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | 0x04000000 | NONE |
| 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 | 0x00020000 | NONE |
| 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 | 0x00000002 | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0ae6d | SP_READ_SEL | 0x0001ff00 | NONE |
| 0x0ae0e | SP_L0_PERF_TUNE | 0x00000024 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10100000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x02000720 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x80080000 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00e15 | UCHE_DBG_ECO_CNTL_0 | 0x80000000 | NONE |
| 0x00e16 | UCHE_HW_DBG_CNTL | 0x01410000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BV+BR |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00080020 | BV+BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BV+BR |
| 0x00df8 | VSC_VISIBILITY_FLUSH_CNTL | 0x00080004 | NONE |

## a850_pwrup_reglist

IFPC + preemption static list (second part of the power-up buffer, after the IFPC list): stored as
(offset, value) pairs read after init; the CP restores them after IFPC and after a preemption.

| # | Offset | Register |
|---|---|---|
| 0 | 0x08f00 | RB_CMP_NC_MODE_CNTL |
| 1 | 0x0ae10 | SP_HLSQ_GC_GMEM_RANGE_MIN |
| 2 | 0x0ae11 | SP_HLSQ_GC_GMEM_RANGE_MIN (high word) |
| 3 | 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP |
| 4 | 0x0ae6d | SP_READ_SEL |
| 5 | 0x0084a | CP_MULTIDRAW_CNTL |
| 6-25 | 0x0b606-0x0b619 | TPL1_BICUBIC_WEIGHTS_TABLE[0..19] |
| 26 | 0x0b600 | TPL1_DBG_ECO_CNTL |
| 27 | 0x0b602 | TPL1_DBG_ECO_CNTL1 |
| 28 | 0x0b604 | TPL1_NC_MODE_CNTL |
| 29 | 0x00e01 | UCHE_MODE_CNTL |
| 30 | 0x00f01 | UCHE_CCHE_MODE_CNTL |
| 31 | 0x00e16 | UCHE_HW_DBG_CNTL |
| 32 | 0x00f02 | UCHE_CCHE_CACHE_WAYS |
| 33 | 0x00f08 | UCHE_CCHE_GC_GMEM_RANGE_MIN |
| 34 | 0x00f09 | UCHE_CCHE_GC_GMEM_RANGE_MIN (high word) |
| 35 | 0x00f0a | UCHE_CCHE_LPAC_GMEM_RANGE_MIN |
| 36 | 0x00f0b | UCHE_CCHE_LPAC_GMEM_RANGE_MIN (high word) |
| 37 | 0x00f06 | UCHE_CCHE_TRAP_BASE |
| 38 | 0x00f07 | UCHE_CCHE_TRAP_BASE (high word) |
| 39 | 0x00f04 | UCHE_CCHE_WRITE_THRU_BASE |
| 40 | 0x00f05 | UCHE_CCHE_WRITE_THRU_BASE (high word) |
| 41 | 0x00e11 | UCHE_CLIENT_PF |
| 42 | 0x00e15 | UCHE_DBG_ECO_CNTL_0 |
| 43 | 0x00e12 | UCHE_GBIF_GX_CONFIG |
| 44 | 0x00e08 | UCHE_TRAP_BASE |
| 45 | 0x00e09 | UCHE_TRAP_BASE (high word) |
| 46 | 0x00e10 | UCHE_VARB_IDLE_TIMEOUT |
| 47 | 0x00e06 | UCHE_WRITE_THRU_BASE |
| 48 | 0x00e07 | UCHE_WRITE_THRU_BASE (high word) |
| 49 | 0x00df8 | VSC_VISIBILITY_FLUSH_CNTL |

## a850_ifpc_reglist

IFPC-only static list (first part of the power-up buffer): the driver reads each register after init
and stores (offset, value) pairs; the CP restores them when the GPU leaves IFPC.

| # | Offset | Register |
|---|---|---|
| 0 | 0x008b6 | CP_INTERRUPT_STATUS_MASK_GLOBAL |
| 1 | 0x00440 | RBBM_NC_MODE_CNTL |
| 2 | 0x0058f | RBBM_SLICE_INTERFACE_HANG_INT_CNTL |
| 3 | 0x005ec | RBBM_SLICE_NC_MODE_CNTL |
| 4 | 0x00500 | RBBM_SLICE_PERFCTR_CNTL |
| 5 | 0x0ae03 | SP_CHICKEN_BITS |
| 6 | 0x0ae09 | SP_CHICKEN_BITS_2 |
| 7 | 0x0ae0a | SP_CHICKEN_BITS_3 |
| 8 | 0x0ae14 | SP_CHICKEN_BITS_5 |
| 9 | 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL |
| 10 | 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 |
| 11 | 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 |
| 12 | 0x0ae12 | SP_HLSQ_LPAC_GMEM_RANGE_MIN |
| 13 | 0x0ae13 | SP_HLSQ_LPAC_GMEM_RANGE_MIN (high word) |
| 14 | 0x0ae02 | SP_NC_MODE_CNTL |
| 15 | 0x0ae0f | SP_PERFCTR_SHADER_MASK |
| 16 | 0x0ae0e | SP_L0_PERF_TUNE |
| 17-72 | 0x00850-0x00887 | CP_PROTECT_GLOBAL[0..55] |
| 73 | 0x0088f | CP_PROTECT_GLOBAL[63] |

## a850_dyn_pwrup_reglist

Dynamic list (third part of the power-up buffer): for each pipe from BR to DDE_BV and each entry whose
pipe set holds that pipe, the driver stores a triplet (PIPEID << 12, offset, value read through that pipe
aperture on the first enabled slice). Perf-counter select registers programmed later are appended as more
triplets.

| Offset | Register | Pipes |
|---|---|---|
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | BV+BR |
| 0x08700 | GRAS_NC_MODE_CNTL | BV+BR |
| 0x08702 | GRAS_DBG_ECO_CNTL | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | BV+BR |
| 0x09f23 | PC_CHICKEN_BITS_5 | BV+BR |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | BV+BR |
| 0x09e0d | PC_VIS_STREAM_CNTL | BV+BR |
| 0x08e07 | RB_CCU_CNTL | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | BR |
| 0x08e08 | RB_CCU_NC_MODE_CNTL | BR |
| 0x08f00 | RB_CMP_NC_MODE_CNTL | BR |
| 0x08e01 | RB_RBP_CNTL | BV+BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | BR |
| 0x08e04 | RB_DBG_ECO_CNTL | BV+BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | BR |
| 0x0a600 | VFD_DBG_ECO_CNTL | BV+BR |
| 0x0a639 | VFD_CB_BV_THRESHOLD | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | BV+BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | BV+BR |
| 0x008b4 | CP_HW_FAULT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV |
| 0x008b8 | CP_INTERRUPT_STATUS_MASK_PIPE | BR+BV+LPAC+AQE0+AQE1+DDE_BR+DDE_BV |
| 0x0084e | CP_PROTECT_CNTL_PIPE | BR+BV+LPAC |
| 0x008af | CP_PROTECT_PIPE[15] | BR+BV+LPAC |
| 0x08e09 | RB_GC_GMEM_PROTECT | BR |
| 0x08e0a | RB_LPAC_GMEM_PROTECT | BR |
| 0x08e50 | RB_CONTEXT_SWITCH_GMEM_SAVE_RESTORE_ENABLE | BR |

## a850_gbif

GBIF (CX side) registers written before the GMU is started.

| Offset | Register | Value |
|---|---|---|
| 0x03c03 | GBIF_QSB_SIDE0 | 0x00071e20 |
| 0x03c04 | GBIF_QSB_SIDE1 | 0x00071e20 |
| 0x03c05 | GBIF_QSB_SIDE2 | 0x00071e20 |
| 0x03c06 | GBIF_QSB_SIDE3 | 0x00071e20 |
| 0x03c00 | GBIF_CX_CONFIG | 0x20023020 |

## a850_nonctxt_regs

Non-context registers written once at hardware init, through each listed pipe aperture.

| Offset | Register | Value | Pipes |
|---|---|---|---|
| 0x00814 | CP_SMMU_STREAM_ID_LPAC | 0x00000101 | NONE |
| 0x0084a | CP_MULTIDRAW_CNTL | 0x00000001 | NONE |
| 0x08702 | GRAS_DBG_ECO_CNTL | 0x01000800 | BV+BR |
| 0x08600 | GRAS_TSEFE_DBG_ECO_CNTL | 0x00200000 | BV+BR |
| 0x09e0a | PC_AUTO_VERTEX_STRIDE | 0x00000001 | BV+BR |
| 0x09e0d | PC_VIS_STREAM_CNTL | 0x10010000 | BV+BR |
| 0x09e64 | PC_CONTEXT_SWITCH_STABILIZE_CNTL_1 | 0x00000002 | BV+BR |
| 0x09e50 | PC_CHICKEN_BITS_1 | 0x00000003 | BV+BR |
| 0x09f20 | PC_CHICKEN_BITS_2 | 0x00000200 | BV+BR |
| 0x09e22 | PC_CHICKEN_BITS_3 | 0x00400000 | BV+BR |
| 0x09e23 | PC_CHICKEN_BITS_4 | 0x00500050 | BV+BR |
| 0x09f23 | PC_CHICKEN_BITS_5 | 0x10000000 | BV+BR |
| 0x08e07 | RB_CCU_CNTL | 0x00000068 | BR |
| 0x08e06 | RB_CCU_DBG_ECO_CNTL | 0x00000600 | BR |
| 0x08e04 | RB_DBG_ECO_CNTL | 0x00020000 | BV+BR |
| 0x08e09 | RB_GC_GMEM_PROTECT | 0x12000000 | BR |
| 0x08e01 | RB_RBP_CNTL | 0x00000060 | BV+BR |
| 0x08f01 | RB_RESOLVE_PREFETCH_CNTL | 0x00000007 | BR |
| 0x08f02 | RB_CMP_DBG_ECO_CNTL | 0x00004000 | BR |
| 0x00440 | RBBM_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x005ec | RBBM_SLICE_NC_MODE_CNTL | 0x00000001 | NONE |
| 0x00500 | RBBM_SLICE_PERFCTR_CNTL | 0x00000001 | NONE |
| 0x0007d | RBBM_POWER_UP_RESET_SW_OVERRIDE | 0x70809060 | NONE |
| 0x0007e | RBBM_POWER_UP_RESET_SW_BV_OVERRIDE | 0x30000000 | NONE |
| 0x00010 | RBBM_WAIT_IDLE_CLOCKS_CNTL | 0x00000030 | NONE |
| 0x00011 | RBBM_WAIT_IDLE_CLOCKS_CNTL2 | 0x00000030 | NONE |
| 0x00008 | RBBM_GBIF_CLIENT_QOS_CNTL | 0x22122212 | NONE |
| 0x0009d | RBBM_CGC_P2S_CNTL | 0x00000040 | NONE |
| 0x0ae03 | SP_CHICKEN_BITS | 0x01000000 | NONE |
| 0x0ae09 | SP_CHICKEN_BITS_2 | 0x00820800 | NONE |
| 0x0ae0a | SP_CHICKEN_BITS_3 | 0x00300000 | NONE |
| 0x0ae14 | SP_CHICKEN_BITS_5 | 0x00000008 | NONE |
| 0x0ae0f | SP_PERFCTR_SHADER_MASK | 0x0000003f | NONE |
| 0x0ae6c | SP_HLSQ_DBG_ECO_CNTL | 0x04000000 | NONE |
| 0x0ae73 | SP_HLSQ_DBG_ECO_CNTL_1 | 0x00020000 | NONE |
| 0x0ae76 | SP_HLSQ_DBG_ECO_CNTL_3 | 0x00000002 | NONE |
| 0x0ae6b | SP_HLSQ_TIMEOUT_THRESHOLD_DP | 0x00000080 | NONE |
| 0x0ae6d | SP_READ_SEL | 0x0001ff00 | NONE |
| 0x0ae0e | SP_L0_PERF_TUNE | 0x00000024 | NONE |
| 0x0b600 | TPL1_DBG_ECO_CNTL | 0x10100000 | NONE |
| 0x0b602 | TPL1_DBG_ECO_CNTL1 | 0x02000720 | NONE |
| 0x00e01 | UCHE_MODE_CNTL | 0x80080000 | NONE |
| 0x00f01 | UCHE_CCHE_MODE_CNTL | 0x00001000 | NONE |
| 0x00e15 | UCHE_DBG_ECO_CNTL_0 | 0x80000000 | NONE |
| 0x00e16 | UCHE_HW_DBG_CNTL | 0x01410000 | NONE |
| 0x00f02 | UCHE_CCHE_CACHE_WAYS | 0x00000800 | NONE |
| 0x00e12 | UCHE_GBIF_GX_CONFIG | 0x010240e0 | NONE |
| 0x00e10 | UCHE_VARB_IDLE_TIMEOUT | 0x00000020 | NONE |
| 0x0a600 | VFD_DBG_ECO_CNTL | 0x00008000 | BV+BR |
| 0x0a639 | VFD_CB_BV_THRESHOLD | 0x00500050 | BV+BR |
| 0x0a63a | VFD_CB_BR_THRESHOLD | 0x00600060 | BV+BR |
| 0x0a63b | VFD_CB_BUSY_REQ_CNT | 0x00200020 | BV+BR |
| 0x0a63c | VFD_CB_LP_REQ_CNT | 0x00080020 | BV+BR |
| 0x09741 | VPC_FLATSHADE_MODE_CNTL | 0x00000001 | BV+BR |
| 0x00df8 | VSC_VISIBILITY_FLUSH_CNTL | 0x00080004 | NONE |
