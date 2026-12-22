# Arm Mali Bifrost: performance counter layout

Companion to [MaliBifrost.md](MaliBifrost.md). Generated from the counter database shipped with Mesa
(`src/panfrost/perf/database/hardwarelayout/Mali-G71.xml`, `Mali-G72.xml`, `Mali-G31.xml`, `Mali-G51.xml`, `Mali-G52.xml`,
`Mali-G76.xml`; Mesa 3a97c266). Mesa selects the layout by model name (`model/pan_model.c`); the G52 r1 variant uses the G52
layout.

Each block in the dump buffer is 64 counters of 32 bits (256 bytes). The index is the counter number inside its block, so its
byte offset inside the block is 4 * index. Indices not listed hold no documented counter. Indices 0 to 3 of every block are a
header, not counters: index 2 holds the PRFCNT_EN mask the block was sampled with (kbase `hwcnt/mali_kbase_hwcnt_gpu.h`: four
header values and 60 counters per block), which is why no counter is listed below index 4.

Block order in the buffer written by a PERFCNT_SAMPLE command: the GPU front-end (job manager) block, the tiler block, one
memory-system block per L2 slice (MEM_FEATURES[11:8] + 1), then one shader-core block per bit position 0 to
fls(SHADER_PRESENT) - 1. A bit position whose core is absent still takes a block. Linux sizes the buffer this
way, and kbase lays the buffer out the same way (its shader block count is fls64 of the core mask, not the popcount; kbase
`hwcnt/mali_kbase_hwcnt_gpu.c`). Mesa reads popcount(SHADER_PRESENT) shader blocks, so for a core mask with holes Mesa's reading
is wrong past the first hole; index shader blocks by core number.

Enable registers: PRFCNT_JM_EN, PRFCNT_TILER_EN, PRFCNT_MMU_L2_EN and PRFCNT_SHADER_EN select which counters of each block are
collected. Bit n of a mask enables the four values 4n to 4n + 3 of that block type (kbase), so with 64 values per block only
bits 0 to 15 select existing values. Linux writes all ones. What an absent core's block contains is not stated by any source.

Counter sets: PERFCNT_CFG bits [9:8] (SETSEL) choose set 0 (primary), 1 (secondary) or 2 (tertiary) in kbase's terms. On JM
parts kbase defines the secondary set only for the shader-core and memory-system blocks; for the front-end and tiler blocks the
secondary set is undefined (kbase does not expose it). No source names the counters of set 1 or 2, so the tables below are set 0
(Mesa always samples set 0). What SHADER_CONFIG bit 3 (ALT_COUNTERS) selects is not documented either.

## Contents

