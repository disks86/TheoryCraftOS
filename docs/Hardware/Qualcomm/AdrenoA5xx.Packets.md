# Qualcomm Adreno A5xx: PM4 opcodes, events and packet payloads

Companion of [AdrenoA5xx.md](AdrenoA5xx.md). Generated from the freedreno PM4 database, keeping the entries valid on
A5xx. The packet header formats (type 4 register writes, type 7 opcodes) and the general command-stream rules are in
[AdrenoCommandStream.md](AdrenoCommandStream.md) and summarised in the main document.

## Type 7 opcodes valid on A5xx

Opcodes the database marks for other generations only are left out. Opcodes without a generation mark are listed;
whether every one of them is implemented by the A5xx PFP/ME microcode is unverified unless the main document says so.

| Opcode | Name |
|---|---|
| 0x04 | PKT4 |
| 0x10 | CP_NOP |
| 0x11 | CP_RECORD_PFP_TIMESTAMP |
| 0x12 | CP_WAIT_MEM_WRITES |
| 0x13 | CP_WAIT_FOR_ME |
| 0x18 | CP_SET_DRAW_STATE_ENABLE_MASK |
| 0x19 | CP_DRAW_PRED_ENABLE_GLOBAL |
| 0x1a | CP_DRAW_PRED_ENABLE_LOCAL |
| 0x1c | CP_PREEMPT_ENABLE |
| 0x1c | CP_YIELD_ENABLE |
| 0x1d | CP_SKIP_IB2_ENABLE_GLOBAL |
| 0x1e | CP_PREEMPT_TOKEN |
| 0x21 | CP_REG_RMW |
| 0x22 | CP_DRAW_INDX |
| 0x23 | CP_SKIP_IB2_ENABLE_LOCAL |
| 0x24 | CP_DRAW_AUTO |
| 0x25 | CP_SET_STATE |
| 0x26 | CP_WAIT_FOR_IDLE |
| 0x28 | CP_DRAW_INDIRECT |
| 0x29 | CP_DRAW_INDX_INDIRECT |
| 0x2c | CP_BLIT |
| 0x2f | CP_SET_BIN_DATA5 |
| 0x30 | CP_LOAD_STATE4 |
| 0x31 | CP_RUN_OPENCL |
| 0x33 | CP_EXEC_CS |
| 0x35 | CP_SET_SUBDRAW_SIZE |
| 0x37 | CP_INDIRECT_BUFFER_PFD |
| 0x38 | CP_DRAW_INDX_OFFSET |
| 0x39 | CP_REG_TEST |
| 0x3a | CP_COND_INDIRECT_BUFFER_PFE |
| 0x3b | CP_INVALIDATE_STATE |
| 0x3c | CP_WAIT_REG_MEM |
| 0x3d | CP_MEM_WRITE |
| 0x3e | CP_REG_TO_MEM |
| 0x3f | CP_INDIRECT_BUFFER |
| 0x3f | CP_INDIRECT_BUFFER_PFE |
| 0x40 | CP_INTERRUPT |
| 0x41 | CP_EXEC_CS_INDIRECT |
| 0x42 | CP_MEM_TO_REG |
| 0x43 | CP_SET_DRAW_STATE |
| 0x44 | CP_COND_EXEC |
| 0x45 | CP_COND_WRITE5 |
| 0x46 | CP_EVENT_WRITE |
| 0x47 | CP_COND_REG_EXEC |
| 0x48 | CP_ME_INIT |
| 0x4a | CP_REG_TO_SCRATCH |
| 0x4b | CP_SET_DRAW_INIT_FLAGS |
| 0x4d | CP_SCRATCH_TO_REG |
| 0x4e | CP_SET_DRAW_PREDICATE |
| 0x4f | CP_MEM_WRITE_CNTR |
| 0x50 | CP_PERFCOUNTER_ACTION |
| 0x52 | CP_WAIT_REG_EQ |
| 0x53 | CP_SMMU_TABLE_UPDATE |
| 0x57 | CP_INDIRECT_BUFFER_CHAIN |
| 0x5c | CP_CONTEXT_REG_BUNCH |
| 0x5e | CP_CONTEXT_UPDATE |
| 0x5f | CP_SET_PROTECTED_MODE |
| 0x62 | CP_WHERE_AM_I |
| 0x64 | CP_SET_VISIBILITY_OVERRIDE |
| 0x66 | CP_SET_SECURE_MODE |
| 0x69 | CP_PREEMPT_ENABLE_GLOBAL |
| 0x6a | CP_PREEMPT_ENABLE_LOCAL |
| 0x6b | CP_CONTEXT_SWITCH_YIELD |
| 0x6c | CP_SET_RENDER_MODE |
| 0x6e | CP_COMPUTE_CHECKPOINT |
| 0x6f | CP_BOOTSTRAP_UCODE |
| 0x71 | CP_TEST_TWO_MEMS |
| 0x73 | CP_MEM_TO_MEM |
| 0x78 | CP_REG_WR_NO_CTXT |

