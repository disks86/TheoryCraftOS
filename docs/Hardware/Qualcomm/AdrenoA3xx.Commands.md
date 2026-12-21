# Qualcomm Adreno A3xx: PM4 packets and events

Companion to [AdrenoA3xx.md](AdrenoA3xx.md). The packet encodings themselves are in [AdrenoCommandStream.md](AdrenoCommandStream.md);
this file lists the type-3 opcodes, events and payload layouts that apply to A3xx, generated from the freedreno PM4 database
(adreno_pm4.xml) with every entry whose generation range excludes A3xx removed. Payload dword numbers count from the first dword
after the type-3 header.

## 1. Type-3 opcodes valid on A3xx

Entries without a generation range in the database are listed too; whether the A3xx PFP/PM4 firmware implements each of
them is not confirmed (unverified) except for the packets the main document uses. Two names share 0x4a;
CP_SET_SHADER_BASES is the one tagged for A2xx-A4xx, so it is the A3xx meaning (unverified).

| Opcode | Name |
|---|---|
| 0x10 | CP_NOP |
| 0x11 | CP_RECORD_PFP_TIMESTAMP |
| 0x12 | CP_WAIT_MEM_WRITES |
| 0x13 | CP_WAIT_FOR_ME |
| 0x19 | CP_DRAW_PRED_ENABLE_GLOBAL |
| 0x1a | CP_DRAW_PRED_ENABLE_LOCAL |
| 0x21 | CP_REG_RMW |
| 0x22 | CP_DRAW_INDX |
| 0x23 | CP_VIZ_QUERY |
| 0x24 | CP_DRAW_AUTO |
| 0x25 | CP_SET_STATE |
| 0x26 | CP_WAIT_FOR_IDLE |
| 0x2f | CP_SET_BIN_DATA |
| 0x30 | CP_LOAD_STATE |
| 0x31 | CP_RUN_OPENCL |
| 0x32 | CP_COND_INDIRECT_BUFFER_PFD |
| 0x33 | CP_EXEC_CS |
| 0x34 | CP_DRAW_INDX_BIN |
| 0x35 | CP_DRAW_INDX_2_BIN |
| 0x36 | CP_DRAW_INDX_2 |
| 0x37 | CP_INDIRECT_BUFFER_PFD |
| 0x38 | CP_DRAW_INDX_OFFSET |
| 0x3a | CP_COND_INDIRECT_BUFFER_PFE |
| 0x3b | CP_INVALIDATE_STATE |
| 0x3c | CP_WAIT_REG_MEM |
| 0x3d | CP_MEM_WRITE |
| 0x3e | CP_REG_TO_MEM |
| 0x3f | CP_INDIRECT_BUFFER |
| 0x40 | CP_INTERRUPT |
| 0x42 | CP_MEM_TO_REG |
| 0x44 | CP_COND_EXEC |
| 0x45 | CP_COND_WRITE |
| 0x46 | CP_EVENT_WRITE |
| 0x47 | CP_COND_REG_EXEC |
| 0x48 | CP_ME_INIT |
| 0x4a | CP_REG_TO_SCRATCH |
| 0x4a | CP_SET_SHADER_BASES |
| 0x4b | CP_SET_DRAW_INIT_FLAGS |
| 0x4d | CP_SCRATCH_TO_REG |
| 0x4e | CP_SET_DRAW_PREDICATE |
| 0x4f | CP_MEM_WRITE_CNTR |
| 0x50 | CP_SET_BIN_MASK |
| 0x51 | CP_SET_BIN_SELECT |
| 0x52 | CP_WAIT_REG_EQ |
| 0x53 | CP_WAIT_REG_GTE |
| 0x5c | CP_WAIT_UNTIL_READ |
| 0x5d | CP_WAIT_IB_PFD_COMPLETE |
| 0x5e | CP_CONTEXT_UPDATE |
| 0x5f | CP_SET_PROTECTED_MODE |
| 0x66 | CP_SET_SECURE_MODE |
| 0x6f | CP_BOOTSTRAP_UCODE |
| 0x71 | CP_TEST_TWO_MEMS |
| 0x78 | CP_REG_WR_NO_CTXT |

Two packets the A3xx drivers emit are tagged for other generations in the database:

