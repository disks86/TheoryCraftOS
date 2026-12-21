# Adreno command stream: packet payload layouts

Companion of [AdrenoCommandStream.md](AdrenoCommandStream.md). Generated from the freedreno PM4 database
(`mesa/src/freedreno/registers/adreno/adreno_pm4.xml`, Mesa 3a97c266). One section per packet payload. "Dword" is
the index of the payload dword (0 = first dword after the header). A 64-bit field spans two dwords, low dword first.
Where a field depends on another field (for example an opcode or mode selector) the "Valid for" column names
the selector and value (`varset=value`); otherwise it names the GPU generations (A2XX..A8XX) for which the
field exists. A field written "(value >> 2)" holds the address shifted right by two, so the low two bits are
implied zero. Fields whose meaning is not known are listed with their raw names (for example `UNK18`, `7`).

## Inline bitsets

### Bitset `vgt_draw_initiator`

| Bits | Field | Type / enum | Valid for |
|---|---|---|---|
| 5:0 | PRIM_TYPE | enum `pc_di_primtype` | all |
| 7:6 | SOURCE_SELECT | enum `pc_di_src_sel` | all |
| 10:9 | VIS_CULL | enum `pc_di_vis_cull_mode` | all |
| 11 | INDEX_SIZE | enum `pc_di_index_size` | all |
| 12 | NOT_EOP | boolean | all |
| 13 | SMALL_INDEX | boolean | all |
| 14 | PRE_DRAW_INITIATOR_ENABLE | boolean | all |
| 31:24 | NUM_INSTANCES | uint | all |

### Bitset `vgt_draw_initiator_a4xx`

| Bits | Field | Type / enum | Valid for |
|---|---|---|---|
| 5:0 | PRIM_TYPE | enum `pc_di_primtype` | all |
| 7:6 | SOURCE_SELECT | enum `pc_di_src_sel` | all |
| 9:8 | VIS_CULL | enum `pc_di_vis_cull_mode` | all |
| 11:10 | INDEX_SIZE | enum `a4xx_index_size` | all |
| 13:12 | PATCH_TYPE | enum `a6xx_patch_type` | all |
| 16 | GS_ENABLE | boolean | all |
| 17 | TESS_ENABLE | boolean | all |

## Packet payloads

### CP_LOAD_STATE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.DST_OFF | 15:0 | uint | all |
| 0 | 0.STATE_SRC | 18:16 | enum `adreno_state_src` | all |
| 0 | 0.STATE_BLOCK | 21:19 | enum `adreno_state_block` | all |
| 0 | 0.NUM_UNIT | 31:22 | uint | all |
| 1 | 1.STATE_TYPE | 1:0 | enum `adreno_state_type` | all |
| 1 | 1.EXT_SRC_ADDR | 31:2 | (value >> 2) | all |

### CP_LOAD_STATE: enum `adreno_state_block`

| Value | Name | Generations |
|---|---|---|
| 0 | SB_VERT_TEX | all |
| 1 | SB_VERT_MIPADDR | all |
| 2 | SB_FRAG_TEX | all |
| 3 | SB_FRAG_MIPADDR | all |
| 4 | SB_VERT_SHADER | all |
| 5 | SB_GEOM_SHADER | all |
| 6 | SB_FRAG_SHADER | all |
| 7 | SB_COMPUTE_SHADER | all |

### CP_LOAD_STATE: enum `adreno_state_type`

| Value | Name | Generations |
|---|---|---|
| 0 | ST_SHADER | all |
| 1 | ST_CONSTANTS | all |

### CP_LOAD_STATE: enum `adreno_state_src`

| Value | Name | Generations |
|---|---|---|
| 0 | SS_DIRECT | all |
| 2 | SS_INVALID_ALL_IC | all |
| 3 | SS_INVALID_PART_IC | all |
| 4 | SS_INDIRECT | all |
| 5 | SS_INDIRECT_TCM | all |
| 6 | SS_INDIRECT_STM | all |

### CP_LOAD_STATE4

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.DST_OFF | 13:0 | uint | all |
| 0 | 0.STATE_SRC | 17:16 | enum `a4xx_state_src` | all |
| 0 | 0.STATE_BLOCK | 21:18 | enum `a4xx_state_block` | all |
| 0 | 0.NUM_UNIT | 31:22 | uint | all |
| 1 | 1.STATE_TYPE | 1:0 | enum `a4xx_state_type` | all |
| 1 | 1.EXT_SRC_ADDR | 31:2 | (value >> 2) | all |
| 2 | 2.EXT_SRC_ADDR_HI | 31:0 | (value >> 0) | A5XX- |

### CP_LOAD_STATE4: enum `a4xx_state_block`

| Value | Name | Generations |
|---|---|---|
| 0x0 | SB4_VS_TEX | all |
| 0x1 | SB4_HS_TEX | all |
| 0x2 | SB4_DS_TEX | all |
| 0x3 | SB4_GS_TEX | all |
| 0x4 | SB4_FS_TEX | all |
| 0x5 | SB4_CS_TEX | all |
| 0x6 | SB4_UBO | all |
| 0x7 | SB4_CS_UBO | all |
| 0x8 | SB4_VS_SHADER | all |
| 0x9 | SB4_HS_SHADER | all |
| 0xa | SB4_DS_SHADER | all |
| 0xb | SB4_GS_SHADER | all |
| 0xc | SB4_FS_SHADER | all |
| 0xd | SB4_CS_SHADER | all |
| 0xe | SB4_SSBO | all |
| 0xf | SB4_CS_SSBO | all |

### CP_LOAD_STATE4: enum `a4xx_state_type`

| Value | Name | Generations |
|---|---|---|
| 0 | ST4_SHADER | all |
| 1 | ST4_CONSTANTS | all |
| 2 | ST4_UBO | all |

### CP_LOAD_STATE4: enum `a4xx_state_src`

| Value | Name | Generations |
|---|---|---|
| 0 | SS4_DIRECT | all |
| 2 | SS4_INDIRECT | all |

### CP_LOAD_STATE6

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.DST_OFF | 13:0 | uint | all |
| 0 | 0.STATE_TYPE | 15:14 | enum `a6xx_state_type` | all |
| 0 | 0.STATE_SRC | 17:16 | enum `a6xx_state_src` | all |
| 0 | 0.STATE_BLOCK | 21:18 | enum `a6xx_state_block` | all |
| 0 | 0.NUM_UNIT | 31:22 | uint | all |
| 1 | 1.EXT_SRC_ADDR | 31:2 | (value >> 2) | all |
| 2 | 2.EXT_SRC_ADDR_HI | 31:0 | (value >> 0) | all |
| 1-2 | EXT_SRC_ADDR | 63:0 (lo dword first) | address | all |

### CP_LOAD_STATE6: enum `a6xx_state_block`