## Events (CP_EVENT_WRITE EVENT field, vgt_event_type)

| Value | Name |
|---|---|
| 0x00 | VS_DEALLOC |
| 0x01 | PS_DEALLOC |
| 0x02 | VS_DONE_TS |
| 0x03 | PS_DONE_TS |
| 0x04 | CACHE_FLUSH_TS |
| 0x05 | CONTEXT_DONE |
| 0x08 | WT_DONE_TS |
| 0x09 | WRITE_PRIMITIVE_COUNTS |
| 0x0b | START_PRIMITIVE_CTRS |
| 0x0c | STOP_PRIMITIVE_CTRS |
| 0x0d | START_FRAGMENT_CTRS |
| 0x0e | STOP_FRAGMENT_CTRS |
| 0x0f | START_COMPUTE_CTRS |
| 0x10 | STOP_COMPUTE_CTRS |
| 0x11 | FLUSH_SO_0 |
| 0x12 | FLUSH_SO_1 |
| 0x13 | FLUSH_SO_2 |
| 0x14 | FLUSH_SO_3 |
| 0x15 | ZPASS_DONE |
| 0x16 | RB_DONE_TS |
| 0x18 | PC_CCU_INVALIDATE_DEPTH |
| 0x19 | PC_CCU_INVALIDATE_COLOR |
| 0x1b | VS_FETCH_DONE |
| 0x1c | PC_CCU_FLUSH_DEPTH_TS |
| 0x1d | PC_CCU_FLUSH_COLOR_TS |
| 0x1e | CCU_RESOLVE |
| 0x25 | LRZ_CLEAR |
| 0x26 | LRZ_FLUSH_INVALIDATE |
| 0x27 | BLIT_OP_FILL_2D |
| 0x28 | BLIT_OP_COPY_2D |
| 0x2a | BLIT_OP_SCALE_2D |
| 0x2b | CONTEXT_DONE_2D |
| 0x2c | VSC_BINNING_START |
| 0x2d | VSC_BINNING_END |

## Packet payload layouts

Dword *n* is the *n*-th dword after the packet header. Fields refer to the enums below or in
[AdrenoA5xx.Enums.md](AdrenoA5xx.Enums.md).

### CP_LOAD_STATE4

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | NUM_UNIT [31:22] (uint)<br>STATE_BLOCK [21:18] (a4xx_state_block)<br>STATE_SRC [17:16] (a4xx_state_src)<br>DST_OFF [13:0] (uint) |
| 1 | 1 | 32 | EXT_SRC_ADDR [31:2] (value >> 2)<br>STATE_TYPE [1:0] (a4xx_state_type) |
| 2 | 2 | 32 | EXT_SRC_ADDR_HI [31:0] |

### CP_DRAW_INDX

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | VIZ_QUERY [31:0] |
| 1 | 1 | 32 | NUM_INSTANCES [31:24] (uint)<br>PRE_DRAW_INITIATOR_ENABLE [14]<br>SMALL_INDEX [13]<br>NOT_EOP [12]<br>INDEX_SIZE [11] (pc_di_index_size)<br>VIS_CULL [10:9] (pc_di_vis_cull_mode)<br>SOURCE_SELECT [7:6] (pc_di_src_sel)<br>PRIM_TYPE [5:0] (pc_di_primtype) |
| 2 | 2 | 32 | NUM_INDICES [31:0] (uint) |
| 3 | 3 | 32 | INDX_BASE [31:0] |
| 4 | 4 | 32 | INDX_SIZE [31:0] |