- [Mali-G71 (v6)](#mali-g71-v6)
- [Mali-G72 (v6)](#mali-g72-v6)
- [Mali-G31 (v7)](#mali-g31-v7)
- [Mali-G51 (v7)](#mali-g51-v7)
- [Mali-G52 (v7, r0 and r1)](#mali-g52-v7-r0-and-r1)
- [Mali-G76 (v7)](#mali-g76-v7)

## Mali-G71 (v6)

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 11 | 0x02C | JS0_WAIT_FLUSH |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 19 | 0x04C | JS1_WAIT_FLUSH |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 27 | 0x06C | JS2_WAIT_FLUSH |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |
| 63 | 0x0FC | CACHE_FLUSH |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TILER_ACTIVE |
| 6 | 0x018 | TRIANGLES |
| 7 | 0x01C | LINES |
| 8 | 0x020 | POINTS |
| 9 | 0x024 | FRONT_FACING |
| 10 | 0x028 | BACK_FACING |
| 11 | 0x02C | PRIM_VISIBLE |
| 12 | 0x030 | PRIM_CULLED |
| 13 | 0x034 | PRIM_CLIPPED |
| 14 | 0x038 | PRIM_SAT_CULLED |
| 17 | 0x044 | BUS_READ |
| 19 | 0x04C | BUS_WRITE |
| 21 | 0x054 | IDVS_POS_SHAD_REQ |
| 22 | 0x058 | IDVS_POS_SHAD_WAIT |
| 23 | 0x05C | IDVS_POS_SHAD_STALL |
| 24 | 0x060 | IDVS_POS_FIFO_FULL |
| 26 | 0x068 | VCACHE_HIT |
| 27 | 0x06C | VCACHE_MISS |
| 34 | 0x088 | IDVS_VBU_HIT |
| 35 | 0x08C | IDVS_VBU_MISS |
| 37 | 0x094 | IDVS_VAR_SHAD_REQ |
| 38 | 0x098 | IDVS_VAR_SHAD_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 6 | 0x018 | FRAG_PRIM_RAST |
| 7 | 0x01C | FRAG_FPK_ACTIVE |
| 9 | 0x024 | FRAG_WARPS |
| 10 | 0x028 | FRAG_PARTIAL_WARPS |
| 11 | 0x02C | FRAG_QUADS_RAST |
| 12 | 0x030 | FRAG_QUADS_EZS_TEST |
| 13 | 0x034 | FRAG_QUADS_EZS_UPDATE |
| 14 | 0x038 | FRAG_QUADS_EZS_KILL |
| 15 | 0x03C | FRAG_LZS_TEST |
| 16 | 0x040 | FRAG_LZS_KILL |
| 18 | 0x048 | FRAG_PTILES |
| 19 | 0x04C | FRAG_TRANS_ELIM |
| 20 | 0x050 | QUAD_FPK_KILLER |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 23 | 0x05C | COMPUTE_TASKS |
| 24 | 0x060 | COMPUTE_WARPS |
| 26 | 0x068 | EXEC_CORE_ACTIVE |
| 28 | 0x070 | EXEC_INSTR_COUNT |
| 29 | 0x074 | EXEC_INSTR_DIVERGED |
| 30 | 0x078 | EXEC_INSTR_STARVING |
| 35 | 0x08C | TEX_INSTR |
| 36 | 0x090 | TEX_INSTR_MIPMAP |
| 37 | 0x094 | TEX_INSTR_COMPRESSED |
| 38 | 0x098 | TEX_INSTR_3D |
| 39 | 0x09C | TEX_INSTR_TRILINEAR |
| 40 | 0x0A0 | TEX_COORD_ISSUE |
| 41 | 0x0A4 | TEX_COORD_STALL |
| 42 | 0x0A8 | TEX_STARVE_CACHE |
| 43 | 0x0AC | TEX_STARVE_FILTER |
| 44 | 0x0B0 | LS_MEM_READ_FULL |
| 45 | 0x0B4 | LS_MEM_READ_SHORT |
| 46 | 0x0B8 | LS_MEM_WRITE_FULL |
| 47 | 0x0BC | LS_MEM_WRITE_SHORT |
| 48 | 0x0C0 | LS_MEM_ATOMIC |
| 49 | 0x0C4 | VARY_INSTR |
| 50 | 0x0C8 | VARY_SLOT_32 |
| 51 | 0x0CC | VARY_SLOT_16 |
| 52 | 0x0D0 | ATTR_INSTR |
| 54 | 0x0D8 | BEATS_RD_FTC |
| 55 | 0x0DC | BEATS_RD_FTC_EXT |
| 56 | 0x0E0 | BEATS_RD_LSC |
| 57 | 0x0E4 | BEATS_RD_LSC_EXT |
| 58 | 0x0E8 | BEATS_RD_TEX |
| 59 | 0x0EC | BEATS_RD_TEX_EXT |
| 60 | 0x0F0 | BEATS_RD_OTHER |
| 61 | 0x0F4 | BEATS_WR_LSC |
| 62 | 0x0F8 | BEATS_WR_TIB |
| 63 | 0x0FC | BEATS_WR_OTHER |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_REQUESTS |
| 5 | 0x014 | MMU_TABLE_READS_L3 |
| 6 | 0x018 | MMU_TABLE_READS_L2 |
| 7 | 0x01C | MMU_HIT_L3 |
| 8 | 0x020 | MMU_HIT_L2 |
| 16 | 0x040 | L2_RD_MSG_IN |
| 17 | 0x044 | L2_RD_MSG_IN_STALL |
| 18 | 0x048 | L2_WR_MSG_IN |
| 19 | 0x04C | L2_WR_MSG_IN_STALL |
| 20 | 0x050 | L2_SNP_MSG_IN |
| 21 | 0x054 | L2_SNP_MSG_IN_STALL |
| 22 | 0x058 | L2_RD_MSG_OUT |
| 23 | 0x05C | L2_RD_MSG_OUT_STALL |
| 24 | 0x060 | L2_WR_MSG_OUT |
| 25 | 0x064 | L2_ANY_LOOKUP |
| 26 | 0x068 | L2_READ_LOOKUP |
| 27 | 0x06C | L2_WRITE_LOOKUP |
| 28 | 0x070 | L2_EXT_SNOOP_LOOKUP |
| 29 | 0x074 | L2_EXT_READ |
| 30 | 0x078 | L2_EXT_READ_NOSNP |
| 31 | 0x07C | L2_EXT_READ_UNIQUE |
| 32 | 0x080 | L2_EXT_READ_BEATS |
| 33 | 0x084 | L2_EXT_AR_STALL |
| 34 | 0x088 | L2_EXT_AR_CNT_Q1 |
| 35 | 0x08C | L2_EXT_AR_CNT_Q2 |
| 36 | 0x090 | L2_EXT_AR_CNT_Q3 |
| 37 | 0x094 | L2_EXT_RRESP_0_127 |
| 38 | 0x098 | L2_EXT_RRESP_128_191 |
| 39 | 0x09C | L2_EXT_RRESP_192_255 |
| 40 | 0x0A0 | L2_EXT_RRESP_256_319 |
| 41 | 0x0A4 | L2_EXT_RRESP_320_383 |
| 42 | 0x0A8 | L2_EXT_WRITE |
| 43 | 0x0AC | L2_EXT_WRITE_NOSNP_FULL |
| 44 | 0x0B0 | L2_EXT_WRITE_NOSNP_PTL |
| 45 | 0x0B4 | L2_EXT_WRITE_SNP_FULL |
| 46 | 0x0B8 | L2_EXT_WRITE_SNP_PTL |
| 47 | 0x0BC | L2_EXT_WRITE_BEATS |
| 48 | 0x0C0 | L2_EXT_W_STALL |
| 49 | 0x0C4 | L2_EXT_AW_CNT_Q1 |
| 50 | 0x0C8 | L2_EXT_AW_CNT_Q2 |
| 51 | 0x0CC | L2_EXT_AW_CNT_Q3 |
| 52 | 0x0D0 | L2_EXT_SNOOP |
| 53 | 0x0D4 | L2_EXT_SNOOP_STALL |

## Mali-G72 (v6)

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 11 | 0x02C | JS0_WAIT_FLUSH |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 19 | 0x04C | JS1_WAIT_FLUSH |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 27 | 0x06C | JS2_WAIT_FLUSH |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |
| 63 | 0x0FC | CACHE_FLUSH |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TILER_ACTIVE |
| 6 | 0x018 | TRIANGLES |
| 7 | 0x01C | LINES |
| 8 | 0x020 | POINTS |
| 9 | 0x024 | FRONT_FACING |
| 10 | 0x028 | BACK_FACING |
| 11 | 0x02C | PRIM_VISIBLE |
| 12 | 0x030 | PRIM_CULLED |
| 13 | 0x034 | PRIM_CLIPPED |
| 14 | 0x038 | PRIM_SAT_CULLED |
| 17 | 0x044 | BUS_READ |
| 19 | 0x04C | BUS_WRITE |
| 21 | 0x054 | IDVS_POS_SHAD_REQ |
| 22 | 0x058 | IDVS_POS_SHAD_WAIT |
| 23 | 0x05C | IDVS_POS_SHAD_STALL |
| 24 | 0x060 | IDVS_POS_FIFO_FULL |
| 26 | 0x068 | VCACHE_HIT |
| 27 | 0x06C | VCACHE_MISS |
| 34 | 0x088 | IDVS_VBU_HIT |
| 35 | 0x08C | IDVS_VBU_MISS |
| 37 | 0x094 | IDVS_VAR_SHAD_REQ |
| 38 | 0x098 | IDVS_VAR_SHAD_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 6 | 0x018 | FRAG_PRIM_RAST |
| 7 | 0x01C | FRAG_FPK_ACTIVE |
| 9 | 0x024 | FRAG_WARPS |
| 10 | 0x028 | FRAG_PARTIAL_WARPS |
| 11 | 0x02C | FRAG_QUADS_RAST |
| 12 | 0x030 | FRAG_QUADS_EZS_TEST |
| 13 | 0x034 | FRAG_QUADS_EZS_UPDATE |
| 14 | 0x038 | FRAG_QUADS_EZS_KILL |
| 15 | 0x03C | FRAG_LZS_TEST |
| 16 | 0x040 | FRAG_LZS_KILL |
| 18 | 0x048 | FRAG_PTILES |
| 19 | 0x04C | FRAG_TRANS_ELIM |
| 20 | 0x050 | QUAD_FPK_KILLER |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 23 | 0x05C | COMPUTE_TASKS |
| 24 | 0x060 | COMPUTE_WARPS |
| 26 | 0x068 | EXEC_CORE_ACTIVE |
| 28 | 0x070 | EXEC_INSTR_COUNT |
| 29 | 0x074 | EXEC_INSTR_DIVERGED |
| 30 | 0x078 | EXEC_INSTR_STARVING |
| 35 | 0x08C | TEX_INSTR |
| 36 | 0x090 | TEX_INSTR_MIPMAP |
| 37 | 0x094 | TEX_INSTR_COMPRESSED |
| 38 | 0x098 | TEX_INSTR_3D |
| 39 | 0x09C | TEX_INSTR_TRILINEAR |
| 40 | 0x0A0 | TEX_COORD_ISSUE |
| 41 | 0x0A4 | TEX_COORD_STALL |
| 42 | 0x0A8 | TEX_STARVE_CACHE |
| 43 | 0x0AC | TEX_STARVE_FILTER |
| 44 | 0x0B0 | LS_MEM_READ_FULL |
| 45 | 0x0B4 | LS_MEM_READ_SHORT |
| 46 | 0x0B8 | LS_MEM_WRITE_FULL |
| 47 | 0x0BC | LS_MEM_WRITE_SHORT |
| 48 | 0x0C0 | LS_MEM_ATOMIC |
| 49 | 0x0C4 | VARY_INSTR |
| 50 | 0x0C8 | VARY_SLOT_32 |
| 51 | 0x0CC | VARY_SLOT_16 |
| 52 | 0x0D0 | ATTR_INSTR |
| 54 | 0x0D8 | BEATS_RD_FTC |
| 55 | 0x0DC | BEATS_RD_FTC_EXT |
| 56 | 0x0E0 | BEATS_RD_LSC |
| 57 | 0x0E4 | BEATS_RD_LSC_EXT |
| 58 | 0x0E8 | BEATS_RD_TEX |
| 59 | 0x0EC | BEATS_RD_TEX_EXT |
| 60 | 0x0F0 | BEATS_RD_OTHER |
| 61 | 0x0F4 | BEATS_WR_LSC |
| 62 | 0x0F8 | BEATS_WR_TIB |
| 63 | 0x0FC | BEATS_WR_OTHER |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_REQUESTS |
| 5 | 0x014 | MMU_TABLE_READS_L3 |
| 6 | 0x018 | MMU_TABLE_READS_L2 |
| 7 | 0x01C | MMU_HIT_L3 |
| 8 | 0x020 | MMU_HIT_L2 |
| 16 | 0x040 | L2_RD_MSG_IN |
| 17 | 0x044 | L2_RD_MSG_IN_STALL |
| 18 | 0x048 | L2_WR_MSG_IN |
| 19 | 0x04C | L2_WR_MSG_IN_STALL |
| 20 | 0x050 | L2_SNP_MSG_IN |
| 21 | 0x054 | L2_SNP_MSG_IN_STALL |
| 22 | 0x058 | L2_RD_MSG_OUT |
| 23 | 0x05C | L2_RD_MSG_OUT_STALL |
| 24 | 0x060 | L2_WR_MSG_OUT |
| 25 | 0x064 | L2_ANY_LOOKUP |
| 26 | 0x068 | L2_READ_LOOKUP |
| 27 | 0x06C | L2_WRITE_LOOKUP |
| 28 | 0x070 | L2_EXT_SNOOP_LOOKUP |
| 29 | 0x074 | L2_EXT_READ |
| 30 | 0x078 | L2_EXT_READ_NOSNP |
| 31 | 0x07C | L2_EXT_READ_UNIQUE |
| 32 | 0x080 | L2_EXT_READ_BEATS |
| 33 | 0x084 | L2_EXT_AR_STALL |
| 34 | 0x088 | L2_EXT_AR_CNT_Q1 |
| 35 | 0x08C | L2_EXT_AR_CNT_Q2 |
| 36 | 0x090 | L2_EXT_AR_CNT_Q3 |
| 37 | 0x094 | L2_EXT_RRESP_0_127 |
| 38 | 0x098 | L2_EXT_RRESP_128_191 |
| 39 | 0x09C | L2_EXT_RRESP_192_255 |
| 40 | 0x0A0 | L2_EXT_RRESP_256_319 |
| 41 | 0x0A4 | L2_EXT_RRESP_320_383 |
| 42 | 0x0A8 | L2_EXT_WRITE |
| 43 | 0x0AC | L2_EXT_WRITE_NOSNP_FULL |
| 44 | 0x0B0 | L2_EXT_WRITE_NOSNP_PTL |
| 45 | 0x0B4 | L2_EXT_WRITE_SNP_FULL |
| 46 | 0x0B8 | L2_EXT_WRITE_SNP_PTL |
| 47 | 0x0BC | L2_EXT_WRITE_BEATS |
| 48 | 0x0C0 | L2_EXT_W_STALL |
| 49 | 0x0C4 | L2_EXT_AW_CNT_Q1 |
| 50 | 0x0C8 | L2_EXT_AW_CNT_Q2 |
| 51 | 0x0CC | L2_EXT_AW_CNT_Q3 |
| 52 | 0x0D0 | L2_EXT_SNOOP |
| 53 | 0x0D4 | L2_EXT_SNOOP_STALL |

## Mali-G31 (v7)

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 11 | 0x02C | JS0_WAIT_FLUSH |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 19 | 0x04C | JS1_WAIT_FLUSH |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 27 | 0x06C | JS2_WAIT_FLUSH |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |
| 63 | 0x0FC | CACHE_FLUSH |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TILER_ACTIVE |
| 6 | 0x018 | TRIANGLES |
| 7 | 0x01C | LINES |
| 8 | 0x020 | POINTS |
| 9 | 0x024 | FRONT_FACING |
| 10 | 0x028 | BACK_FACING |
| 11 | 0x02C | PRIM_VISIBLE |
| 12 | 0x030 | PRIM_CULLED |
| 13 | 0x034 | PRIM_CLIPPED |
| 14 | 0x038 | PRIM_SAT_CULLED |
| 17 | 0x044 | BUS_READ |
| 19 | 0x04C | BUS_WRITE |
| 21 | 0x054 | IDVS_POS_SHAD_REQ |
| 22 | 0x058 | IDVS_POS_SHAD_WAIT |
| 23 | 0x05C | IDVS_POS_SHAD_STALL |
| 24 | 0x060 | IDVS_POS_FIFO_FULL |
| 26 | 0x068 | VCACHE_HIT |
| 27 | 0x06C | VCACHE_MISS |
| 34 | 0x088 | IDVS_VBU_HIT |
| 35 | 0x08C | IDVS_VBU_MISS |
| 37 | 0x094 | IDVS_VAR_SHAD_REQ |
| 38 | 0x098 | IDVS_VAR_SHAD_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 6 | 0x018 | FRAG_PRIM_RAST |
| 7 | 0x01C | FRAG_FPK_ACTIVE |
| 9 | 0x024 | FRAG_WARPS |
| 10 | 0x028 | FRAG_PARTIAL_WARPS |
| 11 | 0x02C | FRAG_QUADS_RAST |
| 12 | 0x030 | FRAG_QUADS_EZS_TEST |
| 13 | 0x034 | FRAG_QUADS_EZS_UPDATE |
| 14 | 0x038 | FRAG_QUADS_EZS_KILL |
| 15 | 0x03C | FRAG_LZS_TEST |
| 16 | 0x040 | FRAG_LZS_KILL |
| 18 | 0x048 | FRAG_PTILES |
| 19 | 0x04C | FRAG_TRANS_ELIM |
| 20 | 0x050 | QUAD_FPK_KILLER |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 23 | 0x05C | COMPUTE_TASKS |
| 24 | 0x060 | COMPUTE_WARPS |
| 26 | 0x068 | EXEC_CORE_ACTIVE |
| 28 | 0x070 | EXEC_INSTR_COUNT |
| 29 | 0x074 | EXEC_INSTR_DIVERGED |
| 30 | 0x078 | EXEC_INSTR_STARVING |
| 35 | 0x08C | TEX_MSGI_NUM_QUADS |
| 36 | 0x090 | TEX_DFCH_NUM_PASSES |
| 37 | 0x094 | TEX_DFCH_NUM_PASSES_MISS |
| 38 | 0x098 | TEX_DFCH_NUM_PASSES_MIP_MAP |
| 39 | 0x09C | TEX_TIDX_NUM_SPLIT_MIP_MAP |
| 40 | 0x0A0 | TEX_TFCH_NUM_LINES_FETCHED |
| 41 | 0x0A4 | TEX_TFCH_NUM_LINES_FETCHED_BLOCK_COMPRESSED |
| 42 | 0x0A8 | TEX_TFCH_NUM_OPERATIONS |
| 43 | 0x0AC | TEX_FILT_NUM_OPERATIONS |
| 44 | 0x0B0 | LS_MEM_READ_FULL |
| 45 | 0x0B4 | LS_MEM_READ_SHORT |
| 46 | 0x0B8 | LS_MEM_WRITE_FULL |
| 47 | 0x0BC | LS_MEM_WRITE_SHORT |
| 48 | 0x0C0 | LS_MEM_ATOMIC |
| 49 | 0x0C4 | VARY_INSTR |
| 50 | 0x0C8 | VARY_SLOT_32 |
| 51 | 0x0CC | VARY_SLOT_16 |
| 52 | 0x0D0 | ATTR_INSTR |
| 54 | 0x0D8 | BEATS_RD_FTC |
| 55 | 0x0DC | BEATS_RD_FTC_EXT |
| 56 | 0x0E0 | BEATS_RD_LSC |
| 57 | 0x0E4 | BEATS_RD_LSC_EXT |
| 58 | 0x0E8 | BEATS_RD_TEX |
| 59 | 0x0EC | BEATS_RD_TEX_EXT |
| 60 | 0x0F0 | BEATS_RD_OTHER |
| 61 | 0x0F4 | BEATS_WR_LSC_WB |
| 62 | 0x0F8 | BEATS_WR_TIB |
| 63 | 0x0FC | BEATS_WR_LSC_OTHER |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_REQUESTS |
| 5 | 0x014 | MMU_TABLE_READS_L3 |
| 6 | 0x018 | MMU_TABLE_READS_L2 |
| 7 | 0x01C | MMU_HIT_L3 |
| 8 | 0x020 | MMU_HIT_L2 |
| 16 | 0x040 | L2_RD_MSG_IN |
| 17 | 0x044 | L2_RD_MSG_IN_STALL |
| 18 | 0x048 | L2_WR_MSG_IN |
| 19 | 0x04C | L2_WR_MSG_IN_STALL |
| 20 | 0x050 | L2_SNP_MSG_IN |
| 21 | 0x054 | L2_SNP_MSG_IN_STALL |
| 22 | 0x058 | L2_RD_MSG_OUT |
| 23 | 0x05C | L2_RD_MSG_OUT_STALL |
| 24 | 0x060 | L2_WR_MSG_OUT |
| 25 | 0x064 | L2_ANY_LOOKUP |
| 26 | 0x068 | L2_READ_LOOKUP |
| 27 | 0x06C | L2_WRITE_LOOKUP |
| 28 | 0x070 | L2_EXT_SNOOP_LOOKUP |
| 29 | 0x074 | L2_EXT_READ |
| 30 | 0x078 | L2_EXT_READ_NOSNP |
| 31 | 0x07C | L2_EXT_READ_UNIQUE |
| 32 | 0x080 | L2_EXT_READ_BEATS |
| 33 | 0x084 | L2_EXT_AR_STALL |
| 34 | 0x088 | L2_EXT_AR_CNT_Q1 |
| 35 | 0x08C | L2_EXT_AR_CNT_Q2 |
| 36 | 0x090 | L2_EXT_AR_CNT_Q3 |
| 37 | 0x094 | L2_EXT_RRESP_0_127 |
| 38 | 0x098 | L2_EXT_RRESP_128_191 |
| 39 | 0x09C | L2_EXT_RRESP_192_255 |
| 40 | 0x0A0 | L2_EXT_RRESP_256_319 |
| 41 | 0x0A4 | L2_EXT_RRESP_320_383 |
| 42 | 0x0A8 | L2_EXT_WRITE |
| 43 | 0x0AC | L2_EXT_WRITE_NOSNP_FULL |
| 44 | 0x0B0 | L2_EXT_WRITE_NOSNP_PTL |
| 45 | 0x0B4 | L2_EXT_WRITE_SNP_FULL |
| 46 | 0x0B8 | L2_EXT_WRITE_SNP_PTL |
| 47 | 0x0BC | L2_EXT_WRITE_BEATS |
| 48 | 0x0C0 | L2_EXT_W_STALL |
| 49 | 0x0C4 | L2_EXT_AW_CNT_Q1 |
| 50 | 0x0C8 | L2_EXT_AW_CNT_Q2 |
| 51 | 0x0CC | L2_EXT_AW_CNT_Q3 |
| 52 | 0x0D0 | L2_EXT_SNOOP |
| 53 | 0x0D4 | L2_EXT_SNOOP_STALL |

## Mali-G51 (v7)

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 11 | 0x02C | JS0_WAIT_FLUSH |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 19 | 0x04C | JS1_WAIT_FLUSH |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 27 | 0x06C | JS2_WAIT_FLUSH |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |
| 63 | 0x0FC | CACHE_FLUSH |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TILER_ACTIVE |
| 6 | 0x018 | TRIANGLES |
| 7 | 0x01C | LINES |
| 8 | 0x020 | POINTS |
| 9 | 0x024 | FRONT_FACING |
| 10 | 0x028 | BACK_FACING |
| 11 | 0x02C | PRIM_VISIBLE |
| 12 | 0x030 | PRIM_CULLED |
| 13 | 0x034 | PRIM_CLIPPED |
| 14 | 0x038 | PRIM_SAT_CULLED |
| 17 | 0x044 | BUS_READ |
| 19 | 0x04C | BUS_WRITE |
| 21 | 0x054 | IDVS_POS_SHAD_REQ |
| 22 | 0x058 | IDVS_POS_SHAD_WAIT |
| 23 | 0x05C | IDVS_POS_SHAD_STALL |
| 24 | 0x060 | IDVS_POS_FIFO_FULL |
| 26 | 0x068 | VCACHE_HIT |
| 27 | 0x06C | VCACHE_MISS |
| 34 | 0x088 | IDVS_VBU_HIT |
| 35 | 0x08C | IDVS_VBU_MISS |
| 37 | 0x094 | IDVS_VAR_SHAD_REQ |
| 38 | 0x098 | IDVS_VAR_SHAD_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 6 | 0x018 | FRAG_PRIM_RAST |
| 7 | 0x01C | FRAG_FPK_ACTIVE |
| 9 | 0x024 | FRAG_WARPS |
| 10 | 0x028 | FRAG_PARTIAL_WARPS |
| 11 | 0x02C | FRAG_QUADS_RAST |
| 12 | 0x030 | FRAG_QUADS_EZS_TEST |
| 13 | 0x034 | FRAG_QUADS_EZS_UPDATE |
| 14 | 0x038 | FRAG_QUADS_EZS_KILL |
| 15 | 0x03C | FRAG_LZS_TEST |
| 16 | 0x040 | FRAG_LZS_KILL |
| 18 | 0x048 | FRAG_PTILES |
| 19 | 0x04C | FRAG_TRANS_ELIM |
| 20 | 0x050 | QUAD_FPK_KILLER |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 23 | 0x05C | COMPUTE_TASKS |
| 24 | 0x060 | COMPUTE_WARPS |
| 26 | 0x068 | EXEC_CORE_ACTIVE |
| 28 | 0x070 | EXEC_INSTR_COUNT |
| 29 | 0x074 | EXEC_INSTR_DIVERGED |
| 30 | 0x078 | EXEC_INSTR_STARVING |
| 35 | 0x08C | TEX_MSGI_NUM_QUADS |
| 36 | 0x090 | TEX_DFCH_NUM_PASSES |
| 37 | 0x094 | TEX_DFCH_NUM_PASSES_MISS |
| 38 | 0x098 | TEX_DFCH_NUM_PASSES_MIP_MAP |
| 39 | 0x09C | TEX_TIDX_NUM_SPLIT_MIP_MAP |
| 40 | 0x0A0 | TEX_TFCH_NUM_LINES_FETCHED |
| 41 | 0x0A4 | TEX_TFCH_NUM_LINES_FETCHED_BLOCK_COMPRESSED |
| 42 | 0x0A8 | TEX_TFCH_NUM_OPERATIONS |
| 43 | 0x0AC | TEX_FILT_NUM_OPERATIONS |
| 44 | 0x0B0 | LS_MEM_READ_FULL |
| 45 | 0x0B4 | LS_MEM_READ_SHORT |
| 46 | 0x0B8 | LS_MEM_WRITE_FULL |
| 47 | 0x0BC | LS_MEM_WRITE_SHORT |
| 48 | 0x0C0 | LS_MEM_ATOMIC |
| 49 | 0x0C4 | VARY_INSTR |
| 50 | 0x0C8 | VARY_SLOT_32 |
| 51 | 0x0CC | VARY_SLOT_16 |
| 52 | 0x0D0 | ATTR_INSTR |
| 54 | 0x0D8 | BEATS_RD_FTC |
| 55 | 0x0DC | BEATS_RD_FTC_EXT |
| 56 | 0x0E0 | BEATS_RD_LSC |
| 57 | 0x0E4 | BEATS_RD_LSC_EXT |
| 58 | 0x0E8 | BEATS_RD_TEX |
| 59 | 0x0EC | BEATS_RD_TEX_EXT |
| 60 | 0x0F0 | BEATS_RD_OTHER |
| 61 | 0x0F4 | BEATS_WR_LSC_OTHER |
| 62 | 0x0F8 | BEATS_WR_TIB |
| 63 | 0x0FC | BEATS_WR_LSC_WB |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_REQUESTS |
| 5 | 0x014 | MMU_TABLE_READS_L3 |
| 6 | 0x018 | MMU_TABLE_READS_L2 |
| 7 | 0x01C | MMU_HIT_L3 |
| 8 | 0x020 | MMU_HIT_L2 |
| 16 | 0x040 | L2_RD_MSG_IN |
| 17 | 0x044 | L2_RD_MSG_IN_STALL |
| 18 | 0x048 | L2_WR_MSG_IN |
| 19 | 0x04C | L2_WR_MSG_IN_STALL |
| 20 | 0x050 | L2_SNP_MSG_IN |
| 21 | 0x054 | L2_SNP_MSG_IN_STALL |
| 22 | 0x058 | L2_RD_MSG_OUT |
| 23 | 0x05C | L2_RD_MSG_OUT_STALL |
| 24 | 0x060 | L2_WR_MSG_OUT |
| 25 | 0x064 | L2_ANY_LOOKUP |
| 26 | 0x068 | L2_READ_LOOKUP |
| 27 | 0x06C | L2_WRITE_LOOKUP |
| 28 | 0x070 | L2_EXT_SNOOP_LOOKUP |
| 29 | 0x074 | L2_EXT_READ |
| 30 | 0x078 | L2_EXT_READ_NOSNP |
| 31 | 0x07C | L2_EXT_READ_UNIQUE |
| 32 | 0x080 | L2_EXT_READ_BEATS |
| 33 | 0x084 | L2_EXT_AR_STALL |
| 34 | 0x088 | L2_EXT_AR_CNT_Q1 |
| 35 | 0x08C | L2_EXT_AR_CNT_Q2 |
| 36 | 0x090 | L2_EXT_AR_CNT_Q3 |
| 37 | 0x094 | L2_EXT_RRESP_0_127 |
| 38 | 0x098 | L2_EXT_RRESP_128_191 |
| 39 | 0x09C | L2_EXT_RRESP_192_255 |
| 40 | 0x0A0 | L2_EXT_RRESP_256_319 |
| 41 | 0x0A4 | L2_EXT_RRESP_320_383 |
| 42 | 0x0A8 | L2_EXT_WRITE |
| 43 | 0x0AC | L2_EXT_WRITE_NOSNP_FULL |
| 44 | 0x0B0 | L2_EXT_WRITE_NOSNP_PTL |
| 45 | 0x0B4 | L2_EXT_WRITE_SNP_FULL |
| 46 | 0x0B8 | L2_EXT_WRITE_SNP_PTL |
| 47 | 0x0BC | L2_EXT_WRITE_BEATS |
| 48 | 0x0C0 | L2_EXT_W_STALL |
| 49 | 0x0C4 | L2_EXT_AW_CNT_Q1 |
| 50 | 0x0C8 | L2_EXT_AW_CNT_Q2 |
| 51 | 0x0CC | L2_EXT_AW_CNT_Q3 |
| 52 | 0x0D0 | L2_EXT_SNOOP |
| 53 | 0x0D4 | L2_EXT_SNOOP_STALL |

## Mali-G52 (v7, r0 and r1)

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 11 | 0x02C | JS0_WAIT_FLUSH |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 19 | 0x04C | JS1_WAIT_FLUSH |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 27 | 0x06C | JS2_WAIT_FLUSH |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |
| 63 | 0x0FC | CACHE_FLUSH |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TILER_ACTIVE |
| 6 | 0x018 | TRIANGLES |
| 7 | 0x01C | LINES |
| 8 | 0x020 | POINTS |
| 9 | 0x024 | FRONT_FACING |
| 10 | 0x028 | BACK_FACING |
| 11 | 0x02C | PRIM_VISIBLE |
| 12 | 0x030 | PRIM_CULLED |
| 13 | 0x034 | PRIM_CLIPPED |
| 14 | 0x038 | PRIM_SAT_CULLED |
| 17 | 0x044 | BUS_READ |
| 19 | 0x04C | BUS_WRITE |
| 21 | 0x054 | IDVS_POS_SHAD_REQ |
| 22 | 0x058 | IDVS_POS_SHAD_WAIT |
| 23 | 0x05C | IDVS_POS_SHAD_STALL |
| 24 | 0x060 | IDVS_POS_FIFO_FULL |
| 26 | 0x068 | VCACHE_HIT |
| 27 | 0x06C | VCACHE_MISS |
| 34 | 0x088 | IDVS_VBU_HIT |
| 35 | 0x08C | IDVS_VBU_MISS |
| 37 | 0x094 | IDVS_VAR_SHAD_REQ |
| 38 | 0x098 | IDVS_VAR_SHAD_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 6 | 0x018 | FRAG_PRIM_RAST |
| 7 | 0x01C | FRAG_FPK_ACTIVE |
| 9 | 0x024 | FRAG_WARPS |
| 10 | 0x028 | FRAG_PARTIAL_WARPS |
| 11 | 0x02C | FRAG_QUADS_RAST |
| 12 | 0x030 | FRAG_QUADS_EZS_TEST |
| 13 | 0x034 | FRAG_QUADS_EZS_UPDATE |
| 14 | 0x038 | FRAG_QUADS_EZS_KILL |
| 15 | 0x03C | FRAG_LZS_TEST |
| 16 | 0x040 | FRAG_LZS_KILL |
| 17 | 0x044 | WARP_REG_SIZE_64 |
| 18 | 0x048 | FRAG_PTILES |
| 19 | 0x04C | FRAG_TRANS_ELIM |
| 20 | 0x050 | QUAD_FPK_KILLER |
| 21 | 0x054 | FULL_QUAD_WARPS |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 23 | 0x05C | COMPUTE_TASKS |
| 24 | 0x060 | COMPUTE_WARPS |
| 26 | 0x068 | EXEC_CORE_ACTIVE |
| 28 | 0x070 | EXEC_INSTR_COUNT |
| 29 | 0x074 | EXEC_INSTR_DIVERGED |
| 30 | 0x078 | EXEC_INSTR_STARVING |
| 35 | 0x08C | TEX_MSGI_NUM_QUADS |
| 36 | 0x090 | TEX_DFCH_NUM_PASSES |
| 37 | 0x094 | TEX_DFCH_NUM_PASSES_MISS |
| 38 | 0x098 | TEX_DFCH_NUM_PASSES_MIP_MAP |
| 39 | 0x09C | TEX_TIDX_NUM_SPLIT_MIP_MAP |
| 40 | 0x0A0 | TEX_TFCH_NUM_LINES_FETCHED |
| 41 | 0x0A4 | TEX_TFCH_NUM_LINES_FETCHED_BLOCK_COMPRESSED |
| 42 | 0x0A8 | TEX_TFCH_NUM_OPERATIONS |
| 43 | 0x0AC | TEX_FILT_NUM_OPERATIONS |
| 44 | 0x0B0 | LS_MEM_READ_FULL |
| 45 | 0x0B4 | LS_MEM_READ_SHORT |
| 46 | 0x0B8 | LS_MEM_WRITE_FULL |
| 47 | 0x0BC | LS_MEM_WRITE_SHORT |
| 48 | 0x0C0 | LS_MEM_ATOMIC |
| 49 | 0x0C4 | VARY_INSTR |
| 50 | 0x0C8 | VARY_SLOT_32 |
| 51 | 0x0CC | VARY_SLOT_16 |
| 52 | 0x0D0 | ATTR_INSTR |
| 54 | 0x0D8 | BEATS_RD_FTC |
| 55 | 0x0DC | BEATS_RD_FTC_EXT |
| 56 | 0x0E0 | BEATS_RD_LSC |
| 57 | 0x0E4 | BEATS_RD_LSC_EXT |
| 58 | 0x0E8 | BEATS_RD_TEX |
| 59 | 0x0EC | BEATS_RD_TEX_EXT |
| 60 | 0x0F0 | BEATS_RD_OTHER |
| 61 | 0x0F4 | BEATS_WR_LSC_WB |
| 62 | 0x0F8 | BEATS_WR_TIB |
| 63 | 0x0FC | BEATS_WR_LSC_OTHER |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_REQUESTS |
| 5 | 0x014 | MMU_TABLE_READS_L3 |
| 6 | 0x018 | MMU_TABLE_READS_L2 |
| 7 | 0x01C | MMU_HIT_L3 |
| 8 | 0x020 | MMU_HIT_L2 |
| 16 | 0x040 | L2_RD_MSG_IN |
| 17 | 0x044 | L2_RD_MSG_IN_STALL |
| 18 | 0x048 | L2_WR_MSG_IN |
| 19 | 0x04C | L2_WR_MSG_IN_STALL |
| 20 | 0x050 | L2_SNP_MSG_IN |
| 21 | 0x054 | L2_SNP_MSG_IN_STALL |
| 22 | 0x058 | L2_RD_MSG_OUT |
| 23 | 0x05C | L2_RD_MSG_OUT_STALL |
| 24 | 0x060 | L2_WR_MSG_OUT |
| 25 | 0x064 | L2_ANY_LOOKUP |
| 26 | 0x068 | L2_READ_LOOKUP |
| 27 | 0x06C | L2_WRITE_LOOKUP |
| 28 | 0x070 | L2_EXT_SNOOP_LOOKUP |
| 29 | 0x074 | L2_EXT_READ |
| 30 | 0x078 | L2_EXT_READ_NOSNP |
| 31 | 0x07C | L2_EXT_READ_UNIQUE |
| 32 | 0x080 | L2_EXT_READ_BEATS |
| 33 | 0x084 | L2_EXT_AR_STALL |
| 34 | 0x088 | L2_EXT_AR_CNT_Q1 |
| 35 | 0x08C | L2_EXT_AR_CNT_Q2 |
| 36 | 0x090 | L2_EXT_AR_CNT_Q3 |
| 37 | 0x094 | L2_EXT_RRESP_0_127 |
| 38 | 0x098 | L2_EXT_RRESP_128_191 |
| 39 | 0x09C | L2_EXT_RRESP_192_255 |
| 40 | 0x0A0 | L2_EXT_RRESP_256_319 |
| 41 | 0x0A4 | L2_EXT_RRESP_320_383 |
| 42 | 0x0A8 | L2_EXT_WRITE |
| 43 | 0x0AC | L2_EXT_WRITE_NOSNP_FULL |
| 44 | 0x0B0 | L2_EXT_WRITE_NOSNP_PTL |
| 45 | 0x0B4 | L2_EXT_WRITE_SNP_FULL |
| 46 | 0x0B8 | L2_EXT_WRITE_SNP_PTL |
| 47 | 0x0BC | L2_EXT_WRITE_BEATS |
| 48 | 0x0C0 | L2_EXT_W_STALL |
| 49 | 0x0C4 | L2_EXT_AW_CNT_Q1 |
| 50 | 0x0C8 | L2_EXT_AW_CNT_Q2 |
| 51 | 0x0CC | L2_EXT_AW_CNT_Q3 |
| 52 | 0x0D0 | L2_EXT_SNOOP |
| 53 | 0x0D4 | L2_EXT_SNOOP_STALL |

## Mali-G76 (v7)

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 11 | 0x02C | JS0_WAIT_FLUSH |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 19 | 0x04C | JS1_WAIT_FLUSH |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 27 | 0x06C | JS2_WAIT_FLUSH |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |
| 63 | 0x0FC | CACHE_FLUSH |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TILER_ACTIVE |
| 6 | 0x018 | TRIANGLES |
| 7 | 0x01C | LINES |
| 8 | 0x020 | POINTS |
| 9 | 0x024 | FRONT_FACING |
| 10 | 0x028 | BACK_FACING |
| 11 | 0x02C | PRIM_VISIBLE |
| 12 | 0x030 | PRIM_CULLED |
| 13 | 0x034 | PRIM_CLIPPED |
| 14 | 0x038 | PRIM_SAT_CULLED |
| 17 | 0x044 | BUS_READ |
| 19 | 0x04C | BUS_WRITE |
| 21 | 0x054 | IDVS_POS_SHAD_REQ |
| 22 | 0x058 | IDVS_POS_SHAD_WAIT |
| 23 | 0x05C | IDVS_POS_SHAD_STALL |
| 24 | 0x060 | IDVS_POS_FIFO_FULL |
| 26 | 0x068 | VCACHE_HIT |
| 27 | 0x06C | VCACHE_MISS |
| 34 | 0x088 | IDVS_VBU_HIT |
| 35 | 0x08C | IDVS_VBU_MISS |
| 37 | 0x094 | IDVS_VAR_SHAD_REQ |
| 38 | 0x098 | IDVS_VAR_SHAD_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 6 | 0x018 | FRAG_PRIM_RAST |
| 7 | 0x01C | FRAG_FPK_ACTIVE |
| 9 | 0x024 | FRAG_WARPS |
| 10 | 0x028 | FRAG_PARTIAL_WARPS |
| 11 | 0x02C | FRAG_QUADS_RAST |
| 12 | 0x030 | FRAG_QUADS_EZS_TEST |
| 13 | 0x034 | FRAG_QUADS_EZS_UPDATE |
| 14 | 0x038 | FRAG_QUADS_EZS_KILL |
| 15 | 0x03C | FRAG_LZS_TEST |
| 16 | 0x040 | FRAG_LZS_KILL |
| 17 | 0x044 | WARP_REG_SIZE_64 |
| 18 | 0x048 | FRAG_PTILES |
| 19 | 0x04C | FRAG_TRANS_ELIM |
| 20 | 0x050 | QUAD_FPK_KILLER |
| 21 | 0x054 | FULL_QUAD_WARPS |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 23 | 0x05C | COMPUTE_TASKS |
| 24 | 0x060 | COMPUTE_WARPS |
| 26 | 0x068 | EXEC_CORE_ACTIVE |
| 28 | 0x070 | EXEC_INSTR_COUNT |
| 29 | 0x074 | EXEC_INSTR_DIVERGED |
| 30 | 0x078 | EXEC_INSTR_STARVING |
| 35 | 0x08C | TEX_MSGI_NUM_QUADS |
| 36 | 0x090 | TEX_DFCH_NUM_PASSES |
| 37 | 0x094 | TEX_DFCH_NUM_PASSES_MISS |
| 38 | 0x098 | TEX_DFCH_NUM_PASSES_MIP_MAP |
| 39 | 0x09C | TEX_TIDX_NUM_SPLIT_MIP_MAP |
| 40 | 0x0A0 | TEX_TFCH_NUM_LINES_FETCHED |
| 41 | 0x0A4 | TEX_TFCH_NUM_LINES_FETCHED_BLOCK_COMPRESSED |
| 42 | 0x0A8 | TEX_TFCH_NUM_OPERATIONS |
| 43 | 0x0AC | TEX_FILT_NUM_OPERATIONS |
| 44 | 0x0B0 | LS_MEM_READ_FULL |
| 45 | 0x0B4 | LS_MEM_READ_SHORT |
| 46 | 0x0B8 | LS_MEM_WRITE_FULL |
| 47 | 0x0BC | LS_MEM_WRITE_SHORT |
| 48 | 0x0C0 | LS_MEM_ATOMIC |
| 49 | 0x0C4 | VARY_INSTR |
| 50 | 0x0C8 | VARY_SLOT_32 |
| 51 | 0x0CC | VARY_SLOT_16 |
| 52 | 0x0D0 | ATTR_INSTR |
| 54 | 0x0D8 | BEATS_RD_FTC |
| 55 | 0x0DC | BEATS_RD_FTC_EXT |
| 56 | 0x0E0 | BEATS_RD_LSC |
| 57 | 0x0E4 | BEATS_RD_LSC_EXT |
| 58 | 0x0E8 | BEATS_RD_TEX |
| 59 | 0x0EC | BEATS_RD_TEX_EXT |
| 60 | 0x0F0 | BEATS_RD_OTHER |
| 61 | 0x0F4 | BEATS_WR_LSC_OTHER |
| 62 | 0x0F8 | BEATS_WR_TIB |
| 63 | 0x0FC | BEATS_WR_LSC_WB |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_REQUESTS |
| 5 | 0x014 | MMU_TABLE_READS_L3 |
| 6 | 0x018 | MMU_TABLE_READS_L2 |
| 7 | 0x01C | MMU_HIT_L3 |
| 8 | 0x020 | MMU_HIT_L2 |
| 16 | 0x040 | L2_RD_MSG_IN |
| 17 | 0x044 | L2_RD_MSG_IN_STALL |
| 18 | 0x048 | L2_WR_MSG_IN |
| 19 | 0x04C | L2_WR_MSG_IN_STALL |
| 20 | 0x050 | L2_SNP_MSG_IN |
| 21 | 0x054 | L2_SNP_MSG_IN_STALL |
| 22 | 0x058 | L2_RD_MSG_OUT |
| 23 | 0x05C | L2_RD_MSG_OUT_STALL |
| 24 | 0x060 | L2_WR_MSG_OUT |
| 25 | 0x064 | L2_ANY_LOOKUP |
| 26 | 0x068 | L2_READ_LOOKUP |
| 27 | 0x06C | L2_WRITE_LOOKUP |
| 28 | 0x070 | L2_EXT_SNOOP_LOOKUP |
| 29 | 0x074 | L2_EXT_READ |
| 30 | 0x078 | L2_EXT_READ_NOSNP |
| 31 | 0x07C | L2_EXT_READ_UNIQUE |
| 32 | 0x080 | L2_EXT_READ_BEATS |
| 33 | 0x084 | L2_EXT_AR_STALL |
| 34 | 0x088 | L2_EXT_AR_CNT_Q1 |
| 35 | 0x08C | L2_EXT_AR_CNT_Q2 |
| 36 | 0x090 | L2_EXT_AR_CNT_Q3 |
| 37 | 0x094 | L2_EXT_RRESP_0_127 |
| 38 | 0x098 | L2_EXT_RRESP_128_191 |
| 39 | 0x09C | L2_EXT_RRESP_192_255 |
| 40 | 0x0A0 | L2_EXT_RRESP_256_319 |
| 41 | 0x0A4 | L2_EXT_RRESP_320_383 |
| 42 | 0x0A8 | L2_EXT_WRITE |
| 43 | 0x0AC | L2_EXT_WRITE_NOSNP_FULL |
| 44 | 0x0B0 | L2_EXT_WRITE_NOSNP_PTL |
| 45 | 0x0B4 | L2_EXT_WRITE_SNP_FULL |
| 46 | 0x0B8 | L2_EXT_WRITE_SNP_PTL |
| 47 | 0x0BC | L2_EXT_WRITE_BEATS |
| 48 | 0x0C0 | L2_EXT_W_STALL |
| 49 | 0x0C4 | L2_EXT_AW_CNT_Q1 |
| 50 | 0x0C8 | L2_EXT_AW_CNT_Q2 |
| 51 | 0x0CC | L2_EXT_AW_CNT_Q3 |
| 52 | 0x0D0 | L2_EXT_SNOOP |
| 53 | 0x0D4 | L2_EXT_SNOOP_STALL |
