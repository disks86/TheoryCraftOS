# Mali Valhall (v9, job manager): performance counter layout

Companion of [MaliValhallJm.md](MaliValhallJm.md). Generated from the counter database shipped with Mesa
(`mesa/src/panfrost/perf/database/hardwarelayout/Mali-G77.xml` and `Mali-G78.xml`, Mesa 3a97c266). Mesa uses the G77 layout
for Mali-G57 and the G78 layout for Mali-G68 (`model/pan_model.c`).

Each block in the dump buffer is 64 counters of 32 bits (256 bytes). The index below is the counter number inside its
block, so its byte offset inside the block is 4 * index. Indices that are not listed hold no documented counter (the low
indices of each block are not described by the sources). Block order in the buffer written by a PERFCNT_SAMPLE
command: the GPU front-end (job manager) block, the tiler block, one memory-system block per L2 slice, then one block per
shader core bit position 0..fls(SHADER_PRESENT)-1, including holes for absent cores.

## Mali-G77 layout

### GPU Front-end (bank 0, 64 counters)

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

### Memory System (bank 0, 64 counters)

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

### Shader Core (bank 0, 64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES_OUT |
| 6 | 0x018 | FRAG_PRIM_RAST |
| 7 | 0x01C | FRAG_FPK_ACTIVE |
| 9 | 0x024 | FRAG_WARPS |
| 10 | 0x028 | FRAG_PARTIAL_QUADS_RAST |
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
| 27 | 0x06C | EXEC_INSTR_FMA |
| 28 | 0x070 | EXEC_INSTR_CVT |
| 29 | 0x074 | EXEC_INSTR_SFU |
| 31 | 0x07C | EXEC_INSTR_DIVERGED |
| 32 | 0x080 | EXEC_ICACHE_MISS |
| 33 | 0x084 | EXEC_STARVE_ARITH |
| 34 | 0x088 | CALL_BLEND_SHADER |
| 35 | 0x08C | TEX_MSGI_NUM_FLITS |
| 36 | 0x090 | TEX_DFCH_CLK_STALLED |
| 37 | 0x094 | TEX_TFCH_CLK_STALLED |
| 38 | 0x098 | TEX_TFCH_STARVED_PENDING_DATA_FETCH |
| 39 | 0x09C | TEX_FILT_NUM_OPERATIONS |
| 40 | 0x0A0 | TEX_FILT_NUM_FXR_OPERATIONS |
| 41 | 0x0A4 | TEX_FILT_NUM_FST_OPERATIONS |
| 42 | 0x0A8 | TEX_MSGO_NUM_MSG |
| 43 | 0x0AC | TEX_MSGO_NUM_FLITS |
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

### Tiler (bank 0, 64 counters)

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
| 18 | 0x048 | BUS_WRITE_UTLB0 |
| 19 | 0x04C | BUS_WRITE_UTLB1 |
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

## Mali-G78 layout

### GPU Front-end (bank 0, 64 counters)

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

### Memory System (bank 0, 64 counters)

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

### Shader Core (bank 0, 64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES_OUT |
| 6 | 0x018 | FRAG_PRIM_RAST |
| 7 | 0x01C | FRAG_FPK_ACTIVE |
| 9 | 0x024 | FRAG_WARPS |
| 10 | 0x028 | FRAG_PARTIAL_QUADS_RAST |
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
| 27 | 0x06C | EXEC_INSTR_FMA |
| 28 | 0x070 | EXEC_INSTR_CVT |
| 29 | 0x074 | EXEC_INSTR_SFU |
| 31 | 0x07C | EXEC_INSTR_DIVERGED |
| 32 | 0x080 | EXEC_ICACHE_MISS |
| 33 | 0x084 | EXEC_STARVE_ARITH |
| 34 | 0x088 | CALL_BLEND_SHADER |
| 35 | 0x08C | TEX_MSGI_NUM_FLITS |
| 36 | 0x090 | TEX_DFCH_CLK_STALLED |
| 37 | 0x094 | TEX_TFCH_CLK_STALLED |
| 38 | 0x098 | TEX_TFCH_STARVED_PENDING_DATA_FETCH |
| 39 | 0x09C | TEX_FILT_NUM_OPERATIONS |
| 40 | 0x0A0 | TEX_FILT_NUM_FXR_OPERATIONS |
| 41 | 0x0A4 | TEX_FILT_NUM_FST_OPERATIONS |
| 42 | 0x0A8 | TEX_MSGO_NUM_MSG |
| 43 | 0x0AC | TEX_MSGO_NUM_FLITS |
| 44 | 0x0B0 | LS_MEM_READ_FULL |
| 45 | 0x0B4 | LS_MEM_READ_SHORT |
| 46 | 0x0B8 | LS_MEM_WRITE_FULL |
| 47 | 0x0BC | LS_MEM_WRITE_SHORT |
| 48 | 0x0C0 | LS_MEM_ATOMIC |
| 49 | 0x0C4 | VARY_INSTR |
| 50 | 0x0C8 | VARY_SLOT_32 |
| 51 | 0x0CC | VARY_SLOT_16 |
| 52 | 0x0D0 | ATTR_INSTR |
| 53 | 0x0D4 | SHADER_CORE_ACTIVE |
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

### Tiler (bank 0, 64 counters)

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
| 18 | 0x048 | BUS_WRITE_UTLB0 |
| 19 | 0x04C | BUS_WRITE_UTLB1 |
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

