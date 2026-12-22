# Adreno A8xx: crash dump, debug bus and GPU state capture

Generated from the downstream KGSL driver (`graphics-kernel` branch `gfx-kernel.lnx.16.0.r15-rel`, commit 7f4e7b27):
`adreno_gen8_snapshot.h`, `adreno_gen8_snapshot.c` and the per-chip `adreno_gen8_X_Y_snapshot.h` tables. Companion of
[AdrenoA8xx.md](AdrenoA8xx.md), whose section 15 ("GPU state capture") explains the procedures. Mainline Linux has
no A8xx crash-dump tables. Register offsets are 32-bit words from the GPU register base. KGSL revisions map to chips
as listed in [AdrenoA8xx.Kgsl.md](AdrenoA8xx.Kgsl.md) (8.0 = A830, 8.2 = A840, 8.3 = A810, 8.6 = A825, 8.9 = A829).

## Identifiers

Cluster IDs (`CP_APERTURE_CNTL_*` bits 11:8 and `SP_READ_SEL`): NONE 0, FE_US 1, FE_S 2, SP_VS 3, VPC_VS 4, VPC_US 5, GRAS 6, SP_PS 7, VPC_PS 8, PS 9.

SP/TP locations (`SP_READ_SEL` bits 20:18): HLSQ_STATE 0, HLSQ_DP 1, SP_TOP 2, USPTP 3, HLSQ_DP_STR 4. uSPTP IDs: uSPTP0 0, uSPTP1 1, SPTOP 15.

Context selection for cluster reads (`CP_APERTURE_CNTL_*.CONTEXTID3D`, bits 5:4): 0 non-context, 1 toggle context, 2 force
context 0, 3 force context 1. Region: UNSLICE registers are read once; SLICE registers are read once per enabled slice
with `USESLICEID` set and the slice in `SLICEID`.

### SP/TP/HLSQ state types (`SP_READ_SEL` bits 15:8)

| Value | State type | Value | State type | Value | State type |
|---|---|---|---|---|---|
| 0 | TP0_NCTX_REG | 1 | TP0_CTX0_3D_CVS_REG | 2 | TP0_CTX0_3D_CPS_REG |
| 3 | TP0_CTX1_3D_CVS_REG | 4 | TP0_CTX1_3D_CPS_REG | 5 | TP0_CTX2_3D_CPS_REG |
| 6 | TP0_CTX3_3D_CPS_REG | 9 | TP0_TMO_DATA | 10 | TP0_SMO_DATA |
| 11 | TP0_MIPMAP_BASE_DATA | 12 | TP_3D_CVS_REG | 13 | TP_3D_CPS_REG |
| 16 | SP_3D_CVS_REG | 17 | SP_3D_CPS_REG | 22 | SP_LB_DATA_RAM |
| 23 | SP_INST_DATA_RAM | 24 | SP_STH | 25 | SP_EVQ |
| 26 | SP_CONSMNG | 30 | HLSQ_INST_DATA_RAM | 31 | SP_INST_DATA_3 |
| 32 | SP_NCTX_REG | 33 | SP_CTX0_3D_CVS_REG | 34 | SP_CTX0_3D_CPS_REG |
| 35 | SP_CTX1_3D_CVS_REG | 36 | SP_CTX1_3D_CPS_REG | 37 | SP_CTX2_3D_CPS_REG |
| 38 | SP_CTX3_3D_CPS_REG | 39 | SP_INST_DATA | 40 | SP_INST_DATA_1 |
| 41 | SP_LB_0_DATA | 42 | SP_LB_1_DATA | 43 | SP_LB_2_DATA |
| 44 | SP_LB_3_DATA | 45 | SP_LB_4_DATA | 46 | SP_LB_5_DATA |
| 47 | SP_LB_6_DATA | 48 | SP_LB_7_DATA | 49 | SP_CB_RAM |
| 50 | SP_LB_13_DATA | 51 | SP_LB_14_DATA | 52 | SP_INST_TAG |
| 53 | SP_INST_DATA_2 | 54 | SP_TMO_TAG | 55 | SP_SMO_TAG |
| 56 | SP_STATE_DATA | 57 | SP_HWAVE_RAM | 58 | SP_L0_INST_BUF |
| 59 | SP_LB_8_DATA | 60 | SP_LB_9_DATA | 61 | SP_LB_10_DATA |
| 62 | SP_LB_11_DATA | 63 | SP_LB_12_DATA | 64 | HLSQ_DATAPATH_DSTR_META |
| 65 | HLSQ_DESC_REMAP_META | 66 | HLSQ_SLICE_TOP_META | 67 | HLSQ_L2STC_TAG_RAM |
| 68 | HLSQ_L2STC_INFO_CMD | 69 | HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 70 | HLSQ_CPS_BE_CTXT_BUF_RAM_TAG |
| 71 | HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 72 | HLSQ_GFX_CPS_BE_CTXT_BUF_RAM | 73 | HLSQ_CHUNK_CVS_RAM |
| 74 | HLSQ_CHUNK_CPS_RAM | 75 | HLSQ_CHUNK_CVS_RAM_TAG | 76 | HLSQ_CHUNK_CPS_RAM_TAG |
| 77 | HLSQ_ICB_CVS_CB_BASE_TAG | 78 | HLSQ_ICB_CPS_CB_BASE_TAG | 79 | HLSQ_CVS_MISC_RAM |
| 80 | HLSQ_CPS_MISC_RAM | 81 | HLSQ_CPS_MISC_RAM_1 | 82 | HLSQ_INST_RAM |
| 83 | HLSQ_GFX_CVS_CONST_RAM | 84 | HLSQ_GFX_CPS_CONST_RAM | 85 | HLSQ_CVS_MISC_RAM_TAG |
| 86 | HLSQ_CPS_MISC_RAM_TAG | 87 | HLSQ_INST_RAM_TAG | 88 | HLSQ_GFX_CVS_CONST_RAM_TAG |
| 89 | HLSQ_GFX_CPS_CONST_RAM_TAG | 90 | HLSQ_GFX_LOCAL_MISC_RAM | 91 | HLSQ_GFX_LOCAL_MISC_RAM_TAG |
| 92 | HLSQ_INST_RAM_1 | 93 | HLSQ_STPROC_META | 94 | HLSQ_SLICE_BACKEND_META |
| 95 | HLSQ_INST_RAM_2 | 96 | HLSQ_DATAPATH_META | 97 | HLSQ_FRONTEND_META |
| 98 | HLSQ_INDIRECT_META | 99 | HLSQ_BACKEND_META |  |  |

### Debug-bus block IDs (`DBGC_CFG_DBGBUS_SEL_*` bits 24:16)

Names follow the pattern block, `GC`/`BR`/`BV` side, `US` (unsliced) or `S_n` (slice *n*), `I_k` (instance). Blocks of
slice *n* are at 128 + 128 * *n* plus the same offset as on slice 0. The columns give which blocks each chip's list reads
(through GX `DBGC`); blocks 1-3 are read through `CX_DBGC` and block 8 is the GBIF GX bus, on every chip.

| ID | Block | 8.0/8.4 | 8.2/8.5 | 8.3/8.8/8.17 | 8.6 | 8.9 |
|---|---|---|---|---|---|---|
| 1 | GBIF_CX_GC_US_I_0 |  |  |  |  |  |
| 2 | GMU_CX_GC_US_I_0 |  |  |  |  |  |
| 3 | CX_GC_US_I_0 |  |  |  |  |  |
| 8 | GBIF_GX_GC_US_I_0 |  |  |  |  |  |
| 9 | GMU_GX_GC_US_I_0 | x | x | x | x | x |
| 10 | DBGC_GC_US_I_0 | x | x | x | x | x |
| 11 | RBBM_GC_US_I_0 | x | x | x | x | x |
| 12 | LARC_GC_US_I_0 | x | x | x | x | x |
| 13 | COM_GC_US_I_0 | x | x | x | x | x |
| 14 | HLSQ_GC_US_I_0 | x | x | x | x | x |
| 15 | CGC_GC_US_I_0 | x | x | x | x | x |
| 20 | VSC_GC_US_I_0_0 | x | x | x | x | x |
| 21 | VSC_GC_US_I_0_1 | x | x | x | x | x |
| 24 | UFC_GC_US_I_0 | x | x | x | x | x |
| 25 | UFC_GC_US_I_1 | x | x | x | x | x |
| 40 | CP_GC_US_I_0_0 | x | x | x | x | x |
| 41 | CP_GC_US_I_0_1 | x | x | x | x | x |
| 42 | CP_GC_US_I_0_2 | x | x | x | x | x |
| 56 | PC_BR_US_I_0 | x | x | x | x | x |
| 57 | PC_BV_US_I_0 | x | x | x | x | x |
| 58 | GPC_BR_US_I_0 | x | x | x | x | x |
| 59 | GPC_BV_US_I_0 | x | x | x | x | x |
| 60 | VPC_BR_US_I_0 | x | x | x | x | x |
| 61 | VPC_BV_US_I_0 | x | x | x | x | x |
| 80 | UCHE_WRAPPER_GC_US_I_0 | x | x | x | x | x |
| 81 | UCHE_GC_US_I_0 | x | x | x | x | x |
| 82 | UCHE_GC_US_I_1 | x | x |  | x | x |
| 83 | UCHE_GC_US_I_0_1 |  | x |  |  |  |
| 84 | UCHE_GC_US_I_1_1 |  | x |  |  |  |
| 128 | CP_GC_S_0_I_0 | x | x | x | x | x |
| 129 | PC_BR_S_0_I_0 | x | x | x | x | x |
| 130 | PC_BV_S_0_I_0 | x | x | x | x | x |
| 131 | TESS_GC_S_0_I_0 | x | x | x | x | x |
| 132 | TSEFE_GC_S_0_I_0 | x | x |  | x | x |
| 133 | TSEBE_GC_S_0_I_0 | x | x | x | x | x |
| 134 | RAS_GC_S_0_I_0 | x | x | x | x | x |
| 135 | LRZ_BR_S_0_I_0 | x | x | x | x | x |
| 136 | LRZ_BV_S_0_I_0 | x | x | x | x | x |
| 137 | VFDP_GC_S_0_I_0 | x | x | x | x | x |
| 138 | GPC_BR_S_0_I_0 | x | x | x | x | x |
| 139 | GPC_BV_S_0_I_0 | x | x | x | x | x |
| 140 | VPCFE_BR_S_0_I_0 | x | x | x | x | x |
| 141 | VPCFE_BV_S_0_I_0 | x | x | x | x | x |
| 142 | VPCBE_BR_S_0_I_0 | x | x | x | x | x |
| 143 | VPCBE_BV_S_0_I_0 | x | x | x | x | x |
| 144 | CCHE_GC_S_0_I_0 | x | x |  | x | x |
| 145 | DBGC_GC_S_0_I_0 | x | x | x | x | x |
| 146 | LARC_GC_S_0_I_0 | x | x | x | x | x |
| 147 | RBBM_GC_S_0_I_0 | x | x | x | x | x |
| 148 | CCRE_GC_S_0_I_0 | x | x | x | x | x |
| 149 | CGC_GC_S_0_I_0 | x | x | x | x | x |
| 150 | GMU_GC_S_0_I_0 | x | x | x | x | x |
| 151 | SLICE_GC_S_0_I_0 | x | x | x | x | x |
| 152 | HLSQ_SPTP_STAR_GC_S_0_I_0 | x | x | x | x | x |
| 160 | USP_GC_S_0_I_0 | x | x | x | x | x |
| 161 | USP_GC_S_0_I_1 | x | x |  | x | x |
| 166 | USPTP_GC_S_0_I_0 | x | x | x | x | x |
| 167 | USPTP_GC_S_0_I_1 | x | x | x | x | x |
| 168 | USPTP_GC_S_0_I_2 | x | x |  | x | x |
| 169 | USPTP_GC_S_0_I_3 | x | x |  | x | x |
| 178 | TP_GC_S_0_I_0 | x | x | x | x | x |
| 179 | TP_GC_S_0_I_1 | x | x | x | x | x |
| 180 | TP_GC_S_0_I_2 | x | x |  | x | x |
| 181 | TP_GC_S_0_I_3 | x | x |  | x | x |
| 190 | RB_GC_S_0_I_0 | x | x | x | x | x |
| 191 | RB_GC_S_0_I_1 | x | x |  | x | x |
| 196 | CCU_GC_S_0_I_0 | x | x | x | x | x |
| 197 | CCU_GC_S_0_I_1 | x | x |  | x | x |
| 202 | HLSQ_GC_S_0_I_0 | x | x | x | x | x |
| 203 | HLSQ_GC_S_0_I_1 | x | x |  | x | x |
| 208 | VFD_GC_S_0_I_0 | x | x | x | x | x |
| 209 | VFD_GC_S_0_I_1 | x | x |  | x | x |
| 256 | CP_GC_S_1_I_0 | x | x |  | x | x |
| 257 | PC_BR_S_1_I_0 | x | x |  | x | x |
| 258 | PC_BV_S_1_I_0 | x | x |  | x | x |
| 259 | TESS_GC_S_1_I_0 | x | x |  | x | x |
| 260 | TSEFE_GC_S_1_I_0 | x | x |  | x | x |
| 261 | TSEBE_GC_S_1_I_0 | x | x |  | x | x |
| 262 | RAS_GC_S_1_I_0 | x | x |  | x | x |
| 263 | LRZ_BR_S_1_I_0 | x | x |  | x | x |
| 264 | LRZ_BV_S_1_I_0 | x | x |  | x | x |
| 265 | VFDP_GC_S_1_I_0 | x | x |  | x | x |
| 266 | GPC_BR_S_1_I_0 | x | x |  | x | x |
| 267 | GPC_BV_S_1_I_0 | x | x |  | x | x |
| 268 | VPCFE_BR_S_1_I_0 | x | x |  | x | x |
| 269 | VPCFE_BV_S_1_I_0 | x | x |  | x | x |
| 270 | VPCBE_BR_S_1_I_0 | x | x |  | x | x |
| 271 | VPCBE_BV_S_1_I_0 | x | x |  | x | x |
| 272 | CCHE_GC_S_1_I_0 | x | x |  | x | x |
| 273 | DBGC_GC_S_1_I_0 | x | x |  | x | x |
| 274 | LARC_GC_S_1_I_0 | x | x |  | x | x |
| 275 | RBBM_GC_S_1_I_0 | x | x |  | x | x |
| 276 | CCRE_GC_S_1_I_0 | x | x |  | x | x |
| 277 | CGC_GC_S_1_I_0 | x | x |  | x | x |
| 278 | GMU_GC_S_1_I_0 | x | x |  | x | x |
| 279 | SLICE_GC_S_1_I_0 | x | x |  | x | x |
| 280 | HLSQ_SPTP_STAR_GC_S_1_I_0 | x | x |  | x | x |
| 288 | USP_GC_S_1_I_0 | x | x |  | x | x |
| 289 | USP_GC_S_1_I_1 | x | x |  | x | x |
| 294 | USPTP_GC_S_1_I_0 | x | x |  | x | x |
| 295 | USPTP_GC_S_1_I_1 | x | x |  | x | x |
| 296 | USPTP_GC_S_1_I_2 | x | x |  | x | x |
| 297 | USPTP_GC_S_1_I_3 | x | x |  | x | x |
| 306 | TP_GC_S_1_I_0 | x | x |  | x | x |
| 307 | TP_GC_S_1_I_1 | x | x |  | x | x |
| 308 | TP_GC_S_1_I_2 | x | x |  | x | x |
| 309 | TP_GC_S_1_I_3 | x | x |  | x | x |
| 318 | RB_GC_S_1_I_0 | x | x |  | x | x |
| 319 | RB_GC_S_1_I_1 | x | x |  | x | x |
| 324 | CCU_GC_S_1_I_0 | x | x |  | x | x |
| 325 | CCU_GC_S_1_I_1 | x | x |  | x | x |
| 330 | HLSQ_GC_S_1_I_0 | x | x |  | x | x |
| 331 | HLSQ_GC_S_1_I_1 | x | x |  | x | x |
| 336 | VFD_GC_S_1_I_0 | x | x |  | x | x |
| 337 | VFD_GC_S_1_I_1 | x | x |  | x | x |
| 384 | CP_GC_S_2_I_0 | x | x |  |  |  |
| 385 | PC_BR_S_2_I_0 | x | x |  |  |  |
| 386 | PC_BV_S_2_I_0 | x | x |  |  |  |
| 387 | TESS_GC_S_2_I_0 | x | x |  |  |  |
| 388 | TSEFE_GC_S_2_I_0 | x | x |  |  |  |
| 389 | TSEBE_GC_S_2_I_0 | x | x |  |  |  |
| 390 | RAS_GC_S_2_I_0 | x | x |  |  |  |
| 391 | LRZ_BR_S_2_I_0 | x | x |  |  |  |
| 392 | LRZ_BV_S_2_I_0 | x | x |  |  |  |
| 393 | VFDP_GC_S_2_I_0 | x | x |  |  |  |
| 394 | GPC_BR_S_2_I_0 | x | x |  |  |  |
| 395 | GPC_BV_S_2_I_0 | x | x |  |  |  |
| 396 | VPCFE_BR_S_2_I_0 | x | x |  |  |  |
| 397 | VPCFE_BV_S_2_I_0 | x | x |  |  |  |
| 398 | VPCBE_BR_S_2_I_0 | x | x |  |  |  |
| 399 | VPCBE_BV_S_2_I_0 | x | x |  |  |  |
| 400 | CCHE_GC_S_2_I_0 | x | x |  |  |  |
| 401 | DBGC_GC_S_2_I_0 | x | x |  |  |  |
| 402 | LARC_GC_S_2_I_0 | x | x |  |  |  |
| 403 | RBBM_GC_S_2_I_0 | x | x |  |  |  |
| 404 | CCRE_GC_S_2_I_0 | x | x |  |  |  |
| 405 | CGC_GC_S_2_I_0 | x | x |  |  |  |
| 406 | GMU_GC_S_2_I_0 | x | x |  |  |  |
| 407 | SLICE_GC_S_2_I_0 | x | x |  |  |  |
| 408 | HLSQ_SPTP_STAR_GC_S_2_I_0 | x | x |  |  |  |
| 416 | USP_GC_S_2_I_0 | x | x |  |  |  |
| 417 | USP_GC_S_2_I_1 | x | x |  |  |  |
| 422 | USPTP_GC_S_2_I_0 | x | x |  |  |  |
| 423 | USPTP_GC_S_2_I_1 | x | x |  |  |  |
| 424 | USPTP_GC_S_2_I_2 | x | x |  |  |  |
| 425 | USPTP_GC_S_2_I_3 | x | x |  |  |  |
| 434 | TP_GC_S_2_I_0 | x | x |  |  |  |
| 435 | TP_GC_S_2_I_1 | x | x |  |  |  |
| 436 | TP_GC_S_2_I_2 | x | x |  |  |  |
| 437 | TP_GC_S_2_I_3 | x | x |  |  |  |
| 446 | RB_GC_S_2_I_0 | x | x |  |  |  |
| 447 | RB_GC_S_2_I_1 | x | x |  |  |  |
| 452 | CCU_GC_S_2_I_0 | x | x |  |  |  |
| 453 | CCU_GC_S_2_I_1 | x | x |  |  |  |
| 458 | HLSQ_GC_S_2_I_0 | x | x |  |  |  |
| 459 | HLSQ_GC_S_2_I_1 | x | x |  |  |  |
| 464 | VFD_GC_S_2_I_0 | x | x |  |  |  |
| 465 | VFD_GC_S_2_I_1 | x | x |  |  |  |

## Per-chip capture lists

KGSL ties each chip to a set of tables; a chip without a table of its own reuses another chip's. 8.3 reuses the 8.0
AHB, plain, CX_MISC and memory-pool lists. 8.6 reuses the 8.0 AHB, RSCC, CX_MISC, CP-cluster, SP/TP-cluster, indexed and
memory-pool lists. 8.9 reuses every 8.2 list except its debug-bus and external-block lists. The tables below are listed
under the chip that defines them.

### 8.0 (A830), 8.4 (`gen8_0_0` tables)

Indexed CP state (write the index to the ADDR register through the pipe aperture, read the DATA register `Count` times):

| ADDR register | DATA register | Region | Pipe | Count (dwords) |
|---|---|---|---|---|
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | BR | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | BV | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | LPAC | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | AQE0 | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | AQE1 | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | DDE_BR | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | DDE_BV | 0x40 |
| CP_DRAW_STATE_ADDR_PIPE | CP_DRAW_STATE_DATA_PIPE | UNSLICE | BR | 0x200 |
| CP_DRAW_STATE_ADDR_PIPE | CP_DRAW_STATE_DATA_PIPE | UNSLICE | BV | 0x200 |
| CP_DRAW_STATE_ADDR_PIPE | CP_DRAW_STATE_DATA_PIPE | UNSLICE | LPAC | 0x200 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | BR | 0x800 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | BV | 0x800 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | LPAC | 0x200 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | AQE0 | 0x100 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | AQE1 | 0x100 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | DDE_BR | 0x100 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | DDE_BV | 0x100 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | BR | 0x8000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | BV | 0x8000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | LPAC | 0x8000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | AQE0 | 0x8000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | AQE1 | 0x8000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | DDE_BR | 0x8000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | DDE_BV | 0x8000 |
| CP_RESOURCE_TABLE_DBG_ADDR_BV | CP_RESOURCE_TABLE_DBG_DATA_BV | UNSLICE | NONE | 0x4100 |
| CP_FIFO_DBG_ADDR_LPAC | CP_FIFO_DBG_DATA_LPAC | UNSLICE | NONE | 0x40 |
| CP_FIFO_DBG_ADDR_DDE_PIPE | CP_FIFO_DBG_DATA_DDE_PIPE | UNSLICE | DDE_BR | 0x1101 |
| CP_FIFO_DBG_ADDR_DDE_PIPE | CP_FIFO_DBG_DATA_DDE_PIPE | UNSLICE | DDE_BV | 0x1101 |

CP memory pool (read with `CP_CHICKEN_DBG_PIPE` bit 2 and, per slice, `CP_SLICE_CHICKEN_DBG_PIPE` bit 2 set to
freeze it; clear both afterwards):

| ADDR register | DATA register | Region | Pipe | Count (dwords) |
|---|---|---|---|---|
| CP_MEM_POOL_DBG_ADDR_PIPE | CP_MEM_POOL_DBG_DATA_PIPE | UNSLICE | BR | 0x2400 |
| CP_MEM_POOL_DBG_ADDR_PIPE | CP_MEM_POOL_DBG_DATA_PIPE | UNSLICE | BV | 0x2400 |
| CP_SLICE_MEM_POOL_DBG_ADDR_PIPE | CP_SLICE_MEM_POOL_DBG_DATA_PIPE | SLICE | BR | 0x2400 |
| CP_SLICE_MEM_POOL_DBG_ADDR_PIPE | CP_SLICE_MEM_POOL_DBG_DATA_PIPE | SLICE | BV | 0x2400 |

Plain register lists (crash dumper or AHB): `gen8_0_0_gpu_registers` (UNSLICE); `gen8_0_0_gpu_slice_registers` (SLICE); `gen8_0_0_dbgc_registers` (UNSLICE); `gen8_0_0_dbgc_slice_registers` (SLICE); `gen8_0_0_cx_dbgc_registers` (UNSLICE).

Registers read over AHB before the crash dumper runs: `gen8_0_0_gbif_registers` (UNSLICE); `gen8_0_0_ahb_precd_gpu_registers` (UNSLICE); `gen8_0_0_ahb_precd_gpu_slice_slice_registers` (SLICE); `gen8_0_0_ahb_secure_gpu_registers` (UNSLICE).

GMU GX-side lists: `gen8_0_0_gmugx_registers` (UNSLICE); `gen8_0_0_gx_clkctl_ahb2phy_broadcast_swman_registers` (UNSLICE); `gen8_0_0_gx_clkctl_ahb2phy_swman_registers` (UNSLICE); `gen8_0_0_gx_clkctl_pll0_cm_pll_taycan_common_registers` (UNSLICE); `gen8_0_0_gx_clkctl_gx_clkctl_reg_registers` (UNSLICE); `gen8_0_0_acd_acd_mnd_registers` (UNSLICE); `gen8_0_0_gmugx_slice_registers` (SLICE).