| Value | Name | Generations |
|---|---|---|
| 0x0 | SB6_VS_TEX | all |
| 0x1 | SB6_HS_TEX | all |
| 0x2 | SB6_DS_TEX | all |
| 0x3 | SB6_GS_TEX | all |
| 0x4 | SB6_FS_TEX | all |
| 0x5 | SB6_CS_TEX | all |
| 0x8 | SB6_VS_SHADER | all |
| 0x9 | SB6_HS_SHADER | all |
| 0xa | SB6_DS_SHADER | all |
| 0xb | SB6_GS_SHADER | all |
| 0xc | SB6_FS_SHADER | all |
| 0xd | SB6_CS_SHADER | all |
| 0xe | SB6_UAV | all |
| 0xf | SB6_CS_UAV | all |

### CP_LOAD_STATE6: enum `a6xx_state_type`

| Value | Name | Generations |
|---|---|---|
| 0 | ST6_SHADER | all |
| 1 | ST6_CONSTANTS | all |
| 2 | ST6_UBO | all |
| 3 | ST6_UAV | all |

### CP_LOAD_STATE6: enum `a6xx_state_src`

| Value | Name | Generations |
|---|---|---|
| 0 | SS6_DIRECT | all |
| 1 | SS6_BINDLESS | all |
| 2 | SS6_INDIRECT | all |
| 3 | SS6_UBO | all |

### CP_DRAW_INDX

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.VIZ_QUERY | 31:0 |  | all |
| 1 | 1 | 31:0 | bitset `vgt_draw_initiator` | all |
| 2 | 2.NUM_INDICES | 31:0 | uint | all |
| 3 | 3.INDX_BASE | 31:0 |  | all |
| 4 | 4.INDX_SIZE | 31:0 |  | all |

### CP_DRAW_INDX_2

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.VIZ_QUERY | 31:0 |  | all |
| 1 | 1 | 31:0 | bitset `vgt_draw_initiator` | all |
| 2 | 2.NUM_INDICES | 31:0 | uint | all |

### CP_DRAW_INDX_OFFSET

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | bitset `vgt_draw_initiator_a4xx` | all |
| 1 | 1.NUM_INSTANCES | 31:0 | uint | all |
| 2 | 2.NUM_INDICES | 31:0 | uint | all |
| 3 | 3.FIRST_INDX | 31:0 |  | all |
| 4-5 | INDX_BASE | 63:0 (lo dword first) | address | A5XX- |
| 6 | 6.MAX_INDICES | 31:0 |  | A5XX- |
| 4 | 4.INDX_BASE | 31:0 | address | all |
| 5 | 5.INDX_SIZE | 31:0 | uint | all |

### CP_DRAW_INDIRECT

Generations: A4XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | bitset `vgt_draw_initiator_a4xx` | all |
| 1 | 1.INDIRECT | 31:0 |  | A4XX |
| 1 | 1.INDIRECT_LO | 31:0 |  | A5XX- |
| 2 | 2.INDIRECT_HI | 31:0 |  | A5XX- |
| 1-2 | INDIRECT | 63:0 (lo dword first) | address | A5XX- |

### CP_DRAW_INDX_INDIRECT

Generations: A4XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | bitset `vgt_draw_initiator_a4xx` | all |
| 1 | 1.INDX_BASE | 31:0 |  | A4XX |
| 2 | 2.INDX_SIZE | 31:0 | uint | A4XX |
| 3 | 3.INDIRECT | 31:0 |  | A4XX |
| 1 | 1.INDX_BASE_LO | 31:0 |  | A5XX- |
| 2 | 2.INDX_BASE_HI | 31:0 |  | A5XX- |
| 1-2 | INDX_BASE | 63:0 (lo dword first) | address | A5XX- |
| 3 | 3.MAX_INDICES | 31:0 | uint | A5XX- |
| 4 | 4.INDIRECT_LO | 31:0 |  | A5XX- |
| 5 | 5.INDIRECT_HI | 31:0 |  | A5XX- |
| 4-5 | INDIRECT | 63:0 (lo dword first) | address | A5XX- |

### CP_DRAW_INDIRECT_MULTI

Generations: A6XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | bitset `vgt_draw_initiator_a4xx` | all |
| 1 | 1.OPCODE | 3:0 | enum `a6xx_draw_indirect_opcode` | all |
| 1 | 1.DST_OFF | 21:8 | hex | all |
| 2 | DRAW_COUNT | 31:0 | uint | all |
| 3-4 | INDIRECT | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_NORMAL |
| 5 | STRIDE | 31:0 | uint | a6xx_draw_indirect_opcode=INDIRECT_OP_NORMAL |
| 3-4 | INDEX | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_INDEXED |
| 5 | MAX_INDICES | 31:0 | uint | a6xx_draw_indirect_opcode=INDIRECT_OP_INDEXED |
| 6-7 | INDIRECT | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_INDEXED |
| 8 | STRIDE | 31:0 | uint | a6xx_draw_indirect_opcode=INDIRECT_OP_INDEXED |
| 3-4 | INDIRECT | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_INDIRECT_COUNT |
| 5-6 | INDIRECT_COUNT | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_INDIRECT_COUNT |
| 7 | STRIDE | 31:0 | uint | a6xx_draw_indirect_opcode=INDIRECT_OP_INDIRECT_COUNT |
| 3-4 | INDEX | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_INDIRECT_COUNT_INDEXED |
| 5 | MAX_INDICES | 31:0 | uint | a6xx_draw_indirect_opcode=INDIRECT_OP_INDIRECT_COUNT_INDEXED |
| 6-7 | INDIRECT | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_INDIRECT_COUNT_INDEXED |
| 8-9 | INDIRECT_COUNT | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_INDIRECT_COUNT_INDEXED |
| 10 | STRIDE | 31:0 | uint | a6xx_draw_indirect_opcode=INDIRECT_OP_INDIRECT_COUNT_INDEXED |
| 3-4 | PRIM_COUNT | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 5 | VERTEX_OFFSET_STRIDE | 31:0 | uint | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 6 | PER_PRIM_STRIDE | 31:0 | address | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 7 | PER_PRIM_OFFSET | 31:0 | address | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 8 | INDEX_OFFSET_STRIDE | 31:0 | address | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 9 | PC_MESH_CNTL | 31:0 | a7xx_pc_mesh_cntl | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 10 | INDEX_SIZE | 31:0 | uint | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 11 | PC_MESH_STEREO_RENDERING_CNTL | 31:0 | a7xx_pc_mesh_stereo_rendering_cntl | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 12-13 | INDEX | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |
| 14-15 | PS_PER_PRIM_BASE | 63:0 (lo dword first) | address | a6xx_draw_indirect_opcode=INDIRECT_OP_MESH |

### CP_DRAW_INDIRECT_MULTI: enum `a6xx_draw_indirect_opcode`

| Value | Name | Generations |
|---|---|---|
| 0x2 | INDIRECT_OP_NORMAL | all |
| 0x4 | INDIRECT_OP_INDEXED | all |
| 0x6 | INDIRECT_OP_INDIRECT_COUNT | all |
| 0x7 | INDIRECT_OP_INDIRECT_COUNT_INDEXED | all |
| 0x8 | INDIRECT_OP_MESH | all |