- CP_SET_CONSTANT (0x2d, tagged A2xx): dword 0 bits 19:16 = 4 selects a register write, bits 15:0 = register offset minus 0x2000
  (so only registers from 0x2000 up). Without bit 31 the following dwords are written to consecutive registers. With bit 31 set the
  payload is [register offset of a source register, value] and the hardware writes value + contents of the source register (used
  with CP_SCRATCH_REG4 as a base address for query results).
- CP_INDIRECT_BUFFER_PFE (0x3f, tagged A5xx) is the same opcode as CP_INDIRECT_BUFFER; Mesa uses it for IB1/IB2 calls on A3xx,
  the kernel uses CP_INDIRECT_BUFFER_PFD (0x37). Payload: [32-bit IB address, size in dwords].

## 2. Events (CP_EVENT_WRITE EVENT field, vgt_event_type) valid on A3xx

| Value | Name |
|---|---|
| 0x00 | VS_DEALLOC |
| 0x01 | PS_DEALLOC |
| 0x02 | VS_DONE_TS |
| 0x03 | PS_DONE_TS |
| 0x04 | CACHE_FLUSH_TS |
| 0x05 | CONTEXT_DONE |
| 0x06 | CACHE_FLUSH |
| 0x07 | HLSQ_FLUSH |
| 0x0d | RST_PIX_CNT |
| 0x0e | RST_VTX_CNT |
| 0x0f | TILE_FLUSH |
| 0x10 | STAT_EVENT |
| 0x14 | CACHE_FLUSH_AND_INV_TS_EVENT |
| 0x15 | ZPASS_DONE |
| 0x16 | RB_DONE_TS |
| 0x17 | PERFCOUNTER_START |
| 0x18 | PERFCOUNTER_STOP |
| 0x1b | VS_FETCH_DONE |
| 0x1c | FACENESS_FLUSH |

## 3. Draw initiator enums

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

### pc_di_face_cull_sel

| Value | Name |
|---|---|
| 0 (0x0) | DI_FACE_CULL_NONE |
| 1 (0x1) | DI_FACE_CULL_FETCH |
| 2 (0x2) | DI_FACE_BACKFACE_CULL |
| 3 (0x3) | DI_FACE_FRONTFACE_CULL |

### pc_di_index_size

| Value | Name |
|---|---|
| 0 (0x0) | INDEX_SIZE_IGN |
| 0 (0x0) | INDEX_SIZE_16_BIT |
| 1 (0x1) | INDEX_SIZE_32_BIT |
| 2 (0x2) | INDEX_SIZE_8_BIT |

### pc_di_vis_cull_mode

| Value | Name |
|---|---|
| 0 (0x0) | IGNORE_VISIBILITY |
| 1 (0x1) | USE_VISIBILITY |

### adreno_pm4_packet_type

| Value | Name |
|---|---|
| 0 (0x0) | CP_TYPE0_PKT |
| 1073741824 (0x40000000) | CP_TYPE1_PKT |
| 2147483648 (0x80000000) | CP_TYPE2_PKT |
| 3221225472 (0xc0000000) | CP_TYPE3_PKT |
| 1073741824 (0x40000000) | CP_TYPE4_PKT |
| 1879048192 (0x70000000) | CP_TYPE7_PKT |

## 4. Packet payload layouts

### CP_LOAD_STATE

Payload is 2 dwords, followed by the state itself when STATE_SRC is SS_DIRECT. A3xx uses STATE_SRC 0 (direct) and 4 (indirect,
EXT_SRC_ADDR is a 32-bit GPU address). NUM_UNIT and DST_OFF count units whose size depends on the block and type: shader constants
(SB_VERT_SHADER/SB_FRAG_SHADER, ST_CONSTANTS) 2 dwords; shader code (same blocks, ST_SHADER) 8 dwords (4 instructions); samplers
(SB_VERT_TEX/SB_FRAG_TEX, ST_SHADER) 2 dwords; texture descriptors (same blocks, ST_CONSTANTS) 4 dwords; mip addresses
(SB_VERT_MIPADDR/SB_FRAG_MIPADDR) 1 dword. See the main document, section 11.

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 31:22 | NUM_UNIT | uint |  |
| 0 | 0 | 21:19 | STATE_BLOCK | adreno_state_block |  |
| 0 | 0 | 18:16 | STATE_SRC | adreno_state_src |  |
| 0 | 0 | 15:0 | DST_OFF | uint |  |
| 1 | 1 | 31:2 | EXT_SRC_ADDR |  | value >> 2 |
| 1 | 1 | 1:0 | STATE_TYPE | adreno_state_type |  |

