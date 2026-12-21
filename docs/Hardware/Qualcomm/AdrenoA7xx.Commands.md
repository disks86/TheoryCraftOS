# Qualcomm Adreno A7xx: command-stream packets

Companion to [AdrenoA7xx.md](AdrenoA7xx.md). Generated from the freedreno PM4 database (Mesa 3a97c266,
`src/freedreno/registers/adreno/adreno_pm4.xml`, `adreno_control_regs.xml`, `adreno_pipe_regs.xml`), keeping the
opcodes, events and payload layouts that the database marks valid for A7XX. The packet header formats (type 4
and type 7, odd parity) are the A6xx ones and are described in [AdrenoCommandStream.md](AdrenoCommandStream.md).

## Conventions

- Opcode is the 7-bit type-7 opcode. Payload dword 0 is the first dword after the header.
- A payload table lists each dword (or 64-bit pair) with its fields, `NAME[hi:lo] type`. `(when V)` marks a
  dword or field whose layout is chosen by another field (a selector with `selects layout`).
- An opcode without a payload table has no layout in the database (the payload is unknown or free-form).
  Not every opcode the firmware implements is known; see "Open gaps" in the main document.

## Type-7 opcodes valid on A7XX

| Opcode | Name | Payload layout |
|---|---|---|
| 0x04 | PKT4 |  |
| 0x0a | IN_IB_END |  |
| 0x0b | IN_GMU_INTERRUPT |  |
| 0x0f | IN_PREEMPT |  |
| 0x10 | CP_NOP |  |
| 0x11 | CP_RECORD_PFP_TIMESTAMP |  |
| 0x12 | CP_WAIT_MEM_WRITES |  |
| 0x13 | CP_WAIT_FOR_ME |  |
| 0x14 | CP_WAIT_TIMESTAMP | [below](#cp_wait_timestamp) |
| 0x15 | CP_GLOBAL_TIMESTAMP |  |
| 0x16 | CP_LOCAL_TIMESTAMP |  |
| 0x17 | CP_THREAD_CONTROL | [below](#cp_thread_control) |
| 0x18 | CP_RESOURCE_LIST | [below](#cp_resource_list) |
| 0x19 | CP_DRAW_PRED_ENABLE_GLOBAL | [below](#cp_draw_pred_enable_global) |
| 0x1a | CP_DRAW_PRED_ENABLE_LOCAL | [below](#cp_draw_pred_enable_local) |
| 0x1b | CP_BV_BR_COUNT_OPS | [below](#cp_bv_br_count_ops) |
| 0x1c | CP_MODIFY_TIMESTAMP | [below](#cp_modify_timestamp) |
| 0x1d | CP_SKIP_IB2_ENABLE_GLOBAL |  |
| 0x1f | CP_RESET_CONTEXT_STATE | [below](#cp_reset_context_state) |
| 0x21 | CP_REG_RMW | [below](#cp_reg_rmw) |
| 0x22 | CP_DRAW_INDX | [below](#cp_draw_indx) |
| 0x23 | CP_SKIP_IB2_ENABLE_LOCAL |  |
| 0x24 | CP_DRAW_AUTO | [below](#cp_draw_auto) |
| 0x25 | CP_SET_STATE |  |
| 0x26 | CP_WAIT_FOR_IDLE |  |
| 0x27 | CP_SKIP_IB_MODE |  |
| 0x28 | CP_DRAW_INDIRECT | [below](#cp_draw_indirect) |
| 0x29 | CP_DRAW_INDX_INDIRECT | [below](#cp_draw_indx_indirect) |
| 0x2a | CP_DRAW_INDIRECT_MULTI | [below](#cp_draw_indirect_multi) |
| 0x2c | CP_BLIT | [below](#cp_blit) |
| 0x2d | CP_SET_UNK_BIN_DATA |  |
| 0x2e | CP_SET_BIN_DATA5_OFFSET | [below](#cp_set_bin_data5_offset) |
| 0x2f | CP_SET_BIN_DATA5 | [below](#cp_set_bin_data5) |
| 0x31 | CP_RUN_OPENCL |  |
| 0x32 | CP_LOAD_STATE6_GEOM |  |
| 0x33 | CP_EXEC_CS | [below](#cp_exec_cs) |
| 0x34 | CP_LOAD_STATE6_FRAG |  |
| 0x35 | CP_SET_SUBDRAW_SIZE |  |
| 0x36 | CP_LOAD_STATE6 | [below](#cp_load_state6) |
| 0x37 | CP_INDIRECT_BUFFER_PFD |  |
| 0x38 | CP_DRAW_INDX_OFFSET | [below](#cp_draw_indx_offset) |
| 0x39 | CP_REG_TEST | [below](#cp_reg_test) |
| 0x3a | CP_CCHE_INVALIDATE |  |
| 0x3b | CP_INVALIDATE_STATE |  |
| 0x3c | CP_WAIT_REG_MEM | [below](#cp_wait_reg_mem) |
| 0x3d | CP_MEM_WRITE | [below](#cp_mem_write) |
| 0x3e | CP_REG_TO_MEM | [below](#cp_reg_to_mem) |
| 0x3f | CP_INDIRECT_BUFFER | [below](#cp_indirect_buffer) |
| 0x40 | CP_INTERRUPT |  |
| 0x41 | CP_EXEC_CS_INDIRECT | [below](#cp_exec_cs_indirect) |
| 0x42 | CP_MEM_TO_REG | [below](#cp_mem_to_reg) |
| 0x43 | CP_SET_DRAW_STATE | [below](#cp_set_draw_state) |
| 0x44 | CP_COND_EXEC | [below](#cp_cond_exec) |
| 0x45 | CP_COND_WRITE5 | [below](#cp_cond_write5) |
| 0x46 | CP_EVENT_WRITE7 | [below](#cp_event_write7) |
| 0x47 | CP_COND_REG_EXEC | [below](#cp_cond_reg_exec) |
| 0x48 | CP_ME_INIT |  |
| 0x49 | CP_MEM_TO_OC_MEM | [below](#cp_mem_to_oc_mem) |
| 0x4a | CP_REG_TO_SCRATCH | [below](#cp_reg_to_scratch) |
| 0x4b | CP_SET_DRAW_INIT_FLAGS |  |
| 0x4c | CP_SCRATCH_WRITE | [below](#cp_scratch_write) |
| 0x4d | CP_SCRATCH_TO_REG | [below](#cp_scratch_to_reg) |
| 0x4e | CP_SET_DRAW_PREDICATE | [below](#cp_set_draw_predicate) |
| 0x4f | CP_MEM_WRITE_CNTR |  |
| 0x50 | CP_START_BIN | [below](#cp_start_bin) |
| 0x51 | CP_END_BIN |  |
| 0x52 | CP_WAIT_REG_EQ |  |
| 0x53 | CP_SMMU_TABLE_UPDATE | [below](#cp_smmu_table_update) |
| 0x55 | CP_SET_AMBLE | [below](#cp_set_amble) |
| 0x56 | CP_SET_PSEUDO_REG | [below](#cp_set_pseudo_reg) |
| 0x57 | CP_INDIRECT_BUFFER_CHAIN |  |
| 0x5c | CP_CONTEXT_REG_BUNCH |  |
| 0x5d | CP_NON_CONTEXT_REG_BUNCH |  |
| 0x5e | CP_CONTEXT_UPDATE |  |
| 0x5f | CP_SET_PROTECTED_MODE |  |
| 0x62 | CP_WHERE_AM_I |  |
| 0x63 | CP_SET_MODE |  |
| 0x64 | CP_SET_VISIBILITY_OVERRIDE |  |
| 0x65 | CP_SET_MARKER | [below](#cp_set_marker) |
| 0x66 | CP_SET_SECURE_MODE |  |
| 0x6b | CP_CONTEXT_SWITCH_YIELD |  |
| 0x6c | CP_SCOPE_CNTL | [below](#cp_scope_cntl) |
| 0x6f | CP_BOOTSTRAP_UCODE |  |
| 0x71 | CP_TEST_TWO_MEMS |  |
| 0x72 | CP_REG_TO_MEM_OFFSET_REG | [below](#cp_reg_to_mem_offset_reg) |
| 0x73 | CP_MEM_TO_MEM | [below](#cp_mem_to_mem) |
| 0x74 | CP_REG_TO_MEM_OFFSET_MEM | [below](#cp_reg_to_mem_offset_mem) |
| 0x75 | CP_MEMCPY | [below](#cp_memcpy) |
| 0x78 | CP_REG_WR_NO_CTXT |  |
| 0x7a | CP_SEND_ME_TO_AQE | [below](#cp_send_me_to_aqe) |
| 0x7c | CP_SET_MVIZ_DATA | [below](#cp_set_mviz_data) |
| 0x7f | CP_FIXED_STRIDE_DRAW_TABLE | [below](#cp_fixed_stride_draw_table) |

92 opcodes.

## Event types (vgt_event_type) valid on A7XX

Used by CP_EVENT_WRITE / CP_EVENT_WRITE7 (dword 0 bits 7:0).

| Value | Name |
|---|---|
| 0x01 | DUMMY_EVENT |
| 0x04 | CACHE_FLUSH_TS |
| 0x05 | CONTEXT_DONE |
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
| 0x18 | CCU_INVALIDATE_DEPTH |
| 0x19 | CCU_INVALIDATE_COLOR |
| 0x1a | CCU_RESOLVE_CLEAN |
| 0x1c | CCU_FLUSH_DEPTH |
| 0x1d | CCU_FLUSH_COLOR |
| 0x1e | CCU_RESOLVE |
| 0x1f | CCU_END_RESOLVE_GROUP |
| 0x20 | CCU_CLEAN_DEPTH |
| 0x21 | CCU_CLEAN_COLOR |
| 0x24 | LRZ_FLIP_BUFFER |
| 0x25 | LRZ_CLEAR |
| 0x26 | LRZ_CACHE_FLUSH |
| 0x28 | LRZ_CACHE_INVALIDATE |
| 0x29 | LRZ_Q_CACHE_INVALIDATE |
| 0x2a | BLIT_OP_SCALE_2D |
| 0x2b | CONTEXT_DONE_2D |
| 0x2c | VSC_BINNING_START |
| 0x2d | VSC_BINNING_END |
| 0x30 | CACHE_RESET |
| 0x31 | CACHE_CLEAN |
| 0x32 | CACHE_FLUSH7 |
| 0x33 | CACHE_INVALIDATE7 |
| 0x35 | SUBPASS_FENCE |
| 0x3f | DEBUG_LABEL |

## Payload layouts

### CP_BLIT

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | OP[3:0] enum cp_blit_cmd |
| 1 | 1 | 32 | SRC_X1[13:0] uint; SRC_Y1[29:16] uint |
| 2 | 2 | 32 | SRC_X2[13:0] uint; SRC_Y2[29:16] uint |
| 3 | 3 | 32 | DST_X1[13:0] uint; DST_Y1[29:16] uint |
| 4 | 4 | 32 | DST_X2[13:0] uint; DST_Y2[29:16] uint |

### CP_BR_RESOURCE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 64 | BASE_ADDR[61:1] address (value>>1); WRITE[0] boolean; ENCODING[63:62] enum cp_br_resource_encoding |

### CP_BV_BR_COUNT_OPS

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | OP[3:0] enum pipe_count_op |
| 1 | 1 | 32 | BR_OFFSET[15:0] uint |

### CP_BV_RESOURCE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 64 | BASE_ADDR[61:1] address (value>>1); WRITE[0] boolean; ENCODING[63:62] enum cp_bv_resource_encoding |

### CP_COMPUTE_CHECKPOINT

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | ADDR_0_LO[31:0] uint |
| 1 | 1 | 32 | ADDR_0_HI[31:0] uint |
| 2 | 2 | 32 |  |
| 3 | 3 | 32 |  |
| 4 | 4 | 32 | ADDR_1_LEN[31:0] uint |
| 5 | 5 | 32 | ADDR_1_LO[31:0] uint |
| 6 | 6 | 32 | ADDR_1_HI[31:0] uint |
| 7 | 7 | 32 |  |

### CP_COND_EXEC

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | BOOL_ADDR | 64 | value: address |
| 2 | TIMESTAMP_ADDR | 64 | value: address |
| 4 | ACTIVE_TIMESTAMP | 32 |  |
| 5 | DWORDS | 32 |  |

### CP_COND_REG_EXEC

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG0[17:0] hex (when REG_COMPARE); PRED_BIT[22:18] uint (when PRED_TEST); SKIP_WAIT_FOR_ME[23] boolean; ONCHIP_MEM[24] boolean; BINNING[25] boolean (when RENDER_MODE); GMEM[26] boolean (when RENDER_MODE); SYSMEM[27] boolean (when RENDER_MODE); BV[25] boolean (when THREAD_MODE); BR[26] boolean (when THREAD_MODE); LPAC[27] boolean (when THREAD_MODE); MODE[31:28] enum compare_mode (selects layout) |
| 1 | 1 (when PRED_TEST) | 32 | DWORDS[23:0] uint |
| 1 | 1 (when REG_COMPARE) | 32 | REG1[17:0] hex; ONCHIP_MEM[24] boolean |
| 1 | 1 (when RENDER_MODE) | 32 | DWORDS[23:0] uint |
| 1 | 1 (when REG_COMPARE_IMM) | 32 | IMM[31:0] uint |
| 1 | 1 (when THREAD_MODE) | 32 | DWORDS[23:0] uint |
| 2 | 2 | 32 | DWORDS[23:0] uint |

### CP_COND_WRITE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | FUNCTION[2:0] enum cp_cond_function; POLL_MEMORY[4] boolean; WRITE_MEMORY[8] boolean |
| 1 | 1 | 32 | POLL_ADDR[31:0] hex |
| 2 | 2 | 32 | REF[31:0] uint |
| 3 | 3 | 32 | MASK[31:0] uint |
| 4 | 4 | 32 | WRITE_ADDR[31:0] hex |
| 5 | 5 | 32 | WRITE_DATA[31:0] uint |

### CP_COND_WRITE5

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | FUNCTION[2:0] enum cp_cond_function; SIGNED_COMPARE[3] boolean; POLL[6:4] enum poll_memory_type; WRITE_MEMORY[8] boolean |
| 1 | POLL_ADDR | 64 | value: address |
| 3 | 3 | 32 | REF[31:0] uint |
| 4 | 4 | 32 | MASK[31:0] uint |
| 5 | WRITE_ADDR | 64 | value: waddress |
| 7 | 7 | 32 | WRITE_DATA[31:0] uint |

### CP_DISPATCH_COMPUTE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | 1 | 32 | X[31:0] uint |
| 2 | 2 | 32 | Y[31:0] uint |
| 3 | 3 | 32 | Z[31:0] uint |

### CP_DRAW_AUTO

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | PRIM_TYPE[5:0] enum pc_di_primtype; SOURCE_SELECT[7:6] enum pc_di_src_sel; VIS_CULL[9:8] enum pc_di_vis_cull_mode; INDEX_SIZE[11:10] enum a4xx_index_size; PATCH_TYPE[13:12] enum a6xx_patch_type; GS_ENABLE[16] boolean; TESS_ENABLE[17] boolean |
| 1 | 1 | 32 | NUM_INSTANCES[31:0] uint |
| 2 | NUM_VERTICES_BASE | 64 | value: address |
| 4 | 4 | 32 | NUM_VERTICES_OFFSET[31:0] uint |
| 5 | 5 | 32 | STRIDE[10:0] uint |

### CP_DRAW_INDIRECT

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | PRIM_TYPE[5:0] enum pc_di_primtype; SOURCE_SELECT[7:6] enum pc_di_src_sel; VIS_CULL[9:8] enum pc_di_vis_cull_mode; INDEX_SIZE[11:10] enum a4xx_index_size; PATCH_TYPE[13:12] enum a6xx_patch_type; GS_ENABLE[16] boolean; TESS_ENABLE[17] boolean |
| 1 | 1 | 32 | INDIRECT_LO[31:0] uint |
| 1 | INDIRECT | 64 | value: address |
| 2 | 2 | 32 | INDIRECT_HI[31:0] uint |

### CP_DRAW_INDIRECT_MULTI

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | PRIM_TYPE[5:0] enum pc_di_primtype; SOURCE_SELECT[7:6] enum pc_di_src_sel; VIS_CULL[9:8] enum pc_di_vis_cull_mode; INDEX_SIZE[11:10] enum a4xx_index_size; PATCH_TYPE[13:12] enum a6xx_patch_type; GS_ENABLE[16] boolean; TESS_ENABLE[17] boolean |
| 1 | 1 | 32 | OPCODE[3:0] enum a6xx_draw_indirect_opcode (selects layout); DST_OFF[21:8] hex |
| 2 | DRAW_COUNT | 32 | value: uint |
| 3 | INDIRECT (when INDIRECT_OP_NORMAL) | 64 | value: address |
| 3 | INDEXED_INDEX (when INDIRECT_OP_INDEXED) | 64 | value: address |
| 3 | INDIRECT_INDIRECT (when INDIRECT_OP_INDIRECT_COUNT) | 64 | value: address |
| 3 | INDIRECT_INDEXED_INDEX (when INDIRECT_OP_INDIRECT_COUNT_INDEXED) | 64 | value: address |
| 3 | MESH_PRIM_COUNT (when INDIRECT_OP_MESH) | 64 | value: address |
| 5 | STRIDE (when INDIRECT_OP_NORMAL) | 32 | value: uint |
| 5 | INDEXED_MAX_INDICES (when INDIRECT_OP_INDEXED) | 32 | value: uint |
| 5 | INDIRECT_INDIRECT_COUNT (when INDIRECT_OP_INDIRECT_COUNT) | 64 | value: address |
| 5 | INDIRECT_INDEXED_MAX_INDICES (when INDIRECT_OP_INDIRECT_COUNT_INDEXED) | 32 | value: uint |
| 5 | MESH_VERTEX_OFFSET_STRIDE (when INDIRECT_OP_MESH) | 32 | value: uint |
| 6 | INDEXED_INDIRECT (when INDIRECT_OP_INDEXED) | 64 | value: address |
| 6 | INDIRECT_INDEXED_INDIRECT (when INDIRECT_OP_INDIRECT_COUNT_INDEXED) | 64 | value: address |
| 6 | MESH_PER_PRIM_STRIDE (when INDIRECT_OP_MESH) | 32 | value: address |
| 7 | INDIRECT_STRIDE (when INDIRECT_OP_INDIRECT_COUNT) | 32 | value: uint |
| 7 | MESH_PER_PRIM_OFFSET (when INDIRECT_OP_MESH) | 32 | value: address |
| 8 | INDEXED_STRIDE (when INDIRECT_OP_INDEXED) | 32 | value: uint |
| 8 | INDIRECT_INDEXED_INDIRECT_COUNT (when INDIRECT_OP_INDIRECT_COUNT_INDEXED) | 64 | value: address |
| 8 | MESH_INDEX_OFFSET_STRIDE (when INDIRECT_OP_MESH) | 32 | value: address |
| 9 | MESH_PC_MESH_CNTL (when INDIRECT_OP_MESH) | 32 | MESHSHADEREN[0] boolean; VIEW[1] boolean; LAYER[2] boolean; SHADINGRATE[3] boolean |
| 10 | INDIRECT_INDEXED_STRIDE (when INDIRECT_OP_INDIRECT_COUNT_INDEXED) | 32 | value: uint |
| 10 | MESH_INDEX_SIZE (when INDIRECT_OP_MESH) | 32 | value: uint |
| 11 | MESH_PC_MESH_STEREO_RENDERING_CNTL (when INDIRECT_OP_MESH) | 32 | ENABLE[0] boolean; VIEWS[5:1] uint; VIEWMASK[21:6] hex; DISABLEMULTIPOS[22] boolean |
| 12 | MESH_INDEX (when INDIRECT_OP_MESH) | 64 | value: address |
| 14 | MESH_PS_PER_PRIM_BASE (when INDIRECT_OP_MESH) | 64 | value: address |

### CP_DRAW_INDX

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | VIZ_QUERY[31:0] uint |
| 1 | 1 | 32 | PRIM_TYPE[5:0] enum pc_di_primtype; SOURCE_SELECT[7:6] enum pc_di_src_sel; VIS_CULL[10:9] enum pc_di_vis_cull_mode; INDEX_SIZE[11] enum pc_di_index_size; NOT_EOP[12] boolean; SMALL_INDEX[13] boolean; PRE_DRAW_INITIATOR_ENABLE[14] boolean; NUM_INSTANCES[31:24] uint |
| 2 | 2 | 32 | NUM_INDICES[31:0] uint |
| 3 | 3 | 32 | INDX_BASE[31:0] uint |
| 4 | 4 | 32 | INDX_SIZE[31:0] uint |

### CP_DRAW_INDX_2

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | VIZ_QUERY[31:0] uint |
| 1 | 1 | 32 | PRIM_TYPE[5:0] enum pc_di_primtype; SOURCE_SELECT[7:6] enum pc_di_src_sel; VIS_CULL[10:9] enum pc_di_vis_cull_mode; INDEX_SIZE[11] enum pc_di_index_size; NOT_EOP[12] boolean; SMALL_INDEX[13] boolean; PRE_DRAW_INITIATOR_ENABLE[14] boolean; NUM_INSTANCES[31:24] uint |
| 2 | 2 | 32 | NUM_INDICES[31:0] uint |

### CP_DRAW_INDX_INDIRECT

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | PRIM_TYPE[5:0] enum pc_di_primtype; SOURCE_SELECT[7:6] enum pc_di_src_sel; VIS_CULL[9:8] enum pc_di_vis_cull_mode; INDEX_SIZE[11:10] enum a4xx_index_size; PATCH_TYPE[13:12] enum a6xx_patch_type; GS_ENABLE[16] boolean; TESS_ENABLE[17] boolean |
| 1 | 1 | 32 | INDX_BASE_LO[31:0] uint |
| 1 | INDX_BASE | 64 | value: address |
| 2 | 2 | 32 | INDX_BASE_HI[31:0] uint |
| 3 | 3 | 32 | MAX_INDICES[31:0] uint |
| 4 | 4 | 32 | INDIRECT_LO[31:0] uint |
| 4 | INDIRECT | 64 | value: address |
| 5 | 5 | 32 | INDIRECT_HI[31:0] uint |

### CP_DRAW_INDX_OFFSET

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | PRIM_TYPE[5:0] enum pc_di_primtype; SOURCE_SELECT[7:6] enum pc_di_src_sel; VIS_CULL[9:8] enum pc_di_vis_cull_mode; INDEX_SIZE[11:10] enum a4xx_index_size; PATCH_TYPE[13:12] enum a6xx_patch_type; GS_ENABLE[16] boolean; TESS_ENABLE[17] boolean |
| 1 | 1 | 32 | NUM_INSTANCES[31:0] uint |
| 2 | 2 | 32 | NUM_INDICES[31:0] uint |
| 3 | 3 | 32 | FIRST_INDX[31:0] uint |
| 4 | INDX_BASE | 64 | value: address |
| 4 | 4 | 32 | INDX_BASE[31:0] address |
| 5 | 5 | 32 | INDX_SIZE[31:0] uint |
| 6 | 6 | 32 | MAX_INDICES[31:0] uint |

### CP_DRAW_PRED_ENABLE_GLOBAL

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | ENABLE[0] boolean |

### CP_DRAW_PRED_ENABLE_LOCAL

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | ENABLE[0] boolean |

### CP_EVENT_WRITE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | EVENT[7:0] enum vgt_event_type; TIMESTAMP[30] boolean; IRQ[31] boolean |
| 1 | ADDR | 64 | value: waddress |
| 3 | 3 | 32 |  |

### CP_EVENT_WRITE7

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | EVENT[7:0] enum vgt_event_type; WRITE_SAMPLE_COUNT[12] boolean; SAMPLE_COUNT_END_OFFSET[13] boolean; WRITE_ACCUM_SAMPLE_COUNT_DIFF[14] boolean; INC_BV_COUNT[16] boolean; INC_BR_COUNT[17] boolean; CLEAR_RENDER_RESOURCE[18] boolean; CLEAR_LRZ_RESOURCE[19] boolean; WRITE_SRC[22:20] enum event_write_src; WRITE_DST[24] enum event_write_dst (selects layout); WRITE_ENABLED[27] boolean; IRQ[31] boolean |
| 1 | 1 (when EV_DST_RAM) | 64 | value: waddress |
| 1 | 1 (when EV_DST_ONCHIP) | 32 | ONCHIP_ADDR_0[31:0] uint |
| 3 | 3 (when EV_DST_RAM) | 32 | PAYLOAD_0[31:0] uint |
| 3 | 3 (when EV_DST_ONCHIP) | 32 | PAYLOAD_0[31:0] uint |
| 4 | 4 (when EV_DST_RAM) | 32 | PAYLOAD_1[31:0] uint |
| 4 | 4 (when EV_DST_ONCHIP) | 32 | PAYLOAD_1[31:0] uint |

### CP_EXEC_CS

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | 1 | 32 | NGROUPS_X[31:0] uint |
| 2 | 2 | 32 | NGROUPS_Y[31:0] uint |
| 3 | 3 | 32 | NGROUPS_Z[31:0] uint |

### CP_EXEC_CS_INDIRECT

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | ADDR | 64 | value: address |
| 3 | 3 | 32 | LOCALSIZEX[11:2] uint; LOCALSIZEY[21:12] uint; LOCALSIZEZ[31:22] uint |

### CP_FIXED_STRIDE_DRAW_TABLE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | IB_BASE | 64 |  |
| 2 | 2 | 32 | IB_SIZE[11:0] uint; STRIDE[31:20] uint |
| 3 | 3 | 32 | COUNT[31:0] uint |

### CP_INDIRECT_BUFFER

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | IB_BASE | 64 | value: address |
| 2 | 2 | 32 | IB_SIZE[19:0] uint |

### CP_LOAD_STATE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | DST_OFF[15:0] uint; STATE_SRC[18:16] enum adreno_state_src; STATE_BLOCK[21:19] enum adreno_state_block; NUM_UNIT[31:22] uint |
| 1 | 1 | 32 | STATE_TYPE[1:0] enum adreno_state_type; EXT_SRC_ADDR[31:2] uint (value>>2) |

### CP_LOAD_STATE4

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | DST_OFF[13:0] uint; STATE_SRC[17:16] enum a4xx_state_src; STATE_BLOCK[21:18] enum a4xx_state_block; NUM_UNIT[31:22] uint |
| 1 | 1 | 32 | STATE_TYPE[1:0] enum a4xx_state_type; EXT_SRC_ADDR[31:2] uint (value>>2) |
| 2 | 2 | 32 | EXT_SRC_ADDR_HI[31:0] uint (value>>0) |

### CP_LOAD_STATE6

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | DST_OFF[13:0] uint; STATE_TYPE[15:14] enum a6xx_state_type; STATE_SRC[17:16] enum a6xx_state_src; STATE_BLOCK[21:18] enum a6xx_state_block; NUM_UNIT[31:22] uint |
| 1 | 1 | 32 | EXT_SRC_ADDR[31:2] uint (value>>2) |
| 1 | EXT_SRC_ADDR | 64 | value: address |
| 2 | 2 | 32 | EXT_SRC_ADDR_HI[31:0] uint (value>>0) |

### CP_MEMCPY

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | DWORDS[31:0] uint |
| 1 | 1 | 32 | SRC_LO[31:0] hex |
| 2 | 2 | 32 | SRC_HI[31:0] hex |
| 3 | 3 | 32 | DST_LO[31:0] hex |
| 4 | 4 | 32 | DST_HI[31:0] hex |

### CP_MEM_TO_MEM

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | NEG_A[0] boolean; NEG_B[1] boolean; NEG_C[2] boolean; DOUBLE[29] boolean; WAIT_FOR_MEM_WRITES[30] boolean; WAIT_CACHE_FLUSH[31] boolean |
| 1 | DST | 64 | value: waddress |
| 3 | SRC_A | 64 | value: address |
| 5 | SRC_B | 64 | value: address |
| 7 | SRC_C | 64 | value: address |

### CP_MEM_TO_OC_MEM

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | CNT[5:0] uint |
| 1 | 1 | 32 | OFFSET[5:0] uint |
| 2 | 2 | 32 | SRC[31:0] uint |
| 3 | 3 | 32 | SRC_HI[31:0] uint |

### CP_MEM_TO_REG

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG[17:0] hex; ONE_REG_WR[18] boolean; CNT[29:19] uint; SHIFT_BY_2[30] boolean; WAIT_CACHE_FLUSH[31] boolean |
| 1 | SRC | 64 | value: address |

### CP_MEM_WRITE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | ADDR | 64 | value: address |

### CP_MODIFY_TIMESTAMP

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | ADD[7:0] uint; OP[31:28] enum timestamp_op |

### CP_PERFCOUNTER_ACTION

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | 1 | 32 | ADDR_0_LO[31:0] uint |
| 2 | 2 | 32 | ADDR_0_HI[31:0] uint |

### CP_REG_RMW

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | DST_REG[17:0] hex; DST_SCRATCH[19] boolean; SKIP_WAIT_FOR_ME[23] boolean; ROTATE[28:24] uint; SRC1_ADD[29] boolean; SRC1_IS_REG[30] boolean; SRC0_IS_REG[31] boolean |
| 1 | 1 | 32 | SRC0[31:0] uint |
| 2 | 2 | 32 | SRC1[31:0] uint |

### CP_REG_TEST

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG[17:0] uint (when SOURCE_REG); OC_MEM_OFFSET[17:0] uint (when SOURCE_OC_MEM); SOURCE[18] enum source_type (selects layout); BIT[24:20] uint; SKIP_WAIT_FOR_ME[25] boolean; PRED_BIT[30:26] uint; PRED_UPDATE[31] boolean |
| 1 | PRED_MASK | 32 | value: hex |
| 2 | PRED_VAL | 32 | value: hex |

### CP_REG_TO_MEM

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG[17:0] hex; CNT[29:18] uint; IS_64B[30] boolean; ACCUMULATE[31] boolean |
| 1 | DEST | 64 | value: address |

### CP_REG_TO_MEM_OFFSET_MEM

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG[17:0] hex; CNT[29:18] uint; IS_64B[30] boolean; ACCUMULATE[31] boolean |
| 1 | DEST | 64 | value: waddress |
| 3 | OFFSET | 64 | value: waddress |

### CP_REG_TO_MEM_OFFSET_REG

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG[17:0] hex; CNT[29:18] uint; IS_64B[30] boolean; ACCUMULATE[31] boolean |
| 1 | DEST | 64 | value: waddress |
| 3 | 3 | 32 | OFFSET0[17:0] hex; OFFSET0_SCRATCH[19] boolean |

### CP_REG_TO_SCRATCH

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG[17:0] hex; SCRATCH[22:20] uint; CNT[26:24] uint; SKIP_WAIT_FOR_ME[27] boolean |

### CP_REG_WRITE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | TRACKER[3:0] enum reg_tracker |
| 1 | 1 | 32 |  |
| 2 | 2 | 32 |  |

### CP_RESET_CONTEXT_STATE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | CLEAR_ON_CHIP_TS[0] boolean; CLEAR_RESOURCE_TABLE[1] boolean; CLEAR_BV_BR_COUNTER[2] boolean; RESET_GLOBAL_LOCAL_TS[3] boolean |

### CP_RESOURCE_LIST

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | BV_COUNT | 32 | value: uint |

### CP_RESOURCE_LIST_BR

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | BR_COUNT[23:0] uint; OVERFLOW_ONCHIP_ADDR[26:24] uint; OVERFLOW[31] boolean |

### CP_SCOPE_CNTL

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | DISABLE_PREEMPTION[0] boolean; SCOPE[31:28] enum cp_scope |

### CP_SCRATCH_TO_REG

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG[17:0] hex; UNK18[18] boolean; SCRATCH[22:20] uint; CNT[26:24] uint |

### CP_SCRATCH_WRITE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | SCRATCH[22:20] uint |

### CP_SEND_ME_TO_AQE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | OPCODE[3:0] enum aqe_opcode (selects layout) |
| 1 | RAYGEN_SBT (when AQE_TRACE_RAYS_0) | 64 | value: address |
| 1 | RAYGEN_SBT (when AQE_TRACE_RAYS_1) | 64 | value: address |
| 1 | INDIRECT_COMMAND (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: address |
| 1 | RAYGEN_SBT (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: address |
| 1 | NGROUPSX (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 1 | NGROUPS (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 2 | NGROUPSY (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 3 | WIDTH (when AQE_TRACE_RAYS_0) | 32 | value: uint |
| 3 | WIDTH (when AQE_TRACE_RAYS_1) | 32 | value: uint |
| 3 | GLOBAL_COUNT_0 (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: waddress |
| 3 | INDIRECT_COMMAND (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: address |
| 3 | NGROUPSZ (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 3 | SHADER_DESCRIPTOR (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 4 | HEIGHT (when AQE_TRACE_RAYS_0) | 32 | value: uint |
| 4 | HEIGHT (when AQE_TRACE_RAYS_1) | 32 | value: uint |
| 4 | SHADER_DESCRIPTOR (when AQE_DISPATCH_MESH) | 64 | value: address |
| 5 | DEPTH (when AQE_TRACE_RAYS_0) | 32 | value: uint |
| 5 | DEPTH (when AQE_TRACE_RAYS_1) | 32 | value: uint |
| 5 | GLOBAL_COUNT_1 (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: waddress |
| 5 | GLOBAL_COUNT_0 (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: waddress |
| 5 | 5 (when AQE_DISPATCH_MESH_INDIRECT) | 32 | ENABLE[0] boolean; VIEWS[5:1] uint; VIEWMASK[21:6] hex; DISABLEMULTIPOS[22] boolean |
| 6 | GLOBAL_COUNT_0 (when AQE_TRACE_RAYS_0) | 64 | value: waddress |
| 6 | GLOBAL_COUNT_0 (when AQE_TRACE_RAYS_1) | 64 | value: waddress |
| 6 | 6 (when AQE_DISPATCH_MESH) | 32 | ENABLE[0] boolean; VIEWS[5:1] uint; VIEWMASK[21:6] hex; DISABLEMULTIPOS[22] boolean |
| 6 | 6 (when AQE_DISPATCH_MESH_INDIRECT) | 32 |  |
| 7 | SLOT_COUNT (when AQE_TRACE_RAYS_INDIRECT2) | 32 | value: uint |
| 7 | GLOBAL_COUNT_1 (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: waddress |
| 7 | 7 (when AQE_DISPATCH_MESH) | 32 |  |
| 7 | TASK_PER_CHUNK (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 8 | GLOBAL_COUNT_1 (when AQE_TRACE_RAYS_0) | 64 | value: waddress |
| 8 | GLOBAL_COUNT_1 (when AQE_TRACE_RAYS_1) | 64 | value: waddress |
| 8 | SLOT_TO_SHADER (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: waddress |
| 8 | TASK_PER_CHUNK (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 8 | MESH_PER_CHUNK (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 9 | SLOT_COUNT (when AQE_TRACE_RAYS_INDIRECT) | 32 | value: uint |
| 9 | MESH_PER_CHUNK (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 9 | PRIM_COUNT_BASE (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 10 | SLOT_COUNT (when AQE_TRACE_RAYS_0) | 32 | value: uint |
| 10 | SLOT_COUNT (when AQE_TRACE_RAYS_1) | 32 | value: uint |
| 10 | SHADER_TO_SLOT (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: waddress |
| 10 | SLOT_TO_SHADER (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: waddress |
| 10 | PRIM_COUNT_BASE (when AQE_DISPATCH_MESH) | 64 | value: address |
| 11 | SLOT_TO_SHADER (when AQE_TRACE_RAYS_0) | 64 | value: waddress |
| 11 | SLOT_TO_SHADER (when AQE_TRACE_RAYS_1) | 64 | value: waddress |
| 11 | PRIM_COUNT_SIZE (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 12 | COUNTS (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: waddress |
| 12 | SHADER_TO_SLOT (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: waddress |
| 12 | PRIM_COUNT_SIZE (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 12 | INDEX_BASE (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 13 | SHADER_TO_SLOT (when AQE_TRACE_RAYS_0) | 64 | value: waddress |
| 13 | SHADER_TO_SLOT (when AQE_TRACE_RAYS_1) | 64 | value: waddress |
| 13 | INDEX_BASE (when AQE_DISPATCH_MESH) | 64 | value: address |
| 14 | MAX_THREADS (when AQE_TRACE_RAYS_INDIRECT2) | 32 | value: uint |
| 14 | COUNTS (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: waddress |
| 14 | INDEX_SIZE (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 15 | COUNTS (when AQE_TRACE_RAYS_0) | 64 | value: waddress |
| 15 | COUNTS (when AQE_TRACE_RAYS_1) | 64 | value: waddress |
| 15 | PENDING_THREAD_IDS (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: waddress |
| 15 | INDEX_SIZE (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 15 | VARYING_BASE (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 16 | MAX_THREADS (when AQE_TRACE_RAYS_INDIRECT) | 32 | value: uint |
| 16 | VARYING_BASE (when AQE_DISPATCH_MESH) | 64 | value: address |
| 17 | MAX_THREADS (when AQE_TRACE_RAYS_0) | 32 | value: uint |
| 17 | MAX_THREADS (when AQE_TRACE_RAYS_1) | 32 | value: uint |
| 17 | SCRATCH0_SIZE (when AQE_TRACE_RAYS_INDIRECT2) | 32 | value: uint |
| 17 | PENDING_THREAD_IDS (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: waddress |
| 17 | VARYING_SIZE (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 18 | PENDING_THREAD_IDS (when AQE_TRACE_RAYS_0) | 64 | value: waddress |
| 18 | PENDING_THREAD_IDS (when AQE_TRACE_RAYS_1) | 64 | value: waddress |
| 18 | SCRATCH0 (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: waddress |
| 18 | VARYING_SIZE (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 18 | PRIMITIVE_VARYING_BASE (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 19 | SCRATCH0_SIZE (when AQE_TRACE_RAYS_INDIRECT) | 32 | value: uint |
| 19 | PRIMITIVE_VARYING_BASE (when AQE_DISPATCH_MESH) | 64 | value: address |
| 20 | SCRATCH0_SIZE (when AQE_TRACE_RAYS_0) | 32 | value: uint |
| 20 | SCRATCH0_SIZE (when AQE_TRACE_RAYS_1) | 32 | value: uint |
| 20 | SCRATCH1_SIZE (when AQE_TRACE_RAYS_INDIRECT2) | 32 | value: uint |
| 20 | SCRATCH0 (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: waddress |
| 20 | PRIMITIVE_VARYING_SIZE (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 21 | SCRATCH0 (when AQE_TRACE_RAYS_0) | 64 | value: waddress |
| 21 | SCRATCH0 (when AQE_TRACE_RAYS_1) | 64 | value: waddress |
| 21 | SCRATCH1 (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: waddress |
| 21 | PRIMITIVE_VARYING_SIZE (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 21 | MESH_VIS_BASE (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 22 | SCRATCH1_SIZE (when AQE_TRACE_RAYS_INDIRECT) | 32 | value: uint |
| 22 | MESH_VIS_BASE (when AQE_DISPATCH_MESH) | 64 | value: address |
| 23 | SCRATCH1_SIZE (when AQE_TRACE_RAYS_0) | 32 | value: uint |
| 23 | SCRATCH1_SIZE (when AQE_TRACE_RAYS_1) | 32 | value: uint |
| 23 | SHADER_IB_ADDRS (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: address |
| 23 | SCRATCH1 (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: waddress |
| 23 | MESH_VIS_SIZE (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 24 | SCRATCH1 (when AQE_TRACE_RAYS_0) | 64 | value: waddress |
| 24 | SCRATCH1 (when AQE_TRACE_RAYS_1) | 64 | value: waddress |
| 24 | MESH_VIS_SIZE (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 24 | PAYLOAD_BASE (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 25 | SHADER_IB_LENGTHS (when AQE_TRACE_RAYS_INDIRECT2) | 64 | value: address |
| 25 | SHADER_IB_ADDRS (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: address |
| 25 | PAYLOAD_BASE (when AQE_DISPATCH_MESH) | 64 | value: address |
| 26 | SHADER_IB_ADDRS (when AQE_TRACE_RAYS_0) | 64 | value: address |
| 26 | SHADER_IB_ADDRS (when AQE_TRACE_RAYS_1) | 64 | value: address |
| 26 | PAYLOAD_SIZE (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 27 | SHADER_IB_LENGTHS (when AQE_TRACE_RAYS_INDIRECT) | 64 | value: address |
| 27 | PAYLOAD_SIZE (when AQE_DISPATCH_MESH) | 32 | value: uint |
| 27 | MESH_COUNT_BASE (when AQE_DISPATCH_MESH_INDIRECT) | 64 | value: address |
| 28 | SHADER_IB_LENGTHS (when AQE_TRACE_RAYS_0) | 64 | value: address |
| 28 | SHADER_IB_LENGTHS (when AQE_TRACE_RAYS_1) | 64 | value: address |
| 28 | MESH_COUNT_BASE (when AQE_DISPATCH_MESH) | 64 | value: address |
| 29 | MESH_COUNT_SIZE (when AQE_DISPATCH_MESH_INDIRECT) | 32 | value: uint |
| 30 | MESH_COUNT_SIZE (when AQE_DISPATCH_MESH) | 32 | value: uint |

### CP_SET_AMBLE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | ADDR | 64 | value: address |
| 2 | 2 | 32 | DWORDS[19:0] uint; TYPE[21:20] enum amble_type |

### CP_SET_BIN

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 |  |
| 1 | 1 | 32 | X1[15:0] uint; Y1[31:16] uint |
| 2 | 2 | 32 | X2[15:0] uint; Y2[31:16] uint |

### CP_SET_BIN_DATA

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | BIN_DATA_ADDR[31:0] hex |
| 1 | 1 | 32 | BIN_SIZE_ADDRESS[31:0] uint |

### CP_SET_BIN_DATA5

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | VSC_MASK[15:0] hex; VSC_SIZE[21:16] uint; VSC_N[26:22] uint; ABS_MASK[28] enum a7xx_abs_mask_mode (selects layout) |
| 1 | BIN_DATA_ADDR (when NO_ABS_MASK) | 64 | value: address |
| 1 | ABS_MASK (when ABS_MASK) | 32 |  |
| 2 | BIN_DATA_ADDR (when ABS_MASK) | 64 | value: address |
| 3 | BIN_SIZE_ADDR (when NO_ABS_MASK) | 64 | value: address |
| 4 | BIN_SIZE_ADDR (when ABS_MASK) | 64 | value: address |
| 5 | BIN_PRIM_STRM (when NO_ABS_MASK) | 64 | value: address |
| 6 | BIN_PRIM_STRM (when ABS_MASK) | 64 | value: address |
| 7 | 7 (when NO_ABS_MASK) | 64 |  |
| 8 | 8 (when ABS_MASK) | 64 |  |
| 9 | 9 (when NO_ABS_MASK) | 64 |  |
| 10 | 10 (when ABS_MASK) | 64 |  |

### CP_SET_BIN_DATA5_OFFSET

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | VSC_MASK[15:0] hex; VSC_SIZE[21:16] uint; VSC_N[26:22] uint; ABS_MASK[28] enum a7xx_abs_mask_mode (selects layout) |
| 1 | 1 (when NO_ABS_MASK) | 32 | BIN_DATA_OFFSET[31:0] uint |
| 1 | ABS_MASK (when ABS_MASK) | 32 |  |
| 2 | 2 (when NO_ABS_MASK) | 32 | BIN_SIZE_OFFSET[31:0] uint |
| 2 | 2 (when ABS_MASK) | 32 | BIN_DATA_OFFSET[31:0] uint |
| 3 | 3 (when NO_ABS_MASK) | 32 | BIN_DATA2_OFFSET[31:0] uint |
| 3 | 3 (when ABS_MASK) | 32 | BIN_SIZE_OFFSET[31:0] uint |
| 4 | 4 (when ABS_MASK) | 32 | BIN_DATA2_OFFSET[31:0] uint |

### CP_SET_DRAW_PREDICATE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | SRC[7:4] enum cp_set_draw_predicate_src; TEST[8] enum cp_draw_pred_test |
| 1 | MEM_ADDR | 64 | value: address |

### CP_SET_DRAW_STATE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | ENTRY(0..99)_0 (stride 3) | 32 | COUNT[15:0] uint; DIRTY[16] boolean; DISABLE[17] boolean; DISABLE_ALL_GROUPS[18] boolean; BINNING[20] boolean; GMEM[21] boolean; SYSMEM[22] boolean; GROUP_ID[29:24] uint |
| 1 | ENTRY(0..99)_ADDR (stride 3) | 64 | value: address |
| 1 | ENTRY(0..99)_1 (stride 3) | 32 | ADDR_LO[31:0] hex |
| 2 | ENTRY(0..99)_2 (stride 3) | 32 | ADDR_HI[31:0] hex |

### CP_SET_MARKER

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | MARKER_MODE[8] enum set_marker_mode (selects layout); MODE[3:0] enum a6xx_marker (when SET_RENDER_MODE); USES_GMEM[4] boolean (when SET_RENDER_MODE); IFPC_MODE[0] enum a6xx_ifpc_mode (when SET_IFPC_MODE); SHADER_USES_RT[9] boolean; RT_WA_START[10] boolean; RT_WA_END[11] boolean |

### CP_SET_MVIZ_DATA

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | BASE | 64 | value: address |
| 2 | STRIDE | 32 | value: uint |
| 3 | OFFSET | 32 | value: uint |
| 4 | 4 | 32 | MVIZ_EN[0] boolean |
| 5 | SIZE | 32 | value: uint |

### CP_SET_PSEUDO_REG

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | ENTRY(0..99)_0 (stride 3) | 32 | PSEUDO_REG[10:0] enum pseudo_reg |
| 1 | ENTRY(0..99)_1 (stride 3) | 32 | LO[31:0] uint |
| 2 | ENTRY(0..99)_2 (stride 3) | 32 | HI[31:0] uint |

### CP_SET_RENDER_MODE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | MODE[8:0] enum render_mode_cmd |
| 1 | 1 | 32 | ADDR_0_LO[31:0] uint |
| 2 | 2 | 32 | ADDR_0_HI[31:0] uint |
| 3 | 3 | 32 | VSC_ENABLE[3] boolean; GMEM_ENABLE[4] boolean |
| 4 | 4 | 32 |  |
| 5 | 5 | 32 | ADDR_1_LEN[31:0] uint |
| 6 | 6 | 32 | ADDR_1_LO[31:0] uint |
| 7 | 7 | 32 | ADDR_1_HI[31:0] uint |

### CP_SMMU_TABLE_UPDATE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | TTBR0_LO[31:0] uint |
| 1 | 1 | 32 | TTBR0_HI[15:0] uint; ASID[31:16] uint |
| 2 | 2 | 32 | CONTEXTIDR[31:0] uint |
| 3 | 3 | 32 | CONTEXTBANK[31:0] uint |

### CP_START_BIN

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | BIN_COUNT | 32 | value: uint |
| 1 | PREFIX_ADDR | 64 | value: address |
| 3 | PREFIX_DWORDS | 32 |  |
| 4 | BODY_DWORDS | 32 |  |

### CP_THREAD_CONTROL

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | THREAD[1:0] enum cp_thread; CONCURRENT_BIN_DISABLE[27] boolean; SYNC_THREADS[31] boolean |

### CP_WAIT_MEM_GTE

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | RESERVED[31:0] hex |
| 1 | POLL_ADDR | 64 | value: address |
| 3 | 3 | 32 | REF[31:0] uint |

### CP_WAIT_REG_MEM

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | FUNCTION[2:0] enum cp_cond_function; SIGNED_COMPARE[3] boolean; POLL[5:4] enum poll_memory_type; WRITE_MEMORY[8] boolean |
| 1 | POLL_ADDR | 64 | value: address |
| 3 | 3 | 32 | REF[31:0] uint |
| 4 | 4 | 32 | MASK[31:0] uint |
| 5 | 5 | 32 | DELAY_LOOP_CYCLES[31:0] uint |

### CP_WAIT_TIMESTAMP

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | WAIT_VALUE_SRC[1:0] enum ts_wait_value_src; WAIT_DST[4] enum ts_wait_type (selects layout) |
| 1 | ADDR (when TS_WAIT_RAM) | 64 | value: address |
| 1 | ONCHIP_ADDR_0 (when TS_WAIT_ONCHIP) | 32 |  |
| 3 | SRC_0 | 32 |  |
| 4 | SRC_1 | 32 |  |

### CP_WAIT_TWO_REGS

| Dword | Name | Width | Fields |
|---|---|---|---|
| 0 | 0 | 32 | REG0[17:0] hex |
| 1 | 1 | 32 | REG1[17:0] hex |
| 2 | 2 | 32 | REF[31:0] uint |

## CP-internal register spaces

These spaces are only visible to the SQE firmware (control registers are reached with the `$addr`/`$data`
mechanism of the microcode, pipe registers with the high byte of `$addr`). They are listed for firmware work and
for decoding firmware; a driver never touches them directly.

### A7XX_CONTROL_REG

Offsets in this table are register numbers within the space.

| Dword | Name | Width | Fields |
|---|---|---|---|
| 1 | RB_RPTR | 32 |  |
| 4 | PREEMPT_INSTR | 32 |  |
| 16 | IB1_BASE | 64 |  |
| 18 | IB1_DWORDS | 32 |  |
| 20 | IB2_BASE | 64 |  |
| 22 | IB2_DWORDS | 32 |  |
| 24 | IB3_BASE | 64 |  |
| 26 | IB3_DWORDS | 32 |  |
| 28 | MEM_READ_ADDR | 64 |  |
| 30 | MEM_READ_DWORDS | 32 |  |
| 48 | WFI_PEND_INCR | 32 |  |
| 49 | QUERY_PEND_INCR | 32 |  |
| 50 | CACHE_CLEAN_PEND_INCR | 32 |  |
| 54 | REG_WRITE_ADDR | 32 |  |
| 55 | REG_WRITE | 32 |  |
| 56 | REG_READ_DWORDS | 32 |  |
| 57 | REG_READ_ADDR | 32 |  |
| 58 | CACHE_CLEAN_PEND_CTR | 32 |  |
| 62 | WFI_PEND_CTR | 32 |  |
| 63 | QUERY_PEND_CTR | 32 |  |
| 65 | DRAW_STATE_SEL | 32 |  |
| 66 | SDS_BASE | 64 |  |
| 68 | SDS_DWORDS | 32 |  |
| 69 | DRAW_STATE_BASE | 64 |  |
| 71 | DRAW_STATE_HDR | 32 |  |
| 73 | DRAW_STATE_ACTIVE_BITMASK | 32 |  |
| 75 | MODE_BITMASK | 32 |  |
| 76 | DRAW_STATE_SET_HDR | 32 |  |
| 77 | DRAW_STATE_SET_PENDING | 32 |  |
| 79 | DRAW_STATE_SET_BASE | 64 |  |
| 84 | IB_LEVEL | 32 |  |
| 88 | LOAD_STORE_HI | 32 |  |
| 91 | REG_READ_TEST_RESULT | 32 | READY[0] boolean; VIOLATION[2] boolean; CLUSTER[6:4] uint |
| 93 | PERFCNTR_CNTL | 32 | NUM_PREEMPTIONS[1:0] enum sqe_perfcntr_cntl; PREEMPTION_REACTION_DELAY[3:2] enum sqe_perfcntr_cntl; PREEMPTION_SWITCH_OUT_TIME[5:4] enum sqe_perfcntr_cntl; PREEMPTION_SWITCH_IN_TIME[7:6] enum sqe_perfcntr_cntl; DEAD_DRAWS_IN_BIN_RENDER[9:8] enum sqe_perfcntr_cntl; PREDICATED_DRAWS_KILLED[11:10] enum sqe_perfcntr_cntl; ZPASS_DONE[15:14] enum sqe_perfcntr_cntl; CONTEXT_DONE[17:16] enum sqe_perfcntr_cntl; CACHE_FLUSH[19:18] enum sqe_perfcntr_cntl; LONG_PREEMPTIONS[21:20] enum sqe_perfcntr_cntl; VSD_DECODE_STARVE[23:22] enum sqe_perfcntr_cntl; SYNC_STALL[25:24] enum sqe_perfcntr_cntl; PM4_WFI_STALL[27:26] enum sqe_perfcntr_cntl; SYS_WFI_STALL[29:28] enum sqe_perfcntr_cntl |
| 96 | PACKET_TABLE_WRITE_ADDR | 32 |  |
| 97 | PACKET_TABLE_WRITE | 32 |  |
| 110 | PREEMPTION_TIMER | 32 |  |
| 111 | PREEMPTION_TIMER_CNTL | 32 | RUNNING[0] boolean |
| 112 | CONTEXT_SWITCH_CNTL | 32 |  |
| 113 | PREEMPT_ENABLE | 32 |  |
| 114 | PREEMPT_TRIGGER | 32 |  |
| 117 | SECURE_MODE | 32 |  |
| 120 | PREEMPT_COOKIE | 32 |  |
| 152 | MARKER | 32 |  |
| 160 | LOAD_STORE_RANGE_MIN | 32 |  |
| 161 | LOAD_STORE_RANGE_LEN | 32 |  |
| 177 | COPROCESSOR_LOCK | 32 |  |
| 212 | APERTURE_CNTL | 32 |  |
| 213 | APERTURE_CNTL_PREEMPT | 32 | USEPREEMPTREG[16] boolean; PIPE[13:12] uint; CLUSTER[10:8] uint; CONTEXT[5:4] uint |
| 214 | BV_INSTR_BASE | 64 |  |
| 216 | BV_CNTL | 32 |  |
| 217 | LPAC_INSTR_BASE | 64 |  |
| 219 | LPAC_CNTL | 32 |  |
| 226 | GLOBAL_TIMESTAMP | 32 |  |
| 227 | LOCAL_TIMESTAMP | 32 |  |
| 575 | THREAD_SYNC | 32 |  |

### A7XX_GEN3_CONTROL_REG

Offsets in this table are register numbers within the space.

| Dword | Name | Width | Fields |
|---|---|---|---|
| 20 | COPROCESSOR_LOCK | 32 |  |
| 24 | REG_WRITE_ADDR | 32 |  |
| 25 | REG_WRITE | 32 |  |
| 26 | REG_READ_DWORDS | 32 |  |
| 27 | REG_READ_ADDR | 32 |  |
| 28 | APERTURE_CNTL | 32 |  |
| 29 | APERTURE_CNTL_PREEMPT | 32 |  |
| 32 | IB1_BASE | 64 |  |
| 34 | IB1_DWORDS | 32 |  |
| 36 | IB2_BASE | 64 |  |
| 38 | IB2_DWORDS | 32 |  |
| 39 | IB2_BASE_HI_PREEMPTION | 32 |  |
| 40 | IB3_BASE | 64 |  |
| 42 | IB3_DWORDS | 32 |  |
| 44 | MEM_READ_ADDR | 64 |  |
| 46 | MEM_READ_DWORDS | 32 |  |
| 47 | MEM_READ_ADDR_HI_PREEMPTION | 32 |  |
| 61 | IB_LEVEL | 32 |  |
| 91 | MODE_BITMASK | 32 |  |
| 112 | PACKET_TABLE_WRITE_ADDR | 32 |  |
| 113 | PACKET_TABLE_WRITE | 32 |  |
| 122 | LOAD_STORE_HI | 32 |  |
| 128 | BV_INSTR_BASE | 64 |  |
| 130 | BV_CNTL | 32 |  |
| 131 | LPAC_INSTR_BASE | 64 |  |
| 133 | LPAC_CNTL | 32 |  |
| 162 | LOAD_STORE_RANGE_MIN | 32 |  |
| 163 | LOAD_STORE_RANGE_LEN | 32 |  |
| 168 | REG_READ_TEST_RESULT | 32 | READY[0] boolean; VIOLATION[2] boolean; CLUSTER[6:4] uint |
| 176 | WFI_PEND_INCR | 32 |  |
| 177 | QUERY_PEND_INCR | 32 |  |
| 178 | WFI_PEND_CTR | 32 |  |
| 179 | QUERY_PEND_CTR | 32 |  |
| 180 | CACHE_CLEAN_PEND_INCR | 32 |  |
| 184 | CACHE_CLEAN_PEND_CTR | 32 |  |
| 201 | PERFCNTR_CNTL | 32 | NUM_PREEMPTIONS[1:0] enum sqe_perfcntr_cntl; PREEMPTION_REACTION_DELAY[3:2] enum sqe_perfcntr_cntl; PREEMPTION_SWITCH_OUT_TIME[5:4] enum sqe_perfcntr_cntl; PREEMPTION_SWITCH_IN_TIME[7:6] enum sqe_perfcntr_cntl; DEAD_DRAWS_IN_BIN_RENDER[9:8] enum sqe_perfcntr_cntl; PREDICATED_DRAWS_KILLED[11:10] enum sqe_perfcntr_cntl; ZPASS_DONE[15:14] enum sqe_perfcntr_cntl; CONTEXT_DONE[17:16] enum sqe_perfcntr_cntl; CACHE_FLUSH[19:18] enum sqe_perfcntr_cntl; LONG_PREEMPTIONS[21:20] enum sqe_perfcntr_cntl; VSD_DECODE_STARVE[23:22] enum sqe_perfcntr_cntl; SYNC_STALL[25:24] enum sqe_perfcntr_cntl; PM4_WFI_STALL[27:26] enum sqe_perfcntr_cntl; SYS_WFI_STALL[29:28] enum sqe_perfcntr_cntl |
| 257 | COMPLETED_BR_COUNT | 32 |  |
| 258 | COMPLETED_BV_COUNT | 32 |  |
| 259 | TIMESTAMP_SUM | 32 |  |
| 260 | GLOBAL_TIMESTAMP | 32 |  |
| 261 | LOCAL_TIMESTAMP | 32 |  |
| 305 | CONTEXT_SWITCH_CNTL | 32 |  |
| 306 | PREEMPT_COOKIE | 32 |  |
| 307 | PREEMPT_ENABLE | 32 |  |
| 308 | PREEMPT_TRIGGER | 32 |  |
| 310 | SECURE_MODE | 32 |  |
| 312 | MARKER | 32 |  |
| 320 | PREEMPTION_TIMER | 32 |  |
| 321 | PREEMPTION_TIMER_CNTL | 32 | RUNNING[0] boolean |
| 622 | AQE1_PREEMPT_BASE | 64 |  |
| 629 | AQE0_PREEMPT_BASE | 64 |  |
| 639 | THREAD_SYNC | 32 |  |

### A7XX_PIPE_REG

Offsets in this table are register numbers within the space.

| Dword | Name | Width | Fields |
|---|---|---|---|
| 129 | WFI_PEND_DECR | 32 |  |
| 130 | QUERY_PEND_DECR | 32 |  |
| 132 | WAIT_MEM_WRITES | 32 |  |
| 135 | WAIT_FOR_IDLE | 32 |  |
| 160 | NRT_ADDR | 64 |  |
| 162 | NRT_DATA | 32 |  |
| 231 | EVENT_CMD | 32 | EVENT_TYPE[2:0] enum a7xx_event_type; TS_WRITE_COUNT[4:3] uint; INC_BR_COUNT[11] boolean; INC_BV_COUNT[12] boolean; CACHE_CLEAN_PEND_DECR[13] boolean; INC_BR_BV_COUNT[17] boolean |
| 232 | EVENT_TS_ADDR | 64 |  |
| 234 | EVENT_TS_CTRL | 32 | MEMSPACE[2:0] enum a7xx_ts_memspace; VALUE[5:3] enum a7xx_ts_value; INTERRUPT[6] boolean; IRQNO[11:7] uint |
| 235 | EVENT_TS_DATA | 64 |  |

## Enumerations

### cp_blit_cmd

| Value | Name |
|---|---|
| 0 | BLIT_OP_FILL |
| 1 | BLIT_OP_COPY |
| 3 | BLIT_OP_SCALE |

### cp_br_resource_encoding

| Value | Name |
|---|---|
| 0 | BR_RES_DIRECT |
| 2 | BR_RES_INDIRECT_READ |
| 3 | BR_RES_INDIRECT_WRITE |

### pipe_count_op

| Value | Name |
|---|---|
| 0x1 | PIPE_CLEAR_BV_BR |
| 0x2 | PIPE_SET_BR_OFFSET |
| 0x3 | PIPE_BR_WAIT_FOR_BV |
| 0x4 | PIPE_BV_WAIT_FOR_BR |

### cp_bv_resource_encoding

| Value | Name |
|---|---|
| 0 | BV_RES_DIRECT |
| 1 | BV_RES_INDIRECT_READ |
| 2 | BV_RES_LRZ |
| 3 | BV_RES_INDIRECT_WRITE |

### compare_mode

| Value | Name |
|---|---|
| 1 | PRED_TEST |
| 2 | REG_COMPARE |
| 3 | RENDER_MODE |
| 4 | REG_COMPARE_IMM |
| 5 | THREAD_MODE |

### cp_cond_function

| Value | Name |
|---|---|
| 0 | WRITE_ALWAYS |
| 1 | WRITE_LT |
| 2 | WRITE_LE |
| 3 | WRITE_EQ |
| 4 | WRITE_NE |
| 5 | WRITE_GE |
| 6 | WRITE_GT |

### poll_memory_type

| Value | Name |
|---|---|
| 0 | POLL_REGISTER |
| 1 | POLL_MEMORY |
| 2 | POLL_SCRATCH |
| 3 | POLL_ON_CHIP |

### pc_di_primtype

| Value | Name |
|---|---|
| 0 | DI_PT_NONE |
| 1 | DI_PT_POINTLIST_PSIZE |
| 2 | DI_PT_LINELIST |
| 3 | DI_PT_LINESTRIP |
| 4 | DI_PT_TRILIST |
| 5 | DI_PT_TRIFAN |
| 6 | DI_PT_TRISTRIP |
| 7 | DI_PT_LINELOOP |
| 8 | DI_PT_RECTLIST |
| 9 | DI_PT_POINTLIST |
| 0xa | DI_PT_LINE_ADJ |
| 0xb | DI_PT_LINESTRIP_ADJ |
| 0xc | DI_PT_TRI_ADJ |
| 0xd | DI_PT_TRISTRIP_ADJ |
| 0x1f | DI_PT_PATCHES0 |
| 0x20 | DI_PT_PATCHES1 |
| 0x21 | DI_PT_PATCHES2 |
| 0x22 | DI_PT_PATCHES3 |
| 0x23 | DI_PT_PATCHES4 |
| 0x24 | DI_PT_PATCHES5 |
| 0x25 | DI_PT_PATCHES6 |
| 0x26 | DI_PT_PATCHES7 |
| 0x27 | DI_PT_PATCHES8 |
| 0x28 | DI_PT_PATCHES9 |
| 0x29 | DI_PT_PATCHES10 |
| 0x2a | DI_PT_PATCHES11 |
| 0x2b | DI_PT_PATCHES12 |
| 0x2c | DI_PT_PATCHES13 |
| 0x2d | DI_PT_PATCHES14 |
| 0x2e | DI_PT_PATCHES15 |
| 0x2f | DI_PT_PATCHES16 |
| 0x30 | DI_PT_PATCHES17 |
| 0x31 | DI_PT_PATCHES18 |
| 0x32 | DI_PT_PATCHES19 |
| 0x33 | DI_PT_PATCHES20 |
| 0x34 | DI_PT_PATCHES21 |
| 0x35 | DI_PT_PATCHES22 |
| 0x36 | DI_PT_PATCHES23 |
| 0x37 | DI_PT_PATCHES24 |
| 0x38 | DI_PT_PATCHES25 |
| 0x39 | DI_PT_PATCHES26 |
| 0x3a | DI_PT_PATCHES27 |
| 0x3b | DI_PT_PATCHES28 |
| 0x3c | DI_PT_PATCHES29 |
| 0x3d | DI_PT_PATCHES30 |
| 0x3e | DI_PT_PATCHES31 |

### pc_di_src_sel

| Value | Name |
|---|---|
| 0 | DI_SRC_SEL_DMA |
| 1 | DI_SRC_SEL_IMMEDIATE |
| 2 | DI_SRC_SEL_AUTO_INDEX |
| 3 | DI_SRC_SEL_AUTO_XFB |

### pc_di_vis_cull_mode

| Value | Name |
|---|---|
| 0 | IGNORE_VISIBILITY |
| 1 | USE_VISIBILITY |

### a4xx_index_size

| Value | Name |
|---|---|
| 0 | INDEX4_SIZE_8_BIT |
| 1 | INDEX4_SIZE_16_BIT |
| 2 | INDEX4_SIZE_32_BIT |

### a6xx_patch_type

| Value | Name |
|---|---|
| 0 | TESS_QUADS |
| 1 | TESS_TRIANGLES |
| 2 | TESS_ISOLINES |

### a6xx_draw_indirect_opcode

| Value | Name |
|---|---|
| 0x2 | INDIRECT_OP_NORMAL |
| 0x4 | INDIRECT_OP_INDEXED |
| 0x6 | INDIRECT_OP_INDIRECT_COUNT |
| 0x7 | INDIRECT_OP_INDIRECT_COUNT_INDEXED |
| 0x8 | INDIRECT_OP_MESH |

### pc_di_index_size

| Value | Name |
|---|---|
| 0 | INDEX_SIZE_IGN |
| 0 | INDEX_SIZE_16_BIT |
| 1 | INDEX_SIZE_32_BIT |
| 2 | INDEX_SIZE_8_BIT |
| None | INDEX_SIZE_INVALID |

### vgt_event_type

| Value | Name |
|---|---|
| 0x04 | CACHE_FLUSH_TS |
| 0x05 | CONTEXT_DONE |
| 0x09 | WRITE_PRIMITIVE_COUNTS |
| 0x0b | START_PRIMITIVE_CTRS |
| 0x0c | STOP_PRIMITIVE_CTRS |
| 0x15 | ZPASS_DONE |
| 0x16 | RB_DONE_TS |
| 0x0d | START_FRAGMENT_CTRS |
| 0x0e | STOP_FRAGMENT_CTRS |
| 0x0f | START_COMPUTE_CTRS |
| 0x10 | STOP_COMPUTE_CTRS |
| 0x11 | FLUSH_SO_0 |
| 0x12 | FLUSH_SO_1 |
| 0x13 | FLUSH_SO_2 |
| 0x14 | FLUSH_SO_3 |
| 0x1e | CCU_RESOLVE |
| 0x24 | LRZ_FLIP_BUFFER |
| 0x25 | LRZ_CLEAR |
| 0x26 | LRZ_CACHE_FLUSH |
| 0x28 | LRZ_CACHE_INVALIDATE |
| 0x29 | LRZ_Q_CACHE_INVALIDATE |
| 0x2a | BLIT_OP_SCALE_2D |
| 0x2b | CONTEXT_DONE_2D |
| 0x2c | VSC_BINNING_START |
| 0x2d | VSC_BINNING_END |
| 0x3f | DEBUG_LABEL |
| 0x01 | DUMMY_EVENT |
| 0x18 | CCU_INVALIDATE_DEPTH |
| 0x19 | CCU_INVALIDATE_COLOR |
| 0x1a | CCU_RESOLVE_CLEAN |
| 0x1c | CCU_FLUSH_DEPTH |
| 0x1d | CCU_FLUSH_COLOR |
| 0x1f | CCU_END_RESOLVE_GROUP |
| 0x20 | CCU_CLEAN_DEPTH |
| 0x21 | CCU_CLEAN_COLOR |
| 0x30 | CACHE_RESET |
| 0x31 | CACHE_CLEAN |
| 0x32 | CACHE_FLUSH7 |
| 0x33 | CACHE_INVALIDATE7 |
| 0x35 | SUBPASS_FENCE |

### event_write_src

| Value | Name |
|---|---|
| 0 | EV_WRITE_USER_32B |
| 1 | EV_WRITE_USER_64B |
| 2 | EV_WRITE_TIMESTAMP_SUM |
| 3 | EV_WRITE_ALWAYSON |
| 4 | EV_WRITE_REGS_CONTENT |

### event_write_dst

| Value | Name |
|---|---|
| 0 | EV_DST_RAM |
| 1 | EV_DST_ONCHIP |

### adreno_state_block

| Value | Name |
|---|---|
| 0 | SB_VERT_TEX |
| 1 | SB_VERT_MIPADDR |
| 2 | SB_FRAG_TEX |
| 3 | SB_FRAG_MIPADDR |
| 4 | SB_VERT_SHADER |
| 5 | SB_GEOM_SHADER |
| 6 | SB_FRAG_SHADER |
| 7 | SB_COMPUTE_SHADER |

### adreno_state_type

| Value | Name |
|---|---|
| 0 | ST_SHADER |
| 1 | ST_CONSTANTS |

### adreno_state_src

| Value | Name |
|---|---|
| 0 | SS_DIRECT |
| 2 | SS_INVALID_ALL_IC |
| 3 | SS_INVALID_PART_IC |
| 4 | SS_INDIRECT |
| 5 | SS_INDIRECT_TCM |
| 6 | SS_INDIRECT_STM |

### a4xx_state_block

| Value | Name |
|---|---|
| 0x0 | SB4_VS_TEX |
| 0x1 | SB4_HS_TEX |
| 0x2 | SB4_DS_TEX |
| 0x3 | SB4_GS_TEX |
| 0x4 | SB4_FS_TEX |
| 0x5 | SB4_CS_TEX |
| 0x6 | SB4_UBO |
| 0x7 | SB4_CS_UBO |
| 0x8 | SB4_VS_SHADER |
| 0x9 | SB4_HS_SHADER |
| 0xa | SB4_DS_SHADER |
| 0xb | SB4_GS_SHADER |
| 0xc | SB4_FS_SHADER |
| 0xd | SB4_CS_SHADER |
| 0xe | SB4_SSBO |
| 0xf | SB4_CS_SSBO |

### a4xx_state_type

| Value | Name |
|---|---|
| 0 | ST4_SHADER |
| 1 | ST4_CONSTANTS |
| 2 | ST4_UBO |

### a4xx_state_src

| Value | Name |
|---|---|
| 0 | SS4_DIRECT |
| 2 | SS4_INDIRECT |

### a6xx_state_block

| Value | Name |
|---|---|
| 0x0 | SB6_VS_TEX |
| 0x1 | SB6_HS_TEX |
| 0x2 | SB6_DS_TEX |
| 0x3 | SB6_GS_TEX |
| 0x4 | SB6_FS_TEX |
| 0x5 | SB6_CS_TEX |
| 0x8 | SB6_VS_SHADER |
| 0x9 | SB6_HS_SHADER |
| 0xa | SB6_DS_SHADER |
| 0xb | SB6_GS_SHADER |
| 0xc | SB6_FS_SHADER |
| 0xd | SB6_CS_SHADER |
| 0xe | SB6_UAV |
| 0xf | SB6_CS_UAV |

### a6xx_state_type

| Value | Name |
|---|---|
| 0 | ST6_SHADER |
| 1 | ST6_CONSTANTS |
| 2 | ST6_UBO |
| 3 | ST6_UAV |

### a6xx_state_src

| Value | Name |
|---|---|
| 0 | SS6_DIRECT |
| 1 | SS6_BINDLESS |
| 2 | SS6_INDIRECT |
| 3 | SS6_UBO |

### timestamp_op

| Value | Name |
|---|---|
| 0 | MODIFY_TIMESTAMP_CLEAR |
| 1 | MODIFY_TIMESTAMP_ADD_GLOBAL |
| 2 | MODIFY_TIMESTAMP_ADD_LOCAL |

### source_type

| Value | Name |
|---|---|
| 0 | SOURCE_REG |
| 1 | SOURCE_OC_MEM |

### reg_tracker

| Value | Name |
|---|---|
| 0x1 | TRACK_CNTL_REG |
| 0x2 | TRACK_RENDER_CNTL |
| 0x4 | UNK_EVENT_WRITE |
| 0x8 | TRACK_LRZ |

### cp_scope

| Value | Name |
|---|---|
| 0 | INTERRUPTS |

### aqe_opcode

| Value | Name |
|---|---|
| 1 | AQE_TRACE_RAYS_0 |
| 2 | AQE_TRACE_RAYS_1 |
| 3 | AQE_TRACE_RAYS_INDIRECT2 |
| 4 | AQE_TRACE_RAYS_INDIRECT |
| 5 | AQE_DISPATCH_MESH |
| 7 | AQE_DISPATCH_MESH_INDIRECT |

### amble_type

| Value | Name |
|---|---|
| 0 | PREAMBLE_AMBLE_TYPE |
| 1 | BIN_PREAMBLE_AMBLE_TYPE |
| 2 | POSTAMBLE_AMBLE_TYPE |
| 3 | KMD_AMBLE_TYPE |

### a7xx_abs_mask_mode

| Value | Name |
|---|---|
| 0x1 | ABS_MASK |
| 0x0 | NO_ABS_MASK |

### cp_set_draw_predicate_src

| Value | Name |
|---|---|
| 1 | PRED_SRC_QUERY_WAIT |
| 2 | PRED_SRC_QUERY_NOWAIT |
| 5 | PRED_SRC_MEM |

### cp_draw_pred_test

| Value | Name |
|---|---|
| 0 | NE_0_PASS |
| 1 | EQ_0_PASS |

### set_marker_mode

| Value | Name |
|---|---|
| 0 | SET_RENDER_MODE |
| 1 | SET_IFPC_MODE |

### a6xx_ifpc_mode

| Value | Name |
|---|---|
| 0 | IFPC_ENABLE |
| 1 | IFPC_DISABLE |

### a6xx_marker

| Value | Name |
|---|---|
| 1 | RM6_DIRECT_RENDER |
| 2 | RM6_BIN_VISIBILITY |
| 3 | RM6_BIN_DIRECT |
| 4 | RM6_BIN_RENDER_START |
| 5 | RM6_BIN_END_OF_DRAWS |
| 6 | RM6_BIN_RESOLVE |
| 7 | RM6_BIN_RENDER_END |
| 8 | RM6_COMPUTE |
| 12 | RM6_BLIT2DSCALE |
| 13 | RM6_IB1LIST_START |
| 14 | RM6_IB1LIST_END |
| 15 | RM7_BIN_VISIBILITY_END |
| 32 | RM8_DEPTH_PASS_START |
| 33 | RM8_DEPTH_PASS_END |
| 34 | RM8_SET_RENDER_TARGET |
| 35 | RM8_PGMEM_ON |
| 36 | RM8_PGMEM_OFF |

### pseudo_reg

| Value | Name |
|---|---|
| 0 | SMMU_INFO |
| 1 | NON_SECURE_SAVE_ADDR |
| 2 | SECURE_SAVE_ADDR |
| 3 | NON_PRIV_SAVE_ADDR |
| 4 | COUNTER |
| 8 | VSC_PIPE_DATA_DRAW_BASE |
| 9 | VSC_SIZE_BASE |
| 10 | VSC_PIPE_DATA_PRIM_BASE |
| 11 | UNK_STRM_ADDRESS |
| 12 | UNK_STRM_SIZE_ADDRESS |
| 16 | BINDLESS_BASE_0_ADDR |
| 17 | BINDLESS_BASE_1_ADDR |
| 18 | BINDLESS_BASE_2_ADDR |
| 19 | BINDLESS_BASE_3_ADDR |
| 20 | BINDLESS_BASE_4_ADDR |
| 21 | BINDLESS_BASE_5_ADDR |
| 22 | BINDLESS_BASE_6_ADDR |

### render_mode_cmd

| Value | Name |
|---|---|
| 1 | BYPASS |
| 2 | BINNING |
| 3 | GMEM |
| 5 | BLIT2D |
| 7 | BLIT2DSCALE |
| 8 | END2D |

### cp_thread

| Value | Name |
|---|---|
| 1 | CP_SET_THREAD_BR |
| 2 | CP_SET_THREAD_BV |
| 3 | CP_SET_THREAD_BOTH |

### ts_wait_value_src

| Value | Name |
|---|---|
| 0 | TS_WAIT_GE_32B |
| 1 | TS_WAIT_GE_64B |
| 2 | TS_WAIT_GE_TIMESTAMP_SUM |

### ts_wait_type

| Value | Name |
|---|---|
| 0 | TS_WAIT_RAM |
| 1 | TS_WAIT_ONCHIP |

### sqe_perfcntr_cntl

| Value | Name |
|---|---|
| 1 | INCR |
| 2 | START |
| 3 | STOP |

### a7xx_event_type

| Value | Name |
|---|---|
| 1 | EVENT |
| 2 | DRAW |
| 3 | DISPATCH |
| 4 | BLIT |

### a7xx_ts_memspace

| Value | Name |
|---|---|
| 0 | NO_MEMORY |
| 1 | EXTERNAL_MEMORY |
| 2 | ON_CHIP_MEMORY |
| 3 | CLEAR_RENDER_RESOURCE |
| 4 | CLEAR_LRZ_RESOURCE |

### a7xx_ts_value

| Value | Name |
|---|---|
| 0 | NO_VALUE |
| 1 | VALUE_DATA_32B |
| 2 | VALUE_DATA_64B |
| 3 | ALWAYS_ON |
| 4 | REGISTER |