### CP_DRAW_AUTO

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | bitset `vgt_draw_initiator_a4xx` | all |
| 1 | 1.NUM_INSTANCES | 31:0 | uint | all |
| 2-3 | NUM_VERTICES_BASE | 63:0 (lo dword first) | address | all |
| 4 | 4.NUM_VERTICES_OFFSET | 31:0 | uint | all |
| 5 | 5.STRIDE | 10:0 | uint | all |

### CP_DRAW_PRED_ENABLE_GLOBAL

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.ENABLE | 0 | boolean | all |

### CP_DRAW_PRED_ENABLE_LOCAL

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.ENABLE | 0 | boolean | all |

### CP_SET_DRAW_PREDICATE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.SRC | 7:4 | enum `cp_set_draw_predicate_src` | all |
| 0 | 0.TEST | 8 | enum `cp_draw_pred_test` | all |
| 1-2 | MEM_ADDR | 63:0 (lo dword first) | address | all |

### CP_SET_DRAW_PREDICATE: enum `cp_set_draw_predicate_src`

| Value | Name | Generations |
|---|---|---|
| 1 | PRED_SRC_QUERY_WAIT | all |
| 2 | PRED_SRC_QUERY_NOWAIT | all |
| 5 | PRED_SRC_MEM | all |

### CP_SET_DRAW_PREDICATE: enum `cp_draw_pred_test`

| Value | Name | Generations |
|---|---|---|
| 0 | NE_0_PASS | all |
| 1 | EQ_0_PASS | all |

### CP_SET_DRAW_STATE

Generations: A4XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0+3*n | (entry n, repeated up to 100 times, stride 3 dwords) |  |  | all |
| 0+3*n+0 | 0.COUNT | 15:0 | uint | all |
| 0+3*n+0 | 0.DIRTY | 16 | boolean | all |
| 0+3*n+0 | 0.DISABLE | 17 | boolean | all |
| 0+3*n+0 | 0.DISABLE_ALL_GROUPS | 18 | boolean | all |
| 0+3*n+0 | 0.LOAD_IMMED | 19 | boolean | A5XX |
| 0+3*n+0 | 0.BINNING | 20 | boolean | A6XX- |
| 0+3*n+0 | 0.GMEM | 21 | boolean | A6XX- |
| 0+3*n+0 | 0.SYSMEM | 22 | boolean | A6XX- |
| 0+3*n+0 | 0.GROUP_ID | 29:24 | uint | all |
| 0+3*n+1-2 | ADDR | 63:0 (lo dword first) | address | all |
| 0+3*n+1 | 1.ADDR_LO | 31:0 | hex | all |
| 0+3*n+2 | 2.ADDR_HI | 31:0 | hex | A5XX- |

### CP_SET_DRAW_STATE_ENABLE_MASK

Generations: A5XX.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.MASK | 31:0 | hex | all |

### CP_SET_BIN

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | value | all |
| 1 | 1.X1 | 15:0 | uint | all |
| 1 | 1.Y1 | 31:16 | uint | all |
| 2 | 2.X2 | 15:0 | uint | all |
| 2 | 2.Y2 | 31:16 | uint | all |

### CP_SET_BIN_DATA

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.BIN_DATA_ADDR | 31:0 | hex | all |
| 1 | 1.BIN_SIZE_ADDRESS | 31:0 |  | all |

### CP_SET_BIN_DATA5

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.VSC_MASK | 15:0 | hex | all |
| 0 | 0.VSC_SIZE | 21:16 | uint | all |
| 0 | 0.VSC_N | 26:22 | uint | all |
| 0 | 0.ABS_MASK | 28 | enum `a7xx_abs_mask_mode` | all |
| 1-2 | BIN_DATA_ADDR | 63:0 (lo dword first) | address | a7xx_abs_mask_mode=NO_ABS_MASK |
| 3-4 | BIN_SIZE_ADDR | 63:0 (lo dword first) | address | a7xx_abs_mask_mode=NO_ABS_MASK |
| 5-6 | BIN_PRIM_STRM | 63:0 (lo dword first) | address | a7xx_abs_mask_mode=NO_ABS_MASK |
| 7-8 | 7 | 63:0 (lo dword first) | value | a7xx_abs_mask_mode=NO_ABS_MASK |
| 9-10 | 9 | 63:0 (lo dword first) | value | a7xx_abs_mask_mode=NO_ABS_MASK |
| 1 | ABS_MASK | 31:0 | value | a7xx_abs_mask_mode=ABS_MASK |
| 2-3 | BIN_DATA_ADDR | 63:0 (lo dword first) | address | a7xx_abs_mask_mode=ABS_MASK |
| 4-5 | BIN_SIZE_ADDR | 63:0 (lo dword first) | address | a7xx_abs_mask_mode=ABS_MASK |
| 6-7 | BIN_PRIM_STRM | 63:0 (lo dword first) | address | a7xx_abs_mask_mode=ABS_MASK |
| 8-9 | 8 | 63:0 (lo dword first) | value | a7xx_abs_mask_mode=ABS_MASK |
| 10-11 | 10 | 63:0 (lo dword first) | value | a7xx_abs_mask_mode=ABS_MASK |

### CP_SET_BIN_DATA5_OFFSET

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.VSC_MASK | 15:0 | hex | all |
| 0 | 0.VSC_SIZE | 21:16 | uint | all |
| 0 | 0.VSC_N | 26:22 | uint | all |
| 0 | 0.ABS_MASK | 28 | enum `a7xx_abs_mask_mode` | all |
| 1 | 1.BIN_DATA_OFFSET | 31:0 | uint | a7xx_abs_mask_mode=NO_ABS_MASK |
| 2 | 2.BIN_SIZE_OFFSET | 31:0 | uint | a7xx_abs_mask_mode=NO_ABS_MASK |
| 3 | 3.BIN_DATA2_OFFSET | 31:0 | uint | a7xx_abs_mask_mode=NO_ABS_MASK |
| 1 | ABS_MASK | 31:0 | value | a7xx_abs_mask_mode=ABS_MASK |
| 2 | 2.BIN_DATA_OFFSET | 31:0 | uint | a7xx_abs_mask_mode=ABS_MASK |
| 3 | 3.BIN_SIZE_OFFSET | 31:0 | uint | a7xx_abs_mask_mode=ABS_MASK |
| 4 | 4.BIN_DATA2_OFFSET | 31:0 | uint | a7xx_abs_mask_mode=ABS_MASK |

### CP_REG_RMW

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.DST_REG | 17:0 | hex | all |
| 0 | 0.DST_SCRATCH | 19 | boolean | A7XX- |
| 0 | 0.SKIP_WAIT_FOR_ME | 23 | boolean | A7XX- |
| 0 | 0.ROTATE | 28:24 | uint | all |
| 0 | 0.SRC1_ADD | 29 | boolean | all |
| 0 | 0.SRC1_IS_REG | 30 | boolean | all |
| 0 | 0.SRC0_IS_REG | 31 | boolean | all |
| 1 | 1.SRC0 | 31:0 | uint | all |
| 2 | 2.SRC1 | 31:0 | uint | all |

