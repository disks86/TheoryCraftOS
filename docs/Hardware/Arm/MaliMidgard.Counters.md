# Mali Midgard (v4, v5): performance counter layout

Companion of [MaliMidgard.md](MaliMidgard.md) (section 15.4). Generated from the counter database shipped with Mesa
(`mesa/src/panfrost/perf/database/hardwarelayout/Mali-T720.xml`, `Mali-T760.xml`, `Mali-T830.xml`, `Mali-T880.xml`, Mesa
3a97c266). Mesa (`model/pan_model.c`) uses the T720 layout for T720, the T760 layout for T760, the T830 layout for T820 and
T830, and the T880 layout for T860 and T880. It names layouts "T60x" and "T62x" for T600 and T620, but the database has no
file for them, so no counter names are known for those parts (unverified).

Each block is 64 counters of 32 bits (256 bytes). The index is the counter number inside its block; its byte offset inside the
block is 4 * index. Indices that are not listed hold no documented counter. Indices 0 to 3 of every block are not described
by the sources (unverified: on later Mali generations they hold a block header and the enable mask).

Block order in the dump buffer as Mesa reads it: the GPU front-end (job manager) block, the tiler block, one memory-system
block per L2 slice, then one shader-core block per core. The Linux driver sizes the v4 buffer as eight blocks per core group
instead, so the v4 order differs (unverified); see section 15.4 of the main document.

## Mali-T720 layout

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | GPU_ACTIVE |
| 5 | 0x014 | IRQ_ACTIVE |
| 6 | 0x018 | JS0_JOBS |
| 7 | 0x01C | JS0_TASKS |
| 8 | 0x020 | JS0_ACTIVE |
| 9 | 0x024 | JS1_JOBS |
| 10 | 0x028 | JS1_TASKS |
| 11 | 0x02C | JS1_ACTIVE |
| 12 | 0x030 | JS2_JOBS |
| 13 | 0x034 | JS2_TASKS |
| 14 | 0x038 | JS2_ACTIVE |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | L2_EXT_WRITE_BEATS |
| 5 | 0x014 | L2_EXT_READ_BEATS |
| 12 | 0x030 | L2_EXT_AR_STALL |
| 13 | 0x034 | L2_EXT_W_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 7 | 0x01C | FRAG_THREADS |
| 8 | 0x020 | FRAG_DUMMY_THREADS |
| 9 | 0x024 | FRAG_QUADS_RAST |
| 10 | 0x028 | FRAG_QUADS_EZS_TEST |
| 11 | 0x02C | FRAG_QUADS_EZS_KILL |
| 12 | 0x030 | FRAG_THREADS_LZS_TEST |
| 13 | 0x034 | FRAG_THREADS_LZS_KILL |
| 15 | 0x03C | FRAG_PTILES |
| 16 | 0x040 | FRAG_TRANS_ELIM |
| 17 | 0x044 | COMPUTE_ACTIVE |
| 19 | 0x04C | COMPUTE_THREADS |
| 20 | 0x050 | TRIPIPE_ACTIVE |
| 21 | 0x054 | ARITH_WORDS |
| 24 | 0x060 | LS_ISSUES |
| 27 | 0x06C | TEX_WORDS |
| 29 | 0x074 | TEX_ISSUES |
| 30 | 0x078 | LSC_READ_HITS |
| 32 | 0x080 | LSC_WRITE_HITS |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TRIANGLES |
| 7 | 0x01C | POINTS |
| 8 | 0x020 | LINES |
| 9 | 0x024 | FRONT_FACING |
| 10 | 0x028 | BACK_FACING |
| 11 | 0x02C | PRIM_VISIBLE |
| 12 | 0x030 | PRIM_CULLED |
| 13 | 0x034 | PRIM_CLIPPED |
| 22 | 0x058 | TILER_ACTIVE |