### CP_DRAW_INDX_2

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | VIZ_QUERY [31:0] |
| 1 | 1 | 32 | NUM_INSTANCES [31:24] (uint)<br>PRE_DRAW_INITIATOR_ENABLE [14]<br>SMALL_INDEX [13]<br>NOT_EOP [12]<br>INDEX_SIZE [11] (pc_di_index_size)<br>VIS_CULL [10:9] (pc_di_vis_cull_mode)<br>SOURCE_SELECT [7:6] (pc_di_src_sel)<br>PRIM_TYPE [5:0] (pc_di_primtype) |
| 2 | 2 | 32 | NUM_INDICES [31:0] (uint) |

### CP_DRAW_INDX_OFFSET

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | TESS_ENABLE [17]<br>GS_ENABLE [16]<br>PATCH_TYPE [13:12] (a6xx_patch_type)<br>INDEX_SIZE [11:10] (a4xx_index_size)<br>VIS_CULL [9:8] (pc_di_vis_cull_mode)<br>SOURCE_SELECT [7:6] (pc_di_src_sel)<br>PRIM_TYPE [5:0] (pc_di_primtype) |
| 1 | 1 | 32 | NUM_INSTANCES [31:0] (uint) |
| 2 | 2 | 32 | NUM_INDICES [31:0] (uint) |
| 3 | 3 | 32 | FIRST_INDX [31:0] |
| 4 | 4 | 32 | INDX_BASE [31:0] (address) |
| 4 | INDX_BASE | 64 | address |
| 5 | 5 | 32 | INDX_SIZE [31:0] (uint) |
| 6 | 6 | 32 | MAX_INDICES [31:0] |

### CP_DRAW_INDIRECT

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | TESS_ENABLE [17]<br>GS_ENABLE [16]<br>PATCH_TYPE [13:12] (a6xx_patch_type)<br>INDEX_SIZE [11:10] (a4xx_index_size)<br>VIS_CULL [9:8] (pc_di_vis_cull_mode)<br>SOURCE_SELECT [7:6] (pc_di_src_sel)<br>PRIM_TYPE [5:0] (pc_di_primtype) |
| 1 | 1 | 32 | INDIRECT_LO [31:0] |
| 1 | INDIRECT | 64 | address |
| 2 | 2 | 32 | INDIRECT_HI [31:0] |

### CP_DRAW_INDX_INDIRECT

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | TESS_ENABLE [17]<br>GS_ENABLE [16]<br>PATCH_TYPE [13:12] (a6xx_patch_type)<br>INDEX_SIZE [11:10] (a4xx_index_size)<br>VIS_CULL [9:8] (pc_di_vis_cull_mode)<br>SOURCE_SELECT [7:6] (pc_di_src_sel)<br>PRIM_TYPE [5:0] (pc_di_primtype) |
| 1 | 1 | 32 | INDX_BASE_LO [31:0] |
| 1 | INDX_BASE | 64 | address |
| 2 | 2 | 32 | INDX_BASE_HI [31:0] |
| 3 | 3 | 32 | MAX_INDICES [31:0] (uint) |
| 4 | 4 | 32 | INDIRECT_LO [31:0] |
| 4 | INDIRECT | 64 | address |
| 5 | 5 | 32 | INDIRECT_HI [31:0] |

### CP_DRAW_AUTO

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | TESS_ENABLE [17]<br>GS_ENABLE [16]<br>PATCH_TYPE [13:12] (a6xx_patch_type)<br>INDEX_SIZE [11:10] (a4xx_index_size)<br>VIS_CULL [9:8] (pc_di_vis_cull_mode)<br>SOURCE_SELECT [7:6] (pc_di_src_sel)<br>PRIM_TYPE [5:0] (pc_di_primtype) |
| 1 | 1 | 32 | NUM_INSTANCES [31:0] (uint) |
| 2 | NUM_VERTICES_BASE | 64 | address |
| 4 | 4 | 32 | NUM_VERTICES_OFFSET [31:0] (uint) |
| 5 | 5 | 32 | STRIDE [10:0] (uint) |

### CP_DRAW_PRED_ENABLE_GLOBAL

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | ENABLE [0] |

### CP_DRAW_PRED_ENABLE_LOCAL

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | ENABLE [0] |