### CP_REG_TO_MEM

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG | 17:0 | hex | all |
| 0 | 0.CNT | 29:18 | uint | all |
| 0 | 0.IS_64B | 30 | boolean | all |
| 0 | 0.ACCUMULATE | 31 | boolean | all |
| 1 | DEST | 31:0 | address | A2XX-A4XX |
| 1-2 | DEST | 63:0 (lo dword first) | address | A5XX- |

### CP_REG_TO_MEM_OFFSET_REG

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG | 17:0 | hex | all |
| 0 | 0.CNT | 29:18 | uint | all |
| 0 | 0.IS_64B | 30 | boolean | all |
| 0 | 0.ACCUMULATE | 31 | boolean | all |
| 1-2 | DEST | 63:0 (lo dword first) | waddress | all |
| 3 | 3.OFFSET0 | 17:0 | hex | all |
| 3 | 3.OFFSET0_SCRATCH | 19 | boolean | all |

### CP_REG_TO_MEM_OFFSET_MEM

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG | 17:0 | hex | all |
| 0 | 0.CNT | 29:18 | uint | all |
| 0 | 0.IS_64B | 30 | boolean | all |
| 0 | 0.ACCUMULATE | 31 | boolean | all |
| 1-2 | DEST | 63:0 (lo dword first) | waddress | all |
| 3-4 | OFFSET | 63:0 (lo dword first) | waddress | all |

### CP_MEM_TO_REG

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG | 17:0 | hex | all |
| 0 | 0.ONE_REG_WR | 18 | boolean | all |
| 0 | 0.CNT | 29:19 | uint | all |
| 0 | 0.SHIFT_BY_2 | 30 | boolean | all |
| 0 | 0.WAIT_CACHE_FLUSH | 31 | boolean | all |
| 1 | SRC | 31:0 | address | A2XX-A4XX |
| 1-2 | SRC | 63:0 (lo dword first) | address | A5XX- |

### CP_MEM_TO_MEM

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.NEG_A | 0 | boolean | all |
| 0 | 0.NEG_B | 1 | boolean | all |
| 0 | 0.NEG_C | 2 | boolean | all |
| 0 | 0.DOUBLE | 29 | boolean | all |
| 0 | 0.WAIT_FOR_MEM_WRITES | 30 | boolean | all |
| 0 | 0.WAIT_CACHE_FLUSH | 31 | boolean | all |
| 1-2 | DST | 63:0 (lo dword first) | waddress | all |
| 3-4 | SRC_A | 63:0 (lo dword first) | address | all |
| 5-6 | SRC_B | 63:0 (lo dword first) | address | all |
| 7-8 | SRC_C | 63:0 (lo dword first) | address | all |

### CP_MEMCPY

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.DWORDS | 31:0 | uint | all |
| 1 | 1.SRC_LO | 31:0 | hex | all |
| 2 | 2.SRC_HI | 31:0 | hex | all |
| 3 | 3.DST_LO | 31:0 | hex | all |
| 4 | 4.DST_HI | 31:0 | hex | all |

### CP_REG_TO_SCRATCH

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG | 17:0 | hex | all |
| 0 | 0.SCRATCH | 22:20 | uint | all |
| 0 | 0.CNT | 26:24 | uint | all |
| 0 | 0.SKIP_WAIT_FOR_ME | 27 | boolean | A7XX- |

### CP_SCRATCH_TO_REG

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG | 17:0 | hex | all |
| 0 | 0.UNK18 | 18 | boolean | all |
| 0 | 0.SCRATCH | 22:20 | uint | all |
| 0 | 0.CNT | 26:24 | uint | all |

### CP_SCRATCH_WRITE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.SCRATCH | 22:20 | uint | all |

### CP_MEM_WRITE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | ADDR | 31:0 | address | A2XX-A4XX |
| 0-1 | ADDR | 63:0 (lo dword first) | address | A5XX- |

### CP_COND_WRITE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.FUNCTION | 2:0 | enum `cp_cond_function` | all |
| 0 | 0.POLL_MEMORY | 4 | boolean | all |
| 0 | 0.WRITE_MEMORY | 8 | boolean | all |
| 1 | 1.POLL_ADDR | 31:0 | hex | all |
| 2 | 2.REF | 31:0 |  | all |
| 3 | 3.MASK | 31:0 |  | all |
| 4 | 4.WRITE_ADDR | 31:0 | hex | all |
| 5 | 5.WRITE_DATA | 31:0 |  | all |

### CP_COND_WRITE5

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.FUNCTION | 2:0 | enum `cp_cond_function` | all |
| 0 | 0.SIGNED_COMPARE | 3 | boolean | all |
| 0 | 0.POLL | 6:4 | enum `poll_memory_type` | all |
| 0 | 0.WRITE_MEMORY | 8 | boolean | all |
| 1-2 | POLL_ADDR | 63:0 (lo dword first) | address | all |
| 3 | 3.REF | 31:0 |  | all |
| 4 | 4.MASK | 31:0 |  | all |
| 5-6 | WRITE_ADDR | 63:0 (lo dword first) | waddress | all |
| 7 | 7.WRITE_DATA | 31:0 |  | all |

### CP_WAIT_MEM_GTE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.RESERVED | 31:0 | hex | all |
| 1-2 | POLL_ADDR | 63:0 (lo dword first) | address | all |
| 3 | 3.REF | 31:0 |  | all |

### CP_WAIT_REG_MEM

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.FUNCTION | 2:0 | enum `cp_cond_function` | all |
| 0 | 0.SIGNED_COMPARE | 3 | boolean | all |
| 0 | 0.POLL | 5:4 | enum `poll_memory_type` | all |
| 0 | 0.WRITE_MEMORY | 8 | boolean | all |
| 1-2 | POLL_ADDR | 63:0 (lo dword first) | address | all |
| 3 | 3.REF | 31:0 |  | all |
| 4 | 4.MASK | 31:0 |  | all |
| 5 | 5.DELAY_LOOP_CYCLES | 31:0 |  | all |

### CP_WAIT_TWO_REGS

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG0 | 17:0 | hex | all |
| 1 | 1.REG1 | 17:0 | hex | all |
| 2 | 2.REF | 31:0 | uint | all |

### CP_DISPATCH_COMPUTE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | value | all |
| 1 | 1.X | 31:0 |  | all |
| 2 | 2.Y | 31:0 |  | all |
| 3 | 3.Z | 31:0 |  | all |