### adreno_state_block

| Value | Name |
|---|---|
| 0 (0x0) | SB_VERT_TEX |
| 1 (0x1) | SB_VERT_MIPADDR |
| 2 (0x2) | SB_FRAG_TEX |
| 3 (0x3) | SB_FRAG_MIPADDR |
| 4 (0x4) | SB_VERT_SHADER |
| 5 (0x5) | SB_GEOM_SHADER |
| 6 (0x6) | SB_FRAG_SHADER |
| 7 (0x7) | SB_COMPUTE_SHADER |

### adreno_state_type

| Value | Name |
|---|---|
| 0 (0x0) | ST_SHADER |
| 1 (0x1) | ST_CONSTANTS |

### adreno_state_src

| Value | Name |
|---|---|
| 0 (0x0) | SS_DIRECT |
| 2 (0x2) | SS_INVALID_ALL_IC |
| 3 (0x3) | SS_INVALID_PART_IC |
| 4 (0x4) | SS_INDIRECT |
| 5 (0x5) | SS_INDIRECT_TCM |
| 6 (0x6) | SS_INDIRECT_STM |

### CP_DRAW_INDX

Dwords 3 and 4 are present only when SOURCE_SELECT is DI_SRC_SEL_DMA: the 32-bit GPU address of the index buffer and its size in bytes.
The A3xx 2-bit index size is split: bit 11 holds bit 0 of the size code and bit 13 (SMALL_INDEX) holds bit 1 (16-bit = 0, 32-bit = 1,
8-bit = 2).

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 31:0 | VIZ_QUERY |  |  |
| 1 | 1 | 31:24 | NUM_INSTANCES | uint | instance count - 1 |
| 1 | 1 | 14 | PRE_DRAW_INITIATOR_ENABLE | boolean |  |
| 1 | 1 | 13 | SMALL_INDEX | boolean |  |
| 1 | 1 | 12 | NOT_EOP | boolean |  |
| 1 | 1 | 11 | INDEX_SIZE | pc_di_index_size |  |
| 1 | 1 | 10:9 | VIS_CULL | pc_di_vis_cull_mode |  |
| 1 | 1 | 7:6 | SOURCE_SELECT | pc_di_src_sel |  |
| 1 | 1 | 5:0 | PRIM_TYPE | pc_di_primtype |  |
| 2 | 2 | 31:0 | NUM_INDICES | uint |  |
| 3 | 3 | 31:0 | INDX_BASE |  |  |
| 4 | 4 | 31:0 | INDX_SIZE |  |  |

### CP_DRAW_INDX_2

The indices follow the 3 dwords inline in the packet, packed at the size INDEX_SIZE selects (with DI_SRC_SEL_IMMEDIATE and 32-bit indices,
one index per dword).

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 31:0 | VIZ_QUERY |  |  |
| 1 | 1 | 31:24 | NUM_INSTANCES | uint | instance count - 1 |
| 1 | 1 | 14 | PRE_DRAW_INITIATOR_ENABLE | boolean |  |
| 1 | 1 | 13 | SMALL_INDEX | boolean |  |
| 1 | 1 | 12 | NOT_EOP | boolean |  |
| 1 | 1 | 11 | INDEX_SIZE | pc_di_index_size |  |
| 1 | 1 | 10:9 | VIS_CULL | pc_di_vis_cull_mode |  |
| 1 | 1 | 7:6 | SOURCE_SELECT | pc_di_src_sel |  |
| 1 | 1 | 5:0 | PRIM_TYPE | pc_di_primtype |  |
| 2 | 2 | 31:0 | NUM_INDICES | uint |  |

### CP_SET_BIN

Dword 0 is written as 0. X1/Y1 and X2/Y2 are the inclusive pixel corners of the bin.

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 31:0 | |  |  |
| 1 | 1 | 31:16 | Y1 | uint |  |
| 1 | 1 | 15:0 | X1 | uint |  |
| 2 | 2 | 31:16 | Y2 | uint |  |
| 2 | 2 | 15:0 | X2 | uint |  |

### CP_SET_BIN_DATA

Both dwords are 32-bit GPU addresses: the VSC pipe data buffer of the pipe that holds this bin and the address of that pipe's 32-bit size
word in the VSC size buffer.

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 31:0 | BIN_DATA_ADDR | hex |  |
| 1 | 1 | 31:0 | BIN_SIZE_ADDRESS |  |  |