## Mali-T760 layout

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_HIT |
| 8 | 0x020 | MMU_TABLE_WALK |
| 9 | 0x024 | MMU_REQUESTS |
| 30 | 0x078 | L2_EXT_WRITE_BEATS |
| 31 | 0x07C | L2_EXT_READ_BEATS |
| 32 | 0x080 | L2_ANY_LOOKUP |
| 33 | 0x084 | L2_READ_LOOKUP |
| 39 | 0x09C | L2_WRITE_LOOKUP |
| 54 | 0x0D8 | L2_EXT_AR_STALL |
| 58 | 0x0E8 | L2_EXT_W_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 11 | 0x02C | FRAG_FPK_ACTIVE |
| 12 | 0x030 | FRAG_THREADS |
| 13 | 0x034 | FRAG_DUMMY_THREADS |
| 14 | 0x038 | FRAG_QUADS_RAST |
| 15 | 0x03C | FRAG_QUADS_EZS_TEST |
| 16 | 0x040 | FRAG_QUADS_EZS_KILL |
| 17 | 0x044 | FRAG_THREADS_LZS_TEST |
| 18 | 0x048 | FRAG_THREADS_LZS_KILL |
| 20 | 0x050 | FRAG_PTILES |
| 21 | 0x054 | FRAG_TRANS_ELIM |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 24 | 0x060 | COMPUTE_THREADS |
| 26 | 0x068 | TRIPIPE_ACTIVE |
| 27 | 0x06C | ARITH_WORDS |
| 32 | 0x080 | LS_ISSUES |
| 38 | 0x098 | TEX_WORDS |
| 42 | 0x0A8 | TEX_ISSUES |
| 48 | 0x0C0 | LSC_READ_HITS |
| 49 | 0x0C4 | LSC_READ_OP |
| 50 | 0x0C8 | LSC_WRITE_HITS |
| 51 | 0x0CC | LSC_WRITE_OP |
| 53 | 0x0D4 | LSC_ATOMIC_OP |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TRIANGLES |
| 7 | 0x01C | POINTS |
| 8 | 0x020 | LINES |
| 9 | 0x024 | VCACHE_HIT |
| 10 | 0x028 | VCACHE_MISS |
| 11 | 0x02C | FRONT_FACING |
| 12 | 0x030 | BACK_FACING |
| 13 | 0x034 | PRIM_VISIBLE |
| 14 | 0x038 | PRIM_CULLED |
| 15 | 0x03C | PRIM_CLIPPED |
| 45 | 0x0B4 | TILER_ACTIVE |

## Mali-T830 layout

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_HIT |
| 8 | 0x020 | MMU_TABLE_WALK |
| 9 | 0x024 | MMU_REQUESTS |
| 30 | 0x078 | L2_EXT_WRITE_BEATS |
| 31 | 0x07C | L2_EXT_READ_BEATS |
| 32 | 0x080 | L2_ANY_LOOKUP |
| 33 | 0x084 | L2_READ_LOOKUP |
| 39 | 0x09C | L2_WRITE_LOOKUP |
| 54 | 0x0D8 | L2_EXT_AR_STALL |
| 58 | 0x0E8 | L2_EXT_W_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 11 | 0x02C | FRAG_FPK_ACTIVE |
| 12 | 0x030 | FRAG_THREADS |
| 13 | 0x034 | FRAG_DUMMY_THREADS |
| 14 | 0x038 | FRAG_QUADS_RAST |
| 15 | 0x03C | FRAG_QUADS_EZS_TEST |
| 16 | 0x040 | FRAG_QUADS_EZS_KILL |
| 17 | 0x044 | FRAG_THREADS_LZS_TEST |
| 18 | 0x048 | FRAG_THREADS_LZS_KILL |
| 20 | 0x050 | FRAG_PTILES |
| 21 | 0x054 | FRAG_TRANS_ELIM |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 24 | 0x060 | COMPUTE_THREADS |
| 26 | 0x068 | TRIPIPE_ACTIVE |
| 27 | 0x06C | ARITH_WORDS |
| 32 | 0x080 | LS_ISSUES |
| 38 | 0x098 | TEX_WORDS |
| 42 | 0x0A8 | TEX_ISSUES |
| 48 | 0x0C0 | LSC_READ_HITS |
| 49 | 0x0C4 | LSC_READ_OP |
| 50 | 0x0C8 | LSC_WRITE_HITS |
| 51 | 0x0CC | LSC_WRITE_OP |
| 53 | 0x0D4 | LSC_ATOMIC_OP |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TRIANGLES |
| 7 | 0x01C | POINTS |
| 8 | 0x020 | LINES |
| 9 | 0x024 | FRONT_FACING |
| 10 | 0x028 | BACK_FACING |
| 11 | 0x02C | PRIM_VISIBLE |
| 12 | 0x030 | PRIM_CULLED |
| 13 | 0x034 | PRIM_CLIPPED |
| 22 | 0x058 | TILER_ACTIVE |