### CP_SET_RENDER_MODE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.MODE | 8:0 | enum `render_mode_cmd` | all |
| 1 | 1.ADDR_0_LO | 31:0 |  | all |
| 2 | 2.ADDR_0_HI | 31:0 |  | all |
| 3 | 3.VSC_ENABLE | 3 | boolean | all |
| 3 | 3.GMEM_ENABLE | 4 | boolean | all |
| 4 | 4 | 31:0 | value | all |
| 5 | 5.ADDR_1_LEN | 31:0 | uint | all |
| 6 | 6.ADDR_1_LO | 31:0 |  | all |
| 7 | 7.ADDR_1_HI | 31:0 |  | all |

### CP_SET_RENDER_MODE: enum `render_mode_cmd`

| Value | Name | Generations |
|---|---|---|
| 1 | BYPASS | all |
| 2 | BINNING | all |
| 3 | GMEM | all |
| 5 | BLIT2D | all |
| 7 | BLIT2DSCALE | all |
| 8 | END2D | all |

### CP_COMPUTE_CHECKPOINT

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.ADDR_0_LO | 31:0 |  | all |
| 1 | 1.ADDR_0_HI | 31:0 |  | all |
| 2 | 2 | 31:0 | value | all |
| 3 | 3 | 31:0 | value | all |
| 4 | 4.ADDR_1_LEN | 31:0 | uint | all |
| 5 | 5.ADDR_1_LO | 31:0 |  | all |
| 6 | 6.ADDR_1_HI | 31:0 |  | all |
| 7 | 7 | 31:0 | value | all |

### CP_PERFCOUNTER_ACTION

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | value | all |
| 1 | 1.ADDR_0_LO | 31:0 |  | all |
| 2 | 2.ADDR_0_HI | 31:0 |  | all |

### CP_EVENT_WRITE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.EVENT | 7:0 | enum `vgt_event_type` | all |
| 0 | 0.TIMESTAMP | 30 | boolean | all |
| 0 | 0.IRQ | 31 | boolean | all |
| 1-2 | ADDR | 63:0 (lo dword first) | waddress | all |
| 3 | 3 | 31:0 | value | all |

### CP_EVENT_WRITE7

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.EVENT | 7:0 | enum `vgt_event_type` | all |
| 0 | 0.WRITE_SAMPLE_COUNT | 12 | boolean | all |
| 0 | 0.SAMPLE_COUNT_END_OFFSET | 13 | boolean | all |
| 0 | 0.WRITE_ACCUM_SAMPLE_COUNT_DIFF | 14 | boolean | all |
| 0 | 0.INC_BV_COUNT | 16 | boolean | all |
| 0 | 0.INC_BR_COUNT | 17 | boolean | all |
| 0 | 0.CLEAR_RENDER_RESOURCE | 18 | boolean | all |
| 0 | 0.CLEAR_LRZ_RESOURCE | 19 | boolean | all |
| 0 | 0.WRITE_SRC | 22:20 | enum `event_write_src` | all |
| 0 | 0.WRITE_DST | 24 | enum `event_write_dst` | all |
| 0 | 0.WRITE_ENABLED | 27 | boolean | all |
| 0 | 0.IRQ | 31 | boolean | all |
| 1-2 | 1 | 63:0 (lo dword first) | waddress | event_write_dst=EV_DST_RAM |
| 3 | 3.PAYLOAD_0 | 31:0 |  | event_write_dst=EV_DST_RAM |
| 4 | 4.PAYLOAD_1 | 31:0 |  | event_write_dst=EV_DST_RAM |
| 1 | 1.ONCHIP_ADDR_0 | 31:0 |  | event_write_dst=EV_DST_ONCHIP |
| 3 | 3.PAYLOAD_0 | 31:0 |  | event_write_dst=EV_DST_ONCHIP |
| 4 | 4.PAYLOAD_1 | 31:0 |  | event_write_dst=EV_DST_ONCHIP |

### CP_EVENT_WRITE7: enum `event_write_src`

| Value | Name | Generations |
|---|---|---|
| 0 | EV_WRITE_USER_32B | all |
| 1 | EV_WRITE_USER_64B | all |
| 2 | EV_WRITE_TIMESTAMP_SUM | all |
| 3 | EV_WRITE_ALWAYSON | all |
| 4 | EV_WRITE_REGS_CONTENT | all |

### CP_EVENT_WRITE7: enum `event_write_dst`

| Value | Name | Generations |
|---|---|---|
| 0 | EV_DST_RAM | all |
| 1 | EV_DST_ONCHIP | all |

### CP_BLIT

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.OP | 3:0 | enum `cp_blit_cmd` | all |
| 1 | 1.SRC_X1 | 13:0 | uint | all |
| 1 | 1.SRC_Y1 | 29:16 | uint | all |
| 2 | 2.SRC_X2 | 13:0 | uint | all |
| 2 | 2.SRC_Y2 | 29:16 | uint | all |
| 3 | 3.DST_X1 | 13:0 | uint | all |
| 3 | 3.DST_Y1 | 29:16 | uint | all |
| 4 | 4.DST_X2 | 13:0 | uint | all |
| 4 | 4.DST_Y2 | 29:16 | uint | all |

### CP_BLIT: enum `cp_blit_cmd`

| Value | Name | Generations |
|---|---|---|
| 0 | BLIT_OP_FILL | all |
| 1 | BLIT_OP_COPY | all |
| 3 | BLIT_OP_SCALE | all |

### CP_EXEC_CS

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | value | all |
| 1 | 1.NGROUPS_X | 31:0 | uint | all |
| 2 | 2.NGROUPS_Y | 31:0 | uint | all |
| 3 | 3.NGROUPS_Z | 31:0 | uint | all |

### CP_EXEC_CS_INDIRECT

Generations: A4XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0 | 31:0 | value | all |
| 1 | ADDR | 31:0 | address | A4XX |
| 2 | 2.LOCALSIZEX | 11:2 | uint | A4XX |
| 2 | 2.LOCALSIZEY | 21:12 | uint | A4XX |
| 2 | 2.LOCALSIZEZ | 31:22 | uint | A4XX |
| 1-2 | ADDR | 63:0 (lo dword first) | address | A5XX- |
| 3 | 3.LOCALSIZEX | 11:2 | uint | A5XX- |
| 3 | 3.LOCALSIZEY | 21:12 | uint | A5XX- |
| 3 | 3.LOCALSIZEZ | 31:22 | uint | A5XX- |

### CP_SET_MARKER

Generations: A6XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.MARKER_MODE | 8 | enum `set_marker_mode` | A6XX-A7XX |
| 0 | 0.MODE | 3:0 | enum `a6xx_marker` | set_marker_mode=SET_RENDER_MODE |
| 0 | 0.USES_GMEM | 4 | boolean | set_marker_mode=SET_RENDER_MODE |
| 0 | 0.IFPC_MODE | 0 | enum `a6xx_ifpc_mode` | set_marker_mode=SET_IFPC_MODE |
| 0 | 0.SHADER_USES_RT | 9 | boolean | A7XX- |
| 0 | 0.RT_WA_START | 10 | boolean | A7XX- |
| 0 | 0.RT_WA_END | 11 | boolean | A7XX- |
| 0 | 0.MARKER_MODE | 8 | enum `set_marker_mode` | A8XX- |
| 0 | 0.MODE | 6:0 | enum `a6xx_marker` | set_marker_mode=SET_RENDER_MODE |
| 0 | 0.USES_GMEM | 7 | boolean | set_marker_mode=SET_RENDER_MODE |
| 0 | 0.IFPC_MODE | 0 | enum `a6xx_ifpc_mode` | set_marker_mode=SET_IFPC_MODE |