### CP_SET_DRAW_PREDICATE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | TEST [8] (cp_draw_pred_test)<br>SRC [7:4] (cp_set_draw_predicate_src) |
| 1 | MEM_ADDR | 64 | address |

### CP_SET_DRAW_STATE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | GROUP[n].0 | 32 | GROUP_ID [29:24] (uint)<br>LOAD_IMMED [19]<br>DISABLE_ALL_GROUPS [18]<br>DISABLE [17]<br>DIRTY [16]<br>COUNT [15:0] (uint) |
| 1 | GROUP[n].1 | 32 | ADDR_LO [31:0] (hex) |
| 1 | GROUP[n].ADDR | 64 | address |
| 2 | GROUP[n].2 | 32 | ADDR_HI [31:0] (hex) |

### CP_SET_DRAW_STATE_ENABLE_MASK

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | MASK [31:0] (hex) |

### CP_SET_BIN

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | 1 | 32 | Y1 [31:16] (uint)<br>X1 [15:0] (uint) |
| 2 | 2 | 32 | Y2 [31:16] (uint)<br>X2 [15:0] (uint) |

### CP_SET_BIN_DATA

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | BIN_DATA_ADDR [31:0] (hex) |
| 1 | 1 | 32 | BIN_SIZE_ADDRESS [31:0] |

### CP_SET_BIN_DATA5

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | VSC_N [26:22] (uint)<br>VSC_SIZE [21:16] (uint)<br>VSC_MASK [15:0] (hex) |
| 1 | BIN_DATA_ADDR | 64 | address |
| 3 | BIN_SIZE_ADDR | 64 | address |
| 5 | BIN_PRIM_STRM | 64 | address |
| 7 | 7 | 64 |  |
| 9 | 9 | 64 |  |

### CP_SET_BIN_DATA5_OFFSET

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | VSC_N [26:22] (uint)<br>VSC_SIZE [21:16] (uint)<br>VSC_MASK [15:0] (hex) |
| 1 | 1 | 32 | BIN_DATA_OFFSET [31:0] (uint) |
| 2 | 2 | 32 | BIN_SIZE_OFFSET [31:0] (uint) |
| 3 | 3 | 32 | BIN_DATA2_OFFSET [31:0] (uint) |

### CP_REG_RMW

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | SRC0_IS_REG [31]<br>SRC1_IS_REG [30]<br>SRC1_ADD [29]<br>ROTATE [28:24] (uint)<br>DST_REG [17:0] (hex) |
| 1 | 1 | 32 | SRC0 [31:0] (uint) |
| 2 | 2 | 32 | SRC1 [31:0] (uint) |

### CP_REG_TO_MEM

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | ACCUMULATE [31]<br>IS_64B [30]<br>CNT [29:18] (uint)<br>REG [17:0] (hex) |
| 1 | DEST | 64 | address |

### CP_REG_TO_MEM_OFFSET_REG

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | ACCUMULATE [31]<br>IS_64B [30]<br>CNT [29:18] (uint)<br>REG [17:0] (hex) |
| 1 | DEST | 64 | waddress |
| 3 | 3 | 32 | OFFSET0_SCRATCH [19]<br>OFFSET0 [17:0] (hex) |

### CP_REG_TO_MEM_OFFSET_MEM

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | ACCUMULATE [31]<br>IS_64B [30]<br>CNT [29:18] (uint)<br>REG [17:0] (hex) |
| 1 | DEST | 64 | waddress |
| 3 | OFFSET | 64 | waddress |

### CP_MEM_TO_REG

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | WAIT_CACHE_FLUSH [31]<br>SHIFT_BY_2 [30]<br>CNT [29:19] (uint)<br>ONE_REG_WR [18]<br>REG [17:0] (hex) |
| 1 | SRC | 64 | address |

### CP_MEM_TO_MEM

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | WAIT_CACHE_FLUSH [31]<br>WAIT_FOR_MEM_WRITES [30]<br>DOUBLE [29]<br>NEG_C [2]<br>NEG_B [1]<br>NEG_A [0] |
| 1 | DST | 64 | waddress |
| 3 | SRC_A | 64 | address |
| 5 | SRC_B | 64 | address |
| 7 | SRC_C | 64 | address |