## Mali-T880 layout

### GPU Front-end (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 6 | 0x018 | GPU_ACTIVE |
| 7 | 0x01C | IRQ_ACTIVE |
| 8 | 0x020 | JS0_JOBS |
| 9 | 0x024 | JS0_TASKS |
| 10 | 0x028 | JS0_ACTIVE |
| 12 | 0x030 | JS0_WAIT_READ |
| 13 | 0x034 | JS0_WAIT_ISSUE |
| 14 | 0x038 | JS0_WAIT_DEPEND |
| 15 | 0x03C | JS0_WAIT_FINISH |
| 16 | 0x040 | JS1_JOBS |
| 17 | 0x044 | JS1_TASKS |
| 18 | 0x048 | JS1_ACTIVE |
| 20 | 0x050 | JS1_WAIT_READ |
| 21 | 0x054 | JS1_WAIT_ISSUE |
| 22 | 0x058 | JS1_WAIT_DEPEND |
| 23 | 0x05C | JS1_WAIT_FINISH |
| 24 | 0x060 | JS2_JOBS |
| 25 | 0x064 | JS2_TASKS |
| 26 | 0x068 | JS2_ACTIVE |
| 28 | 0x070 | JS2_WAIT_READ |
| 29 | 0x074 | JS2_WAIT_ISSUE |
| 30 | 0x078 | JS2_WAIT_DEPEND |
| 31 | 0x07C | JS2_WAIT_FINISH |

### Memory System (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | MMU_HIT |
| 8 | 0x020 | MMU_TABLE_WALK |
| 9 | 0x024 | MMU_REQUESTS |
| 30 | 0x078 | L2_EXT_WRITE_BEATS |
| 31 | 0x07C | L2_EXT_READ_BEATS |
| 32 | 0x080 | L2_ANY_LOOKUP |
| 33 | 0x084 | L2_READ_LOOKUP |
| 39 | 0x09C | L2_WRITE_LOOKUP |
| 54 | 0x0D8 | L2_EXT_AR_STALL |
| 58 | 0x0E8 | L2_EXT_W_STALL |

### Shader Core (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | FRAG_ACTIVE |
| 5 | 0x014 | FRAG_PRIMITIVES |
| 11 | 0x02C | FRAG_FPK_ACTIVE |
| 12 | 0x030 | FRAG_THREADS |
| 13 | 0x034 | FRAG_DUMMY_THREADS |
| 14 | 0x038 | FRAG_QUADS_RAST |
| 15 | 0x03C | FRAG_QUADS_EZS_TEST |
| 16 | 0x040 | FRAG_QUADS_EZS_KILL |
| 17 | 0x044 | FRAG_THREADS_LZS_TEST |
| 18 | 0x048 | FRAG_THREADS_LZS_KILL |
| 20 | 0x050 | FRAG_PTILES |
| 21 | 0x054 | FRAG_TRANS_ELIM |
| 22 | 0x058 | COMPUTE_ACTIVE |
| 24 | 0x060 | COMPUTE_THREADS |
| 26 | 0x068 | TRIPIPE_ACTIVE |
| 27 | 0x06C | ARITH_WORDS |
| 32 | 0x080 | LS_ISSUES |
| 38 | 0x098 | TEX_WORDS |
| 42 | 0x0A8 | TEX_ISSUES |
| 48 | 0x0C0 | LSC_READ_HITS |
| 49 | 0x0C4 | LSC_READ_OP |
| 50 | 0x0C8 | LSC_WRITE_HITS |
| 51 | 0x0CC | LSC_WRITE_OP |
| 53 | 0x0D4 | LSC_ATOMIC_OP |

### Tiler (64 counters)

| Index | Byte offset | Counter |
|------:|------------:|---------|
| 4 | 0x010 | TRIANGLES |
| 7 | 0x01C | POINTS |
| 8 | 0x020 | LINES |
| 9 | 0x024 | VCACHE_HIT |
| 10 | 0x028 | VCACHE_MISS |
| 11 | 0x02C | FRONT_FACING |
| 12 | 0x030 | BACK_FACING |
| 13 | 0x034 | PRIM_VISIBLE |
| 14 | 0x038 | PRIM_CULLED |
| 15 | 0x03C | PRIM_CLIPPED |
| 45 | 0x0B4 | TILER_ACTIVE |