External blocks (GMU, clock controllers, power): `gen8_0_0_gdpm_lkg_registers`, `gen8_0_0_gpu_cc_ahb2phy_broadcast_swman_registers`, `gen8_0_0_gpu_cc_ahb2phy_swman_registers`, `gen8_0_0_gpu_cc_gpu_cc_reg_registers`, `gen8_0_0_gpu_cc_pll0_cm_pll_taycan_common_registers`, `gen8_0_0_cpr_registers`.

CP registers per pipe:

| Cluster | Region | Pipe | Context | Ranges | Sub-block select |
|---|---|---|---|---|---|
| NONE | UNSLICE | NONE | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_none_registers` |  |
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_br_registers` |  |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_cp_slice_cp_pipe_br_registers` |  |
| NONE | UNSLICE | BV | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_bv_registers` |  |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_0_0_cp_slice_cp_pipe_bv_registers` |  |
| NONE | UNSLICE | LPAC | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_lpac_registers` |  |
| NONE | UNSLICE | AQE0 | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_aqe0_registers` |  |
| NONE | UNSLICE | AQE1 | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_aqe1_registers` |  |
| NONE | UNSLICE | DDE_BR | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_dde_br_registers` |  |
| NONE | UNSLICE | DDE_BV | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_dde_bv_registers` |  |

Cluster (MVC) registers:

| Cluster | Region | Pipe | Context | Ranges | Sub-block select |
|---|---|---|---|---|---|
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_pipe_br_registers` |  |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_slice_pipe_br_registers` |  |
| NONE | UNSLICE | BV | NON_CONTEXT | `gen8_0_0_non_context_pipe_bv_registers` |  |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_0_0_non_context_slice_pipe_bv_registers` |  |
| NONE | UNSLICE | LPAC | NON_CONTEXT | `gen8_0_0_non_context_pipe_lpac_registers` |  |
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_pipe_br_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_slice_pipe_br_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_slice_pipe_br_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| VPC_VS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_gras_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_gras_slice_pipe_br_cluster_vpc_vs_registers` |  |
| GRAS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_gras_slice_pipe_br_cluster_gras_registers` |  |
| GRAS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_gras_slice_pipe_br_cluster_gras_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_gras_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_gras_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| GRAS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_gras_slice_pipe_bv_cluster_gras_registers` |  |
| GRAS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_gras_slice_pipe_bv_cluster_gras_registers` |  |
| FE_US | UNSLICE | BR | FORCE_CTXT_0 | `gen8_0_0_pc_pipe_br_cluster_fe_us_registers` |  |
| FE_US | UNSLICE | BR | FORCE_CTXT_1 | `gen8_0_0_pc_pipe_br_cluster_fe_us_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_pc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_pc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_US | UNSLICE | BV | FORCE_CTXT_0 | `gen8_0_0_pc_pipe_bv_cluster_fe_us_registers` |  |
| FE_US | UNSLICE | BV | FORCE_CTXT_1 | `gen8_0_0_pc_pipe_bv_cluster_fe_us_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_pc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_pc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vfd_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vfd_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vfd_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vfd_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_fe_s_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_US | UNSLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_pipe_br_cluster_vpc_us_registers` |  |
| VPC_US | UNSLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_pipe_br_cluster_vpc_us_registers` |  |
| VPC_PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_ps_registers` |  |
| VPC_PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_ps_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_fe_s_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_US | UNSLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_pipe_bv_cluster_vpc_us_registers` |  |
| VPC_US | UNSLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_pipe_bv_cluster_vpc_us_registers` |  |
| VPC_PS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers` |  |
| VPC_PS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers` |  |

SP/TP registers read through `SP_READ_SEL` and the `SP_AHB_READ_APERTURE` window (0xc000) at the given base:

| Cluster | Region | SPs | uSPTPs | State type | Pipe | Context | Location | Ranges | Register base |
|---|---|---|---|---|---|---|---|---|---|
| NONE | UNSLICE | 2 | 1 | SP_NCTX_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_non_context_sp_pipe_br_hlsq_state_registers` | 0xae00 |
| NONE | UNSLICE | 2 | 1 | SP_NCTX_REG | BR | 0 | SP_TOP | `gen8_0_0_non_context_sp_pipe_br_sp_top_registers` | 0xae00 |
| NONE | UNSLICE | 2 | 1 | SP_NCTX_REG | BR | 0 | USPTP | `gen8_0_0_non_context_sp_pipe_br_usptp_registers` | 0xae00 |
| NONE | UNSLICE | 2 | 1 | TP0_NCTX_REG | BR | 0 | USPTP | `gen8_0_0_non_context_tpl1_pipe_br_usptp_registers` | 0xb600 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BR | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BR | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BR | 0 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BR | 0 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_usptp_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BV | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BV | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BV | 0 | USPTP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX0_3D_CVS_REG | BV | 0 | USPTP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BR | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BR | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BR | 1 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BV | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BV | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_CTX1_3D_CVS_REG | BV | 1 | USPTP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | BR | 0 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | BR | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | BR | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | BR | 0 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | BR | 0 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_usptp_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | LPAC | 0 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | LPAC | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | LPAC | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX0_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX1_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX1_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX1_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX1_3D_CPS_REG | BR | 1 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX1_3D_CPS_REG | BR | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX1_3D_CPS_REG | BR | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX1_3D_CPS_REG | BR | 1 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX2_3D_CPS_REG | BR | 2 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX2_3D_CPS_REG | BR | 2 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX3_3D_CPS_REG | BR | 3 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_CTX3_3D_CPS_REG | BR | 3 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | TP0_CTX0_3D_CVS_REG | BR | 0 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 2 | 1 | TP0_CTX0_3D_CVS_REG | BV | 0 | USPTP | `gen8_0_0_tpl1_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 2 | 1 | TP0_CTX1_3D_CVS_REG | BR | 1 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 2 | 1 | TP0_CTX1_3D_CVS_REG | BV | 1 | USPTP | `gen8_0_0_tpl1_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 2 | 1 | TP0_CTX0_3D_CPS_REG | BR | 0 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 2 | 1 | TP0_CTX0_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_0_0_tpl1_slice_pipe_lpac_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 2 | 1 | TP0_CTX1_3D_CPS_REG | BR | 1 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 2 | 1 | TP0_CTX2_3D_CPS_REG | BR | 2 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 2 | 1 | TP0_CTX3_3D_CPS_REG | BR | 3 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |

Shader-processor memories (read through `SP_READ_SEL` and the 0xc000 window, `Size` dwords each):

| State type | Size (dwords) | SPs | uSPTP | Pipe | Location | Region | Contexts |
|---|---|---|---|---|---|---|---|
| TP0_TMO_DATA | 0x200 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_SMO_DATA | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_MIPMAP_BASE_DATA | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_3 | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_1 | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_0_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_1_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_2_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_3_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_4_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_5_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_6_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_7_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_CB_RAM | 0x390 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_13_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_14_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_TAG | 0x100 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_2 | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_TMO_TAG | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_SMO_TAG | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_STATE_DATA | 0x40 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_HWAVE_RAM | 0x200 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_L0_INST_BUF | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_8_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_9_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_10_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_11_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_12_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| HLSQ_DATAPATH_DSTR_META | 0x600 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DATAPATH_DSTR_META | 0x20 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0xa0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0xc | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0x8 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x48 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x48 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_L2STC_TAG_RAM | 0x200 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_L2STC_INFO_CMD | 0x474 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 0x400 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 0x400 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_BE_CTXT_BUF_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM | 0x1c0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM | 0x1c0 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM | 0x300 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM | 0x180 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM_TAG | 0x40 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM_TAG | 0x40 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CVS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CVS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CPS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CPS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM | 0x540 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM | 0x540 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM | 0xb0 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_1 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x800 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x200 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM | 0x800 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM | 0x800 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM_TAG | 0x60 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM_TAG | 0x60 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_TAG | 0x600 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_TAG | 0x12 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x10 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x4 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM_TAG | 0x40 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM_TAG | 0x60 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM_TAG | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x3c0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x280 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x50 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM_TAG | 0x14 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM_TAG | 0xc | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_1 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_STPROC_META | 0x400 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0x188 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0x188 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0xc0 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_2 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DATAPATH_META | 0x20 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INDIRECT_META | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x34 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x34 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |

### 8.2 (A840), 8.5 (`gen8_2_0` tables)

Indexed CP state (write the index to the ADDR register through the pipe aperture, read the DATA register `Count` times):

| ADDR register | DATA register | Region | Pipe | Count (dwords) |
|---|---|---|---|---|
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | BR | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | BV | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | LPAC | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | AQE0 | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | AQE1 | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | DDE_BR | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | DDE_BV | 0x40 |
| CP_DRAW_STATE_ADDR_PIPE | CP_DRAW_STATE_DATA_PIPE | UNSLICE | BR | 0x200 |
| CP_DRAW_STATE_ADDR_PIPE | CP_DRAW_STATE_DATA_PIPE | UNSLICE | BV | 0x200 |
| CP_DRAW_STATE_ADDR_PIPE | CP_DRAW_STATE_DATA_PIPE | UNSLICE | LPAC | 0x200 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | BR | 0x800 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | BV | 0x800 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | LPAC | 0x200 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | AQE0 | 0x100 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | AQE1 | 0x100 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | DDE_BR | 0x200 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | DDE_BV | 0x200 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | BR | 0xa000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | BV | 0xa000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | LPAC | 0xa000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | AQE0 | 0xa000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | AQE1 | 0xa000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | DDE_BR | 0xa000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | DDE_BV | 0xa000 |
| CP_RESOURCE_TABLE_DBG_ADDR_BV | CP_RESOURCE_TABLE_DBG_DATA_BV | UNSLICE | NONE | 0x4100 |
| CP_FIFO_DBG_ADDR_LPAC | CP_FIFO_DBG_DATA_LPAC | UNSLICE | NONE | 0x40 |
| CP_FIFO_DBG_ADDR_DDE_PIPE | CP_FIFO_DBG_DATA_DDE_PIPE | UNSLICE | DDE_BR | 0x1101 |
| CP_FIFO_DBG_ADDR_DDE_PIPE | CP_FIFO_DBG_DATA_DDE_PIPE | UNSLICE | DDE_BV | 0x1101 |

CP memory pool (read with `CP_CHICKEN_DBG_PIPE` bit 2 and, per slice, `CP_SLICE_CHICKEN_DBG_PIPE` bit 2 set to
freeze it; clear both afterwards):

| ADDR register | DATA register | Region | Pipe | Count (dwords) |
|---|---|---|---|---|
| CP_MEM_POOL_DBG_ADDR_PIPE | CP_MEM_POOL_DBG_DATA_PIPE | UNSLICE | BR | 0x2400 |
| CP_MEM_POOL_DBG_ADDR_PIPE | CP_MEM_POOL_DBG_DATA_PIPE | UNSLICE | BV | 0x2400 |
| CP_SLICE_MEM_POOL_DBG_ADDR_PIPE | CP_SLICE_MEM_POOL_DBG_DATA_PIPE | SLICE | BR | 0x2400 |
| CP_SLICE_MEM_POOL_DBG_ADDR_PIPE | CP_SLICE_MEM_POOL_DBG_DATA_PIPE | SLICE | BV | 0x2400 |

Plain register lists (crash dumper or AHB): `gen8_2_0_gpu_registers` (UNSLICE); `gen8_2_0_gpu_slice_registers` (SLICE); `gen8_2_0_cx_misc_registers` (UNSLICE); `gen8_2_0_dbgc_registers` (UNSLICE); `gen8_2_0_dbgc_slice_registers` (SLICE); `gen8_2_0_cx_dbgc_registers` (UNSLICE).

Registers read over AHB before the crash dumper runs: `gen8_2_0_gbif_registers` (UNSLICE); `gen8_2_0_ahb_precd_gpu_registers` (UNSLICE); `gen8_2_0_ahb_precd_gpu_slice_registers` (SLICE); `gen8_2_0_ahb_secure_gpu_registers` (UNSLICE).

GMU GX-side lists: `gen8_2_0_gmugx_registers` (UNSLICE); `gen8_2_0_gmugx_slice_registers` (SLICE); `gen8_2_0_gmuao_registers` (UNSLICE); `gen8_2_0_gx_clkctl_gx_clkctl_reg_registers` (UNSLICE); `gen8_2_0_gx_clkctl_ahb2phy_broadcast_swman_registers` (UNSLICE); `gen8_2_0_gx_clkctl_pll0_cm_pll_taycan_common_registers` (UNSLICE); `gen8_2_0_gx_clkctl_ahb2phy_swman_registers` (UNSLICE); `gen8_2_0_acd_acd_mnd_registers` (UNSLICE).

External blocks (GMU, clock controllers, power): `gen8_2_0_gdpm_lkg_registers`, `gen8_2_0_gpu_cc_ahb2phy_swman_registers`, `gen8_2_0_cpr_registers`, `gen8_2_0_cpr_gmxc_registers`, `gen8_2_0_gpu_cc_ahb2phy_broadcast_swman_registers`, `gen8_2_0_gpu_cc_pll0_cm_pll_taycan_common_registers`, `gen8_2_0_gpu_cc_gpu_cc_reg_registers`.

CP registers per pipe:

| Cluster | Region | Pipe | Context | Ranges | Sub-block select |
|---|---|---|---|---|---|
| NONE | UNSLICE | NONE | NON_CONTEXT | `gen8_2_0_cp_cp_pipe_none_registers` |  |
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_2_0_cp_cp_pipe_br_registers` |  |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_2_0_cp_slice_cp_pipe_br_registers` |  |
| NONE | UNSLICE | BV | NON_CONTEXT | `gen8_2_0_cp_cp_pipe_bv_registers` |  |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_2_0_cp_slice_cp_pipe_bv_registers` |  |
| NONE | UNSLICE | LPAC | NON_CONTEXT | `gen8_2_0_cp_cp_pipe_lpac_registers` |  |
| NONE | UNSLICE | AQE0 | NON_CONTEXT | `gen8_2_0_cp_cp_pipe_aqe0_registers` |  |
| NONE | UNSLICE | AQE1 | NON_CONTEXT | `gen8_2_0_cp_cp_pipe_aqe1_registers` |  |
| NONE | UNSLICE | DDE_BR | NON_CONTEXT | `gen8_2_0_cp_cp_pipe_dde_br_registers` |  |
| NONE | UNSLICE | DDE_BV | NON_CONTEXT | `gen8_2_0_cp_cp_pipe_dde_bv_registers` |  |

Cluster (MVC) registers:

| Cluster | Region | Pipe | Context | Ranges | Sub-block select |
|---|---|---|---|---|---|
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_2_0_non_context_pipe_br_registers` |  |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_2_0_non_context_slice_pipe_br_registers` |  |
| NONE | UNSLICE | BV | NON_CONTEXT | `gen8_2_0_non_context_pipe_bv_registers` |  |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_2_0_non_context_slice_pipe_bv_registers` |  |
| NONE | UNSLICE | LPAC | NON_CONTEXT | `gen8_2_0_non_context_pipe_lpac_registers` |  |
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_2_0_non_context_rb_pipe_br_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_2_0_non_context_rb_slice_pipe_br_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_2_0_non_context_rb_slice_pipe_br_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_2_0_non_context_rb_slice_pipe_bv_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_2_0_non_context_rb_slice_pipe_bv_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| PS | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_rb_slice_pipe_br_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| PS | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_rb_slice_pipe_br_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| PS | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_rb_slice_pipe_br_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| PS | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_rb_slice_pipe_br_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| PS | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_rb_slice_pipe_bv_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| PS | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_rb_slice_pipe_bv_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = 0 |
| PS | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_rb_slice_pipe_bv_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| PS | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_rb_slice_pipe_bv_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = 0x9 |
| VPC_VS | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_gras_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_gras_slice_pipe_br_cluster_vpc_vs_registers` |  |
| GRAS | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_gras_slice_pipe_br_cluster_gras_registers` |  |
| GRAS | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_gras_slice_pipe_br_cluster_gras_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_gras_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_gras_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| GRAS | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_gras_slice_pipe_bv_cluster_gras_registers` |  |
| GRAS | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_gras_slice_pipe_bv_cluster_gras_registers` |  |
| FE_US | UNSLICE | BR | FORCE_CTXT_0 | `gen8_2_0_pc_pipe_br_cluster_fe_us_registers` |  |
| FE_US | UNSLICE | BR | FORCE_CTXT_1 | `gen8_2_0_pc_pipe_br_cluster_fe_us_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_pc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_pc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_US | UNSLICE | BV | FORCE_CTXT_0 | `gen8_2_0_pc_pipe_bv_cluster_fe_us_registers` |  |
| FE_US | UNSLICE | BV | FORCE_CTXT_1 | `gen8_2_0_pc_pipe_bv_cluster_fe_us_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_pc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_pc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_vfd_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_vfd_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_vfd_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_vfd_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_vpc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_vpc_slice_pipe_br_cluster_fe_s_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_vpc_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_vpc_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_US | UNSLICE | BR | FORCE_CTXT_0 | `gen8_2_0_vpc_pipe_br_cluster_vpc_us_registers` |  |
| VPC_US | UNSLICE | BR | FORCE_CTXT_1 | `gen8_2_0_vpc_pipe_br_cluster_vpc_us_registers` |  |
| VPC_PS | SLICE | BR | FORCE_CTXT_0 | `gen8_2_0_vpc_slice_pipe_br_cluster_vpc_ps_registers` |  |
| VPC_PS | SLICE | BR | FORCE_CTXT_1 | `gen8_2_0_vpc_slice_pipe_br_cluster_vpc_ps_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_vpc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_vpc_slice_pipe_bv_cluster_fe_s_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_US | UNSLICE | BV | FORCE_CTXT_0 | `gen8_2_0_vpc_pipe_bv_cluster_vpc_us_registers` |  |
| VPC_US | UNSLICE | BV | FORCE_CTXT_1 | `gen8_2_0_vpc_pipe_bv_cluster_vpc_us_registers` |  |
| VPC_PS | SLICE | BV | FORCE_CTXT_0 | `gen8_2_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers` |  |
| VPC_PS | SLICE | BV | FORCE_CTXT_1 | `gen8_2_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers` |  |

SP/TP registers read through `SP_READ_SEL` and the `SP_AHB_READ_APERTURE` window (0xc000) at the given base:

| Cluster | Region | SPs | uSPTPs | State type | Pipe | Context | Location | Ranges | Register base |
|---|---|---|---|---|---|---|---|---|---|
| NONE | UNSLICE | 2 | 1 | SP_NCTX_REG | NONE | 0 | HLSQ_STATE | `gen8_2_0_non_context_sp_pipe_none_hlsq_state_registers` | 0xae00 |
| NONE | UNSLICE | 2 | 1 | SP_NCTX_REG | NONE | 0 | SP_TOP | `gen8_2_0_non_context_sp_pipe_none_sp_top_registers` | 0xae00 |
| NONE | UNSLICE | 2 | 1 | SP_NCTX_REG | NONE | 0 | USPTP | `gen8_2_0_non_context_sp_pipe_none_usptp_registers` | 0xae00 |
| NONE | UNSLICE | 2 | 1 | TP0_NCTX_REG | NONE | 0 | USPTP | `gen8_2_0_non_context_tpl1_pipe_none_usptp_registers` | 0xb600 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 2 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 3 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 4 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 5 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 6 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 7 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 2 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 3 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 4 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 5 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 6 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 7 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 0 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 1 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 0 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 1 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 2 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 3 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 0 | USPTP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 1 | USPTP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BR | 0 | USPTP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_usptp_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 2 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 3 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 4 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 5 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 6 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 7 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 2 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 3 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 4 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 5 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 6 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 7 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 0 | SP_TOP | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 1 | SP_TOP | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 0 | SP_TOP | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 1 | SP_TOP | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 0 | USPTP | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 1 | USPTP | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | SP_3D_CVS_REG | BV | 0 | USPTP | `gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 2 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 3 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 4 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 5 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 6 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 7 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 2 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 3 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 4 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 5 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 6 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 7 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 0 | HLSQ_DP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 1 | HLSQ_DP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 0 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 1 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 0 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 1 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 2 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 3 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 4 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 5 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 6 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 7 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 8 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 9 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 10 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 11 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 12 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 13 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 14 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 15 | SP_TOP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 0 | USPTP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 1 | USPTP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | BR | 0 | USPTP | `gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_usptp_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | LPAC | 0 | HLSQ_DP | `gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | LPAC | 0 | SP_TOP | `gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | LPAC | 0 | SP_TOP | `gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 2 | 1 | SP_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 2 | 1 | TP_3D_CVS_REG | BR | 0 | USPTP | `gen8_2_0_tpl1_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 2 | 1 | TP_3D_CVS_REG | BR | 1 | USPTP | `gen8_2_0_tpl1_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 2 | 1 | TP_3D_CVS_REG | BV | 0 | USPTP | `gen8_2_0_tpl1_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 2 | 1 | TP_3D_CVS_REG | BV | 1 | USPTP | `gen8_2_0_tpl1_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 2 | 1 | TP_3D_CPS_REG | BR | 0 | USPTP | `gen8_2_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 2 | 1 | TP_3D_CPS_REG | BR | 1 | USPTP | `gen8_2_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 2 | 1 | TP_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_2_0_tpl1_slice_pipe_lpac_cluster_sp_ps_usptp_registers` | 0xb000 |

Shader-processor memories (read through `SP_READ_SEL` and the 0xc000 window, `Size` dwords each):

| State type | Size (dwords) | SPs | uSPTP | Pipe | Location | Region | Contexts |
|---|---|---|---|---|---|---|---|
| TP0_TMO_DATA | 0x200 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_TMO_DATA | 0x200 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| TP0_SMO_DATA | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_SMO_DATA | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| TP0_MIPMAP_BASE_DATA | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_MIPMAP_BASE_DATA | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_DATA_RAM | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 15 |
| SP_LB_DATA_RAM | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 15 |
| SP_INST_DATA_RAM | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 4 |
| SP_INST_DATA_RAM | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 4 |
| SP_STH | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_STH | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_EVQ | 0x200 | 2 | SPTOP | BR | SP_TOP | SLICE | 1 |
| SP_EVQ | 0x200 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_EVQ | 0x200 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_EVQ | 0x40 | 2 | SPTOP | BV | SP_TOP | SLICE | 1 |
| SP_EVQ | 0x40 | 2 | uSPTP0 | BV | USPTP | SLICE | 1 |
| SP_EVQ | 0x40 | 2 | uSPTP1 | BV | USPTP | SLICE | 1 |
| SP_EVQ | 0x40 | 2 | SPTOP | LPAC | SP_TOP | SLICE | 1 |
| SP_EVQ | 0x40 | 2 | uSPTP0 | LPAC | USPTP | SLICE | 1 |
| SP_EVQ | 0x40 | 2 | uSPTP1 | LPAC | USPTP | SLICE | 1 |
| SP_CONSMNG | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_CONSMNG | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| HLSQ_INST_DATA_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 4 |
| SP_CB_RAM | 0x390 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_CB_RAM | 0x390 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_INST_TAG | 0x100 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_TAG | 0x100 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_TMO_TAG | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_TMO_TAG | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_SMO_TAG | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_SMO_TAG | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_STATE_DATA | 0x40 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_STATE_DATA | 0x40 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_HWAVE_RAM | 0x200 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_HWAVE_RAM | 0x200 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_L0_INST_BUF | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_L0_INST_BUF | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| HLSQ_DATAPATH_DSTR_META | 0x600 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DATAPATH_DSTR_META | 0x20 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0xa0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0xc | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0x8 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x48 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x48 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_L2STC_TAG_RAM | 0x200 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_L2STC_INFO_CMD | 0x474 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 0x400 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 0x400 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_BE_CTXT_BUF_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 2 |
| HLSQ_CHUNK_CVS_RAM | 0x1c0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM | 0x1c0 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM | 0x300 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM | 0x180 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM_TAG | 0x40 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM_TAG | 0x40 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CVS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CVS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CPS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CPS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM | 0x540 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM | 0x540 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 2 |
| HLSQ_CPS_MISC_RAM | 0xb0 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 2 |
| HLSQ_CPS_MISC_RAM_1 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM | 0x800 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 2 |
| HLSQ_GFX_CPS_CONST_RAM | 0x800 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 2 |
| HLSQ_CVS_MISC_RAM_TAG | 0x60 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM_TAG | 0x60 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_TAG | 0x600 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_TAG | 0x12 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x10 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x4 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM_TAG | 0x40 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM_TAG | 0x60 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM_TAG | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x3c0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x280 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x50 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM_TAG | 0x14 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM_TAG | 0xc | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_STPROC_META | 0x400 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0x188 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0x188 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0xc0 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DATAPATH_META | 0x20 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INDIRECT_META | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x34 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x34 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |

### 8.3 (A810), 8.8, 8.17 (`gen8_3_0` tables)

Indexed CP state (write the index to the ADDR register through the pipe aperture, read the DATA register `Count` times):

| ADDR register | DATA register | Region | Pipe | Count (dwords) |
|---|---|---|---|---|
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | BR | 0x40 |
| CP_SQE_STAT_ADDR_PIPE | CP_SQE_STAT_DATA_PIPE | UNSLICE | BV | 0x40 |
| CP_DRAW_STATE_ADDR_PIPE | CP_DRAW_STATE_DATA_PIPE | UNSLICE | BR | 0x200 |
| CP_DRAW_STATE_ADDR_PIPE | CP_DRAW_STATE_DATA_PIPE | UNSLICE | BV | 0x200 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | BR | 0x800 |
| CP_ROQ_DBG_ADDR_PIPE | CP_ROQ_DBG_DATA_PIPE | UNSLICE | BV | 0x800 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | BR | 0x8000 |
| CP_SQE_UCODE_DBG_ADDR_PIPE | CP_SQE_UCODE_DBG_DATA_PIPE | UNSLICE | BV | 0x8000 |
| CP_RESOURCE_TABLE_DBG_ADDR_BV | CP_RESOURCE_TABLE_DBG_DATA_BV | UNSLICE | NONE | 0x4100 |
| CP_FIFO_DBG_ADDR_DDE_PIPE | CP_FIFO_DBG_DATA_DDE_PIPE | UNSLICE | DDE_BR | 0x1101 |
| CP_FIFO_DBG_ADDR_DDE_PIPE | CP_FIFO_DBG_DATA_DDE_PIPE | UNSLICE | DDE_BV | 0x1101 |

GMU GX-side lists: `gen8_3_0_gmugx_registers` (UNSLICE); `gen8_3_0_gmugx_slice_registers` (SLICE).

External blocks (GMU, clock controllers, power): `gen8_3_0_gdpm_lkg_registers`, `gen8_0_0_gpu_cc_ahb2phy_broadcast_swman_registers`, `gen8_0_0_gpu_cc_ahb2phy_swman_registers`, `gen8_3_0_gpu_cc_gpu_cc_reg_registers`, `gen8_3_0_gpu_cc_pll0_cm_pll_lucid_ole_registers`, `gen8_3_0_acd_acd_mnd_registers`, `gen8_0_0_gx_clkctl_ahb2phy_broadcast_swman_registers`, `gen8_0_0_gx_clkctl_ahb2phy_swman_registers`, `gen8_3_0_gx_clkctl_pll0_cm_pll_lucid_ole_registers`, `gen8_3_0_gx_clkctl_gx_clkctl_reg_registers`.

CP registers per pipe:

| Cluster | Region | Pipe | Context | Ranges | Sub-block select |
|---|---|---|---|---|---|
| NONE | UNSLICE | NONE | NON_CONTEXT | `gen8_3_0_cp_cp_pipe_none_registers` |  |
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_br_registers` |  |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_cp_slice_cp_pipe_br_registers` |  |
| NONE | UNSLICE | BV | NON_CONTEXT | `gen8_0_0_cp_cp_pipe_bv_registers` |  |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_0_0_cp_slice_cp_pipe_bv_registers` |  |
| NONE | UNSLICE | LPAC | NON_CONTEXT | `gen8_3_0_cp_cp_pipe_lpac_registers` |  |
| NONE | UNSLICE | AQE0 | NON_CONTEXT | `gen8_3_0_cp_cp_pipe_aqe0_registers` |  |
| NONE | UNSLICE | AQE1 | NON_CONTEXT | `gen8_3_0_cp_cp_pipe_aqe1_registers` |  |
| NONE | UNSLICE | DDE_BR | NON_CONTEXT | `gen8_3_0_cp_cp_pipe_dde_br_registers` |  |
| NONE | UNSLICE | DDE_BV | NON_CONTEXT | `gen8_3_0_cp_cp_pipe_dde_bv_registers` |  |

Cluster (MVC) registers:

| Cluster | Region | Pipe | Context | Ranges | Sub-block select |
|---|---|---|---|---|---|
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_pipe_br_registers` |  |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_slice_pipe_br_registers` |  |
| NONE | UNSLICE | BV | NON_CONTEXT | `gen8_0_0_non_context_pipe_bv_registers` |  |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_0_0_non_context_slice_pipe_bv_registers` |  |
| NONE | UNSLICE | LPAC | NON_CONTEXT | `gen8_0_0_non_context_pipe_lpac_registers` |  |
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_pipe_br_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rbp_sel |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_slice_pipe_br_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rac_sel |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_slice_pipe_br_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rbp_sel |
| PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rac_sel |
| PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rac_sel |
| PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rbp_sel |
| PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rbp_sel |
| VPC_VS | SLICE | BR | FORCE_CTXT_0 | `gen8_3_0_gras_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_1 | `gen8_3_0_gras_slice_pipe_br_cluster_vpc_vs_registers` |  |
| GRAS | SLICE | BR | FORCE_CTXT_0 | `gen8_3_0_gras_slice_pipe_br_cluster_gras_registers` |  |
| GRAS | SLICE | BR | FORCE_CTXT_1 | `gen8_3_0_gras_slice_pipe_br_cluster_gras_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_0 | `gen8_3_0_gras_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_1 | `gen8_3_0_gras_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| GRAS | SLICE | BV | FORCE_CTXT_0 | `gen8_3_0_gras_slice_pipe_bv_cluster_gras_registers` |  |
| GRAS | SLICE | BV | FORCE_CTXT_1 | `gen8_3_0_gras_slice_pipe_bv_cluster_gras_registers` |  |
| FE_US | UNSLICE | BR | FORCE_CTXT_0 | `gen8_0_0_pc_pipe_br_cluster_fe_us_registers` |  |
| FE_US | UNSLICE | BR | FORCE_CTXT_1 | `gen8_0_0_pc_pipe_br_cluster_fe_us_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_pc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_pc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_US | UNSLICE | BV | FORCE_CTXT_0 | `gen8_0_0_pc_pipe_bv_cluster_fe_us_registers` |  |
| FE_US | UNSLICE | BV | FORCE_CTXT_1 | `gen8_0_0_pc_pipe_bv_cluster_fe_us_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_pc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_pc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vfd_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vfd_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vfd_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vfd_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_fe_s_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_US | UNSLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_pipe_br_cluster_vpc_us_registers` |  |
| VPC_US | UNSLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_pipe_br_cluster_vpc_us_registers` |  |
| VPC_PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_ps_registers` |  |
| VPC_PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_ps_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_fe_s_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_US | UNSLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_pipe_bv_cluster_vpc_us_registers` |  |
| VPC_US | UNSLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_pipe_bv_cluster_vpc_us_registers` |  |
| VPC_PS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers` |  |
| VPC_PS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers` |  |

SP/TP registers read through `SP_READ_SEL` and the `SP_AHB_READ_APERTURE` window (0xc000) at the given base:

| Cluster | Region | SPs | uSPTPs | State type | Pipe | Context | Location | Ranges | Register base |
|---|---|---|---|---|---|---|---|---|---|
| NONE | UNSLICE | 1 | 2 | SP_NCTX_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_non_context_sp_pipe_br_hlsq_state_registers` | 0xae00 |
| NONE | UNSLICE | 1 | 2 | SP_NCTX_REG | BR | 0 | SP_TOP | `gen8_0_0_non_context_sp_pipe_br_sp_top_registers` | 0xae00 |
| NONE | UNSLICE | 1 | 2 | SP_NCTX_REG | BR | 0 | USPTP | `gen8_0_0_non_context_sp_pipe_br_sp_top_registers` | 0xae00 |
| NONE | UNSLICE | 1 | 2 | SP_NCTX_REG | BR | 0 | HLSQ_DP_STR | `gen8_3_0_non_context_sp_pipe_none_hlsq_dp_str_registers` | 0xae00 |
| NONE | UNSLICE | 1 | 2 | TP0_NCTX_REG | BR | 0 | USPTP | `gen8_0_0_non_context_tpl1_pipe_br_usptp_registers` | 0xb600 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BR | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BR | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BR | 0 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BR | 0 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_usptp_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BV | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BV | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BV | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BV | 0 | USPTP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX0_3D_CVS_REG | BV | 0 | USPTP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BR | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BR | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BR | 1 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BV | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_shared_const_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BV | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BV | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | SP_CTX1_3D_CVS_REG | BV | 1 | USPTP | `gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | BR | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | BR | 0 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | BR | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | BR | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | BR | 0 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | BR | 0 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_usptp_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | LPAC | 0 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | LPAC | 0 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | LPAC | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | LPAC | 0 | SP_TOP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX0_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX1_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX1_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX1_3D_CPS_REG | BR | 1 | HLSQ_STATE | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_shared_const_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX1_3D_CPS_REG | BR | 1 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX1_3D_CPS_REG | BR | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX1_3D_CPS_REG | BR | 1 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX1_3D_CPS_REG | BR | 1 | USPTP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX2_3D_CPS_REG | BR | 2 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX2_3D_CPS_REG | BR | 2 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX3_3D_CPS_REG | BR | 3 | HLSQ_DP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers` | 0xa800 |
| SP_PS | SLICE | 1 | 2 | SP_CTX3_3D_CPS_REG | BR | 3 | SP_TOP | `gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers` | 0xa800 |
| SP_VS | SLICE | 1 | 2 | TP0_CTX0_3D_CVS_REG | BR | 0 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 1 | 2 | TP0_CTX0_3D_CVS_REG | BV | 0 | USPTP | `gen8_0_0_tpl1_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 1 | 2 | TP0_CTX1_3D_CVS_REG | BR | 1 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_VS | SLICE | 1 | 2 | TP0_CTX1_3D_CVS_REG | BV | 1 | USPTP | `gen8_0_0_tpl1_slice_pipe_bv_cluster_sp_vs_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 1 | 2 | TP0_CTX0_3D_CPS_REG | BR | 0 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 1 | 2 | TP0_CTX0_3D_CPS_REG | LPAC | 0 | USPTP | `gen8_0_0_tpl1_slice_pipe_lpac_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 1 | 2 | TP0_CTX1_3D_CPS_REG | BR | 1 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 1 | 2 | TP0_CTX2_3D_CPS_REG | BR | 2 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |
| SP_PS | SLICE | 1 | 2 | TP0_CTX3_3D_CPS_REG | BR | 3 | USPTP | `gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers` | 0xb000 |

Shader-processor memories (read through `SP_READ_SEL` and the 0xc000 window, `Size` dwords each):

| State type | Size (dwords) | SPs | uSPTP | Pipe | Location | Region | Contexts |
|---|---|---|---|---|---|---|---|
| TP0_TMO_DATA | 0x200 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_SMO_DATA | 0x80 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_MIPMAP_BASE_DATA | 0x80 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_3 | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_1 | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_0_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_1_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_2_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_3_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_4_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_5_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_6_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_7_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_CB_RAM | 0x390 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_13_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_14_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_TAG | 0x100 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_2 | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_TMO_TAG | 0x80 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_SMO_TAG | 0x80 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_STATE_DATA | 0x40 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_HWAVE_RAM | 0x200 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_L0_INST_BUF | 0x80 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_8_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_9_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_10_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_11_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_12_DATA | 0x800 | 1 | uSPTP0 | BR | USPTP | SLICE | 1 |
| HLSQ_DATAPATH_DSTR_META | 0x600 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DATAPATH_DSTR_META | 0x20 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0xa0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0xc | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0x8 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x48 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x48 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_L2STC_TAG_RAM | 0x200 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_L2STC_INFO_CMD | 0x474 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 0x400 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 0x400 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_BE_CTXT_BUF_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM | 0x1c0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM | 0x1c0 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM | 0x300 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM_TAG | 0x40 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CVS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CVS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CPS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM | 0x540 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM | 0x540 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM | 0xb0 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_1 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x800 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x200 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM | 0x800 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM | 0x800 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM_TAG | 0x60 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM_TAG | 0x60 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_TAG | 0x600 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_TAG | 0x12 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x10 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x4 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM_TAG | 0x40 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM_TAG | 0x60 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM_TAG | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x3c0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x280 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x50 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM_TAG | 0x14 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM_TAG | 0xc | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_1 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_STPROC_META | 0x400 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0x188 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0x188 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0xc0 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_2 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DATAPATH_META | 0x20 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INDIRECT_META | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x34 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x34 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |

### 8.6 (A825) (`gen8_6_0` tables)

Plain register lists (crash dumper or AHB): `gen8_6_0_gpu_registers` (UNSLICE); `gen8_6_0_gpu_slice_registers` (SLICE); `gen8_0_0_dbgc_registers` (UNSLICE); `gen8_0_0_dbgc_slice_registers` (SLICE); `gen8_0_0_cx_dbgc_registers` (UNSLICE).

GMU GX-side lists: `gen8_0_0_gmugx_registers` (UNSLICE); `gen8_0_0_gx_clkctl_ahb2phy_broadcast_swman_registers` (UNSLICE); `gen8_0_0_gx_clkctl_ahb2phy_swman_registers` (UNSLICE); `gen8_6_0_gx_clkctl_pll0_cm_pll_lucid_ole_registers` (UNSLICE); `gen8_6_0_gx_clkctl_gx_clkctl_reg_registers` (UNSLICE); `gen8_6_0_acd_acd_registers` (UNSLICE); `gen8_0_0_gmugx_slice_registers` (SLICE).

External blocks (GMU, clock controllers, power): `gen8_0_0_gdpm_lkg_registers`, `gen8_0_0_gpu_cc_ahb2phy_broadcast_swman_registers`, `gen8_0_0_gpu_cc_ahb2phy_swman_registers`, `gen8_6_0_gpu_cc_gpu_cc_reg_registers`, `gen8_6_0_gpu_cc_pll0_cm_pll_lucid_ole_registers`, `gen8_6_0_cpr_registers`.

Cluster (MVC) registers:

| Cluster | Region | Pipe | Context | Ranges | Sub-block select |
|---|---|---|---|---|---|
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_pipe_br_registers` |  |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_6_0_non_context_slice_pipe_br_registers` |  |
| NONE | UNSLICE | BV | NON_CONTEXT | `gen8_0_0_non_context_pipe_bv_registers` |  |
| NONE | SLICE | BV | NON_CONTEXT | `gen8_6_0_non_context_slice_pipe_bv_registers` |  |
| NONE | UNSLICE | LPAC | NON_CONTEXT | `gen8_0_0_non_context_pipe_lpac_registers` |  |
| NONE | UNSLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_pipe_br_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rbp_sel |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_slice_pipe_br_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rac_sel |
| NONE | SLICE | BR | NON_CONTEXT | `gen8_0_0_non_context_rb_slice_pipe_br_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rbp_sel |
| PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rac_sel |
| PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rac_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rac_sel |
| PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rbp_sel |
| PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_rb_slice_pipe_br_cluster_ps_rbp_registers` | RB_SUB_BLOCK_SEL_CNTL = gen8_0_0_rb_rbp_sel |
| VPC_VS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_gras_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_gras_slice_pipe_br_cluster_vpc_vs_registers` |  |
| GRAS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_gras_slice_pipe_br_cluster_gras_registers` |  |
| GRAS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_gras_slice_pipe_br_cluster_gras_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_gras_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_gras_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| GRAS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_gras_slice_pipe_bv_cluster_gras_registers` |  |
| GRAS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_gras_slice_pipe_bv_cluster_gras_registers` |  |
| FE_US | UNSLICE | BR | FORCE_CTXT_0 | `gen8_0_0_pc_pipe_br_cluster_fe_us_registers` |  |
| FE_US | UNSLICE | BR | FORCE_CTXT_1 | `gen8_0_0_pc_pipe_br_cluster_fe_us_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_pc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_pc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_US | UNSLICE | BV | FORCE_CTXT_0 | `gen8_0_0_pc_pipe_bv_cluster_fe_us_registers` |  |
| FE_US | UNSLICE | BV | FORCE_CTXT_1 | `gen8_0_0_pc_pipe_bv_cluster_fe_us_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_pc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_pc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vfd_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vfd_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vfd_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vfd_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_fe_s_registers` |  |
| FE_S | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_fe_s_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_vs_registers` |  |
| VPC_US | UNSLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_pipe_br_cluster_vpc_us_registers` |  |
| VPC_US | UNSLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_pipe_br_cluster_vpc_us_registers` |  |
| VPC_PS | SLICE | BR | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_ps_registers` |  |
| VPC_PS | SLICE | BR | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_br_cluster_vpc_ps_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_fe_s_registers` |  |
| FE_S | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_fe_s_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_VS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers` |  |
| VPC_US | UNSLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_pipe_bv_cluster_vpc_us_registers` |  |
| VPC_US | UNSLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_pipe_bv_cluster_vpc_us_registers` |  |
| VPC_PS | SLICE | BV | FORCE_CTXT_0 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers` |  |
| VPC_PS | SLICE | BV | FORCE_CTXT_1 | `gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers` |  |

Shader-processor memories (read through `SP_READ_SEL` and the 0xc000 window, `Size` dwords each):

| State type | Size (dwords) | SPs | uSPTP | Pipe | Location | Region | Contexts |
|---|---|---|---|---|---|---|---|
| TP0_TMO_DATA | 0x200 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_TMO_DATA | 0x200 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| TP0_SMO_DATA | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_SMO_DATA | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| TP0_MIPMAP_BASE_DATA | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| TP0_MIPMAP_BASE_DATA | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_3 | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_3 | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_1 | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_1 | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_0_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_0_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_1_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_1_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_2_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_2_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_3_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_3_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_4_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_4_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_5_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_5_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_6_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_6_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_7_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_7_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_CB_RAM | 0x390 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_CB_RAM | 0x390 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_13_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_13_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_14_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_14_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_INST_TAG | 0x100 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_TAG | 0x100 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_2 | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_INST_DATA_2 | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_TMO_TAG | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_TMO_TAG | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_SMO_TAG | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_SMO_TAG | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_STATE_DATA | 0x40 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_STATE_DATA | 0x40 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_HWAVE_RAM | 0x200 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_HWAVE_RAM | 0x200 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_L0_INST_BUF | 0x80 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_L0_INST_BUF | 0x80 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_8_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_8_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_9_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_9_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_10_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_10_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_11_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_11_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| SP_LB_12_DATA | 0x800 | 2 | uSPTP0 | BR | USPTP | SLICE | 1 |
| SP_LB_12_DATA | 0x800 | 2 | uSPTP1 | BR | USPTP | SLICE | 1 |
| HLSQ_DATAPATH_DSTR_META | 0x600 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DATAPATH_DSTR_META | 0x20 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0xa0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0xc | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DESC_REMAP_META | 0x8 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x48 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x48 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_TOP_META | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_L2STC_TAG_RAM | 0x200 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_L2STC_INFO_CMD | 0x474 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_BE_CTXT_BUF_RAM_TAG | 0x100 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 0x400 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_BE_CTXT_BUF_RAM | 0x400 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_BE_CTXT_BUF_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM | 0x1c0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM | 0x1c0 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM | 0x300 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM | 0x180 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CVS_RAM_TAG | 0x40 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CHUNK_CPS_RAM_TAG | 0x40 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CVS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CVS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CPS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_ICB_CPS_CB_BASE_TAG | 0x10 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM | 0x540 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM | 0x540 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM | 0xb0 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_1 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x800 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM | 0x200 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM | 0x800 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM | 0x800 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM_TAG | 0x60 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CVS_MISC_RAM_TAG | 0x60 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_TAG | 0x600 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_CPS_MISC_RAM_TAG | 0x12 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x10 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_TAG | 0x4 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM_TAG | 0x40 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CVS_CONST_RAM_TAG | 0x40 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM_TAG | 0x60 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_CPS_CONST_RAM_TAG | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x3c0 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x280 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM | 0x50 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM_TAG | 0x14 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_GFX_LOCAL_MISC_RAM_TAG | 0xc | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_1 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_STPROC_META | 0x400 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0x188 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0x188 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_SLICE_BACKEND_META | 0xc0 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INST_RAM_2 | 0x800 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_DATAPATH_META | 0x20 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_FRONTEND_META | 0x80 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_INDIRECT_META | 0x10 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x34 | 1 | uSPTP0 | BR | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x34 | 1 | uSPTP0 | BV | HLSQ_STATE | UNSLICE | 1 |
| HLSQ_BACKEND_META | 0x20 | 1 | uSPTP0 | LPAC | HLSQ_STATE | UNSLICE | 1 |

### 8.9 (A829) (`gen8_9_0` tables)

External blocks (GMU, clock controllers, power): `gen8_2_0_gpu_cc_ahb2phy_broadcast_swman_registers`, `gen8_2_0_gdpm_lkg_registers`, `gen8_9_0_cpr_registers`, `gen8_2_0_gpu_cc_ahb2phy_swman_registers`, `gen8_9_0_gpu_cc_gpu_cc_reg_registers`, `gen8_2_0_gpu_cc_pll0_cm_pll_taycan_common_registers`.

## Register ranges

Each list is a set of inclusive word-offset ranges. "Block", "Region", "Pipe", "Cluster" and "Location" are KGSL's
annotations; a list without them is a plain list.

### gen8_0_0_acd_acd_mnd_registers

Block ACD_ACD_MND; REGION UNSLICE; Pipeline PIPE_NONE. 11 ranges, 68 registers.

0x1a400-0x1a416, 0x1a420-0x1a42d, 0x1a430-0x1a431, 0x1a435, 0x1a437, 0x1a43a, 0x1a442-0x1a44b, 0x1a44e-0x1a453,
0x1a456-0x1a458, 0x1a45b-0x1a45d, 0x1a45f-0x1a462

### gen8_0_0_ahb_precd_gpu_registers

Block AHB_PRECD. 1 ranges, 2 registers.

0x00012-0x00013

### gen8_0_0_ahb_precd_gpu_slice_slice_registers

Block AHB_PRECD; REGION SLICE. 1 ranges, 3 registers.

0x00580-0x00582

### gen8_0_0_ahb_secure_gpu_registers

Block AHB_SECURE. 3 ranges, 7 registers.

0x0f400, 0x0f800-0x0f803, 0x0fc00-0x0fc01

### gen8_0_0_cp_cp_pipe_aqe0_registers

Block CP; REGION UNSLICE; Pipeline PIPE_AQE0; Cluster CLUSTER_NONE. 10 ranges, 22 registers.

0x0084d, 0x008b0-0x008b4, 0x008b7-0x008b9, 0x008bb, 0x008f0-0x008f1, 0x008f4-0x008f5, 0x008f8-0x008f9,
0x00910-0x00913, 0x0091d, 0x00925

### gen8_0_0_cp_cp_pipe_aqe1_registers

Block CP; REGION UNSLICE; Pipeline PIPE_AQE1; Cluster CLUSTER_NONE. 10 ranges, 22 registers.

0x0084d, 0x008b0-0x008b4, 0x008b7-0x008b9, 0x008bb, 0x008f0-0x008f1, 0x008f4-0x008f5, 0x008f8-0x008f9,
0x00910-0x00913, 0x0091d, 0x00925

### gen8_0_0_cp_cp_pipe_br_registers

Block CP; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 8 ranges, 96 registers.

0x00830-0x00837, 0x0084d-0x0084f, 0x008a0-0x008b4, 0x008b7-0x008bb, 0x008f0-0x008f9, 0x00900-0x0091e,
0x00920-0x00926, 0x00930-0x0093a

### gen8_0_0_cp_cp_pipe_bv_registers

Block CP; REGION UNSLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 9 ranges, 72 registers.

0x00830-0x00835, 0x0084d-0x0084f, 0x008b0-0x008b4, 0x008b7-0x008bb, 0x008f0-0x008f9, 0x00900-0x00913,
0x00918-0x0091d, 0x00920-0x00925, 0x00930-0x0093a

### gen8_0_0_cp_cp_pipe_dde_br_registers

Block CP; REGION UNSLICE; Pipeline PIPE_DDE_BR; Cluster CLUSTER_NONE. 13 ranges, 30 registers.

0x0084d, 0x008b0-0x008b4, 0x008b7-0x008b9, 0x008bb, 0x008f0-0x008f1, 0x008f4-0x008f5, 0x008f8-0x008f9,
0x008fe-0x008ff, 0x00910-0x00913, 0x00918, 0x0091c-0x0091e, 0x00920-0x00921, 0x00924-0x00925

### gen8_0_0_cp_cp_pipe_dde_bv_registers

Block CP; REGION UNSLICE; Pipeline PIPE_DDE_BV; Cluster CLUSTER_NONE. 13 ranges, 29 registers.

0x0084d, 0x008b0-0x008b4, 0x008b7-0x008b9, 0x008bb, 0x008f0-0x008f1, 0x008f4-0x008f5, 0x008f8-0x008f9,
0x008fe-0x008ff, 0x00910-0x00913, 0x00918, 0x0091c-0x0091d, 0x00920-0x00921, 0x00924-0x00925

### gen8_0_0_cp_cp_pipe_lpac_registers

Block CP; REGION UNSLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_NONE. 9 ranges, 77 registers.

0x00830-0x00837, 0x0084d-0x0084f, 0x008a0-0x008b4, 0x008b7-0x008bb, 0x008f0-0x008f5, 0x008f8-0x008f9,
0x00900-0x00913, 0x00918-0x0091d, 0x00920-0x00925

### gen8_0_0_cp_cp_pipe_none_registers

Block CP; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE. 14 ranges, 307 registers.

0x00800-0x0081e, 0x00820-0x0082d, 0x00838-0x0083e, 0x00840-0x00847, 0x0084b-0x0084c, 0x00850-0x0088f,
0x008b5-0x008b6, 0x008c0-0x008cb, 0x008d0-0x008e4, 0x008e7-0x008ee, 0x008fa-0x008fd, 0x00928-0x00929,
0x00958-0x0095b, 0x00980-0x009ff

### gen8_0_0_cp_slice_cp_pipe_br_registers

Block CP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 4 ranges, 23 registers.

0x00b00-0x00b0c, 0x00b10, 0x00b80-0x00b84, 0x00b90-0x00b93

### gen8_0_0_cp_slice_cp_pipe_bv_registers

Block CP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 4 ranges, 23 registers.

0x00b00-0x00b0c, 0x00b10, 0x00b80-0x00b84, 0x00b90-0x00b93

### gen8_0_0_cpr_registers

Block CPR; REGION UNSLICE; Pipeline PIPE_NONE. 20 ranges, 479 registers.

0x26800-0x26805, 0x26808-0x2680c, 0x26814, 0x2681c, 0x26820-0x26838, 0x26840, 0x26848, 0x26850, 0x26880-0x2689f,
0x26980-0x269b0, 0x269c0-0x269c8, 0x269e0-0x269ee, 0x269fb-0x269ff, 0x26a02-0x26a07, 0x26a09-0x26a0b,
0x26a10-0x26b0f, 0x27440-0x27441, 0x27444, 0x27480-0x274a2, 0x274ac-0x274c4

### gen8_0_0_cx_dbgc_registers

Block CX_DBGC; REGION UNSLICE; Pipeline PIPE_NONE. 6 ranges, 75 registers.

0x18400-0x1841c, 0x1841e-0x1843d, 0x18440-0x18444, 0x18450-0x18455, 0x1846a, 0x18580-0x18581

### gen8_0_0_cx_misc_registers

Block CX_MISC; REGION UNSLICE; Pipeline PIPE_NONE. 7 ranges, 58 registers.

0x27800, 0x27810-0x27814, 0x27820-0x27824, 0x27828-0x2782a, 0x27832-0x27857, 0x27880-0x27883, 0x27c00-0x27c01

### gen8_0_0_dbgc_registers

Block DBGC; REGION UNSLICE; Pipeline PIPE_NONE. 21 ranges, 152 registers.

0x00600-0x0061c, 0x0061e-0x0063d, 0x00640-0x00644, 0x00650-0x00655, 0x00660, 0x00662-0x00668, 0x0066a,
0x00680-0x00685, 0x00700-0x00704, 0x00707-0x0070a, 0x0070f-0x00716, 0x00720-0x00724, 0x00730-0x00732, 0x00740,
0x00742-0x0074a, 0x00750-0x00755, 0x00759-0x0075c, 0x00760-0x00763, 0x00770, 0x00780-0x0078d, 0x00790

### gen8_0_0_dbgc_slice_registers

Block DBGC; REGION SLICE; Pipeline PIPE_NONE. 2 ranges, 61 registers.

0x007a0-0x007d5, 0x007e0-0x007e6

### gen8_0_0_gbif_registers

Block GBIF; REGION UNSLICE; Pipeline PIPE_NONE. 8 ranges, 59 registers.

0x03c00-0x03c0b, 0x03c40-0x03c42, 0x03c45-0x03c47, 0x03c49-0x03c4e, 0x03c50-0x03c57, 0x03cc0-0x03cc4,
0x03cc6-0x03cd5, 0x03ce0-0x03ce5

### gen8_0_0_gdpm_lkg_registers

Block GDPM_LKG; REGION UNSLICE; Pipeline PIPE_NONE. 8 ranges, 19 registers.

0x21c00, 0x21c08-0x21c09, 0x21c0e-0x21c0f, 0x21c4f-0x21c50, 0x21c52, 0x21c54-0x21c56, 0x21c58-0x21c5a,
0x21c5c-0x21c60

### gen8_0_0_gmu_registers

Block GMUAO', 'GMUCX', 'GMUCX_RAM; REGION UNSLICE; Pipeline PIPE_NONE. 156 ranges, 597 registers.

0x10001, 0x10003, 0x10401, 0x10403, 0x10801, 0x10803, 0x10c01, 0x10c03, 0x11001, 0x11003, 0x11401, 0x11403, 0x11801,
0x11803, 0x11c01, 0x11c03, 0x1f400-0x1f40b, 0x1f40f-0x1f411, 0x1f500, 0x1f507, 0x1f509-0x1f50b, 0x1f700-0x1f701,
0x1f704-0x1f706, 0x1f708-0x1f709, 0x1f70c-0x1f70d, 0x1f710-0x1f711, 0x1f713-0x1f716, 0x1f718-0x1f71d,
0x1f720-0x1f725, 0x1f729, 0x1f730-0x1f747, 0x1f750-0x1f75a, 0x1f75c, 0x1f780-0x1f781, 0x1f784-0x1f78b,
0x1f790-0x1f797, 0x1f7a0-0x1f7a7, 0x1f7b0-0x1f7b7, 0x1f7e0-0x1f7e1, 0x1f7e4-0x1f7e5, 0x1f7e8-0x1f7e9,
0x1f7ec-0x1f7ed, 0x1f800-0x1f804, 0x1f807-0x1f808, 0x1f80b-0x1f80c, 0x1f80f, 0x1f811, 0x1f813-0x1f817,
0x1f819-0x1f81c, 0x1f824-0x1f830, 0x1f840-0x1f842, 0x1f848, 0x1f84c, 0x1f850, 0x1f858-0x1f859, 0x1f868-0x1f869,
0x1f878-0x1f883, 0x1f930-0x1f931, 0x1f934-0x1f935, 0x1f938-0x1f939, 0x1f93c-0x1f93d, 0x1f940-0x1f941, 0x1f943,
0x1f948-0x1f94a, 0x1f94f-0x1f951, 0x1f954-0x1f955, 0x1f95d, 0x1f962-0x1f96b, 0x1f970, 0x1f97c-0x1f97e,
0x1f980-0x1f981, 0x1f984-0x1f986, 0x1f992-0x1f993, 0x1f996-0x1f99e, 0x1f9c0-0x1f9cf, 0x1f9f0-0x1f9f1,
0x1f9f8-0x1f9fa, 0x1f9fc, 0x1fa00-0x1fa03, 0x1fc00-0x1fc01, 0x1fc04-0x1fc07, 0x1fc10, 0x1fc14, 0x1fc18-0x1fc19,
0x1fc20, 0x1fc24-0x1fc26, 0x1fc30-0x1fc33, 0x1fc38-0x1fc3b, 0x1fc40-0x1fc49, 0x1fc50-0x1fc59, 0x1fc60-0x1fc7f,
0x1fca0-0x1fcef, 0x20000-0x20007, 0x20010-0x20015, 0x20018-0x2001a, 0x2001c-0x2001d, 0x20020-0x20021,
0x20024-0x20025, 0x2002a-0x2002c, 0x20030-0x20031, 0x20034-0x20036, 0x20080-0x20087, 0x20300-0x20301,
0x20304-0x20305, 0x20308-0x2030c, 0x20310-0x20314, 0x20318-0x2031a, 0x20320-0x20322, 0x20324-0x20326,
0x20328-0x2032a, 0x20330-0x20333, 0x20338, 0x20340-0x20345, 0x20348-0x20350, 0x20354-0x2035b, 0x20360-0x20367,
0x20370-0x20377, 0x23801, 0x23803, 0x23805, 0x23807, 0x23809, 0x2380b, 0x2380d, 0x2380f, 0x23811, 0x23813, 0x23815,
0x23817, 0x23819, 0x2381b, 0x2381d, 0x2381f-0x23820, 0x23822, 0x23824, 0x23826, 0x23828, 0x2382a, 0x2382c, 0x2382e,
0x23830, 0x23832, 0x23834, 0x23836, 0x23838, 0x2383a, 0x2383c, 0x2383e, 0x23840-0x23847, 0x23b00-0x23b01, 0x23b03,
0x23b05-0x23b0e, 0x23b10-0x23b13, 0x23b15-0x23b16, 0x23b28, 0x23b30

### gen8_0_0_gmugx_registers

Block GMUGX; REGION UNSLICE; Pipeline PIPE_NONE. 15 ranges, 174 registers.

0x0dc00-0x0dc0d, 0x0dc10-0x0dc11, 0x0dc13-0x0dc15, 0x0dc18-0x0dc1a, 0x0dc1c-0x0dc2f, 0x0dc40-0x0dc42,
0x0dc60-0x0dc7f, 0x0dc88-0x0dc90, 0x0dc98-0x0dc99, 0x0dca0-0x0dcbf, 0x0dcc8-0x0dcd0, 0x0dcd8-0x0dcd9,
0x0dce0-0x0dcff, 0x0dd08-0x0dd10, 0x0dd18-0x0dd19

### gen8_0_0_gmugx_slice_registers

Block GMUGX; REGION SLICE; Pipeline PIPE_NONE. 23 ranges, 312 registers.

0x0e400-0x0e401, 0x0e404-0x0e40a, 0x0e40e-0x0e42f, 0x0e438-0x0e440, 0x0e448-0x0e449, 0x0e450-0x0e46f,
0x0e478-0x0e480, 0x0e488-0x0e489, 0x0e490-0x0e4af, 0x0e4b8-0x0e4c0, 0x0e4c8-0x0e4c9, 0x0e4d0-0x0e4ef,
0x0e4f8-0x0e500, 0x0e508-0x0e509, 0x0e510-0x0e52f, 0x0e538-0x0e540, 0x0e548-0x0e549, 0x0e550-0x0e56f,
0x0e578-0x0e580, 0x0e588-0x0e589, 0x0e590-0x0e5af, 0x0e5b8-0x0e5c0, 0x0e5c8-0x0e5c9

### gen8_0_0_gpu_cc_ahb2phy_broadcast_swman_registers

Block GPU_CC_AHB2PHY_BROADCAST_SWMAN; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 256 registers.

0x24c00-0x24cff

### gen8_0_0_gpu_cc_ahb2phy_swman_registers

Block GPU_CC_AHB2PHY_SWMAN; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 6 registers.

0x24800-0x24805

### gen8_0_0_gpu_cc_gpu_cc_reg_registers

Block GPU_CC_GPU_CC_REG; REGION UNSLICE; Pipeline PIPE_NONE. 25 ranges, 130 registers.

0x25400-0x25404, 0x25800-0x25804, 0x25c00-0x25c04, 0x26000-0x26004, 0x26400-0x26406, 0x26415-0x2641d,
0x2641f-0x26440, 0x26443-0x26444, 0x26478-0x2647a, 0x26489-0x2648a, 0x2649c-0x2649e, 0x264a0-0x264a1,
0x264c5-0x264c7, 0x264e8-0x264ea, 0x264f9-0x264fc, 0x2650b, 0x2651c-0x2651e, 0x26540-0x2654b, 0x26554-0x26556,
0x26558-0x2655c, 0x2655e-0x2655f, 0x26563, 0x2656d-0x26573, 0x26576, 0x26578-0x2657a

### gen8_0_0_gpu_cc_pll0_cm_pll_taycan_common_registers

Block GPU_CC_PLL0_CM_PLL_TAYCAN_COMMON; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 14 registers.

0x24000-0x2400d

### gen8_0_0_gpu_registers

Block BROADCAST', 'GRAS', 'PC; REGION UNSLICE; Pipeline PIPE_NONE. 117 ranges, 1154 registers.

0x00000, 0x00002, 0x00008-0x0000d, 0x00010-0x00013, 0x00015-0x00016, 0x00018, 0x0001a, 0x0001c, 0x00028-0x0002b,
0x0002d-0x00039, 0x00040-0x00053, 0x00062-0x00066, 0x00069-0x0006e, 0x00071-0x00072, 0x00074, 0x00076-0x0007c,
0x0007f-0x0009a, 0x0009d-0x000af, 0x000b2-0x000d4, 0x000d7-0x000e2, 0x000e5-0x000e6, 0x000e9-0x000f1,
0x000f4-0x000f6, 0x000f9-0x00108, 0x0010b-0x0010e, 0x00111, 0x00114-0x0011c, 0x0011f-0x00121, 0x00125, 0x00127,
0x00129, 0x0012b-0x00131, 0x00134-0x00138, 0x0013a, 0x0013c-0x0013f, 0x00142-0x00150, 0x00153-0x00155,
0x00158-0x00159, 0x0015c, 0x00166-0x00179, 0x0019e-0x001a3, 0x001b0-0x002c9, 0x002e2-0x0036b, 0x00380-0x0039b,
0x003a4-0x003ab, 0x003b4-0x003c5, 0x003ce-0x003cf, 0x003e0, 0x003f0, 0x00440-0x00444, 0x00460, 0x00c02-0x00c04,
0x00c06, 0x00c10-0x00cd9, 0x00ce0-0x00d0c, 0x00df0-0x00df4, 0x00e01-0x00e04, 0x00e06-0x00e09, 0x00e0e-0x00e13,
0x00e15-0x00e16, 0x00e20-0x00e37, 0x0ec00-0x0ec01, 0x0ec05, 0x0ec07, 0x0ec0a, 0x0ec12, 0x0ec26-0x0ec28,
0x0ec2b-0x0ec2d, 0x0ec2f, 0x0ec40-0x0ec41, 0x0ec45, 0x0ec47, 0x0ec4a, 0x0ec52, 0x0ec66-0x0ec68, 0x0ec6b-0x0ec6d,
0x0ec6f, 0x0ec80-0x0ec81, 0x0ec85, 0x0ec87, 0x0ec8a, 0x0ec92, 0x0eca6-0x0eca8, 0x0ecab-0x0ecad, 0x0ecaf,
0x0ecc0-0x0ecc1, 0x0ecc5, 0x0ecc7, 0x0ecca, 0x0ecd2, 0x0ece6-0x0ece8, 0x0eceb-0x0eced, 0x0ecef, 0x0ed00-0x0ed01,
0x0ed05, 0x0ed07, 0x0ed0a, 0x0ed12, 0x0ed26-0x0ed28, 0x0ed2b-0x0ed2d, 0x0ed2f, 0x0ed40-0x0ed41, 0x0ed45, 0x0ed47,
0x0ed4a, 0x0ed52, 0x0ed66-0x0ed68, 0x0ed6b-0x0ed6d, 0x0ed6f, 0x0ed80-0x0ed81, 0x0ed85, 0x0ed87, 0x0ed8a, 0x0ed92,
0x0eda6-0x0eda8, 0x0edab-0x0edad, 0x0edaf

### gen8_0_0_gpu_slice_registers

Block BROADCAST', 'GRAS', 'PC; REGION SLICE; Pipeline PIPE_NONE. 12 ranges, 89 registers.

0x00500, 0x00580-0x00584, 0x00586-0x0058b, 0x0058f-0x00599, 0x005a0-0x005b3, 0x005c0, 0x005c2-0x005c6,
0x005e0-0x005e3, 0x005ec, 0x00f01-0x00f02, 0x00f04-0x00f0c, 0x00f20-0x00f37

### gen8_0_0_gras_slice_pipe_br_cluster_gras_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_GRAS. 13 ranges, 326 registers.

0x08080, 0x08086-0x08092, 0x080c0-0x080df, 0x08101-0x08110, 0x08130-0x0814f, 0x08200-0x08213, 0x08220-0x08225,
0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f, 0x0829f-0x082b7, 0x082d0-0x0832f, 0x08500-0x08508

### gen8_0_0_gras_slice_pipe_br_cluster_vpc_vs_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_VS. 8 ranges, 232 registers.

0x08200-0x08213, 0x08220-0x08225, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f, 0x0829f-0x082b7,
0x082d0-0x0832f, 0x08500-0x08508

### gen8_0_0_gras_slice_pipe_bv_cluster_gras_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_GRAS. 13 ranges, 326 registers.

0x08080, 0x08086-0x08092, 0x080c0-0x080df, 0x08101-0x08110, 0x08130-0x0814f, 0x08200-0x08213, 0x08220-0x08225,
0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f, 0x0829f-0x082b7, 0x082d0-0x0832f, 0x08500-0x08508

### gen8_0_0_gras_slice_pipe_bv_cluster_vpc_vs_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_VS. 8 ranges, 232 registers.

0x08200-0x08213, 0x08220-0x08225, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f, 0x0829f-0x082b7,
0x082d0-0x0832f, 0x08500-0x08508

### gen8_0_0_gx_clkctl_ahb2phy_broadcast_swman_registers

Block GX_CLKCTL_AHB2PHY_BROADCAST_SWMAN; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 256 registers.

0x19c00-0x19cff

### gen8_0_0_gx_clkctl_ahb2phy_swman_registers

Block GX_CLKCTL_AHB2PHY_SWMAN; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 6 registers.

0x19800-0x19805

### gen8_0_0_gx_clkctl_gx_clkctl_reg_registers

Block GX_CLKCTL_GX_CLKCTL_REG; REGION UNSLICE; Pipeline PIPE_NONE. 11 ranges, 83 registers.

0x1a000-0x1a004, 0x1a008-0x1a014, 0x1a017, 0x1a019, 0x1a022, 0x1a024-0x1a029, 0x1a03f-0x1a05d, 0x1a060-0x1a063,
0x1a065-0x1a066, 0x1a068-0x1a076, 0x1a078-0x1a07b

### gen8_0_0_gx_clkctl_pll0_cm_pll_taycan_common_registers

Block GX_CLKCTL_PLL0_CM_PLL_TAYCAN_COMMON; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 14 registers.

0x19000-0x1900d

### gen8_0_0_non_context_pipe_br_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 11 ranges, 1124 registers.

0x09600-0x09605, 0x09610-0x09617, 0x09620-0x09627, 0x09670-0x0967b, 0x09e00-0x09e04, 0x09e06-0x09e15,
0x09e17-0x09e23, 0x09e30-0x09e3f, 0x09e50-0x09e59, 0x09e60-0x09e65, 0x0d200-0x0d5ff

### gen8_0_0_non_context_pipe_bv_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION UNSLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 11 ranges, 1124 registers.

0x09600-0x09605, 0x09610-0x09617, 0x09620-0x09627, 0x09670-0x0967b, 0x09e00-0x09e04, 0x09e06-0x09e15,
0x09e17-0x09e23, 0x09e30-0x09e3f, 0x09e50-0x09e59, 0x09e60-0x09e65, 0x0d200-0x0d5ff

### gen8_0_0_non_context_pipe_lpac_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION UNSLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_NONE. 1 ranges, 1 registers.

0x00e14

### gen8_0_0_non_context_rb_pipe_br_rbp_registers

Block RB; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 4 ranges, 26 registers.

0x08f00-0x08f07, 0x08f10-0x08f15, 0x08f20-0x08f29, 0x08f30-0x08f31

### gen8_0_0_non_context_rb_slice_pipe_br_rac_registers

Block RB; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 5 ranges, 32 registers.

0x08e09-0x08e0b, 0x08e10-0x08e17, 0x08e51-0x08e5a, 0x08e69-0x08e6f, 0x08ea0-0x08ea3

### gen8_0_0_non_context_rb_slice_pipe_br_rbp_registers

Block RB; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 9 ranges, 28 registers.

0x08e01, 0x08e04, 0x08e06-0x08e08, 0x08e0c, 0x08e18-0x08e1c, 0x08e3b-0x08e40, 0x08e50, 0x08e5d, 0x08e77-0x08e7f

### gen8_0_0_non_context_slice_pipe_br_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 21 ranges, 300 registers.

0x08600-0x08602, 0x08610-0x08613, 0x08700-0x08703, 0x08710-0x08713, 0x08720-0x08723, 0x08730-0x08733,
0x08740-0x08744, 0x09680-0x09681, 0x09690-0x0969b, 0x09740-0x09745, 0x09750-0x0975b, 0x09770-0x097ef,
0x09f00-0x09f0f, 0x09f20-0x09f23, 0x09f30-0x09f31, 0x0a600, 0x0a603, 0x0a610-0x0a61f, 0x0a630-0x0a632,
0x0a638-0x0a63c, 0x0a640-0x0a67f

### gen8_0_0_non_context_slice_pipe_bv_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 21 ranges, 300 registers.

0x08600-0x08602, 0x08610-0x08613, 0x08700-0x08703, 0x08710-0x08713, 0x08720-0x08723, 0x08730-0x08733,
0x08740-0x08744, 0x09680-0x09681, 0x09690-0x0969b, 0x09740-0x09745, 0x09750-0x0975b, 0x09770-0x097ef,
0x09f00-0x09f0f, 0x09f20-0x09f23, 0x09f30-0x09f31, 0x0a600, 0x0a603, 0x0a610-0x0a61f, 0x0a630-0x0a632,
0x0a638-0x0a63c, 0x0a640-0x0a67f

### gen8_0_0_non_context_sp_pipe_br_hlsq_state_registers

Block SP; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location HLSQ_STATE. 8 ranges, 34 registers.

0x0ae05, 0x0ae10-0x0ae13, 0x0ae15-0x0ae16, 0x0ae52, 0x0ae60-0x0ae67, 0x0ae69-0x0ae6e, 0x0ae70-0x0ae75,
0x0aec0-0x0aec5

### gen8_0_0_non_context_sp_pipe_br_sp_top_registers

Block SP; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location SP_TOP. 6 ranges, 60 registers.

0x0ae00-0x0ae0c, 0x0ae0f, 0x0ae35, 0x0ae3a-0x0ae3f, 0x0ae50-0x0ae52, 0x0ae80-0x0aea3

### gen8_0_0_non_context_sp_pipe_br_usptp_registers

Block SP; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location USPTP. 9 ranges, 64 registers.

0x0ae00-0x0ae0c, 0x0ae0f, 0x0ae17-0x0ae19, 0x0ae30-0x0ae32, 0x0ae35, 0x0ae3a-0x0ae3b, 0x0ae3e-0x0ae3f,
0x0ae50-0x0ae52, 0x0ae80-0x0aea3

### gen8_0_0_non_context_tpl1_pipe_br_usptp_registers

Block TPL1; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location USPTP. 5 ranges, 48 registers.

0x0b600, 0x0b602, 0x0b604, 0x0b606-0x0b61e, 0x0b620-0x0b633

### gen8_0_0_pc_pipe_br_cluster_fe_us_registers

Block PC; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_FE_US. 6 ranges, 35 registers.

0x09805-0x09807, 0x0980b, 0x09812-0x09817, 0x0981a-0x0981b, 0x09b00-0x09b0d, 0x09b10-0x09b18

### gen8_0_0_pc_pipe_bv_cluster_fe_us_registers

Block PC; REGION UNSLICE; Pipeline PIPE_BV; Cluster CLUSTER_FE_US. 6 ranges, 35 registers.

0x09805-0x09807, 0x0980b, 0x09812-0x09817, 0x0981a-0x0981b, 0x09b00-0x09b0d, 0x09b10-0x09b18

### gen8_0_0_pc_slice_pipe_br_cluster_fe_s_registers

Block PC; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_FE_S. 2 ranges, 23 registers.

0x09b00-0x09b0d, 0x09b10-0x09b18

### gen8_0_0_pc_slice_pipe_bv_cluster_fe_s_registers

Block PC; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_FE_S. 2 ranges, 23 registers.

0x09b00-0x09b0d, 0x09b10-0x09b18

### gen8_0_0_rb_slice_pipe_br_cluster_ps_rac_registers

Block RB; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_PS. 36 ranges, 151 registers.

0x08802, 0x08804-0x0880a, 0x0880e-0x08811, 0x08813-0x08814, 0x08818-0x0881e, 0x08821, 0x08823-0x08826, 0x08829,
0x0882b-0x0882e, 0x08831, 0x08833-0x08836, 0x08839, 0x0883b-0x0883e, 0x08841, 0x08843-0x08846, 0x08849,
0x0884b-0x0884e, 0x08851, 0x08853-0x08856, 0x08859, 0x0885b-0x0885e, 0x08860-0x08864, 0x08870, 0x08873-0x08876,
0x08878-0x08879, 0x08882-0x08885, 0x08887-0x08889, 0x08891, 0x08898-0x08899, 0x088b0-0x088cf, 0x088e5,
0x088f4-0x088f5, 0x08930-0x08937, 0x08c00-0x08c01, 0x08c18-0x08c1f, 0x08c26-0x08c34

### gen8_0_0_rb_slice_pipe_br_cluster_ps_rbp_registers

Block RB; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_PS. 36 ranges, 104 registers.

0x08800-0x08801, 0x08803, 0x0880b-0x0880d, 0x08812, 0x08815-0x08816, 0x08820, 0x08822, 0x08827-0x08828, 0x0882a,
0x0882f-0x08830, 0x08832, 0x08837-0x08838, 0x0883a, 0x0883f-0x08840, 0x08842, 0x08847-0x08848, 0x0884a,
0x0884f-0x08850, 0x08852, 0x08857-0x08858, 0x0885a, 0x0885f, 0x08865, 0x08871-0x08872, 0x08877, 0x08880-0x08881,
0x08886, 0x08890, 0x088d0-0x088e4, 0x088e6, 0x088e8-0x088ea, 0x088f0-0x088f1, 0x08900-0x0891a, 0x08927-0x08928,
0x08c17, 0x08c20-0x08c25

### gen8_0_0_rscc_rsc_registers

Block RSCC_RSC; REGION UNSLICE; Pipeline PIPE_NONE. 101 ranges, 606 registers.

0x14000-0x14034, 0x14036, 0x14040-0x14042, 0x14044-0x14045, 0x14047, 0x14080-0x14084, 0x14089-0x1408c,
0x14091-0x14094, 0x14099-0x1409c, 0x140a1-0x140a4, 0x140a9-0x140ac, 0x140b1-0x140b4, 0x140b9-0x140bc,
0x14100-0x14104, 0x14114-0x14119, 0x14124-0x14132, 0x14154-0x1416b, 0x14340-0x14341, 0x14344, 0x14346-0x1437c,
0x143f0-0x143f8, 0x143fa-0x143fe, 0x14400-0x14404, 0x14406-0x1440a, 0x1440c-0x14410, 0x14412-0x14416,
0x14418-0x1441c, 0x1441e-0x14422, 0x14424, 0x14498-0x144a0, 0x144a2-0x144a6, 0x144a8-0x144ac, 0x144ae-0x144b2,
0x144b4-0x144b8, 0x144ba-0x144be, 0x144c0-0x144c4, 0x144c6-0x144ca, 0x144cc, 0x14540-0x14548, 0x1454a-0x1454e,
0x14550-0x14554, 0x14556-0x1455a, 0x1455c-0x14560, 0x14562-0x14566, 0x14568-0x1456c, 0x1456e-0x14572, 0x14574,
0x145e8-0x145f0, 0x145f2-0x145f6, 0x145f8-0x145fc, 0x145fe-0x14602, 0x14604-0x14608, 0x1460a-0x1460e,
0x14610-0x14614, 0x14616-0x1461a, 0x1461c, 0x14690-0x14698, 0x1469a-0x1469e, 0x146a0-0x146a4, 0x146a6-0x146aa,
0x146ac-0x146b0, 0x146b2-0x146b6, 0x146b8-0x146bc, 0x146be-0x146c2, 0x146c4, 0x14738-0x14740, 0x14742-0x14746,
0x14748-0x1474c, 0x1474e-0x14752, 0x14754-0x14758, 0x1475a-0x1475e, 0x14760-0x14764, 0x14766-0x1476a, 0x1476c,
0x147e0-0x147e8, 0x147ea-0x147ee, 0x147f0-0x147f4, 0x147f6-0x147fa, 0x147fc-0x14800, 0x14802-0x14806,
0x14808-0x1480c, 0x1480e-0x14812, 0x14814, 0x14888-0x14890, 0x14892-0x14896, 0x14898-0x1489c, 0x1489e-0x148a2,
0x148a4-0x148a8, 0x148aa-0x148ae, 0x148b0-0x148b4, 0x148b6-0x148ba, 0x148bc, 0x14930-0x14938, 0x1493a-0x1493e,
0x14940-0x14944, 0x14946-0x1494a, 0x1494c-0x14950, 0x14952-0x14956, 0x14958-0x1495c, 0x1495e-0x14962, 0x14964

### gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location HLSQ_DP. 2 ranges, 13 registers.

0x0a9b1, 0x0a9d4-0x0a9df

### gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 2 ranges, 44 registers.

0x0a9e0-0x0a9f9, 0x0ab0a-0x0ab1b

### gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 21 ranges, 88 registers.

0x0a980-0x0a984, 0x0a99e, 0x0a9a7, 0x0a9aa, 0x0a9af-0x0a9b0, 0x0a9b2-0x0a9b5, 0x0a9ba, 0x0a9bc, 0x0a9c4, 0x0a9c6,
0x0a9cd, 0x0a9fa-0x0a9fc, 0x0aa00, 0x0aa0d-0x0aa12, 0x0aa30-0x0aa31, 0x0aaf2-0x0aaf3, 0x0ab00-0x0ab03, 0x0ab05,
0x0ab09, 0x0ab23, 0x0abd0-0x0abff

### gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 2 ranges, 320 registers.

0x0aa40-0x0aadf, 0x0ab30-0x0abcf

### gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location SP_TOP. 2 ranges, 44 registers.

0x0a9e0-0x0a9f9, 0x0ab0a-0x0ab1b

### gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location SP_TOP. 17 ranges, 34 registers.

0x0a980, 0x0a982-0x0a984, 0x0a99e-0x0a9a2, 0x0a9a7-0x0a9a8, 0x0a9aa-0x0a9ab, 0x0a9ae, 0x0a9b0-0x0a9b1,
0x0a9b3-0x0a9b5, 0x0a9ba-0x0a9bc, 0x0a9be, 0x0a9c5, 0x0a9ce, 0x0aa00-0x0aa03, 0x0ab00, 0x0ab02, 0x0ab04-0x0ab05,
0x0ab09

### gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_usptp_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location USPTP. 15 ranges, 89 registers.

0x0a980-0x0a982, 0x0a985-0x0a9a6, 0x0a9a8-0x0a9a9, 0x0a9ab-0x0a9ae, 0x0a9b0-0x0a9b3, 0x0a9b6-0x0a9b9,
0x0a9bb-0x0a9bf, 0x0a9c2-0x0a9c3, 0x0a9c5, 0x0a9cd-0x0a9ce, 0x0a9d0-0x0a9d3, 0x0aa01-0x0aa0c, 0x0aa30-0x0aa31,
0x0aaf2-0x0aaf3, 0x0ab00-0x0ab07

### gen8_0_0_sp_slice_pipe_br_cluster_sp_ps_usptp_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location USPTP. 2 ranges, 320 registers.

0x0aa40-0x0aadf, 0x0ab30-0x0abcf

### gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 2 ranges, 34 registers.

0x0a8a0-0x0a8af, 0x0ab0a-0x0ab1b

### gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 29 ranges, 114 registers.

0x0a800-0x0a801, 0x0a81b-0x0a81d, 0x0a822, 0x0a824, 0x0a827-0x0a82a, 0x0a830, 0x0a832-0x0a835, 0x0a83a, 0x0a83c,
0x0a83f-0x0a841, 0x0a85b-0x0a85d, 0x0a862, 0x0a864, 0x0a867, 0x0a870, 0x0a872, 0x0a88c-0x0a88e, 0x0a893, 0x0a895,
0x0a898, 0x0a89a-0x0a89d, 0x0a8b0-0x0a8bb, 0x0a8c0-0x0a8c3, 0x0a974-0x0a977, 0x0ab00-0x0ab03, 0x0ab05, 0x0ab09,
0x0ab23, 0x0abd0-0x0abff

### gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 1 ranges, 160 registers.

0x0ab30-0x0abcf

### gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location SP_TOP. 2 ranges, 34 registers.

0x0a8a0-0x0a8af, 0x0ab0a-0x0ab1b

### gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location SP_TOP. 23 ranges, 39 registers.

0x0a800, 0x0a81c-0x0a81d, 0x0a822-0x0a824, 0x0a826, 0x0a82d, 0x0a82f-0x0a831, 0x0a834-0x0a835, 0x0a83a-0x0a83c,
0x0a83e, 0x0a840, 0x0a85c-0x0a85d, 0x0a862-0x0a864, 0x0a866, 0x0a868, 0x0a870-0x0a871, 0x0a88d-0x0a88e,
0x0a893-0x0a895, 0x0a897, 0x0a899, 0x0ab00, 0x0ab02, 0x0ab04-0x0ab05, 0x0ab09

### gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_usptp_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location USPTP. 15 ranges, 145 registers.

0x0a800-0x0a81b, 0x0a81e-0x0a821, 0x0a823-0x0a827, 0x0a82d, 0x0a82f-0x0a833, 0x0a836-0x0a839, 0x0a83b-0x0a85b,
0x0a85e-0x0a861, 0x0a863-0x0a868, 0x0a870-0x0a88c, 0x0a88f-0x0a892, 0x0a894-0x0a899, 0x0a8c0-0x0a8c3,
0x0a974-0x0a977, 0x0ab00-0x0ab07

### gen8_0_0_sp_slice_pipe_br_cluster_sp_vs_usptp_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location USPTP. 1 ranges, 160 registers.

0x0ab30-0x0abcf

### gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 2 ranges, 34 registers.

0x0a8a0-0x0a8af, 0x0ab0a-0x0ab1b

### gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 28 ranges, 112 registers.

0x0a800-0x0a801, 0x0a81b-0x0a81d, 0x0a822, 0x0a824, 0x0a827-0x0a82a, 0x0a830, 0x0a832-0x0a835, 0x0a83a, 0x0a83c,
0x0a83f-0x0a841, 0x0a85b-0x0a85d, 0x0a862, 0x0a864, 0x0a867, 0x0a870, 0x0a872, 0x0a88c-0x0a88e, 0x0a893, 0x0a895,
0x0a898, 0x0a89a-0x0a89d, 0x0a8b0-0x0a8bb, 0x0a8c0-0x0a8c3, 0x0a974-0x0a977, 0x0ab00-0x0ab02, 0x0ab09, 0x0ab23,
0x0abd0-0x0abff

### gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 1 ranges, 160 registers.

0x0ab30-0x0abcf

### gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location SP_TOP. 2 ranges, 34 registers.

0x0a8a0-0x0a8af, 0x0ab0a-0x0ab1b

### gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location SP_TOP. 22 ranges, 37 registers.

0x0a800, 0x0a81c-0x0a81d, 0x0a822-0x0a824, 0x0a826, 0x0a82d, 0x0a82f-0x0a831, 0x0a834-0x0a835, 0x0a83a-0x0a83c,
0x0a83e, 0x0a840, 0x0a85c-0x0a85d, 0x0a862-0x0a864, 0x0a866, 0x0a868, 0x0a870-0x0a871, 0x0a88d-0x0a88e,
0x0a893-0x0a895, 0x0a897, 0x0a899, 0x0ab00, 0x0ab02, 0x0ab09

### gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location USPTP. 16 ranges, 142 registers.

0x0a800-0x0a81b, 0x0a81e-0x0a821, 0x0a823-0x0a827, 0x0a82d, 0x0a82f-0x0a833, 0x0a836-0x0a839, 0x0a83b-0x0a85b,
0x0a85e-0x0a861, 0x0a863-0x0a868, 0x0a870-0x0a88c, 0x0a88f-0x0a892, 0x0a894-0x0a899, 0x0a8c0-0x0a8c3,
0x0a974-0x0a977, 0x0ab00-0x0ab02, 0x0ab06-0x0ab07

### gen8_0_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location USPTP. 1 ranges, 160 registers.

0x0ab30-0x0abcf

### gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_dp_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location HLSQ_DP. 2 ranges, 13 registers.

0x0a9b1, 0x0a9d4-0x0a9df

### gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 2 ranges, 22 registers.

0x0a9e2-0x0a9e3, 0x0a9e6-0x0a9f9

### gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 14 ranges, 73 registers.

0x0a9b0, 0x0a9b2-0x0a9b5, 0x0a9ba, 0x0a9bc, 0x0a9c4, 0x0a9cd, 0x0a9fa-0x0a9fc, 0x0aa00, 0x0aa10-0x0aa12,
0x0aa31-0x0aa35, 0x0aaf3, 0x0ab00-0x0ab01, 0x0ab23, 0x0abd0-0x0abff

### gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 2 ranges, 320 registers.

0x0aa40-0x0aadf, 0x0ab30-0x0abcf

### gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location SP_TOP. 2 ranges, 22 registers.

0x0a9e2-0x0a9e3, 0x0a9e6-0x0a9f9

### gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location SP_TOP. 8 ranges, 13 registers.

0x0a9b0-0x0a9b1, 0x0a9b3-0x0a9b5, 0x0a9ba-0x0a9bc, 0x0a9be, 0x0a9c5, 0x0a9ce, 0x0aa00, 0x0ab00

### gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location USPTP. 11 ranges, 26 registers.

0x0a9b0-0x0a9b3, 0x0a9b6-0x0a9b9, 0x0a9bb-0x0a9be, 0x0a9c2-0x0a9c3, 0x0a9c5, 0x0a9cd-0x0a9ce, 0x0a9d0-0x0a9d3,
0x0aa31, 0x0aaf3, 0x0ab00-0x0ab01, 0x0ab06

### gen8_0_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location USPTP. 2 ranges, 320 registers.

0x0aa40-0x0aadf, 0x0ab30-0x0abcf

### gen8_0_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers

Block TPL1; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location USPTP. 6 ranges, 41 registers.

0x0b180-0x0b183, 0x0b190-0x0b195, 0x0b2c0-0x0b2d7, 0x0b300-0x0b304, 0x0b307, 0x0b309

### gen8_0_0_tpl1_slice_pipe_br_cluster_sp_vs_usptp_registers

Block TPL1; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location USPTP. 3 ranges, 7 registers.

0x0b300-0x0b304, 0x0b307, 0x0b309

### gen8_0_0_tpl1_slice_pipe_bv_cluster_sp_vs_usptp_registers

Block TPL1; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location USPTP. 3 ranges, 7 registers.

0x0b300-0x0b304, 0x0b307, 0x0b309

### gen8_0_0_tpl1_slice_pipe_lpac_cluster_sp_ps_usptp_registers

Block TPL1; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location USPTP. 5 ranges, 7 registers.

0x0b180-0x0b181, 0x0b300-0x0b301, 0x0b304, 0x0b307, 0x0b309

### gen8_0_0_vfd_slice_pipe_br_cluster_fe_s_registers

Block VFD; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_FE_S. 2 ranges, 236 registers.

0x0a000-0x0a009, 0x0a00e-0x0a0ef

### gen8_0_0_vfd_slice_pipe_bv_cluster_fe_s_registers

Block VFD; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_FE_S. 2 ranges, 236 registers.

0x0a000-0x0a009, 0x0a00e-0x0a0ef

### gen8_0_0_vpc_pipe_br_cluster_vpc_us_registers

Block VPC; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_US. 3 ranges, 58 registers.

0x09180, 0x09182-0x0919f, 0x09300-0x0931a

### gen8_0_0_vpc_pipe_bv_cluster_vpc_us_registers

Block VPC; REGION UNSLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_US. 3 ranges, 58 registers.

0x09180, 0x09182-0x0919f, 0x09300-0x0931a

### gen8_0_0_vpc_slice_pipe_br_cluster_fe_s_registers

Block VPC; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_FE_S. 1 ranges, 27 registers.

0x09300-0x0931a

### gen8_0_0_vpc_slice_pipe_br_cluster_vpc_ps_registers

Block VPC; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_PS. 4 ranges, 52 registers.

0x09240-0x0924f, 0x09252-0x09255, 0x09278-0x0927c, 0x09300-0x0931a

### gen8_0_0_vpc_slice_pipe_br_cluster_vpc_vs_registers

Block VPC; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_VS. 2 ranges, 29 registers.

0x090c0-0x090c1, 0x09300-0x0931a

### gen8_0_0_vpc_slice_pipe_bv_cluster_fe_s_registers

Block VPC; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_FE_S. 1 ranges, 27 registers.

0x09300-0x0931a

### gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers

Block VPC; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_PS. 4 ranges, 52 registers.

0x09240-0x0924f, 0x09252-0x09255, 0x09278-0x0927c, 0x09300-0x0931a

### gen8_0_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers

Block VPC; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_VS. 2 ranges, 29 registers.

0x090c0-0x090c1, 0x09300-0x0931a

### gen8_2_0_acd_acd_mnd_registers

Block ACD_ACD_MND; REGION UNSLICE; Pipeline PIPE_NONE. 11 ranges, 69 registers.

0x1a400-0x1a416, 0x1a420-0x1a42d, 0x1a430-0x1a431, 0x1a435, 0x1a437, 0x1a43a, 0x1a442-0x1a44b, 0x1a44e-0x1a454,
0x1a456-0x1a458, 0x1a45b-0x1a45d, 0x1a45f-0x1a462

### gen8_2_0_ahb_precd_gpu_registers

Block AHB_PRECD; REGION UNSLICE. 1 ranges, 2 registers.

0x00012-0x00013

### gen8_2_0_ahb_precd_gpu_slice_registers

Block AHB_PRECD; REGION SLICE. 1 ranges, 3 registers.

0x00580-0x00582

### gen8_2_0_ahb_secure_gpu_registers

Block AHB_SECURE; REGION UNSLICE. 3 ranges, 7 registers.

0x0f400, 0x0f800-0x0f803, 0x0fc00-0x0fc01

### gen8_2_0_cp_cp_pipe_aqe0_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_AQE0; Cluster CLUSTER_NONE. 10 ranges, 22 registers.

0x0084d, 0x008b0-0x008b4, 0x008b7-0x008b9, 0x008bb, 0x008f0-0x008f1, 0x008f4-0x008f5, 0x008f8-0x008f9,
0x00910-0x00913, 0x0091d, 0x00925

### gen8_2_0_cp_cp_pipe_aqe1_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_AQE1; Cluster CLUSTER_NONE. 10 ranges, 22 registers.

0x0084d, 0x008b0-0x008b4, 0x008b7-0x008b9, 0x008bb, 0x008f0-0x008f1, 0x008f4-0x008f5, 0x008f8-0x008f9,
0x00910-0x00913, 0x0091d, 0x00925

### gen8_2_0_cp_cp_pipe_br_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_BR; Cluster CLUSTER_NONE. 8 ranges, 96 registers.

0x00830-0x00837, 0x0084d-0x0084f, 0x008a0-0x008b4, 0x008b7-0x008bb, 0x008f0-0x008f9, 0x00900-0x0091e,
0x00920-0x00926, 0x00930-0x0093a

### gen8_2_0_cp_cp_pipe_bv_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_BV; Cluster CLUSTER_NONE. 9 ranges, 72 registers.

0x00830-0x00835, 0x0084d-0x0084f, 0x008b0-0x008b4, 0x008b7-0x008bb, 0x008f0-0x008f9, 0x00900-0x00913,
0x00918-0x0091d, 0x00920-0x00925, 0x00930-0x0093a

### gen8_2_0_cp_cp_pipe_dde_br_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_DDE_BR; Cluster CLUSTER_NONE. 11 ranges, 36 registers.

0x0084d, 0x008b0-0x008b4, 0x008b7-0x008b9, 0x008bb, 0x008f0-0x008f1, 0x008f4-0x008f5, 0x008f8-0x008f9,
0x008fe-0x008ff, 0x0090c-0x00917, 0x0091c-0x0091e, 0x00924-0x00926

### gen8_2_0_cp_cp_pipe_dde_bv_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_DDE_BV; Cluster CLUSTER_NONE. 11 ranges, 36 registers.

0x0084d, 0x008b0-0x008b4, 0x008b7-0x008b9, 0x008bb, 0x008f0-0x008f1, 0x008f4-0x008f5, 0x008f8-0x008f9,
0x008fe-0x008ff, 0x0090c-0x00917, 0x0091c-0x0091e, 0x00924-0x00926

### gen8_2_0_cp_cp_pipe_lpac_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_LPAC; Cluster CLUSTER_NONE. 9 ranges, 77 registers.

0x00830-0x00837, 0x0084d-0x0084f, 0x008a0-0x008b4, 0x008b7-0x008bb, 0x008f0-0x008f5, 0x008f8-0x008f9,
0x00900-0x00913, 0x00918-0x0091d, 0x00920-0x00925

### gen8_2_0_cp_cp_pipe_none_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_NONE; Cluster CLUSTER_NONE. 14 ranges, 307 registers.

0x00800-0x0081e, 0x00820-0x0082d, 0x00838-0x0083e, 0x00840-0x00847, 0x0084b-0x0084c, 0x00850-0x0088f,
0x008b5-0x008b6, 0x008c0-0x008cb, 0x008d0-0x008e4, 0x008e7-0x008ee, 0x008fa-0x008fd, 0x00928-0x00929,
0x00958-0x0095b, 0x00980-0x009ff

### gen8_2_0_cp_slice_cp_pipe_br_registers

Block CP; REGION SLICE; Pipeline CP_PIPE_BR; Cluster CLUSTER_NONE. 4 ranges, 23 registers.

0x00b00-0x00b0c, 0x00b10, 0x00b80-0x00b84, 0x00b90-0x00b93

### gen8_2_0_cp_slice_cp_pipe_bv_registers

Block CP; REGION SLICE; Pipeline CP_PIPE_BV; Cluster CLUSTER_NONE. 4 ranges, 23 registers.

0x00b00-0x00b0c, 0x00b10, 0x00b80-0x00b84, 0x00b90-0x00b93

### gen8_2_0_cpr_gmxc_registers

Block CPR_GMXC; REGION UNSLICE; Pipeline PIPE_NONE. 26 ranges, 606 registers.

0x22800-0x22805, 0x22808-0x2280d, 0x22814-0x22815, 0x2281c, 0x22820-0x22839, 0x22840-0x22841, 0x22848-0x22849,
0x22850-0x22851, 0x22880-0x228a6, 0x22980-0x229b0, 0x229c0-0x229c3, 0x229c5-0x229c8, 0x229e0-0x229f1,
0x229fb-0x229ff, 0x22a02-0x22a07, 0x22a09-0x22a0b, 0x22a10-0x22b4f, 0x23000-0x23014, 0x23031-0x23040,
0x23480-0x234a2, 0x234ac-0x234c8, 0x234d1-0x234d6, 0x2358d, 0x23590, 0x235a0, 0x235b0

### gen8_2_0_cpr_registers

Block CPR; REGION UNSLICE; Pipeline PIPE_NONE. 26 ranges, 608 registers.

0x26800-0x26805, 0x26808-0x2680d, 0x26814-0x26815, 0x2681c, 0x26820-0x26839, 0x26840-0x26841, 0x26848-0x26849,
0x26850-0x26851, 0x26880-0x268a8, 0x26980-0x269b0, 0x269c0-0x269c3, 0x269c5-0x269c8, 0x269e0-0x269f1,
0x269fb-0x269ff, 0x26a02-0x26a07, 0x26a09-0x26a0b, 0x26a10-0x26b4f, 0x27000-0x27014, 0x27031-0x27040,
0x27480-0x274a2, 0x274ac-0x274c8, 0x274d1-0x274d6, 0x2758d, 0x27590, 0x275a0, 0x275b0

### gen8_2_0_cx_dbgc_registers

Block CX_DBGC; REGION UNSLICE; Pipeline PIPE_NONE. 6 ranges, 75 registers.

0x18400-0x1841c, 0x1841e-0x1843d, 0x18440-0x18444, 0x18450-0x18455, 0x1846a, 0x18580-0x18581

### gen8_2_0_cx_misc_registers

Block CX_MISC; REGION UNSLICE; Pipeline PIPE_NONE. 7 ranges, 70 registers.

0x27800, 0x27810-0x27814, 0x27820-0x27824, 0x27828-0x2782a, 0x27832-0x27857, 0x27880-0x2788b, 0x27c00-0x27c05

### gen8_2_0_dbgc_registers

Block DBGC; REGION UNSLICE; Pipeline PIPE_NONE. 22 ranges, 155 registers.

0x00600-0x0061c, 0x0061e-0x0063d, 0x00640-0x00644, 0x00650-0x00655, 0x00660, 0x00662-0x00668, 0x0066a,
0x00680-0x00685, 0x00700-0x00704, 0x00707-0x0070a, 0x0070f-0x00716, 0x00720-0x00724, 0x00730-0x00732, 0x00740,
0x00742-0x0074a, 0x00750-0x00755, 0x00759-0x0075c, 0x00760-0x00763, 0x00770, 0x00775-0x00777, 0x00780-0x0078d,
0x00790

### gen8_2_0_dbgc_slice_registers

Block DBGC; REGION SLICE; Pipeline PIPE_NONE. 2 ranges, 65 registers.

0x007a0-0x007d9, 0x007e0-0x007e6

### gen8_2_0_gbif_registers

Block GBIF; REGION UNSLICE; Pipeline PIPE_NONE. 10 ranges, 62 registers.

0x03c00-0x03c0b, 0x03c40-0x03c42, 0x03c45-0x03c47, 0x03c49-0x03c4e, 0x03c50-0x03c57, 0x03cc0-0x03cc4,
0x03cc6-0x03cd5, 0x03ce0-0x03ce5, 0x03d00-0x03d01, 0x03d03

### gen8_2_0_gdpm_lkg_registers

Block GDPM_LKG; REGION UNSLICE; Pipeline PIPE_NONE. 9 ranges, 34 registers.

0x21c00, 0x21c08-0x21c09, 0x21c0c-0x21c0d, 0x21c40-0x21c41, 0x21c44-0x21c4b, 0x21c80-0x21c88, 0x21ca0-0x21ca7,
0x21cc0, 0x21ce0

### gen8_2_0_gmuao_registers

Block GMUAO; REGION UNSLICE; Pipeline PIPE_NONE. 55 ranges, 77 registers.

0x10001, 0x10003, 0x10401, 0x10403, 0x10801, 0x10803, 0x10c01, 0x10c03, 0x11001, 0x11003, 0x11401, 0x11403, 0x11801,
0x11803, 0x11c01, 0x11c03, 0x23801, 0x23803, 0x23805, 0x23807, 0x23809, 0x2380b, 0x2380d, 0x2380f, 0x23811, 0x23813,
0x23815, 0x23817, 0x23819, 0x2381b, 0x2381d, 0x2381f-0x23820, 0x23822, 0x23824, 0x23826, 0x23828, 0x2382a, 0x2382c,
0x2382e, 0x23830, 0x23832, 0x23834, 0x23836, 0x23838, 0x2383a, 0x2383c, 0x2383e, 0x23840-0x23847, 0x23b00-0x23b01,
0x23b03, 0x23b05-0x23b0e, 0x23b10-0x23b13, 0x23b15-0x23b16, 0x23b28, 0x23b30

### gen8_2_0_gmucx_registers

Block GMUCX', 'GMUCX_RAM; REGION UNSLICE; Pipeline PIPE_NONE. 136 ranges, 710 registers.

0x1f400-0x1f40b, 0x1f40f-0x1f411, 0x1f500, 0x1f507, 0x1f509-0x1f50b, 0x1f700-0x1f701, 0x1f704-0x1f706,
0x1f708-0x1f709, 0x1f70c-0x1f70d, 0x1f710-0x1f711, 0x1f713-0x1f716, 0x1f718-0x1f71d, 0x1f720-0x1f725, 0x1f729,
0x1f730-0x1f747, 0x1f750-0x1f75a, 0x1f75c, 0x1f780-0x1f781, 0x1f784-0x1f78b, 0x1f790-0x1f797, 0x1f7a0-0x1f7a7,
0x1f7b0-0x1f7ba, 0x1f7e0-0x1f7e1, 0x1f7e4-0x1f7e5, 0x1f7e8-0x1f7e9, 0x1f7ec-0x1f7ed, 0x1f800-0x1f804,
0x1f807-0x1f808, 0x1f80b-0x1f80c, 0x1f80f, 0x1f811, 0x1f813-0x1f817, 0x1f819-0x1f81c, 0x1f824-0x1f830,
0x1f840-0x1f842, 0x1f848, 0x1f84c, 0x1f850, 0x1f858-0x1f859, 0x1f868-0x1f869, 0x1f878-0x1f883, 0x1f930-0x1f931,
0x1f934-0x1f935, 0x1f938-0x1f939, 0x1f93c-0x1f93d, 0x1f940-0x1f941, 0x1f943, 0x1f948-0x1f94a, 0x1f94f-0x1f951,
0x1f954-0x1f955, 0x1f95d, 0x1f962-0x1f96e, 0x1f970-0x1f973, 0x1f97c-0x1f97e, 0x1f980-0x1f981, 0x1f984-0x1f986,
0x1f992-0x1f993, 0x1f996-0x1f99e, 0x1f9c0-0x1f9cf, 0x1f9f0-0x1f9f1, 0x1f9f8-0x1f9fa, 0x1f9fc, 0x1fa00-0x1fa03,
0x1fc00-0x1fc01, 0x1fc04-0x1fc0d, 0x1fc10, 0x1fc14, 0x1fc18-0x1fc19, 0x1fc20, 0x1fc24-0x1fc26, 0x1fc30-0x1fc33,
0x1fc38-0x1fc3b, 0x1fc40-0x1fc49, 0x1fc50-0x1fc59, 0x1fc60-0x1fc7f, 0x1fca0-0x1fcef, 0x1fd80-0x1fd81,
0x1fd83-0x1fd84, 0x1fd88-0x1fda7, 0x1fdb0-0x1fdb3, 0x1fdb8-0x1fdbb, 0x1fdc0-0x1fdc3, 0x1fdc8-0x1fdcb,
0x1fdd0-0x1fdd3, 0x1fdd8-0x1fddb, 0x1fde0-0x1fde3, 0x1fe00-0x1fe01, 0x1fe03-0x1fe05, 0x1fe08-0x1fe0a,
0x1fe10-0x1fe12, 0x1fe40-0x1fe44, 0x1fe70-0x1fe71, 0x1fe74-0x1fe77, 0x1fe88-0x1fe8b, 0x1fe9c, 0x1fec0-0x1fec4,
0x1fef0-0x1fef1, 0x1fef4-0x1fef7, 0x1ff08-0x1ff0b, 0x1ff1c, 0x1ff20-0x1ff21, 0x20000-0x20007, 0x20010-0x20015,
0x20018-0x2001a, 0x2001c-0x20022, 0x20024-0x20025, 0x2002a-0x2002c, 0x20030-0x20031, 0x20034-0x20036,
0x20080-0x2008a, 0x20120, 0x20128, 0x20200-0x20204, 0x20208-0x20209, 0x20224-0x20226, 0x20228-0x20229,
0x2022c-0x2022d, 0x20230-0x2024f, 0x20260-0x20261, 0x20268-0x20269, 0x20270-0x20272, 0x20278-0x20279,
0x2027c-0x2028c, 0x20300-0x20301, 0x20304-0x20305, 0x20308-0x2030c, 0x20310-0x20314, 0x20318-0x2031a,
0x20320-0x20322, 0x20324-0x20326, 0x20328-0x2032a, 0x2032c-0x2032e, 0x20330-0x20333, 0x20338, 0x20340-0x2034f,
0x20380-0x20385

### gen8_2_0_gmugx_registers

Block GMUGX; REGION UNSLICE; Pipeline PIPE_NONE. 15 ranges, 174 registers.

0x0dc00-0x0dc0d, 0x0dc10-0x0dc11, 0x0dc13-0x0dc15, 0x0dc18-0x0dc1a, 0x0dc1c-0x0dc2f, 0x0dc40-0x0dc42,
0x0dc60-0x0dc7f, 0x0dc88-0x0dc90, 0x0dc98-0x0dc99, 0x0dca0-0x0dcbf, 0x0dcc8-0x0dcd0, 0x0dcd8-0x0dcd9,
0x0dce0-0x0dcff, 0x0dd08-0x0dd10, 0x0dd18-0x0dd19

### gen8_2_0_gmugx_slice_registers

Block GMUGX; REGION SLICE; Pipeline PIPE_NONE. 23 ranges, 314 registers.

0x0e400-0x0e401, 0x0e404-0x0e40a, 0x0e40c-0x0e42f, 0x0e438-0x0e440, 0x0e448-0x0e449, 0x0e450-0x0e46f,
0x0e478-0x0e480, 0x0e488-0x0e489, 0x0e490-0x0e4af, 0x0e4b8-0x0e4c0, 0x0e4c8-0x0e4c9, 0x0e4d0-0x0e4ef,
0x0e4f8-0x0e500, 0x0e508-0x0e509, 0x0e510-0x0e52f, 0x0e538-0x0e540, 0x0e548-0x0e549, 0x0e550-0x0e56f,
0x0e578-0x0e580, 0x0e588-0x0e589, 0x0e590-0x0e5af, 0x0e5b8-0x0e5c0, 0x0e5c8-0x0e5c9

### gen8_2_0_gpu_cc_ahb2phy_broadcast_swman_registers

Block GPU_CC_AHB2PHY_BROADCAST_SWMAN; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 256 registers.

0x24c00-0x24cff

### gen8_2_0_gpu_cc_ahb2phy_swman_registers

Block GPU_CC_AHB2PHY_SWMAN; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 6 registers.

0x24800-0x24805

### gen8_2_0_gpu_cc_gpu_cc_reg_registers

Block GPU_CC_GPU_CC_REG; REGION UNSLICE; Pipeline PIPE_NONE. 27 ranges, 127 registers.

0x25400-0x25404, 0x25800-0x25804, 0x25c00-0x25c04, 0x26000-0x26004, 0x26400-0x26406, 0x26415-0x26418,
0x2641c-0x2641d, 0x2641f-0x2643e, 0x26441-0x26442, 0x26478-0x2647a, 0x26489-0x2648c, 0x2649e, 0x264a0-0x264a1,
0x264a3-0x264a4, 0x264c5-0x264c7, 0x264e8-0x264e9, 0x264f9-0x264fd, 0x2650c, 0x2651c-0x2651e, 0x26540-0x2654b,
0x26554-0x26556, 0x26558-0x2655c, 0x2655e-0x2655f, 0x26563, 0x2656d-0x26573, 0x26576, 0x26578-0x2657a

### gen8_2_0_gpu_cc_pll0_cm_pll_taycan_common_registers

Block GPU_CC_PLL0_CM_PLL_TAYCAN_COMMON; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 14 registers.

0x24000-0x2400d

### gen8_2_0_gpu_registers

Block BROADCAST', 'GRAS', 'PC; REGION UNSLICE; Pipeline PIPE_NONE. 116 ranges, 1184 registers.

0x00008-0x0000d, 0x00010-0x00011, 0x00015-0x00016, 0x00018, 0x0001a, 0x0001c, 0x0001e, 0x00028-0x0002b,
0x0002d-0x00039, 0x00040-0x00053, 0x00062-0x00066, 0x00069-0x0006e, 0x00071-0x00072, 0x00074, 0x00076-0x0009a,
0x0009d-0x000af, 0x000b2-0x000d4, 0x000d7-0x000e3, 0x000e5-0x000e6, 0x000e9-0x000f1, 0x000f4-0x000f6,
0x000f9-0x00108, 0x0010b-0x0010e, 0x00111, 0x00114-0x0011c, 0x0011f-0x00121, 0x00125, 0x00127, 0x00129,
0x0012b-0x00131, 0x00134-0x00138, 0x0013a, 0x0013c-0x0013f, 0x00142-0x00151, 0x00153-0x00155, 0x00158-0x00159,
0x0015c, 0x00166-0x00179, 0x0019e-0x001a3, 0x001b0-0x002c9, 0x002e2-0x0037d, 0x00380-0x0039b, 0x003a4-0x003ab,
0x003b4-0x003c5, 0x003ce-0x003cf, 0x003e0, 0x003f0, 0x00440-0x00444, 0x0044d-0x0044f, 0x00460, 0x00c02-0x00c04,
0x00c06-0x00c0c, 0x00c10-0x00cd9, 0x00ce0-0x00d0c, 0x00df0-0x00df4, 0x00e01-0x00e04, 0x00e06-0x00e09,
0x00e0e-0x00e13, 0x00e15-0x00e18, 0x00e20-0x00e37, 0x0ec00-0x0ec01, 0x0ec05, 0x0ec07, 0x0ec0a, 0x0ec12,
0x0ec26-0x0ec28, 0x0ec2b-0x0ec2d, 0x0ec2f, 0x0ec40-0x0ec41, 0x0ec45, 0x0ec47, 0x0ec4a, 0x0ec52, 0x0ec66-0x0ec68,
0x0ec6b-0x0ec6d, 0x0ec6f, 0x0ec80-0x0ec81, 0x0ec85, 0x0ec87, 0x0ec8a, 0x0ec92, 0x0eca6-0x0eca8, 0x0ecab-0x0ecad,
0x0ecaf, 0x0ecc0-0x0ecc1, 0x0ecc5, 0x0ecc7, 0x0ecca, 0x0ecd2, 0x0ece6-0x0ece8, 0x0eceb-0x0eced, 0x0ecef,
0x0ed00-0x0ed01, 0x0ed05, 0x0ed07, 0x0ed0a, 0x0ed12, 0x0ed26-0x0ed28, 0x0ed2b-0x0ed2d, 0x0ed2f, 0x0ed40-0x0ed41,
0x0ed45, 0x0ed47, 0x0ed4a, 0x0ed52, 0x0ed66-0x0ed68, 0x0ed6b-0x0ed6d, 0x0ed6f, 0x0ed80-0x0ed81, 0x0ed85, 0x0ed87,
0x0ed8a, 0x0ed92, 0x0eda6-0x0eda8, 0x0edab-0x0edad, 0x0edaf

### gen8_2_0_gpu_slice_registers

Block BROADCAST', 'GRAS', 'PC; REGION SLICE; Pipeline PIPE_NONE. 12 ranges, 88 registers.

0x00500, 0x00583-0x00584, 0x00586-0x0058d, 0x0058f-0x00599, 0x005a0-0x005b3, 0x005c0, 0x005c2-0x005c6,
0x005e0-0x005e3, 0x005ec, 0x00f01-0x00f02, 0x00f04-0x00f0c, 0x00f20-0x00f37

### gen8_2_0_gras_slice_pipe_br_cluster_gras_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_GRAS. 14 ranges, 332 registers.

0x08080, 0x08086-0x08092, 0x080c0-0x080df, 0x08101-0x08110, 0x08130-0x0814f, 0x08200-0x08213, 0x08220-0x08225,
0x08228-0x0822d, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f, 0x0829f-0x082b7, 0x082d0-0x0832f,
0x08500-0x08508

### gen8_2_0_gras_slice_pipe_br_cluster_vpc_vs_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_VS. 9 ranges, 238 registers.

0x08200-0x08213, 0x08220-0x08225, 0x08228-0x0822d, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f,
0x0829f-0x082b7, 0x082d0-0x0832f, 0x08500-0x08508

### gen8_2_0_gras_slice_pipe_bv_cluster_gras_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_GRAS. 14 ranges, 332 registers.

0x08080, 0x08086-0x08092, 0x080c0-0x080df, 0x08101-0x08110, 0x08130-0x0814f, 0x08200-0x08213, 0x08220-0x08225,
0x08228-0x0822d, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f, 0x0829f-0x082b7, 0x082d0-0x0832f,
0x08500-0x08508

### gen8_2_0_gras_slice_pipe_bv_cluster_vpc_vs_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_VS. 9 ranges, 238 registers.

0x08200-0x08213, 0x08220-0x08225, 0x08228-0x0822d, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f,
0x0829f-0x082b7, 0x082d0-0x0832f, 0x08500-0x08508

### gen8_2_0_gx_clkctl_ahb2phy_broadcast_swman_registers

Block GX_CLKCTL_AHB2PHY_BROADCAST_SWMAN; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 256 registers.

0x19c00-0x19cff

### gen8_2_0_gx_clkctl_ahb2phy_swman_registers

Block GX_CLKCTL_AHB2PHY_SWMAN; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 6 registers.

0x19800-0x19805

### gen8_2_0_gx_clkctl_gx_clkctl_reg_registers

Block GX_CLKCTL_GX_CLKCTL_REG; REGION UNSLICE; Pipeline PIPE_NONE. 21 ranges, 184 registers.

0x1a000-0x1a004, 0x1a008-0x1a014, 0x1a016-0x1a01b, 0x1a022, 0x1a024-0x1a02b, 0x1a02e-0x1a037, 0x1a039-0x1a03a,
0x1a03f-0x1a05d, 0x1a060-0x1a063, 0x1a065-0x1a066, 0x1a068-0x1a076, 0x1a078-0x1a07c, 0x1a080, 0x1a085, 0x1a08d,
0x1a0a1-0x1a0a3, 0x1a0a6-0x1a0a8, 0x1a0aa, 0x1a0ae-0x1a0b2, 0x1a0b4-0x1a0b5, 0x1a0b7-0x1a0f7

### gen8_2_0_gx_clkctl_pll0_cm_pll_taycan_common_registers

Block GX_CLKCTL_PLL0_CM_PLL_TAYCAN_COMMON; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 14 registers.

0x19000-0x1900d

### gen8_2_0_non_context_pipe_br_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 11 ranges, 1301 registers.

0x00e40-0x00eef, 0x09600-0x09605, 0x09610-0x09617, 0x09620-0x09627, 0x09670-0x0967b, 0x09e00-0x09e15,
0x09e17-0x09e23, 0x09e30-0x09e3f, 0x09e50-0x09e59, 0x09e60-0x09e65, 0x0d200-0x0d5ff

### gen8_2_0_non_context_pipe_bv_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION UNSLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 12 ranges, 1300 registers.

0x00e40-0x00eef, 0x09600-0x09605, 0x09610-0x09617, 0x09620-0x09627, 0x09670-0x0967b, 0x09e00-0x09e04,
0x09e06-0x09e15, 0x09e17-0x09e23, 0x09e30-0x09e3f, 0x09e50-0x09e59, 0x09e60-0x09e65, 0x0d200-0x0d5ff

### gen8_2_0_non_context_pipe_lpac_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION UNSLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_NONE. 2 ranges, 177 registers.

0x00e14, 0x00e40-0x00eef

### gen8_2_0_non_context_rb_pipe_br_rbp_registers

Block RB; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 4 ranges, 27 registers.

0x08f00-0x08f07, 0x08f10-0x08f15, 0x08f20-0x08f2a, 0x08f30-0x08f31

### gen8_2_0_non_context_rb_slice_pipe_br_rac_registers

Block RB; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 5 ranges, 46 registers.

0x08e09-0x08e0b, 0x08e10-0x08e17, 0x08e51-0x08e5a, 0x08e69-0x08e71, 0x08ea0-0x08eaf

### gen8_2_0_non_context_rb_slice_pipe_br_rbp_registers

Block RB; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 9 ranges, 31 registers.

0x08e01, 0x08e04, 0x08e06-0x08e08, 0x08e0c, 0x08e18-0x08e1c, 0x08e3b-0x08e40, 0x08e50, 0x08e5d-0x08e60,
0x08e77-0x08e7f

### gen8_2_0_non_context_rb_slice_pipe_bv_rac_registers

Block RB; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 2 ranges, 17 registers.

0x08e10-0x08e17, 0x08e69-0x08e71

### gen8_2_0_non_context_rb_slice_pipe_bv_rbp_registers

Block RB; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 6 ranges, 23 registers.

0x08e01, 0x08e04, 0x08e18-0x08e1c, 0x08e3b-0x08e40, 0x08e5e-0x08e60, 0x08e79-0x08e7f

### gen8_2_0_non_context_slice_pipe_br_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 21 ranges, 301 registers.

0x08600-0x08602, 0x08610-0x08613, 0x08700-0x08704, 0x08710-0x08713, 0x08720-0x08723, 0x08730-0x08733,
0x08740-0x08744, 0x09680-0x09681, 0x09690-0x0969b, 0x09740-0x09745, 0x09750-0x0975b, 0x09770-0x097ef,
0x09f00-0x09f0f, 0x09f20-0x09f23, 0x09f30-0x09f31, 0x0a600, 0x0a603, 0x0a610-0x0a61f, 0x0a630-0x0a632,
0x0a638-0x0a63c, 0x0a640-0x0a67f

### gen8_2_0_non_context_slice_pipe_bv_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 21 ranges, 301 registers.

0x08600-0x08602, 0x08610-0x08613, 0x08700-0x08704, 0x08710-0x08713, 0x08720-0x08723, 0x08730-0x08733,
0x08740-0x08744, 0x09680-0x09681, 0x09690-0x0969b, 0x09740-0x09745, 0x09750-0x0975b, 0x09770-0x097ef,
0x09f00-0x09f0f, 0x09f20-0x09f23, 0x09f30-0x09f31, 0x0a600, 0x0a603, 0x0a610-0x0a61f, 0x0a630-0x0a632,
0x0a638-0x0a63c, 0x0a640-0x0a67f

### gen8_2_0_non_context_sp_pipe_none_hlsq_state_registers

Block SP; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location HLSQ_STATE. 10 ranges, 99 registers.

0x0ae05, 0x0ae10-0x0ae13, 0x0ae15-0x0ae16, 0x0ae52, 0x0ae60-0x0ae67, 0x0ae69-0x0ae6e, 0x0ae70-0x0ae76,
0x0aec0-0x0aec5, 0x0aed0-0x0aeef, 0x0af00-0x0af1f

### gen8_2_0_non_context_sp_pipe_none_sp_top_registers

Block SP; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location SP_TOP. 6 ranges, 60 registers.

0x0ae00-0x0ae0c, 0x0ae0f, 0x0ae35, 0x0ae3a-0x0ae3f, 0x0ae50-0x0ae52, 0x0ae80-0x0aea3

### gen8_2_0_non_context_sp_pipe_none_usptp_registers

Block SP; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location USPTP. 9 ranges, 64 registers.

0x0ae00-0x0ae0c, 0x0ae0f, 0x0ae17-0x0ae19, 0x0ae30-0x0ae32, 0x0ae35, 0x0ae3a-0x0ae3b, 0x0ae3e-0x0ae3f,
0x0ae50-0x0ae52, 0x0ae80-0x0aea3

### gen8_2_0_non_context_tpl1_pipe_none_usptp_registers

Block TPL1; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location USPTP. 5 ranges, 48 registers.

0x0b600, 0x0b602, 0x0b604, 0x0b606-0x0b61e, 0x0b620-0x0b633

### gen8_2_0_pc_pipe_br_cluster_fe_us_registers

Block PC; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_FE_US. 6 ranges, 35 registers.

0x09805-0x09807, 0x0980b, 0x09812-0x09817, 0x0981a-0x0981b, 0x09b00-0x09b0d, 0x09b10-0x09b18

### gen8_2_0_pc_pipe_bv_cluster_fe_us_registers

Block PC; REGION UNSLICE; Pipeline PIPE_BV; Cluster CLUSTER_FE_US. 6 ranges, 35 registers.

0x09805-0x09807, 0x0980b, 0x09812-0x09817, 0x0981a-0x0981b, 0x09b00-0x09b0d, 0x09b10-0x09b18

### gen8_2_0_pc_slice_pipe_br_cluster_fe_s_registers

Block PC; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_FE_S. 2 ranges, 23 registers.

0x09b00-0x09b0d, 0x09b10-0x09b18

### gen8_2_0_pc_slice_pipe_bv_cluster_fe_s_registers

Block PC; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_FE_S. 2 ranges, 23 registers.

0x09b00-0x09b0d, 0x09b10-0x09b18

### gen8_2_0_rb_slice_pipe_br_cluster_ps_rac_registers

Block RB; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_PS. 38 ranges, 162 registers.

0x08802, 0x08804-0x0880a, 0x0880e-0x08811, 0x08813-0x08814, 0x08818-0x0881f, 0x08821, 0x08823-0x08826, 0x08829,
0x0882b-0x0882e, 0x08831, 0x08833-0x08836, 0x08839, 0x0883b-0x0883e, 0x08841, 0x08843-0x08846, 0x08849,
0x0884b-0x0884e, 0x08851, 0x08853-0x08856, 0x08859, 0x0885b-0x0885e, 0x08860-0x08864, 0x08870, 0x08873-0x08876,
0x08878-0x08879, 0x08882-0x08885, 0x08887-0x08889, 0x08891, 0x08898-0x08899, 0x088a0-0x088a7, 0x088ad-0x088ae,
0x088b0-0x088cf, 0x088e5, 0x088f4-0x088f5, 0x08930-0x08937, 0x08c00-0x08c01, 0x08c18-0x08c1f, 0x08c26-0x08c34

### gen8_2_0_rb_slice_pipe_br_cluster_ps_rbp_registers

Block RB; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_PS. 37 ranges, 106 registers.

0x08800-0x08801, 0x08803, 0x0880b-0x0880d, 0x08812, 0x08815-0x08817, 0x08820, 0x08822, 0x08827-0x08828, 0x0882a,
0x0882f-0x08830, 0x08832, 0x08837-0x08838, 0x0883a, 0x0883f-0x08840, 0x08842, 0x08847-0x08848, 0x0884a,
0x0884f-0x08850, 0x08852, 0x08857-0x08858, 0x0885a, 0x0885f, 0x08865, 0x08871-0x08872, 0x08877, 0x08880-0x08881,
0x08886, 0x08890, 0x088af, 0x088d0-0x088e4, 0x088e6, 0x088e8-0x088ea, 0x088f0-0x088f1, 0x08900-0x0891a,
0x08927-0x08928, 0x08c17, 0x08c20-0x08c25

### gen8_2_0_rb_slice_pipe_bv_cluster_ps_rac_registers

Block RB; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_PS. 10 ranges, 55 registers.

0x08802, 0x08804-0x08808, 0x08870, 0x08873-0x08876, 0x08878-0x08879, 0x08882-0x08885, 0x08887-0x08889,
0x08898-0x08899, 0x088b0-0x088cf, 0x088e5

### gen8_2_0_rb_slice_pipe_bv_cluster_ps_rbp_registers

Block RB; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_PS. 12 ranges, 36 registers.

0x08800-0x08801, 0x08803, 0x08817, 0x08865, 0x08871-0x08872, 0x08877, 0x08880-0x08881, 0x08886, 0x088d0-0x088d4,
0x088d7-0x088e4, 0x088e8-0x088ea, 0x08900-0x08902

### gen8_2_0_rscc_rsc_registers

Block RSCC_RSC; REGION UNSLICE; Pipeline PIPE_NONE. 101 ranges, 606 registers.

0x14000-0x14034, 0x14036, 0x14040-0x14042, 0x14044-0x14045, 0x14047, 0x14080-0x14084, 0x14089-0x1408c,
0x14091-0x14094, 0x14099-0x1409c, 0x140a1-0x140a4, 0x140a9-0x140ac, 0x140b1-0x140b4, 0x140b9-0x140bc,
0x14100-0x14104, 0x14114-0x14119, 0x14124-0x14132, 0x14154-0x1416b, 0x14340-0x14341, 0x14344, 0x14346-0x1437c,
0x143f0-0x143f8, 0x143fa-0x143fe, 0x14400-0x14404, 0x14406-0x1440a, 0x1440c-0x14410, 0x14412-0x14416,
0x14418-0x1441c, 0x1441e-0x14422, 0x14424, 0x14498-0x144a0, 0x144a2-0x144a6, 0x144a8-0x144ac, 0x144ae-0x144b2,
0x144b4-0x144b8, 0x144ba-0x144be, 0x144c0-0x144c4, 0x144c6-0x144ca, 0x144cc, 0x14540-0x14548, 0x1454a-0x1454e,
0x14550-0x14554, 0x14556-0x1455a, 0x1455c-0x14560, 0x14562-0x14566, 0x14568-0x1456c, 0x1456e-0x14572, 0x14574,
0x145e8-0x145f0, 0x145f2-0x145f6, 0x145f8-0x145fc, 0x145fe-0x14602, 0x14604-0x14608, 0x1460a-0x1460e,
0x14610-0x14614, 0x14616-0x1461a, 0x1461c, 0x14690-0x14698, 0x1469a-0x1469e, 0x146a0-0x146a4, 0x146a6-0x146aa,
0x146ac-0x146b0, 0x146b2-0x146b6, 0x146b8-0x146bc, 0x146be-0x146c2, 0x146c4, 0x14738-0x14740, 0x14742-0x14746,
0x14748-0x1474c, 0x1474e-0x14752, 0x14754-0x14758, 0x1475a-0x1475e, 0x14760-0x14764, 0x14766-0x1476a, 0x1476c,
0x147e0-0x147e8, 0x147ea-0x147ee, 0x147f0-0x147f4, 0x147f6-0x147fa, 0x147fc-0x14800, 0x14802-0x14806,
0x14808-0x1480c, 0x1480e-0x14812, 0x14814, 0x14888-0x14890, 0x14892-0x14896, 0x14898-0x1489c, 0x1489e-0x148a2,
0x148a4-0x148a8, 0x148aa-0x148ae, 0x148b0-0x148b4, 0x148b6-0x148ba, 0x148bc, 0x14930-0x14938, 0x1493a-0x1493e,
0x14940-0x14944, 0x14946-0x1494a, 0x1494c-0x14950, 0x14952-0x14956, 0x14958-0x1495c, 0x1495e-0x14962, 0x14964

### gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_dp_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location HLSQ_DP. 2 ranges, 14 registers.

0x0a9b0-0x0a9b1, 0x0a9d4-0x0a9df

### gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 2 ranges, 44 registers.

0x0a9e0-0x0a9f9, 0x0ab0a-0x0ab1b

### gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 21 ranges, 169 registers.

0x0a980-0x0a984, 0x0a9a7, 0x0a9aa, 0x0a9af-0x0a9b0, 0x0a9b2-0x0a9b5, 0x0a9ba, 0x0a9bc, 0x0a9c4, 0x0a9cd,
0x0a9fa-0x0a9fc, 0x0aa00, 0x0aa0d-0x0aa12, 0x0aa30-0x0aa31, 0x0aaf2-0x0aaf3, 0x0ab00-0x0ab03, 0x0ab05, 0x0ab09,
0x0ab23-0x0ab26, 0x0abd0-0x0ac1f, 0x0ac40-0x0ac4f, 0x0ac60-0x0ac7f

### gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_hlsq_state_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 2 ranges, 320 registers.

0x0aa40-0x0aadf, 0x0ab30-0x0abcf

### gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location SP_TOP. 2 ranges, 44 registers.

0x0a9e0-0x0a9f9, 0x0ab0a-0x0ab1b

### gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_sp_top_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location SP_TOP. 15 ranges, 31 registers.

0x0a980, 0x0a982-0x0a984, 0x0a9a7-0x0a9a8, 0x0a9aa-0x0a9ab, 0x0a9ae, 0x0a9b0-0x0a9b1, 0x0a9b3-0x0a9b5,
0x0a9ba-0x0a9bc, 0x0a9be, 0x0a9c5, 0x0a9cd-0x0a9ce, 0x0aa00-0x0aa03, 0x0ab00, 0x0ab02-0x0ab05, 0x0ab09

### gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_usptp_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location USPTP. 15 ranges, 80 registers.

0x0a980-0x0a982, 0x0a985-0x0a99d, 0x0a9a8-0x0a9a9, 0x0a9ab-0x0a9ae, 0x0a9b0-0x0a9b3, 0x0a9b6-0x0a9b9,
0x0a9bb-0x0a9bf, 0x0a9c2-0x0a9c3, 0x0a9c5, 0x0a9cd-0x0a9ce, 0x0a9d0-0x0a9d3, 0x0aa01-0x0aa0c, 0x0aa30-0x0aa31,
0x0aaf2-0x0aaf3, 0x0ab00-0x0ab07

### gen8_2_0_sp_slice_pipe_br_cluster_sp_ps_usptp_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location USPTP. 2 ranges, 320 registers.

0x0aa40-0x0aadf, 0x0ab30-0x0abcf

### gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 2 ranges, 34 registers.

0x0a8a0-0x0a8af, 0x0ab0a-0x0ab1b

### gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 32 ranges, 198 registers.

0x0a800-0x0a801, 0x0a81b-0x0a81d, 0x0a822, 0x0a824, 0x0a827-0x0a82a, 0x0a82e, 0x0a830, 0x0a832-0x0a835, 0x0a83a,
0x0a83c, 0x0a83f-0x0a841, 0x0a85b-0x0a85d, 0x0a862, 0x0a864, 0x0a867, 0x0a870, 0x0a872, 0x0a88c-0x0a88e, 0x0a893,
0x0a895, 0x0a898, 0x0a89a-0x0a89d, 0x0a8b0-0x0a8bb, 0x0a8c0-0x0a8c3, 0x0a974-0x0a977, 0x0ab00-0x0ab03, 0x0ab05,
0x0ab09, 0x0ab23-0x0ab26, 0x0abd0-0x0ac1f, 0x0ac40-0x0ac4f, 0x0ac60-0x0ac7f

### gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_hlsq_state_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 1 ranges, 160 registers.

0x0ab30-0x0abcf

### gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location SP_TOP. 2 ranges, 34 registers.

0x0a8a0-0x0a8af, 0x0ab0a-0x0ab1b

### gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_sp_top_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location SP_TOP. 19 ranges, 44 registers.

0x0a800, 0x0a81c-0x0a81d, 0x0a822-0x0a824, 0x0a826-0x0a827, 0x0a82d, 0x0a82f-0x0a831, 0x0a834-0x0a835,
0x0a83a-0x0a83c, 0x0a83e-0x0a840, 0x0a85c-0x0a85d, 0x0a862-0x0a864, 0x0a866-0x0a868, 0x0a870-0x0a871,
0x0a88d-0x0a88e, 0x0a893-0x0a895, 0x0a897-0x0a899, 0x0ab00, 0x0ab02-0x0ab05, 0x0ab09

### gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_usptp_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location USPTP. 15 ranges, 145 registers.

0x0a800-0x0a81b, 0x0a81e-0x0a821, 0x0a823-0x0a827, 0x0a82d, 0x0a82f-0x0a833, 0x0a836-0x0a839, 0x0a83b-0x0a85b,
0x0a85e-0x0a861, 0x0a863-0x0a868, 0x0a870-0x0a88c, 0x0a88f-0x0a892, 0x0a894-0x0a899, 0x0a8c0-0x0a8c3,
0x0a974-0x0a977, 0x0ab00-0x0ab07

### gen8_2_0_sp_slice_pipe_br_cluster_sp_vs_usptp_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location USPTP. 1 ranges, 160 registers.

0x0ab30-0x0abcf

### gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 2 ranges, 34 registers.

0x0a8a0-0x0a8af, 0x0ab0a-0x0ab1b

### gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 31 ranges, 196 registers.

0x0a800-0x0a801, 0x0a81b-0x0a81d, 0x0a822, 0x0a824, 0x0a827-0x0a82a, 0x0a82e, 0x0a830, 0x0a832-0x0a835, 0x0a83a,
0x0a83c, 0x0a83f-0x0a841, 0x0a85b-0x0a85d, 0x0a862, 0x0a864, 0x0a867, 0x0a870, 0x0a872, 0x0a88c-0x0a88e, 0x0a893,
0x0a895, 0x0a898, 0x0a89a-0x0a89d, 0x0a8b0-0x0a8bb, 0x0a8c0-0x0a8c3, 0x0a974-0x0a977, 0x0ab00-0x0ab02, 0x0ab09,
0x0ab23-0x0ab26, 0x0abd0-0x0ac1f, 0x0ac40-0x0ac4f, 0x0ac60-0x0ac7f

### gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_hlsq_state_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location HLSQ_STATE. 1 ranges, 160 registers.

0x0ab30-0x0abcf

### gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location SP_TOP. 2 ranges, 34 registers.

0x0a8a0-0x0a8af, 0x0ab0a-0x0ab1b

### gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_sp_top_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location SP_TOP. 19 ranges, 41 registers.

0x0a800, 0x0a81c-0x0a81d, 0x0a822-0x0a824, 0x0a826-0x0a827, 0x0a82d, 0x0a82f-0x0a831, 0x0a834-0x0a835,
0x0a83a-0x0a83c, 0x0a83e-0x0a840, 0x0a85c-0x0a85d, 0x0a862-0x0a864, 0x0a866-0x0a868, 0x0a870-0x0a871,
0x0a88d-0x0a88e, 0x0a893-0x0a895, 0x0a897-0x0a899, 0x0ab00, 0x0ab02, 0x0ab09

### gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location USPTP. 16 ranges, 142 registers.

0x0a800-0x0a81b, 0x0a81e-0x0a821, 0x0a823-0x0a827, 0x0a82d, 0x0a82f-0x0a833, 0x0a836-0x0a839, 0x0a83b-0x0a85b,
0x0a85e-0x0a861, 0x0a863-0x0a868, 0x0a870-0x0a88c, 0x0a88f-0x0a892, 0x0a894-0x0a899, 0x0a8c0-0x0a8c3,
0x0a974-0x0a977, 0x0ab00-0x0ab02, 0x0ab06-0x0ab07

### gen8_2_0_sp_slice_pipe_bv_cluster_sp_vs_usptp_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location USPTP. 1 ranges, 160 registers.

0x0ab30-0x0abcf

### gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_dp_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location HLSQ_DP. 2 ranges, 14 registers.

0x0a9b0-0x0a9b1, 0x0a9d4-0x0a9df

### gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 2 ranges, 22 registers.

0x0a9e2-0x0a9e3, 0x0a9e6-0x0a9f9

### gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 16 ranges, 156 registers.

0x0a9b0, 0x0a9b2-0x0a9b5, 0x0a9ba, 0x0a9bc, 0x0a9c4, 0x0a9cd, 0x0a9fa-0x0a9fc, 0x0aa00, 0x0aa10-0x0aa12,
0x0aa31-0x0aa35, 0x0aaf3, 0x0ab00-0x0ab01, 0x0ab23-0x0ab26, 0x0abd0-0x0ac1f, 0x0ac40-0x0ac4f, 0x0ac60-0x0ac7f

### gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_hlsq_state_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location HLSQ_STATE. 2 ranges, 320 registers.

0x0aa40-0x0aadf, 0x0ab30-0x0abcf

### gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_cctx_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location SP_TOP. 2 ranges, 22 registers.

0x0a9e2-0x0a9e3, 0x0a9e6-0x0a9f9

### gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_sp_top_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location SP_TOP. 8 ranges, 14 registers.

0x0a9b0-0x0a9b1, 0x0a9b3-0x0a9b5, 0x0a9ba-0x0a9bc, 0x0a9be, 0x0a9c5, 0x0a9cd-0x0a9ce, 0x0aa00, 0x0ab00

### gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location USPTP. 11 ranges, 26 registers.

0x0a9b0-0x0a9b3, 0x0a9b6-0x0a9b9, 0x0a9bb-0x0a9be, 0x0a9c2-0x0a9c3, 0x0a9c5, 0x0a9cd-0x0a9ce, 0x0a9d0-0x0a9d3,
0x0aa31, 0x0aaf3, 0x0ab00-0x0ab01, 0x0ab06

### gen8_2_0_sp_slice_pipe_lpac_cluster_sp_ps_usptp_shared_const_registers

Block SP; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location USPTP. 2 ranges, 320 registers.

0x0aa40-0x0aadf, 0x0ab30-0x0abcf

### gen8_2_0_tpl1_slice_pipe_br_cluster_sp_ps_usptp_registers

Block TPL1; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_PS; Location USPTP. 5 ranges, 34 registers.

0x0b180-0x0b182, 0x0b2c0-0x0b2d7, 0x0b300-0x0b304, 0x0b307, 0x0b309

### gen8_2_0_tpl1_slice_pipe_br_cluster_sp_vs_usptp_registers

Block TPL1; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_SP_VS; Location USPTP. 3 ranges, 7 registers.

0x0b300-0x0b304, 0x0b307, 0x0b309

### gen8_2_0_tpl1_slice_pipe_bv_cluster_sp_vs_usptp_registers

Block TPL1; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_SP_VS; Location USPTP. 3 ranges, 7 registers.

0x0b300-0x0b304, 0x0b307, 0x0b309

### gen8_2_0_tpl1_slice_pipe_lpac_cluster_sp_ps_usptp_registers

Block TPL1; REGION SLICE; Pipeline PIPE_LPAC; Cluster CLUSTER_SP_PS; Location USPTP. 5 ranges, 7 registers.

0x0b180-0x0b181, 0x0b300-0x0b301, 0x0b304, 0x0b307, 0x0b309

### gen8_2_0_vfd_slice_pipe_br_cluster_fe_s_registers

Block VFD; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_FE_S. 2 ranges, 236 registers.

0x0a000-0x0a009, 0x0a00e-0x0a0ef

### gen8_2_0_vfd_slice_pipe_bv_cluster_fe_s_registers

Block VFD; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_FE_S. 2 ranges, 236 registers.

0x0a000-0x0a009, 0x0a00e-0x0a0ef

### gen8_2_0_vpc_pipe_br_cluster_vpc_us_registers

Block VPC; REGION UNSLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_US. 3 ranges, 58 registers.

0x09180, 0x09182-0x0919f, 0x09300-0x0931a

### gen8_2_0_vpc_pipe_bv_cluster_vpc_us_registers

Block VPC; REGION UNSLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_US. 3 ranges, 58 registers.

0x09180, 0x09182-0x0919f, 0x09300-0x0931a

### gen8_2_0_vpc_slice_pipe_br_cluster_fe_s_registers

Block VPC; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_FE_S. 1 ranges, 27 registers.

0x09300-0x0931a

### gen8_2_0_vpc_slice_pipe_br_cluster_vpc_ps_registers

Block VPC; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_PS. 4 ranges, 52 registers.

0x09240-0x0924f, 0x09252-0x09255, 0x09278-0x0927c, 0x09300-0x0931a

### gen8_2_0_vpc_slice_pipe_br_cluster_vpc_vs_registers

Block VPC; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_VS. 2 ranges, 29 registers.

0x090c0-0x090c1, 0x09300-0x0931a

### gen8_2_0_vpc_slice_pipe_bv_cluster_fe_s_registers

Block VPC; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_FE_S. 1 ranges, 27 registers.

0x09300-0x0931a

### gen8_2_0_vpc_slice_pipe_bv_cluster_vpc_ps_registers

Block VPC; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_PS. 4 ranges, 52 registers.

0x09240-0x0924f, 0x09252-0x09255, 0x09278-0x0927c, 0x09300-0x0931a

### gen8_2_0_vpc_slice_pipe_bv_cluster_vpc_vs_registers

Block VPC; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_VS. 2 ranges, 29 registers.

0x090c0-0x090c1, 0x09300-0x0931a

### gen8_3_0_acd_acd_mnd_registers

Block ACD_ACD; REGION UNSLICE; Pipeline PIPE_NONE. 10 ranges, 53 registers.

0x1a400-0x1a416, 0x1a420-0x1a42d, 0x1a430-0x1a431, 0x1a435, 0x1a437, 0x1a43a, 0x1a442, 0x1a456-0x1a458,
0x1a45b-0x1a45d, 0x1a45f-0x1a462

### gen8_3_0_cp_cp_pipe_aqe0_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_AQE0; Cluster CLUSTER_NONE. 2 ranges, 5 registers.

0x008b3-0x008b4, 0x008b7-0x008b9

### gen8_3_0_cp_cp_pipe_aqe1_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_AQE1; Cluster CLUSTER_NONE. 2 ranges, 5 registers.

0x008b3-0x008b4, 0x008b7-0x008b9

### gen8_3_0_cp_cp_pipe_dde_br_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_DDE_BR; Cluster CLUSTER_NONE. 3 ranges, 7 registers.

0x008b3-0x008b4, 0x008b7-0x008b9, 0x008fe-0x008ff

### gen8_3_0_cp_cp_pipe_dde_bv_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_DDE_BV; Cluster CLUSTER_NONE. 3 ranges, 7 registers.

0x008b3-0x008b4, 0x008b7-0x008b9, 0x008fe-0x008ff

### gen8_3_0_cp_cp_pipe_lpac_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_LPAC; Cluster CLUSTER_NONE. 3 ranges, 13 registers.

0x00830-0x00837, 0x008b3-0x008b4, 0x008b7-0x008b9

### gen8_3_0_cp_cp_pipe_none_registers

Block CP; REGION UNSLICE; Pipeline CP_PIPE_NONE; Cluster CLUSTER_NONE. 15 ranges, 297 registers.

0x00800-0x0080a, 0x00813-0x0081e, 0x00820-0x0082d, 0x00838-0x0083e, 0x00840-0x00847, 0x0084b-0x0084c,
0x00850-0x0088f, 0x008b5-0x008b6, 0x008c0-0x008cb, 0x008d0-0x008e4, 0x008e7-0x008ee, 0x008fa-0x008fb,
0x00928-0x00929, 0x00958-0x0095b, 0x00980-0x009ff

### gen8_3_0_gdpm_lkg_registers

Block GDPM_LKG; REGION UNSLICE; Pipeline PIPE_NONE. 8 ranges, 19 registers.

0x21c00, 0x21c08-0x21c09, 0x21c0e-0x21c0f, 0x21c4f-0x21c50, 0x21c52, 0x21c54-0x21c56, 0x21c58-0x21c5a,
0x21c5c-0x21c60

### gen8_3_0_gmu_registers

Block GMUAO', 'GMUCX', 'GMUCX_RAM; REGION UNSLICE; Pipeline PIPE_NONE. 155 ranges, 599 registers.

0x10001, 0x10003, 0x10401, 0x10403, 0x10801, 0x10803, 0x10c01, 0x10c03, 0x11001, 0x11003, 0x11401, 0x11403, 0x11801,
0x11803, 0x11c01, 0x11c03, 0x1f400-0x1f40b, 0x1f40f-0x1f411, 0x1f500, 0x1f507, 0x1f509-0x1f50b, 0x1f700-0x1f701,
0x1f704-0x1f706, 0x1f708-0x1f709, 0x1f70c-0x1f70d, 0x1f710-0x1f711, 0x1f713-0x1f716, 0x1f718-0x1f71d,
0x1f720-0x1f725, 0x1f729, 0x1f730-0x1f747, 0x1f750-0x1f75a, 0x1f75c, 0x1f780-0x1f781, 0x1f784-0x1f78b,
0x1f790-0x1f797, 0x1f7a0-0x1f7a7, 0x1f7b0-0x1f7b7, 0x1f7e0-0x1f7e1, 0x1f7e4-0x1f7e5, 0x1f7e8-0x1f7e9,
0x1f7ec-0x1f7ed, 0x1f800-0x1f804, 0x1f807-0x1f808, 0x1f80b-0x1f80c, 0x1f80f, 0x1f811, 0x1f813-0x1f817,
0x1f819-0x1f81c, 0x1f824-0x1f830, 0x1f840-0x1f842, 0x1f848, 0x1f84c, 0x1f850, 0x1f858-0x1f859, 0x1f868-0x1f869,
0x1f878-0x1f883, 0x1f930-0x1f931, 0x1f934-0x1f935, 0x1f938-0x1f939, 0x1f93c-0x1f93d, 0x1f940-0x1f941, 0x1f943,
0x1f948-0x1f94a, 0x1f94f-0x1f951, 0x1f954-0x1f955, 0x1f95d, 0x1f962-0x1f96b, 0x1f970, 0x1f97c-0x1f97e,
0x1f980-0x1f981, 0x1f984-0x1f986, 0x1f992-0x1f993, 0x1f996-0x1f99e, 0x1f9c0-0x1f9cf, 0x1f9f0-0x1f9f1,
0x1f9f8-0x1f9fa, 0x1f9fc, 0x1fa00-0x1fa03, 0x1fc00-0x1fc01, 0x1fc04-0x1fc07, 0x1fc10, 0x1fc14, 0x1fc18-0x1fc19,
0x1fc20, 0x1fc24-0x1fc26, 0x1fc30-0x1fc33, 0x1fc38-0x1fc3b, 0x1fc40-0x1fc49, 0x1fc50-0x1fc59, 0x1fc60-0x1fc7f,
0x1fca0-0x1fcef, 0x20000-0x20007, 0x20010-0x20015, 0x20018-0x2001a, 0x2001c-0x2001d, 0x20020-0x20021,
0x20024-0x20025, 0x2002a-0x2002c, 0x20030-0x20031, 0x20034-0x20036, 0x20080-0x20087, 0x20300-0x20301,
0x20304-0x20305, 0x20308-0x2030c, 0x20310-0x20314, 0x20318-0x2031a, 0x20320-0x20322, 0x20324-0x20326,
0x20328-0x2032a, 0x20330-0x20333, 0x20338, 0x20340-0x20350, 0x20354-0x2035b, 0x20360-0x20367, 0x20370-0x20377,
0x23801, 0x23803, 0x23805, 0x23807, 0x23809, 0x2380b, 0x2380d, 0x2380f, 0x23811, 0x23813, 0x23815, 0x23817, 0x23819,
0x2381b, 0x2381d, 0x2381f-0x23820, 0x23822, 0x23824, 0x23826, 0x23828, 0x2382a, 0x2382c, 0x2382e, 0x23830, 0x23832,
0x23834, 0x23836, 0x23838, 0x2383a, 0x2383c, 0x2383e, 0x23840-0x23847, 0x23b00-0x23b01, 0x23b03, 0x23b05-0x23b0e,
0x23b10-0x23b13, 0x23b15-0x23b16, 0x23b28, 0x23b30

### gen8_3_0_gmugx_registers

Block GMUGX; REGION UNSLICE; Pipeline PIPE_NONE. 17 ranges, 170 registers.

0x0dc00-0x0dc0d, 0x0dc10-0x0dc11, 0x0dc13-0x0dc15, 0x0dc18-0x0dc1a, 0x0dc1c-0x0dc23, 0x0dc26-0x0dc2b,
0x0dc2e-0x0dc2f, 0x0dc40-0x0dc42, 0x0dc60-0x0dc7f, 0x0dc88-0x0dc90, 0x0dc98-0x0dc99, 0x0dca0-0x0dcbf,
0x0dcc8-0x0dcd0, 0x0dcd8-0x0dcd9, 0x0dce0-0x0dcff, 0x0dd08-0x0dd10, 0x0dd18-0x0dd19

### gen8_3_0_gmugx_slice_registers

Block GMUGX; REGION SLICE; Pipeline PIPE_NONE. 19 ranges, 224 registers.

0x0e400-0x0e401, 0x0e404, 0x0e406-0x0e408, 0x0e40a, 0x0e40e-0x0e42f, 0x0e438-0x0e440, 0x0e448-0x0e449,
0x0e490-0x0e4af, 0x0e4b8-0x0e4c0, 0x0e4c8-0x0e4c9, 0x0e4d0-0x0e4ef, 0x0e4f8-0x0e500, 0x0e508-0x0e509,
0x0e510-0x0e52f, 0x0e538-0x0e540, 0x0e548-0x0e549, 0x0e590-0x0e5af, 0x0e5b8-0x0e5c0, 0x0e5c8-0x0e5c9

### gen8_3_0_gpu_cc_gpu_cc_reg_registers

Block GPU_CC_GPU_CC_REG; REGION UNSLICE; Pipeline PIPE_NONE. 27 ranges, 127 registers.

0x25400-0x25404, 0x25800-0x25804, 0x25c00-0x25c04, 0x26000-0x26004, 0x26400-0x26406, 0x26415-0x2641d,
0x2641f-0x26437, 0x26439-0x2643b, 0x2643d-0x2643f, 0x26443-0x26444, 0x26478-0x2647a, 0x26489-0x2648a,
0x2649c-0x2649e, 0x264a0-0x264a1, 0x264c5-0x264c7, 0x264e8-0x264ea, 0x264f9-0x264fc, 0x2650b, 0x2651c-0x2651e,
0x26540-0x2654b, 0x26554-0x26556, 0x26558-0x2655c, 0x2655e-0x2655f, 0x26563, 0x2656d-0x26573, 0x26576,
0x26578-0x2657a

### gen8_3_0_gpu_cc_pll0_cm_pll_lucid_ole_registers

Block GPU_CC_PLL0_CM_PLL_LUCID_OLE; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 16 registers.

0x24000-0x2400f

### gen8_3_0_gras_slice_pipe_br_cluster_gras_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_GRAS. 14 ranges, 332 registers.

0x08080, 0x08086-0x08092, 0x080c0-0x080df, 0x08101-0x08110, 0x08130-0x0814f, 0x08200-0x08213, 0x08220-0x08225,
0x08228-0x0822d, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f, 0x0829f-0x082b7, 0x082d0-0x0832f,
0x08500-0x08508

### gen8_3_0_gras_slice_pipe_br_cluster_vpc_vs_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_VPC_VS. 9 ranges, 238 registers.

0x08200-0x08213, 0x08220-0x08225, 0x08228-0x0822d, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f,
0x0829f-0x082b7, 0x082d0-0x0832f, 0x08500-0x08508

### gen8_3_0_gras_slice_pipe_bv_cluster_gras_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_GRAS. 14 ranges, 332 registers.

0x08080, 0x08086-0x08092, 0x080c0-0x080df, 0x08101-0x08110, 0x08130-0x0814f, 0x08200-0x08213, 0x08220-0x08225,
0x08228-0x0822d, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f, 0x0829f-0x082b7, 0x082d0-0x0832f,
0x08500-0x08508

### gen8_3_0_gras_slice_pipe_bv_cluster_vpc_vs_registers

Block GRAS; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_VPC_VS. 9 ranges, 238 registers.

0x08200-0x08213, 0x08220-0x08225, 0x08228-0x0822d, 0x08230-0x0823b, 0x08240-0x0825f, 0x08270-0x0828f,
0x0829f-0x082b7, 0x082d0-0x0832f, 0x08500-0x08508

### gen8_3_0_gx_clkctl_gx_clkctl_reg_registers

Block GX_CLKCTL_GX_CLKCTL_REG; REGION UNSLICE; Pipeline PIPE_NONE. 12 ranges, 82 registers.

0x1a000-0x1a004, 0x1a008-0x1a012, 0x1a014, 0x1a017, 0x1a019, 0x1a022, 0x1a024-0x1a029, 0x1a03f-0x1a05d,
0x1a060-0x1a063, 0x1a065-0x1a066, 0x1a068-0x1a076, 0x1a078-0x1a07b

### gen8_3_0_gx_clkctl_pll0_cm_pll_lucid_ole_registers

Block GX_CLKCTL_PLL0_CM_PLL_LUCID_OLE; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 16 registers.

0x19000-0x1900f

### gen8_3_0_non_context_sp_pipe_none_hlsq_dp_str_registers

Block SP; REGION UNSLICE; Pipeline PIPE_NONE; Cluster CLUSTER_NONE; Location HLSQ_DP_STR. 5 ranges, 18 registers.

0x0ae05, 0x0ae60-0x0ae65, 0x0ae6b-0x0ae6c, 0x0ae73-0x0ae75, 0x0aec0-0x0aec5

### gen8_3_0_rscc_rsc_registers

Block RSCC_RSC; REGION UNSLICE; Pipeline PIPE_NONE. 99 ranges, 598 registers.

0x14000-0x14034, 0x14036, 0x14040-0x14042, 0x14044-0x14045, 0x14047, 0x14080-0x14084, 0x14089-0x1408c,
0x14091-0x14094, 0x14099-0x1409c, 0x140a1-0x140a4, 0x140a9-0x140ac, 0x14100-0x14104, 0x14114-0x14119,
0x14124-0x14132, 0x14154-0x1416b, 0x14340-0x14341, 0x14344, 0x14346-0x1437c, 0x143f0-0x143f8, 0x143fa-0x143fe,
0x14400-0x14404, 0x14406-0x1440a, 0x1440c-0x14410, 0x14412-0x14416, 0x14418-0x1441c, 0x1441e-0x14422, 0x14424,
0x14498-0x144a0, 0x144a2-0x144a6, 0x144a8-0x144ac, 0x144ae-0x144b2, 0x144b4-0x144b8, 0x144ba-0x144be,
0x144c0-0x144c4, 0x144c6-0x144ca, 0x144cc, 0x14540-0x14548, 0x1454a-0x1454e, 0x14550-0x14554, 0x14556-0x1455a,
0x1455c-0x14560, 0x14562-0x14566, 0x14568-0x1456c, 0x1456e-0x14572, 0x14574, 0x145e8-0x145f0, 0x145f2-0x145f6,
0x145f8-0x145fc, 0x145fe-0x14602, 0x14604-0x14608, 0x1460a-0x1460e, 0x14610-0x14614, 0x14616-0x1461a, 0x1461c,
0x14690-0x14698, 0x1469a-0x1469e, 0x146a0-0x146a4, 0x146a6-0x146aa, 0x146ac-0x146b0, 0x146b2-0x146b6,
0x146b8-0x146bc, 0x146be-0x146c2, 0x146c4, 0x14738-0x14740, 0x14742-0x14746, 0x14748-0x1474c, 0x1474e-0x14752,
0x14754-0x14758, 0x1475a-0x1475e, 0x14760-0x14764, 0x14766-0x1476a, 0x1476c, 0x147e0-0x147e8, 0x147ea-0x147ee,
0x147f0-0x147f4, 0x147f6-0x147fa, 0x147fc-0x14800, 0x14802-0x14806, 0x14808-0x1480c, 0x1480e-0x14812, 0x14814,
0x14888-0x14890, 0x14892-0x14896, 0x14898-0x1489c, 0x1489e-0x148a2, 0x148a4-0x148a8, 0x148aa-0x148ae,
0x148b0-0x148b4, 0x148b6-0x148ba, 0x148bc, 0x14930-0x14938, 0x1493a-0x1493e, 0x14940-0x14944, 0x14946-0x1494a,
0x1494c-0x14950, 0x14952-0x14956, 0x14958-0x1495c, 0x1495e-0x14962, 0x14964

### gen8_6_0_acd_acd_registers

Block ACD_ACD; REGION UNSLICE; Pipeline PIPE_NONE. 10 ranges, 53 registers.

0x1a400-0x1a416, 0x1a420-0x1a42d, 0x1a430-0x1a431, 0x1a435, 0x1a437, 0x1a43a, 0x1a442, 0x1a456-0x1a458,
0x1a45b-0x1a45d, 0x1a45f-0x1a462

### gen8_6_0_cpr_registers

Block CPR; REGION UNSLICE; Pipeline PIPE_NONE. 22 ranges, 504 registers.

0x26800-0x26805, 0x26808-0x2680d, 0x26814-0x26815, 0x2681c, 0x26820-0x26839, 0x26840-0x26841, 0x26848-0x26849,
0x26850-0x26851, 0x26880-0x268a2, 0x26980-0x269b0, 0x269c0-0x269c2, 0x269c6-0x269c8, 0x269e0-0x269ee,
0x269fb-0x269ff, 0x26a02-0x26a07, 0x26a09-0x26a0b, 0x26a10-0x26b0f, 0x27440-0x27441, 0x27444, 0x27480-0x274a2,
0x274ac-0x274c4, 0x274c8-0x274da

### gen8_6_0_gmu_registers

Block GMUGX; REGION UNSLICE; Pipeline PIPE_NONE. 155 ranges, 599 registers.

0x10001, 0x10003, 0x10401, 0x10403, 0x10801, 0x10803, 0x10c01, 0x10c03, 0x11001, 0x11003, 0x11401, 0x11403, 0x11801,
0x11803, 0x11c01, 0x11c03, 0x1f400-0x1f40b, 0x1f40f-0x1f411, 0x1f500, 0x1f507, 0x1f509-0x1f50b, 0x1f700-0x1f701,
0x1f704-0x1f706, 0x1f708-0x1f709, 0x1f70c-0x1f70d, 0x1f710-0x1f711, 0x1f713-0x1f716, 0x1f718-0x1f71d,
0x1f720-0x1f725, 0x1f729, 0x1f730-0x1f747, 0x1f750-0x1f75a, 0x1f75c, 0x1f780-0x1f781, 0x1f784-0x1f78b,
0x1f790-0x1f797, 0x1f7a0-0x1f7a7, 0x1f7b0-0x1f7b7, 0x1f7e0-0x1f7e1, 0x1f7e4-0x1f7e5, 0x1f7e8-0x1f7e9,
0x1f7ec-0x1f7ed, 0x1f800-0x1f804, 0x1f807-0x1f808, 0x1f80b-0x1f80c, 0x1f80f, 0x1f811, 0x1f813-0x1f817,
0x1f819-0x1f81c, 0x1f824-0x1f830, 0x1f840-0x1f842, 0x1f848, 0x1f84c, 0x1f850, 0x1f858-0x1f859, 0x1f868-0x1f869,
0x1f878-0x1f883, 0x1f930-0x1f931, 0x1f934-0x1f935, 0x1f938-0x1f939, 0x1f93c-0x1f93d, 0x1f940-0x1f941, 0x1f943,
0x1f948-0x1f94a, 0x1f94f-0x1f951, 0x1f954-0x1f955, 0x1f95d, 0x1f962-0x1f96b, 0x1f970, 0x1f97c-0x1f97e,
0x1f980-0x1f981, 0x1f984-0x1f986, 0x1f992-0x1f993, 0x1f996-0x1f99e, 0x1f9c0-0x1f9cf, 0x1f9f0-0x1f9f1,
0x1f9f8-0x1f9fa, 0x1f9fc, 0x1fa00-0x1fa03, 0x1fc00-0x1fc01, 0x1fc04-0x1fc07, 0x1fc10, 0x1fc14, 0x1fc18-0x1fc19,
0x1fc20, 0x1fc24-0x1fc26, 0x1fc30-0x1fc33, 0x1fc38-0x1fc3b, 0x1fc40-0x1fc49, 0x1fc50-0x1fc59, 0x1fc60-0x1fc7f,
0x1fca0-0x1fcef, 0x20000-0x20007, 0x20010-0x20015, 0x20018-0x2001a, 0x2001c-0x2001d, 0x20020-0x20021,
0x20024-0x20025, 0x2002a-0x2002c, 0x20030-0x20031, 0x20034-0x20036, 0x20080-0x20087, 0x20300-0x20301,
0x20304-0x20305, 0x20308-0x2030c, 0x20310-0x20314, 0x20318-0x2031a, 0x20320-0x20322, 0x20324-0x20326,
0x20328-0x2032a, 0x20330-0x20333, 0x20338, 0x20340-0x20350, 0x20354-0x2035b, 0x20360-0x20367, 0x20370-0x20377,
0x23801, 0x23803, 0x23805, 0x23807, 0x23809, 0x2380b, 0x2380d, 0x2380f, 0x23811, 0x23813, 0x23815, 0x23817, 0x23819,
0x2381b, 0x2381d, 0x2381f-0x23820, 0x23822, 0x23824, 0x23826, 0x23828, 0x2382a, 0x2382c, 0x2382e, 0x23830, 0x23832,
0x23834, 0x23836, 0x23838, 0x2383a, 0x2383c, 0x2383e, 0x23840-0x23847, 0x23b00-0x23b01, 0x23b03, 0x23b05-0x23b0e,
0x23b10-0x23b13, 0x23b15-0x23b16, 0x23b28, 0x23b30

### gen8_6_0_gpu_cc_gpu_cc_reg_registers

Block GPU_CC_GPU_CC_REG; REGION UNSLICE; Pipeline PIPE_NONE. 28 ranges, 124 registers.

0x25400-0x25404, 0x25800-0x25804, 0x25c00-0x25c04, 0x26000-0x26004, 0x26400-0x26406, 0x26415-0x26418,
0x2641c-0x2641d, 0x2641f-0x26437, 0x26439-0x2643a, 0x2643c-0x2643f, 0x26443-0x26444, 0x26478-0x2647a,
0x26489-0x2648a, 0x2649c-0x2649e, 0x264a0-0x264a1, 0x264c5-0x264c7, 0x264e8-0x264ea, 0x264f9-0x264fc, 0x2650b,
0x2651c-0x2651e, 0x26540-0x2654b, 0x26554-0x26556, 0x26558-0x2655c, 0x2655e-0x2655f, 0x26563, 0x2656d-0x26573,
0x26576, 0x26578-0x2657a

### gen8_6_0_gpu_cc_pll0_cm_pll_lucid_ole_registers

Block GPU_CC_PLL0_CM_PLL_LUCID_OLE; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 16 registers.

0x24000-0x2400f

### gen8_6_0_gpu_registers

Block BROADCAST', 'GRAS', 'PC; REGION UNSLICE; Pipeline PIPE_NONE. 118 ranges, 1153 registers.

0x00000, 0x00002, 0x00008-0x0000d, 0x00010-0x00011, 0x00015-0x00016, 0x00018, 0x0001a, 0x0001c, 0x0001e,
0x00028-0x0002b, 0x0002d-0x00039, 0x00040-0x00053, 0x00062-0x00066, 0x00069-0x0006e, 0x00071-0x00072, 0x00074,
0x00076-0x0007c, 0x0007f-0x0009a, 0x0009d-0x000af, 0x000b2-0x000d4, 0x000d7-0x000e2, 0x000e5-0x000e6,
0x000e9-0x000f1, 0x000f4-0x000f6, 0x000f9-0x00108, 0x0010b-0x0010e, 0x00111, 0x00114-0x0011c, 0x0011f-0x00121,
0x00125, 0x00127, 0x00129, 0x0012b-0x00131, 0x00134-0x00138, 0x0013a, 0x0013c-0x0013f, 0x00142-0x00150,
0x00153-0x00155, 0x00158-0x00159, 0x0015c, 0x00166-0x00179, 0x0019e-0x001a3, 0x001b0-0x002c9, 0x002e2-0x0036b,
0x00380-0x0039b, 0x003a4-0x003ab, 0x003b4-0x003c5, 0x003ce-0x003cf, 0x003e0, 0x003f0, 0x00440-0x00444, 0x00460,
0x00c02-0x00c04, 0x00c06, 0x00c10-0x00cd9, 0x00ce0-0x00d0c, 0x00df0-0x00df4, 0x00e01-0x00e04, 0x00e06-0x00e09,
0x00e0e-0x00e13, 0x00e15-0x00e16, 0x00e20-0x00e37, 0x0ec00-0x0ec01, 0x0ec05, 0x0ec07, 0x0ec0a, 0x0ec12,
0x0ec26-0x0ec28, 0x0ec2b-0x0ec2d, 0x0ec2f, 0x0ec40-0x0ec41, 0x0ec45, 0x0ec47, 0x0ec4a, 0x0ec52, 0x0ec66-0x0ec68,
0x0ec6b-0x0ec6d, 0x0ec6f, 0x0ec80-0x0ec81, 0x0ec85, 0x0ec87, 0x0ec8a, 0x0ec92, 0x0eca6-0x0eca8, 0x0ecab-0x0ecad,
0x0ecaf, 0x0ecc0-0x0ecc1, 0x0ecc5, 0x0ecc7, 0x0ecca, 0x0ecd2, 0x0ece6-0x0ece8, 0x0eceb-0x0eced, 0x0ecef,
0x0ed00-0x0ed01, 0x0ed05, 0x0ed07, 0x0ed0a, 0x0ed12, 0x0ed26-0x0ed28, 0x0ed2b-0x0ed2d, 0x0ed2f, 0x0ed40-0x0ed41,
0x0ed45, 0x0ed47, 0x0ed4a, 0x0ed52, 0x0ed66-0x0ed68, 0x0ed6b-0x0ed6d, 0x0ed6f, 0x0ed80-0x0ed81, 0x0ed85, 0x0ed87,
0x0ed8a, 0x0ed92, 0x0eda6-0x0eda8, 0x0edab-0x0edad, 0x0edaf

### gen8_6_0_gpu_slice_registers

Block BROADCAST', 'GRAS', 'PC; REGION SLICE; Pipeline PIPE_NONE. 12 ranges, 86 registers.

0x00500, 0x00583-0x00584, 0x00586-0x0058b, 0x0058f-0x00599, 0x005a0-0x005b3, 0x005c0, 0x005c2-0x005c6,
0x005e0-0x005e3, 0x005ec, 0x00f01-0x00f02, 0x00f04-0x00f0c, 0x00f20-0x00f37

### gen8_6_0_gx_clkctl_gx_clkctl_reg_registers

Block GX_CLKCTL_GX_CLKCTL_REG; REGION UNSLICE; Pipeline PIPE_NONE. 12 ranges, 85 registers.

0x1a000-0x1a004, 0x1a008-0x1a012, 0x1a014, 0x1a017, 0x1a019-0x1a01c, 0x1a022, 0x1a024-0x1a029, 0x1a03f-0x1a05d,
0x1a060-0x1a063, 0x1a065-0x1a066, 0x1a068-0x1a076, 0x1a078-0x1a07b

### gen8_6_0_gx_clkctl_pll0_cm_pll_lucid_ole_registers

Block GX_CLKCTL_PLL0_CM_PLL_LUCID_OLE; REGION UNSLICE; Pipeline PIPE_NONE. 1 ranges, 16 registers.

0x19000-0x1900f

### gen8_6_0_non_context_slice_pipe_br_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION SLICE; Pipeline PIPE_BR; Cluster CLUSTER_NONE. 21 ranges, 301 registers.

0x08600-0x08602, 0x08610-0x08613, 0x08700-0x08704, 0x08710-0x08713, 0x08720-0x08723, 0x08730-0x08733,
0x08740-0x08744, 0x09680-0x09681, 0x09690-0x0969b, 0x09740-0x09745, 0x09750-0x0975b, 0x09770-0x097ef,
0x09f00-0x09f0f, 0x09f20-0x09f23, 0x09f30-0x09f31, 0x0a600, 0x0a603, 0x0a610-0x0a61f, 0x0a630-0x0a632,
0x0a638-0x0a63c, 0x0a640-0x0a67f

### gen8_6_0_non_context_slice_pipe_bv_registers

Block BROADCAST', 'CX_DBGC', 'CX_MISC', 'DBGC', 'GBIF', 'GMUAO; REGION SLICE; Pipeline PIPE_BV; Cluster CLUSTER_NONE. 21 ranges, 301 registers.

0x08600-0x08602, 0x08610-0x08613, 0x08700-0x08704, 0x08710-0x08713, 0x08720-0x08723, 0x08730-0x08733,
0x08740-0x08744, 0x09680-0x09681, 0x09690-0x0969b, 0x09740-0x09745, 0x09750-0x0975b, 0x09770-0x097ef,
0x09f00-0x09f0f, 0x09f20-0x09f23, 0x09f30-0x09f31, 0x0a600, 0x0a603, 0x0a610-0x0a61f, 0x0a630-0x0a632,
0x0a638-0x0a63c, 0x0a640-0x0a67f

### gen8_9_0_cpr_registers

Block CPR; REGION UNSLICE; Pipeline PIPE_NONE. 26 ranges, 604 registers.

0x26800-0x26805, 0x26808-0x2680d, 0x26814-0x26815, 0x2681c, 0x26820-0x26839, 0x26840-0x26841, 0x26848-0x26849,
0x26850-0x26851, 0x26880-0x268a4, 0x26980-0x269b0, 0x269c0-0x269c3, 0x269c5-0x269c8, 0x269e0-0x269f1,
0x269fb-0x269ff, 0x26a02-0x26a07, 0x26a09-0x26a0b, 0x26a10-0x26b4f, 0x27000-0x27014, 0x27031-0x27040,
0x27480-0x274a2, 0x274ac-0x274c8, 0x274d1-0x274d6, 0x2758d, 0x27590, 0x275a0, 0x275b0

### gen8_9_0_gpu_cc_gpu_cc_reg_registers

Block GPU_CC_GPU_CC_REG; REGION UNSLICE; Pipeline PIPE_NONE. 25 ranges, 131 registers.

0x25400-0x25404, 0x25800-0x25804, 0x25c00-0x25c04, 0x26000-0x26004, 0x26400-0x26406, 0x26415-0x2641d,
0x2641f-0x2643f, 0x26442-0x26443, 0x26478-0x2647a, 0x26489-0x2648c, 0x2649c-0x2649e, 0x264a0-0x264a1,
0x264c5-0x264c7, 0x264e8-0x264e9, 0x264f9-0x264fd, 0x2650c, 0x2651c-0x2651e, 0x26540-0x2654b, 0x26554-0x26556,
0x26558-0x2655c, 0x2655e-0x2655f, 0x26563, 0x2656d-0x26573, 0x26576, 0x26578-0x2657a