### CP_SET_MARKER: enum `set_marker_mode`

| Value | Name | Generations |
|---|---|---|
| 0 | SET_RENDER_MODE | all |
| 1 | SET_IFPC_MODE | all |

### CP_SET_MARKER: enum `a6xx_ifpc_mode`

| Value | Name | Generations |
|---|---|---|
| 0 | IFPC_ENABLE | all |
| 1 | IFPC_DISABLE | all |

### CP_SET_MARKER: enum `a6xx_marker`

| Value | Name | Generations |
|---|---|---|
| 1 | RM6_DIRECT_RENDER | all |
| 2 | RM6_BIN_VISIBILITY | all |
| 3 | RM6_BIN_DIRECT | all |
| 4 | RM6_BIN_RENDER_START | all |
| 5 | RM6_BIN_END_OF_DRAWS | all |
| 6 | RM6_BIN_RESOLVE | all |
| 7 | RM6_BIN_RENDER_END | all |
| 8 | RM6_COMPUTE | all |
| 12 | RM6_BLIT2DSCALE | all |
| 13 | RM6_IB1LIST_START | all |
| 14 | RM6_IB1LIST_END | all |
| 15 | RM7_BIN_VISIBILITY_END | all |
| 32 | RM8_DEPTH_PASS_START | all |
| 33 | RM8_DEPTH_PASS_END | all |
| 34 | RM8_SET_RENDER_TARGET | all |
| 35 | RM8_PGMEM_ON | all |
| 36 | RM8_PGMEM_OFF | all |

### CP_SET_PSEUDO_REG

Generations: A6XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0+3*n | (entry n, repeated up to 100 times, stride 3 dwords) |  |  | all |
| 0+3*n+0 | 0.PSEUDO_REG | 10:0 | enum `pseudo_reg` | all |
| 0+3*n+1 | 1.LO | 31:0 |  | all |
| 0+3*n+2 | 2.HI | 31:0 |  | all |

### CP_SET_PSEUDO_REG: enum `pseudo_reg`

| Value | Name | Generations |
|---|---|---|
| 0 | SMMU_INFO | all |
| 1 | NON_SECURE_SAVE_ADDR | all |
| 2 | SECURE_SAVE_ADDR | all |
| 3 | NON_PRIV_SAVE_ADDR | all |
| 4 | COUNTER | all |
| 8 | VSC_PIPE_DATA_DRAW_BASE | all |
| 9 | VSC_SIZE_BASE | all |
| 10 | VSC_PIPE_DATA_PRIM_BASE | all |
| 11 | UNK_STRM_ADDRESS | all |
| 12 | UNK_STRM_SIZE_ADDRESS | all |
| 16 | BINDLESS_BASE_0_ADDR | all |
| 17 | BINDLESS_BASE_1_ADDR | all |
| 18 | BINDLESS_BASE_2_ADDR | all |
| 19 | BINDLESS_BASE_3_ADDR | all |
| 20 | BINDLESS_BASE_4_ADDR | all |
| 21 | BINDLESS_BASE_5_ADDR | all |
| 22 | BINDLESS_BASE_6_ADDR | all |

### CP_REG_TEST

Generations: A6XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG | 17:0 |  | source_type=SOURCE_REG |
| 0 | 0.OC_MEM_OFFSET | 17:0 |  | source_type=SOURCE_OC_MEM |
| 0 | 0.SOURCE | 18 | enum `source_type` | all |
| 0 | 0.BIT | 24:20 | uint | all |
| 0 | 0.SKIP_WAIT_FOR_ME | 25 | boolean | all |
| 0 | 0.PRED_BIT | 30:26 | uint | all |
| 0 | 0.PRED_UPDATE | 31 | boolean | all |
| 1 | PRED_MASK | 31:0 | hex | all |
| 2 | PRED_VAL | 31:0 | hex | all |

### CP_REG_TEST: enum `source_type`

| Value | Name | Generations |
|---|---|---|
| 0 | SOURCE_REG | all |
| 1 | SOURCE_OC_MEM | A7XX- |

### CP_COND_REG_EXEC

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.REG0 | 17:0 | hex | REG_COMPARE |
| 0 | 0.PRED_BIT | 22:18 | uint | PRED_TEST |
| 0 | 0.SKIP_WAIT_FOR_ME | 23 | boolean | A7XX- |
| 0 | 0.ONCHIP_MEM | 24 | boolean | A7XX- |
| 0 | 0.BINNING | 25 | boolean | RENDER_MODE |
| 0 | 0.GMEM | 26 | boolean | RENDER_MODE |
| 0 | 0.SYSMEM | 27 | boolean | RENDER_MODE |
| 0 | 0.BV | 25 | boolean | THREAD_MODE |
| 0 | 0.BR | 26 | boolean | THREAD_MODE |
| 0 | 0.LPAC | 27 | boolean | THREAD_MODE |
| 0 | 0.MODE | 31:28 | enum `compare_mode` | all |
| 1 | 1.DWORDS | 23:0 | uint | compare_mode=PRED_TEST |
| 1 | 1.REG1 | 17:0 | hex | compare_mode=REG_COMPARE |
| 1 | 1.ONCHIP_MEM | 24 | boolean | A7XX- |
| 1 | 1.DWORDS | 23:0 | uint | compare_mode=RENDER_MODE |
| 1 | 1.IMM | 31:0 |  | compare_mode=REG_COMPARE_IMM |
| 1 | 1.DWORDS | 23:0 | uint | compare_mode=THREAD_MODE |
| 2 | 2.DWORDS | 23:0 | uint | all |

### CP_COND_REG_EXEC: enum `compare_mode`

| Value | Name | Generations |
|---|---|---|
| 1 | PRED_TEST | all |
| 2 | REG_COMPARE | all |
| 3 | RENDER_MODE | A6XX- |
| 4 | REG_COMPARE_IMM | A7XX- |
| 5 | THREAD_MODE | A7XX- |

### CP_COND_EXEC

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0-1 | BOOL_ADDR | 63:0 (lo dword first) | address | all |
| 2-3 | TIMESTAMP_ADDR | 63:0 (lo dword first) | address | all |
| 4 | ACTIVE_TIMESTAMP | 31:0 | value | all |
| 5 | DWORDS | 31:0 | value | all |

### CP_SET_AMBLE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0-1 | ADDR | 63:0 (lo dword first) | address | all |
| 2 | 2.DWORDS | 19:0 | uint | all |
| 2 | 2.TYPE | 21:20 | enum `amble_type` | all |

### CP_SET_AMBLE: enum `amble_type`