### CP_REG_RMW

The new register value is ((old AND dword 1) rotated left by ROTATE) OR dword 2 (or plus dword 2 with SRC1_ADD). The A3xx drivers only
use the plain form: dword 0 = register offset (no flag bits), dword 1 = AND mask, dword 2 = OR value (e.g. RBBM_CLOCK_CTL, 0xfffcffff, 0
on A320). Whether the A3xx microcode honours the flag bits (SRCn_IS_REG, SRC1_ADD, ROTATE) is unverified.

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 31 | SRC0_IS_REG | boolean |  |
| 0 | 0 | 30 | SRC1_IS_REG | boolean |  |
| 0 | 0 | 29 | SRC1_ADD | boolean |  |
| 0 | 0 | 28:24 | ROTATE | uint |  |
| 0 | 0 | 17:0 | DST_REG | hex |  |
| 1 | 1 | 31:0 | SRC0 | uint |  |
| 2 | 2 | 31:0 | SRC1 | uint |  |

### CP_REG_TO_MEM

On A3xx DEST is a single 32-bit dword (the 64-bit form belongs to A5xx and later).

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 31 | ACCUMULATE | boolean |  |
| 0 | 0 | 30 | IS_64B | boolean |  |
| 0 | 0 | 29:18 | CNT | uint |  |
| 0 | 0 | 17:0 | REG | hex |  |
| 1 | DEST | 31:0 | | address |  |

### CP_MEM_TO_REG

SRC is a 32-bit GPU address on A3xx.

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 31 | WAIT_CACHE_FLUSH | boolean |  |
| 0 | 0 | 30 | SHIFT_BY_2 | boolean |  |
| 0 | 0 | 29:19 | CNT | uint |  |
| 0 | 0 | 18 | ONE_REG_WR | boolean |  |
| 0 | 0 | 17:0 | REG | hex |  |
| 1 | SRC | 31:0 | | address |  |

### CP_MEM_WRITE

Dword 0 is the 32-bit destination address, followed by the dwords to write.

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | ADDR | 31:0 | | address |  |

### CP_COND_WRITE

All addresses are 32-bit on A3xx.

| Dword | Name | Bits | Field | Type | Notes |
|---|---|---|---|---|---|
| 0 | 0 | 8 | WRITE_MEMORY | boolean |  |
| 0 | 0 | 4 | POLL_MEMORY | boolean |  |
| 0 | 0 | 2:0 | FUNCTION | cp_cond_function |  |
| 1 | 1 | 31:0 | POLL_ADDR | hex |  |
| 2 | 2 | 31:0 | REF |  |  |
| 3 | 3 | 31:0 | MASK |  |  |
| 4 | 4 | 31:0 | WRITE_ADDR | hex |  |
| 5 | 5 | 31:0 | WRITE_DATA |  |  |

### CP_EVENT_WRITE

The database shows the A4xx+ form. On A3xx the packet is either 1 dword (event only) or 3 dwords: [event and flags, 32-bit address, 32-bit
value]. With CACHE_FLUSH_TS the value is written to the address after the caches flush, and IRQ (bit 31) raises RBBM_INT_0 bit
CACHE_FLUSH_TS (20). Dword 3 does not exist on A3xx.

A3xx layout (the A3xx drivers only use this form; TIMESTAMP, bit 30, is defined by the database but not used on A3xx, unverified):

| Dword | Bits | Field | Meaning |
|---|---|---|---|
| 0 | 31 | IRQ | Raise the event's interrupt when done (CACHE_FLUSH_TS: RBBM_INT_0 bit 20) |
| 0 | 30 | TIMESTAMP | Database only, unused on A3xx (unverified) |
| 0 | 7:0 | EVENT | vgt_event_type (section 2) |
| 1 | 31:0 | ADDR | 32-bit GPU address to write (timestamp events only) |
| 2 | 31:0 | DATA | 32-bit value written to ADDR |

## 5. Enums referenced by the payloads

### cp_cond_function

| Value | Name |
|---|---|
| 0 (0x0) | WRITE_ALWAYS |
| 1 (0x1) | WRITE_LT |
| 2 (0x2) | WRITE_LE |
| 3 (0x3) | WRITE_EQ |
| 4 (0x4) | WRITE_NE |
| 5 (0x5) | WRITE_GE |
| 6 (0x6) | WRITE_GT |