### CP_MEMCPY

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | DWORDS [31:0] (uint) |
| 1 | 1 | 32 | SRC_LO [31:0] (hex) |
| 2 | 2 | 32 | SRC_HI [31:0] (hex) |
| 3 | 3 | 32 | DST_LO [31:0] (hex) |
| 4 | 4 | 32 | DST_HI [31:0] (hex) |

### CP_REG_TO_SCRATCH

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | CNT [26:24] (uint)<br>SCRATCH [22:20] (uint)<br>REG [17:0] (hex) |

### CP_SCRATCH_TO_REG

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | CNT [26:24] (uint)<br>SCRATCH [22:20] (uint)<br>UNK18 [18]<br>REG [17:0] (hex) |

### CP_SCRATCH_WRITE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | SCRATCH [22:20] (uint) |

### CP_MEM_WRITE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | ADDR | 64 | address |

### CP_COND_WRITE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | WRITE_MEMORY [8]<br>POLL_MEMORY [4]<br>FUNCTION [2:0] (cp_cond_function) |
| 1 | 1 | 32 | POLL_ADDR [31:0] (hex) |
| 2 | 2 | 32 | REF [31:0] |
| 3 | 3 | 32 | MASK [31:0] |
| 4 | 4 | 32 | WRITE_ADDR [31:0] (hex) |
| 5 | 5 | 32 | WRITE_DATA [31:0] |

### CP_COND_WRITE5

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | WRITE_MEMORY [8]<br>POLL [6:4] (poll_memory_type)<br>SIGNED_COMPARE [3]<br>FUNCTION [2:0] (cp_cond_function) |
| 1 | POLL_ADDR | 64 | address |
| 3 | 3 | 32 | REF [31:0] |
| 4 | 4 | 32 | MASK [31:0] |
| 5 | WRITE_ADDR | 64 | waddress |
| 7 | 7 | 32 | WRITE_DATA [31:0] |

### CP_WAIT_MEM_GTE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | RESERVED [31:0] (hex) |
| 1 | POLL_ADDR | 64 | address |
| 3 | 3 | 32 | REF [31:0] |

### CP_WAIT_REG_MEM

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | WRITE_MEMORY [8]<br>POLL [5:4] (poll_memory_type)<br>SIGNED_COMPARE [3]<br>FUNCTION [2:0] (cp_cond_function) |
| 1 | POLL_ADDR | 64 | address |
| 3 | 3 | 32 | REF [31:0] |
| 4 | 4 | 32 | MASK [31:0] |
| 5 | 5 | 32 | DELAY_LOOP_CYCLES [31:0] |

### CP_WAIT_TWO_REGS

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | REG0 [17:0] (hex) |
| 1 | 1 | 32 | REG1 [17:0] (hex) |
| 2 | 2 | 32 | REF [31:0] (uint) |

### CP_DISPATCH_COMPUTE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | 1 | 32 | X [31:0] |
| 2 | 2 | 32 | Y [31:0] |
| 3 | 3 | 32 | Z [31:0] |

### CP_SET_RENDER_MODE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | MODE [8:0] (render_mode_cmd) |
| 1 | 1 | 32 | ADDR_0_LO [31:0] |
| 2 | 2 | 32 | ADDR_0_HI [31:0] |
| 3 | 3 | 32 | GMEM_ENABLE [4]<br>VSC_ENABLE [3] |
| 4 | 4 | 32 |  |
| 5 | 5 | 32 | ADDR_1_LEN [31:0] (uint) |
| 6 | 6 | 32 | ADDR_1_LO [31:0] |
| 7 | 7 | 32 | ADDR_1_HI [31:0] |

### CP_COMPUTE_CHECKPOINT

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | ADDR_0_LO [31:0] |
| 1 | 1 | 32 | ADDR_0_HI [31:0] |
| 2 | 2 | 32 |  |
| 3 | 3 | 32 |  |
| 4 | 4 | 32 | ADDR_1_LEN [31:0] (uint) |
| 5 | 5 | 32 | ADDR_1_LO [31:0] |
| 6 | 6 | 32 | ADDR_1_HI [31:0] |
| 7 | 7 | 32 |  |

### CP_PERFCOUNTER_ACTION

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | 1 | 32 | ADDR_0_LO [31:0] |
| 2 | 2 | 32 | ADDR_0_HI [31:0] |