| Value | Name | Generations |
|---|---|---|
| 0 | PREAMBLE_AMBLE_TYPE | all |
| 1 | BIN_PREAMBLE_AMBLE_TYPE | all |
| 2 | POSTAMBLE_AMBLE_TYPE | all |
| 3 | KMD_AMBLE_TYPE | all |

### CP_REG_WRITE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.TRACKER | 3:0 | enum `reg_tracker` | all |
| 1 | 1 | 31:0 | value | all |
| 2 | 2 | 31:0 | value | all |

### CP_REG_WRITE: enum `reg_tracker`

| Value | Name | Generations |
|---|---|---|
| 0x1 | TRACK_CNTL_REG | all |
| 0x2 | TRACK_RENDER_CNTL | all |
| 0x4 | UNK_EVENT_WRITE | all |
| 0x8 | TRACK_LRZ | all |

### CP_SMMU_TABLE_UPDATE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.TTBR0_LO | 31:0 |  | all |
| 1 | 1.TTBR0_HI | 15:0 |  | all |
| 1 | 1.ASID | 31:16 |  | all |
| 2 | 2.CONTEXTIDR | 31:0 |  | all |
| 3 | 3.CONTEXTBANK | 31:0 |  | all |

### CP_START_BIN

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | BIN_COUNT | 31:0 | uint | all |
| 1-2 | PREFIX_ADDR | 63:0 (lo dword first) | address | all |
| 3 | PREFIX_DWORDS | 31:0 | value | all |
| 4 | BODY_DWORDS | 31:0 | value | all |

### CP_WAIT_TIMESTAMP

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.WAIT_VALUE_SRC | 1:0 | enum `ts_wait_value_src` | all |
| 0 | 0.WAIT_DST | 4 | enum `ts_wait_type` | all |
| 1-2 | ADDR | 63:0 (lo dword first) | address | ts_wait_type=TS_WAIT_RAM |
| 1 | ONCHIP_ADDR_0 | 31:0 | value | ts_wait_type=TS_WAIT_ONCHIP |
| 3 | SRC_0 | 31:0 | value | all |
| 4 | SRC_1 | 31:0 | value | all |

### CP_WAIT_TIMESTAMP: enum `ts_wait_value_src`

| Value | Name | Generations |
|---|---|---|
| 0 | TS_WAIT_GE_32B | all |
| 1 | TS_WAIT_GE_64B | all |
| 2 | TS_WAIT_GE_TIMESTAMP_SUM | all |

### CP_WAIT_TIMESTAMP: enum `ts_wait_type`

| Value | Name | Generations |
|---|---|---|
| 0 | TS_WAIT_RAM | all |
| 1 | TS_WAIT_ONCHIP | all |

### CP_BV_BR_COUNT_OPS

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.OP | 3:0 | enum `pipe_count_op` | all |
| 1 | 1.BR_OFFSET | 15:0 | uint | all |

### CP_BV_BR_COUNT_OPS: enum `pipe_count_op`

| Value | Name | Generations |
|---|---|---|
| 0x1 | PIPE_CLEAR_BV_BR | all |
| 0x2 | PIPE_SET_BR_OFFSET | all |
| 0x3 | PIPE_BR_WAIT_FOR_BV | all |
| 0x4 | PIPE_BV_WAIT_FOR_BR | all |

### CP_MODIFY_TIMESTAMP

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.ADD | 7:0 | uint | all |
| 0 | 0.OP | 31:28 | enum `timestamp_op` | all |

### CP_MODIFY_TIMESTAMP: enum `timestamp_op`

| Value | Name | Generations |
|---|---|---|
| 0 | MODIFY_TIMESTAMP_CLEAR | all |
| 1 | MODIFY_TIMESTAMP_ADD_GLOBAL | all |
| 2 | MODIFY_TIMESTAMP_ADD_LOCAL | all |

### CP_MEM_TO_OC_MEM

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.CNT | 5:0 | uint | all |
| 1 | 1.OFFSET | 5:0 | uint | all |
| 2 | 2.SRC | 31:0 |  | all |
| 3 | 3.SRC_HI | 31:0 |  | all |

### CP_THREAD_CONTROL

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.THREAD | 1:0 | enum `cp_thread` | all |
| 0 | 0.CONCURRENT_BIN_DISABLE | 27 | boolean | all |
| 0 | 0.SYNC_THREADS | 31 | boolean | all |

### CP_THREAD_CONTROL: enum `cp_thread`

| Value | Name | Generations |
|---|---|---|
| 1 | CP_SET_THREAD_BR | all |
| 2 | CP_SET_THREAD_BV | all |
| 3 | CP_SET_THREAD_BOTH | all |

### CP_FIXED_STRIDE_DRAW_TABLE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0-1 | IB_BASE | 63:0 (lo dword first) | value | all |
| 2 | 2.IB_SIZE | 11:0 |  | all |
| 2 | 2.STRIDE | 31:20 |  | all |
| 3 | 3.COUNT | 31:0 |  | all |

### CP_RESET_CONTEXT_STATE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.CLEAR_ON_CHIP_TS | 0 | boolean | all |
| 0 | 0.CLEAR_RESOURCE_TABLE | 1 | boolean | all |
| 0 | 0.CLEAR_BV_BR_COUNTER | 2 | boolean | all |
| 0 | 0.RESET_GLOBAL_LOCAL_TS | 3 | boolean | all |

### CP_SCOPE_CNTL

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.DISABLE_PREEMPTION | 0 | boolean | all |
| 0 | 0.SCOPE | 31:28 | enum `cp_scope` | all |

### CP_SCOPE_CNTL: enum `cp_scope`

| Value | Name | Generations |
|---|---|---|
| 0 | INTERRUPTS | all |

### CP_INDIRECT_BUFFER

Generations: A5XX-.

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0-1 | IB_BASE | 63:0 (lo dword first) | address | all |
| 2 | 2.IB_SIZE | 19:0 |  | all |

### CP_RESOURCE_LIST

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | BV_COUNT | 31:0 | uint | all |

### CP_BV_RESOURCE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0-1 | 0.BASE_ADDR | 61:1 of the qword | address (value >> 1) | all |
| 0-1 | 0.WRITE | 0 of the qword | boolean | all |
| 0-1 | 0.ENCODING | 63:62 of the qword | enum `cp_bv_resource_encoding` | all |

### CP_BV_RESOURCE: enum `cp_bv_resource_encoding`

| Value | Name | Generations |
|---|---|---|
| 0 | BV_RES_DIRECT | all |
| 1 | BV_RES_INDIRECT_READ | all |
| 2 | BV_RES_LRZ | all |
| 3 | BV_RES_INDIRECT_WRITE | all |

### CP_RESOURCE_LIST_BR

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.BR_COUNT | 23:0 | uint | all |
| 0 | 0.OVERFLOW_ONCHIP_ADDR | 26:24 |  | all |
| 0 | 0.OVERFLOW | 31 | boolean | all |

### CP_BR_RESOURCE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0-1 | 0.BASE_ADDR | 61:1 of the qword | address (value >> 1) | all |
| 0-1 | 0.WRITE | 0 of the qword | boolean | all |
| 0-1 | 0.ENCODING | 63:62 of the qword | enum `cp_br_resource_encoding` | all |

### CP_BR_RESOURCE: enum `cp_br_resource_encoding`

| Value | Name | Generations |
|---|---|---|
| 0 | BR_RES_DIRECT | all |
| 2 | BR_RES_INDIRECT_READ | all |
| 3 | BR_RES_INDIRECT_WRITE | all |

### CP_SEND_ME_TO_AQE

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0 | 0.OPCODE | 3:0 | enum `aqe_opcode` | all |
| 1-2 | RAYGEN_SBT | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_0 |
| 3 | WIDTH | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_0 |
| 4 | HEIGHT | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_0 |
| 5 | DEPTH | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_0 |
| 6-7 | GLOBAL_COUNT_0 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_0 |
| 8-9 | GLOBAL_COUNT_1 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_0 |
| 10 | SLOT_COUNT | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_0 |
| 11-12 | SLOT_TO_SHADER | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_0 |
| 13-14 | SHADER_TO_SLOT | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_0 |
| 15-16 | COUNTS | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_0 |
| 17 | MAX_THREADS | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_0 |
| 18-19 | PENDING_THREAD_IDS | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_0 |
| 20 | SCRATCH0_SIZE | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_0 |
| 21-22 | SCRATCH0 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_0 |
| 23 | SCRATCH1_SIZE | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_0 |
| 24-25 | SCRATCH1 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_0 |
| 26-27 | SHADER_IB_ADDRS | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_0 |
| 28-29 | SHADER_IB_LENGTHS | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_0 |
| 1-2 | RAYGEN_SBT | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_1 |
| 3 | WIDTH | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_1 |
| 4 | HEIGHT | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_1 |
| 5 | DEPTH | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_1 |
| 6-7 | GLOBAL_COUNT_0 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_1 |
| 8-9 | GLOBAL_COUNT_1 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_1 |
| 10 | SLOT_COUNT | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_1 |
| 11-12 | SLOT_TO_SHADER | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_1 |
| 13-14 | SHADER_TO_SLOT | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_1 |
| 15-16 | COUNTS | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_1 |
| 17 | MAX_THREADS | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_1 |
| 18-19 | PENDING_THREAD_IDS | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_1 |
| 20 | SCRATCH0_SIZE | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_1 |
| 21-22 | SCRATCH0 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_1 |
| 23 | SCRATCH1_SIZE | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_1 |
| 24-25 | SCRATCH1 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_1 |
| 26-27 | SHADER_IB_ADDRS | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_1 |
| 28-29 | SHADER_IB_LENGTHS | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_1 |
| 1-2 | INDIRECT_COMMAND | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 3-4 | GLOBAL_COUNT_0 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 5-6 | GLOBAL_COUNT_1 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 7 | SLOT_COUNT | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 8-9 | SLOT_TO_SHADER | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 10-11 | SHADER_TO_SLOT | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 12-13 | COUNTS | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 14 | MAX_THREADS | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 15-16 | PENDING_THREAD_IDS | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 17 | SCRATCH0_SIZE | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 18-19 | SCRATCH0 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 20 | SCRATCH1_SIZE | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 21-22 | SCRATCH1 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 23-24 | SHADER_IB_ADDRS | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 25-26 | SHADER_IB_LENGTHS | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_INDIRECT2 |
| 1-2 | RAYGEN_SBT | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 3-4 | INDIRECT_COMMAND | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 5-6 | GLOBAL_COUNT_0 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 7-8 | GLOBAL_COUNT_1 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 9 | SLOT_COUNT | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 10-11 | SLOT_TO_SHADER | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 12-13 | SHADER_TO_SLOT | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 14-15 | COUNTS | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 16 | MAX_THREADS | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 17-18 | PENDING_THREAD_IDS | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 19 | SCRATCH0_SIZE | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 20-21 | SCRATCH0 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 22 | SCRATCH1_SIZE | 31:0 | uint | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 23-24 | SCRATCH1 | 63:0 (lo dword first) | waddress | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 25-26 | SHADER_IB_ADDRS | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 27-28 | SHADER_IB_LENGTHS | 63:0 (lo dword first) | address | aqe_opcode=AQE_TRACE_RAYS_INDIRECT |
| 1 | NGROUPSX | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 2 | NGROUPSY | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 3 | NGROUPSZ | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 4-5 | SHADER_DESCRIPTOR | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH |
| 6 | 6 | 31:0 | a7xx_pc_mesh_stereo_rendering_cntl | aqe_opcode=AQE_DISPATCH_MESH |
| 7 | 7 | 31:0 | value | aqe_opcode=AQE_DISPATCH_MESH |
| 8 | TASK_PER_CHUNK | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 9 | MESH_PER_CHUNK | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 10-11 | PRIM_COUNT_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH |
| 12 | PRIM_COUNT_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 13-14 | INDEX_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH |
| 15 | INDEX_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 16-17 | VARYING_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH |
| 18 | VARYING_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 19-20 | PRIMITIVE_VARYING_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH |
| 21 | PRIMITIVE_VARYING_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 22-23 | MESH_VIS_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH |
| 24 | MESH_VIS_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 25-26 | PAYLOAD_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH |
| 27 | PAYLOAD_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 28-29 | MESH_COUNT_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH |
| 30 | MESH_COUNT_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH |
| 1-2 | NGROUPS | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 3-4 | SHADER_DESCRIPTOR | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 5 | 5 | 31:0 | a7xx_pc_mesh_stereo_rendering_cntl | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 6 | 6 | 31:0 | value | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 7 | TASK_PER_CHUNK | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 8 | MESH_PER_CHUNK | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 9-10 | PRIM_COUNT_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 11 | PRIM_COUNT_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 12-13 | INDEX_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 14 | INDEX_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 15-16 | VARYING_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 17 | VARYING_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 18-19 | PRIMITIVE_VARYING_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 20 | PRIMITIVE_VARYING_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 21-22 | MESH_VIS_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 23 | MESH_VIS_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 24-25 | PAYLOAD_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 26 | PAYLOAD_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 27-28 | MESH_COUNT_BASE | 63:0 (lo dword first) | address | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |
| 29 | MESH_COUNT_SIZE | 31:0 | uint | aqe_opcode=AQE_DISPATCH_MESH_INDIRECT |

### CP_SET_MVIZ_DATA

Dword offsets count from the first payload dword (the dword after the header).

| Dword | Field | Bits | Type / enum | Valid for |
|---|---|---|---|---|
| 0-1 | BASE | 63:0 (lo dword first) | address | all |
| 2 | STRIDE | 31:0 | uint | all |
| 3 | OFFSET | 31:0 | uint | all |
| 4 | 4.MVIZ_EN | 0 | boolean | all |
| 5 | SIZE | 31:0 | uint | all |