### CP_EVENT_WRITE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | IRQ [31]<br>TIMESTAMP [30]<br>EVENT [7:0] (vgt_event_type) |
| 1 | ADDR | 64 | waddress |
| 3 | 3 | 32 |  |

### CP_BLIT

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | OP [3:0] (cp_blit_cmd) |
| 1 | 1 | 32 | SRC_Y1 [29:16] (uint)<br>SRC_X1 [13:0] (uint) |
| 2 | 2 | 32 | SRC_Y2 [29:16] (uint)<br>SRC_X2 [13:0] (uint) |
| 3 | 3 | 32 | DST_Y1 [29:16] (uint)<br>DST_X1 [13:0] (uint) |
| 4 | 4 | 32 | DST_Y2 [29:16] (uint)<br>DST_X2 [13:0] (uint) |

### CP_EXEC_CS

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | 1 | 32 | NGROUPS_X [31:0] (uint) |
| 2 | 2 | 32 | NGROUPS_Y [31:0] (uint) |
| 3 | 3 | 32 | NGROUPS_Z [31:0] (uint) |

### CP_EXEC_CS_INDIRECT

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | ADDR | 64 | address |
| 3 | 3 | 32 | LOCALSIZEZ [31:22] (uint)<br>LOCALSIZEY [21:12] (uint)<br>LOCALSIZEX [11:2] (uint) |

### CP_COND_REG_EXEC

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | MODE [31:28] (compare_mode)<br>SYSMEM [27] (boolean, only for RENDER_MODE)<br>LPAC [27] (boolean, only for THREAD_MODE)<br>GMEM [26] (boolean, only for RENDER_MODE)<br>BR [26] (boolean, only for THREAD_MODE)<br>BINNING [25] (boolean, only for RENDER_MODE)<br>BV [25] (boolean, only for THREAD_MODE)<br>PRED_BIT [22:18] (uint, only for PRED_TEST)<br>REG0 [17:0] (hex, only for REG_COMPARE) |
| 1 | 1 | 32 | only when PRED_TEST<br>DWORDS [23:0] (uint) |
| 1 | 1 | 32 | only when REG_COMPARE<br>REG1 [17:0] (hex) |
| 1 | 1 | 32 | only when RENDER_MODE<br>DWORDS [23:0] (uint) |
| 1 | 1 | 32 | only when REG_COMPARE_IMM<br>IMM [31:0] |
| 1 | 1 | 32 | only when THREAD_MODE<br>DWORDS [23:0] (uint) |
| 2 | 2 | 32 | DWORDS [23:0] (uint) |

### CP_COND_EXEC

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | BOOL_ADDR | 64 | address |
| 2 | TIMESTAMP_ADDR | 64 | address |
| 4 | ACTIVE_TIMESTAMP | 32 |  |
| 5 | DWORDS | 32 |  |

### CP_SMMU_TABLE_UPDATE

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | 0 | 32 | TTBR0_LO [31:0] |
| 1 | 1 | 32 | ASID [31:16]<br>TTBR0_HI [15:0] |
| 2 | 2 | 32 | CONTEXTIDR [31:0] |
| 3 | 3 | 32 | CONTEXTBANK [31:0] |

### CP_INDIRECT_BUFFER

| Dword | Name | Width | Fields / type |
|---|---|---|---|
| 0 | IB_BASE | 64 | address |
| 2 | 2 | 32 | IB_SIZE [19:0] |

## Enums used by the packet payloads

### a4xx_index_size

| Value | Name | Note |
|---|---|---|
| 0 | INDEX4_SIZE_8_BIT |  |
| 1 | INDEX4_SIZE_16_BIT |  |
| 2 | INDEX4_SIZE_32_BIT |  |

### a4xx_state_block

| Value | Name | Note |
|---|---|---|
| 0x0 | SB4_VS_TEX |  |
| 0x1 | SB4_HS_TEX |  |
| 0x2 | SB4_DS_TEX |  |
| 0x3 | SB4_GS_TEX |  |
| 0x4 | SB4_FS_TEX |  |
| 0x5 | SB4_CS_TEX |  |
| 0x6 | SB4_UBO |  |
| 0x7 | SB4_CS_UBO |  |
| 0x8 | SB4_VS_SHADER |  |
| 0x9 | SB4_HS_SHADER |  |
| 0xa | SB4_DS_SHADER |  |
| 0xb | SB4_GS_SHADER |  |
| 0xc | SB4_FS_SHADER |  |
| 0xd | SB4_CS_SHADER |  |
| 0xe | SB4_SSBO |  |
| 0xf | SB4_CS_SSBO |  |

### a4xx_state_src

| Value | Name | Note |
|---|---|---|
| 0 | SS4_DIRECT |  |
| 2 | SS4_INDIRECT |  |

### a4xx_state_type

| Value | Name | Note |
|---|---|---|
| 0 | ST4_SHADER |  |
| 1 | ST4_CONSTANTS |  |
| 2 | ST4_UBO |  |

### a6xx_patch_type

| Value | Name | Note |
|---|---|---|
| 0 | TESS_QUADS |  |
| 1 | TESS_TRIANGLES |  |
| 2 | TESS_ISOLINES |  |

### compare_mode

| Value | Name | Note |
|---|---|---|
| 1 | PRED_TEST |  |
| 2 | REG_COMPARE |  |

### cp_blit_cmd

| Value | Name | Note |
|---|---|---|
| 0 | BLIT_OP_FILL |  |
| 1 | BLIT_OP_COPY |  |
| 3 | BLIT_OP_SCALE |  |

### cp_cond_function

| Value | Name | Note |
|---|---|---|
| 0 | WRITE_ALWAYS |  |
| 1 | WRITE_LT |  |
| 2 | WRITE_LE |  |
| 3 | WRITE_EQ |  |
| 4 | WRITE_NE |  |
| 5 | WRITE_GE |  |
| 6 | WRITE_GT |  |

### cp_draw_pred_test

| Value | Name | Note |
|---|---|---|
| 0 | NE_0_PASS |  |
| 1 | EQ_0_PASS |  |

### cp_set_draw_predicate_src

| Value | Name | Note |
|---|---|---|
| 1 | PRED_SRC_QUERY_WAIT |  |
| 2 | PRED_SRC_QUERY_NOWAIT |  |
| 5 | PRED_SRC_MEM |  |

### pc_di_index_size

| Value | Name | Note |
|---|---|---|
| 0 | INDEX_SIZE_IGN |  |
| 0 | INDEX_SIZE_16_BIT |  |
| 1 | INDEX_SIZE_32_BIT |  |
| 2 | INDEX_SIZE_8_BIT |  |
| None | INDEX_SIZE_INVALID |  |

### pc_di_primtype

| Value | Name | Note |
|---|---|---|
| 0 | DI_PT_NONE |  |
| 1 | DI_PT_POINTLIST_PSIZE |  |
| 2 | DI_PT_LINELIST |  |
| 3 | DI_PT_LINESTRIP |  |
| 4 | DI_PT_TRILIST |  |
| 5 | DI_PT_TRIFAN |  |
| 6 | DI_PT_TRISTRIP |  |
| 7 | DI_PT_LINELOOP |  |
| 8 | DI_PT_RECTLIST |  |
| 9 | DI_PT_POINTLIST |  |
| 0xa | DI_PT_LINE_ADJ |  |
| 0xb | DI_PT_LINESTRIP_ADJ |  |
| 0xc | DI_PT_TRI_ADJ |  |
| 0xd | DI_PT_TRISTRIP_ADJ |  |
| 0x1f | DI_PT_PATCHES0 |  |
| 0x20 | DI_PT_PATCHES1 |  |
| 0x21 | DI_PT_PATCHES2 |  |
| 0x22 | DI_PT_PATCHES3 |  |
| 0x23 | DI_PT_PATCHES4 |  |
| 0x24 | DI_PT_PATCHES5 |  |
| 0x25 | DI_PT_PATCHES6 |  |
| 0x26 | DI_PT_PATCHES7 |  |
| 0x27 | DI_PT_PATCHES8 |  |
| 0x28 | DI_PT_PATCHES9 |  |
| 0x29 | DI_PT_PATCHES10 |  |
| 0x2a | DI_PT_PATCHES11 |  |
| 0x2b | DI_PT_PATCHES12 |  |
| 0x2c | DI_PT_PATCHES13 |  |
| 0x2d | DI_PT_PATCHES14 |  |
| 0x2e | DI_PT_PATCHES15 |  |
| 0x2f | DI_PT_PATCHES16 |  |
| 0x30 | DI_PT_PATCHES17 |  |
| 0x31 | DI_PT_PATCHES18 |  |
| 0x32 | DI_PT_PATCHES19 |  |
| 0x33 | DI_PT_PATCHES20 |  |
| 0x34 | DI_PT_PATCHES21 |  |
| 0x35 | DI_PT_PATCHES22 |  |
| 0x36 | DI_PT_PATCHES23 |  |
| 0x37 | DI_PT_PATCHES24 |  |
| 0x38 | DI_PT_PATCHES25 |  |
| 0x39 | DI_PT_PATCHES26 |  |
| 0x3a | DI_PT_PATCHES27 |  |
| 0x3b | DI_PT_PATCHES28 |  |
| 0x3c | DI_PT_PATCHES29 |  |
| 0x3d | DI_PT_PATCHES30 |  |
| 0x3e | DI_PT_PATCHES31 |  |

### pc_di_src_sel

| Value | Name | Note |
|---|---|---|
| 0 | DI_SRC_SEL_DMA |  |
| 1 | DI_SRC_SEL_IMMEDIATE |  |
| 2 | DI_SRC_SEL_AUTO_INDEX |  |
| 3 | DI_SRC_SEL_AUTO_XFB |  |

### pc_di_vis_cull_mode

| Value | Name | Note |
|---|---|---|
| 0 | IGNORE_VISIBILITY |  |
| 1 | USE_VISIBILITY |  |

### poll_memory_type

| Value | Name | Note |
|---|---|---|
| 0 | POLL_REGISTER |  |
| 1 | POLL_MEMORY |  |
| 2 | POLL_SCRATCH |  |

### render_mode_cmd

| Value | Name | Note |
|---|---|---|
| 1 | BYPASS |  |
| 2 | BINNING |  |
| 3 | GMEM |  |
| 5 | BLIT2D |  |
| 7 | BLIT2DSCALE |  |
| 8 | END2D |  |

### vgt_event_type

| Value | Name | Note |
|---|---|---|
| 0x00 | VS_DEALLOC |  |
| 0x01 | PS_DEALLOC |  |
| 0x02 | VS_DONE_TS |  |
| 0x03 | PS_DONE_TS |  |
| 0x04 | CACHE_FLUSH_TS |  |
| 0x05 | CONTEXT_DONE |  |
| 0x09 | WRITE_PRIMITIVE_COUNTS |  |
| 0x0b | START_PRIMITIVE_CTRS |  |
| 0x0c | STOP_PRIMITIVE_CTRS |  |
| 0x15 | ZPASS_DONE |  |
| 0x16 | RB_DONE_TS |  |
| 0x1b | VS_FETCH_DONE |  |
| 0x08 | WT_DONE_TS |  |
| 0x0d | START_FRAGMENT_CTRS |  |
| 0x0e | STOP_FRAGMENT_CTRS |  |
| 0x0f | START_COMPUTE_CTRS |  |
| 0x10 | STOP_COMPUTE_CTRS |  |
| 0x11 | FLUSH_SO_0 |  |
| 0x12 | FLUSH_SO_1 |  |
| 0x13 | FLUSH_SO_2 |  |
| 0x14 | FLUSH_SO_3 |  |
| 0x18 | PC_CCU_INVALIDATE_DEPTH |  |
| 0x19 | PC_CCU_INVALIDATE_COLOR |  |
| 0x1c | PC_CCU_FLUSH_DEPTH_TS |  |
| 0x1d | PC_CCU_FLUSH_COLOR_TS |  |
| 0x1e | CCU_RESOLVE |  |
| 0x25 | LRZ_CLEAR |  |
| 0x26 | LRZ_FLUSH_INVALIDATE |  |
| 0x27 | BLIT_OP_FILL_2D |  |
| 0x28 | BLIT_OP_COPY_2D |  |
| 0x2a | BLIT_OP_SCALE_2D |  |
| 0x2b | CONTEXT_DONE_2D |  |
| 0x2c | VSC_BINNING_START |  |
| 0x2d | VSC_BINNING_END |  |

