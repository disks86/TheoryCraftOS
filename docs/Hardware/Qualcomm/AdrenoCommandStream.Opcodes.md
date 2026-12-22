# Adreno command stream: CP opcodes and events

Companion of [AdrenoCommandStream.md](AdrenoCommandStream.md). Generated from the freedreno PM4 database
(`mesa/src/freedreno/registers/adreno/adreno_pm4.xml`, Mesa 3a97c266). The opcode is bits 15:8 of a type-3
header (A2xx-A4xx) or bits 22:16 of a type-7 header (A5xx and later). The same number was reused for different
packets in later generations, so always read the Generations column; "all" means the database gives no
generation limit, which does not prove that every firmware implements the packet. The Meaning column is a
short summary; the main document describes the important packets in full, and the payload layouts are in
[AdrenoCommandStream.Packets.md](AdrenoCommandStream.Packets.md).

## Opcodes (144 entries)

| Opcode | Name | Generations | Payload layout | Meaning |
|---|---|---|---|---|
| 0x04 | PKT4 | A5XX- | - | A5xx+ firmware jump-table entry for type-4 register writes (not emitted as an opcode). |
| 0x0a | IN_IB_END | A6XX- | - | A6xx+ firmware entry run when the ROQ runs dry at the end of an IB. |
| 0x0b | IN_GMU_INTERRUPT | A6XX- | - | A6xx+ firmware entry for IFPC save/restore. |
| 0x0f | IN_PREEMPT | A6XX- | - | A6xx+ firmware entry for preemption/context switch. |
| 0x10 | CP_NOP | all | - | Skip the payload dwords. Payload may carry debug markers. |
| 0x11 | CP_RECORD_PFP_TIMESTAMP | all | - | Record the real time at which the PFP processed the packet. |
| 0x12 | CP_WAIT_MEM_WRITES | all | - | Wait for outstanding CP memory writes to complete (no payload). |
| 0x13 | CP_WAIT_FOR_ME | all | - | PFP waits until the PFP-to-ME FIFO is empty (no payload on A5xx+). |
| 0x14 | CP_WAIT_MEM_GTE | A6XX | [CP_WAIT_MEM_GTE](AdrenoCommandStream.Packets.md#cp_wait_mem_gte) | A6xx: wait until a memory value is >= REF (signed). |
| 0x14 | CP_WAIT_TIMESTAMP | A7XX- | [CP_WAIT_TIMESTAMP](AdrenoCommandStream.Packets.md#cp_wait_timestamp) | A7xx+: wait until a 32/64-bit memory or on-chip value is >= SRC_0. |
| 0x15 | CP_GLOBAL_TIMESTAMP | A7XX- | - | A7xx+: one-dword payload (global timestamp). |
| 0x16 | CP_LOCAL_TIMESTAMP | A7XX- | - | A7xx+: one-dword payload (local timestamp), follows CP_GLOBAL_TIMESTAMP. |
| 0x17 | CP_THREAD_CONTROL | A7XX- | [CP_THREAD_CONTROL](AdrenoCommandStream.Packets.md#cp_thread_control) | A7xx+: select which CP thread(s) (BR render, BV visibility) execute the following packets; optional thread sync. |
| 0x17 | IN_IB_PREFETCH_END | A2XX | - | A2xx internal: IB prefetch end. |
| 0x18 | CP_RESOURCE_LIST | A7XX- | [CP_RESOURCE_LIST](AdrenoCommandStream.Packets.md#cp_resource_list) | A7xx+: declare BV and BR resources to synchronise concurrent binning. |
| 0x18 | CP_SET_DRAW_STATE_ENABLE_MASK | A5XX | [CP_SET_DRAW_STATE_ENABLE_MASK](AdrenoCommandStream.Packets.md#cp_set_draw_state_enable_mask) | A5xx: mask ANDed with the pending draw-state groups at each draw; all ones after CP_ME_INIT. |
| 0x19 | CP_DRAW_PRED_ENABLE_GLOBAL | all | [CP_DRAW_PRED_ENABLE_GLOBAL](AdrenoCommandStream.Packets.md#cp_draw_pred_enable_global) | Enable/disable draw predication globally (also resets the predicate to passing). |
| 0x1a | CP_DRAW_PRED_ENABLE_LOCAL | all | [CP_DRAW_PRED_ENABLE_LOCAL](AdrenoCommandStream.Packets.md#cp_draw_pred_enable_local) | Enable/disable predication locally, leaving other predicate state alone. |
| 0x1b | CP_BV_BR_COUNT_OPS | A7XX- | [CP_BV_BR_COUNT_OPS](AdrenoCommandStream.Packets.md#cp_bv_br_count_ops) | A7xx+: clear BV/BR counters or make one thread wait for the other. |
| 0x1c | CP_MODIFY_TIMESTAMP | A7XX- | [CP_MODIFY_TIMESTAMP](AdrenoCommandStream.Packets.md#cp_modify_timestamp) | A7xx+: clear, add to local or add to global timestamp. |
| 0x1c | CP_PREEMPT_ENABLE | A5XX | - | A5xx: enable or disable preemption. |
| 0x1c | CP_YIELD_ENABLE | A5XX | - | A5xx: enable yield (preemption point) in the ring. |
| 0x1d | CP_SKIP_IB2_ENABLE_GLOBAL | A5XX- | - | Enable skipping of IB2s/draws that the visibility stream marks as empty (global bit). |
| 0x1e | CP_PREEMPT_TOKEN | A5XX | - | A5xx: preemption token. Payload: main document 10.11. |
| 0x1f | CP_RESET_CONTEXT_STATE | A7XX- | [CP_RESET_CONTEXT_STATE](AdrenoCommandStream.Packets.md#cp_reset_context_state) | A7xx+: reset on-chip timestamps, the resource table and BV/BR counters. |
| 0x1f | IN_SUBBLK_PREFETCH | A2XX | - | A2xx internal: sub-block prefetch. |
| 0x20 | IN_INSTR_PREFETCH | A2XX | - | A2xx internal: instruction prefetch. |
| 0x21 | CP_REG_RMW | all | [CP_REG_RMW](AdrenoCommandStream.Packets.md#cp_reg_rmw) | Read-modify-write of a register (or scratch on A7xx+): dst = rotl(dst & src0, rot) OR/ADD src1. |
| 0x22 | CP_DRAW_INDX | all | [CP_DRAW_INDX](AdrenoCommandStream.Packets.md#cp_draw_indx) | A2xx-A3xx draw: viz query, draw initiator, index count, index base, index buffer size. |
| 0x23 | CP_SKIP_IB2_ENABLE_LOCAL | A5XX- | - | Local enable bit for IB2 skipping. |
| 0x23 | CP_VIZ_QUERY | A2XX-A4XX | - | Begin/end a visibility query extent. |
| 0x24 | CP_DRAW_AUTO | all | [CP_DRAW_AUTO](AdrenoCommandStream.Packets.md#cp_draw_auto) | Draw a vertex count derived from a transform-feedback byte counter in memory. |
| 0x25 | CP_SET_STATE | all | - | Fetch state sub-blocks and start shader code DMA. |
| 0x26 | CP_WAIT_FOR_IDLE | all | - | Wait until the 3D pipeline is idle before further work (CP itself may continue). One dummy dword payload on old parts, none on A5xx+. |
| 0x27 | CP_IM_LOAD | A2XX | - | A2xx: load shader instruction memory from a pointer. |
| 0x27 | CP_SKIP_IB_MODE | A7XX- | - | A7xx+: IB skip mode. |
| 0x28 | CP_DRAW_INDIRECT | A4XX- | [CP_DRAW_INDIRECT](AdrenoCommandStream.Packets.md#cp_draw_indirect) | A4xx+ non-indexed draw with parameters read from memory. |
| 0x29 | CP_DRAW_INDX_INDIRECT | A4XX- | [CP_DRAW_INDX_INDIRECT](AdrenoCommandStream.Packets.md#cp_draw_indx_indirect) | A4xx+ indexed draw with parameters read from memory. |
| 0x2a | CP_DRAW_INDIRECT_MULTI | A6XX- | [CP_DRAW_INDIRECT_MULTI](AdrenoCommandStream.Packets.md#cp_draw_indirect_multi) | A6xx+ multi-draw indirect (with optional draw count from memory, mesh variant on A7xx+). |
| 0x2b | CP_IM_LOAD_IMMEDIATE | A2XX | - | A2xx: load shader instruction memory from the packet payload. |
| 0x2c | CP_BLIT | A5XX- | [CP_BLIT](AdrenoCommandStream.Packets.md#cp_blit) | A5xx+: 2D blit engine fill/copy/scale with source and destination rectangles. |
| 0x2c | CP_IM_STORE | A2XX | - | A2xx: copy shader instruction memory to system memory. |
| 0x2d | CP_SET_CONSTANT | A2XX | - | A2xx: load a constant/register into the chip and memory. |
| 0x2d | CP_SET_UNK_BIN_DATA | A7XX- | - | A750+: seen in place of CP_SET_BIN_DATA5_OFFSET with different values (database note); layout unknown, no driver emits it (main document, Open gaps). |
| 0x2e | CP_LOAD_CONSTANT_CONTEXT | A2XX | - | A2xx: load constants from memory. |
| 0x2e | CP_SET_BIN_DATA5_OFFSET | A6XX- | [CP_SET_BIN_DATA5_OFFSET](AdrenoCommandStream.Packets.md#cp_set_bin_data5_offset) | A6xx+: CP_SET_BIN_DATA5 with offsets relative to the VSC base registers/pseudo registers. |
| 0x2f | CP_SET_BIN_DATA | A2XX-A4XX | [CP_SET_BIN_DATA](AdrenoCommandStream.Packets.md#cp_set_bin_data) | A2xx-A4xx: set the visibility-stream data address and size address for the current bin. |
| 0x2f | CP_SET_BIN_DATA5 | A5XX- | [CP_SET_BIN_DATA5](AdrenoCommandStream.Packets.md#cp_set_bin_data5) | A5xx+: select the visibility stream (pipe data, size, primitive stream) and bit for the current bin. |
| 0x30 | CP_LOAD_STATE | A3XX | [CP_LOAD_STATE](AdrenoCommandStream.Packets.md#cp_load_state) | A3xx: load shader code or constants into a state block. |
| 0x30 | CP_LOAD_STATE4 | A4XX-A5XX | [CP_LOAD_STATE4](AdrenoCommandStream.Packets.md#cp_load_state4) | A4xx-A5xx: load shader code, constants, UBO, SSBO or texture state into a state block. |
| 0x31 | CP_RUN_OPENCL | all | - | Launch an OpenCL kernel (pre-A5xx compute launch). |
| 0x32 | CP_COND_INDIRECT_BUFFER_PFD | A3XX | - | A3xx: call an IB if a flag is set (prefetch disabled). |
| 0x32 | CP_LOAD_STATE6_GEOM | A6XX- | [CP_LOAD_STATE6](AdrenoCommandStream.Packets.md#cp_load_state6) | A6xx+: CP_LOAD_STATE6 for the geometry (VS..GS) state. |
| 0x33 | CP_EXEC_CS | all | [CP_EXEC_CS](AdrenoCommandStream.Packets.md#cp_exec_cs) | Dispatch compute with NGROUPS_X/Y/Z. |
| 0x34 | CP_DRAW_INDX_BIN | A2XX-A4XX | - | Draw with index buffer and bin IDs. |
| 0x34 | CP_LOAD_STATE6_FRAG | A6XX- | [CP_LOAD_STATE6](AdrenoCommandStream.Packets.md#cp_load_state6) | A6xx+: CP_LOAD_STATE6 for the fragment/compute state. |
| 0x35 | CP_DRAW_INDX_2_BIN | A2XX-A4XX | - | Draw with inline indices and bin IDs. |
| 0x35 | CP_SET_SUBDRAW_SIZE | A5XX- | - | Set the sub-draw size. |
| 0x36 | CP_DRAW_INDX_2 | A2XX-A4XX | [CP_DRAW_INDX_2](AdrenoCommandStream.Packets.md#cp_draw_indx_2) | Draw with the indices inline in the packet. |
| 0x36 | CP_LOAD_STATE6 | A6XX- | [CP_LOAD_STATE6](AdrenoCommandStream.Packets.md#cp_load_state6) | A6xx+: CP_LOAD_STATE6 for shared state (UAVs of graphics stages). |
| 0x37 | CP_INDIRECT_BUFFER_PFD | all | [CP_INDIRECT_BUFFER](AdrenoCommandStream.Packets.md#cp_indirect_buffer) | Indirect buffer call with pipelined (prefetch-disabled) start; used from the ring on A2xx-A4xx. |
| 0x38 | CP_DRAW_INDX_OFFSET | all | [CP_DRAW_INDX_OFFSET](AdrenoCommandStream.Packets.md#cp_draw_indx_offset) | A4xx+ main draw: initiator, instances, index count, first index, index buffer address and size. |
| 0x39 | CP_REG_TEST | A5XX- | [CP_REG_TEST](AdrenoCommandStream.Packets.md#cp_reg_test) | A5xx+: test one bit of a register and set a predicate bit used by CP_COND_REG_EXEC. |
| 0x3a | CP_CCHE_INVALIDATE | A7XX- | - | A740+: invalidate the CCHE cache. Payload: main document 10.11. |
| 0x3a | CP_COND_INDIRECT_BUFFER_PFE | A3XX-A5XX | [CP_INDIRECT_BUFFER](AdrenoCommandStream.Packets.md#cp_indirect_buffer) | Call an IB if a flag is set (prefetch enabled). |
| 0x3b | CP_INVALIDATE_STATE | all | - | Selectively invalidate state pointers. Payload: main document 10.11. |
| 0x3c | CP_WAIT_REG_MEM | all | [CP_WAIT_REG_MEM](AdrenoCommandStream.Packets.md#cp_wait_reg_mem) | Poll a register, memory word or scratch until a masked compare is true; busy-loops DELAY_LOOP_CYCLES between tries. |
| 0x3d | CP_MEM_WRITE | all | [CP_MEM_WRITE](AdrenoCommandStream.Packets.md#cp_mem_write) | Write the following payload dwords to memory at the given address. |
| 0x3e | CP_REG_TO_MEM | all | [CP_REG_TO_MEM](AdrenoCommandStream.Packets.md#cp_reg_to_mem) | Copy one or more registers (optionally as one 64-bit atomic read, optionally accumulating) to memory. |
| 0x3f | CP_INDIRECT_BUFFER | all | [CP_INDIRECT_BUFFER](AdrenoCommandStream.Packets.md#cp_indirect_buffer) | Call an indirect buffer (IB1 from the ring, IB2 from an IB1). A2xx-A4xx: address, size; A5xx+: address lo, hi, size (bits 0-19). |
| 0x3f | CP_INDIRECT_BUFFER_PFE | A5XX | [CP_INDIRECT_BUFFER](AdrenoCommandStream.Packets.md#cp_indirect_buffer) | A5xx name of opcode 0x3f used from the ring: IB call with prefetch. |
| 0x40 | CP_INTERRUPT | all | - | Raise an interrupt from the command stream. |
| 0x41 | CP_EXEC_CS_INDIRECT | A4XX- | [CP_EXEC_CS_INDIRECT](AdrenoCommandStream.Packets.md#cp_exec_cs_indirect) | Dispatch compute with group counts read from memory. |
| 0x42 | CP_MEM_TO_REG | all | [CP_MEM_TO_REG](AdrenoCommandStream.Packets.md#cp_mem_to_reg) | Copy dwords from memory into consecutive registers (or one register). |
| 0x43 | CP_SET_DRAW_STATE | A4XX- | [CP_SET_DRAW_STATE](AdrenoCommandStream.Packets.md#cp_set_draw_state) | A4xx+: register (or immediately run) groups of state IBs that the CP runs before the next draw. |
| 0x44 | CP_COND_EXEC | all | [CP_COND_EXEC](AdrenoCommandStream.Packets.md#cp_cond_exec) | Execute the next DWORDS dwords only if *BOOL_ADDR != 0 and ACTIVE_TIMESTAMP is ahead of *TIMESTAMP_ADDR (wrapping compare). |
| 0x45 | CP_COND_WRITE | A2XX-A4XX | [CP_COND_WRITE](AdrenoCommandStream.Packets.md#cp_cond_write) | A2xx-A4xx: compare a register/memory word with REF under MASK; if true write WRITE_DATA. |
| 0x45 | CP_COND_WRITE5 | A5XX- | [CP_COND_WRITE5](AdrenoCommandStream.Packets.md#cp_cond_write5) | A5xx+: 64-bit-address form of CP_COND_WRITE, with signed compare and scratch/on-chip poll sources. |
| 0x46 | CP_EVENT_WRITE | A2XX-A6XX | [CP_EVENT_WRITE](AdrenoCommandStream.Packets.md#cp_event_write) | Send a pipeline event (vgt_event_type); with an address the event writes a value or timestamp when done; bit 31 raises an IRQ. |
| 0x46 | CP_EVENT_WRITE7 | A7XX- | [CP_EVENT_WRITE7](AdrenoCommandStream.Packets.md#cp_event_write7) | A7xx+ event write with selectable source (user 32/64-bit, timestamp sum, always-on, register contents) and destination (RAM or on-chip). |
| 0x47 | CP_COND_REG_EXEC | all | [CP_COND_REG_EXEC](AdrenoCommandStream.Packets.md#cp_cond_reg_exec) | Execute the next DWORDS dwords conditionally (predicate bit, register compare, render mode, BV/BR/LPAC thread). |
| 0x47 | IN_INSTR_MATCH | A2XX | - | A2xx internal: instruction match. |
| 0x48 | CP_ME_INIT | all | - | Initialise the micro engine after firmware start; payload is a field-presence mask followed by init values (see main document, CP_ME_INIT). |
| 0x49 | CP_MEM_TO_OC_MEM | A7XX- | [CP_MEM_TO_OC_MEM](AdrenoCommandStream.Packets.md#cp_mem_to_oc_mem) | A7xx+: copy memory into the 48-dword on-chip scratch read by CP_REG_TEST SOURCE_OC_MEM. |
| 0x49 | IN_CONST_PREFETCH | A2XX | - | A2xx internal: constant prefetch. |
| 0x4a | CP_REG_TO_SCRATCH | all | [CP_REG_TO_SCRATCH](AdrenoCommandStream.Packets.md#cp_reg_to_scratch) | Copy registers to CP scratch RAM. |
| 0x4a | CP_SET_SHADER_BASES | A2XX-A4XX | - | A2xx-A4xx: repartition shader instruction memory. |
| 0x4b | CP_SET_DRAW_INIT_FLAGS | all | - | Set PFP draw-initiator flags ORed into every draw initiator. |
| 0x4c | CP_SCRATCH_WRITE | A6XX- | [CP_SCRATCH_WRITE](AdrenoCommandStream.Packets.md#cp_scratch_write) | A6xx+: write the payload dwords into CP scratch RAM starting at SCRATCH. |
| 0x4c | CP_SET_BIN | A2XX | [CP_SET_BIN](AdrenoCommandStream.Packets.md#cp_set_bin) | A2xx: set the bin rectangle (X1,Y1)-(X2,Y2). |
| 0x4d | CP_SCRATCH_TO_REG | all | [CP_SCRATCH_TO_REG](AdrenoCommandStream.Packets.md#cp_scratch_to_reg) | Copy CP scratch RAM entries to registers. |
| 0x4e | CP_SET_DRAW_PREDICATE | all | [CP_SET_DRAW_PREDICATE](AdrenoCommandStream.Packets.md#cp_set_draw_predicate) | Latch a draw predicate from memory or a query record. |
| 0x4f | CP_MEM_WRITE_CNTR | all | - | Write the CP program counter value to memory. |
| 0x50 | CP_PERFCOUNTER_ACTION | A5XX | [CP_PERFCOUNTER_ACTION](AdrenoCommandStream.Packets.md#cp_perfcounter_action) | A5xx: perfcounter action with an address. |
| 0x50 | CP_SET_BIN_MASK | A2XX-A4XX | - | Set the 64-bit PFP bin mask. |
| 0x50 | CP_START_BIN | A6XX- | [CP_START_BIN](AdrenoCommandStream.Packets.md#cp_start_bin) | A650+: start a firmware loop over BIN_COUNT bins with per-bin prefix IBs; body ends at CP_END_BIN. |
| 0x51 | CP_END_BIN | A6XX- | - | A650+: end of a CP_START_BIN body. |
| 0x51 | CP_SET_BIN_SELECT | A2XX-A4XX | - | Set the 64-bit PFP bin select. |
| 0x52 | CP_WAIT_REG_EQ | all | - | Wait until a register equals a value. |
| 0x53 | CP_SMMU_TABLE_UPDATE | A5XX- | [CP_SMMU_TABLE_UPDATE](AdrenoCommandStream.Packets.md#cp_smmu_table_update) | A5xx+: switch the SMMU context bank TTBR0/ASID (per-process page tables); privileged. |
| 0x53 | CP_WAIT_REG_GTE | A2XX-A4XX | - | Wait until a register is greater or equal to a value. |
| 0x54 | CP_CONTEXT_SWITCH | A6XX | - | A6xx: write CP context-switch info to the following dwords and force a switch. |
| 0x55 | CP_SET_AMBLE | A6XX- | [CP_SET_AMBLE](AdrenoCommandStream.Packets.md#cp_set_amble) | A6xx+: register preamble/postamble IBs run on context save/restore. |
| 0x55 | IN_INCR_UPDT_STATE | A2XX | - | A2xx internal: incremental state update. |
| 0x56 | CP_SET_PSEUDO_REG | A6XX- | [CP_SET_PSEUDO_REG](AdrenoCommandStream.Packets.md#cp_set_pseudo_reg) | A6xx+: set internal CP pseudo registers (preemption save addresses, VSC bases, bindless bases). |
| 0x56 | IN_INCR_UPDT_CONST | A2XX | - | A2xx internal: incremental constant update. |
| 0x57 | CP_INDIRECT_BUFFER_CHAIN | A5XX- | [CP_INDIRECT_BUFFER](AdrenoCommandStream.Packets.md#cp_indirect_buffer) | Jump (not call) to another buffer at the same IB level; must be the last packet of the IB; not allowed in draw-state IBs. |
| 0x57 | IN_INCR_UPDT_INSTR | A2XX | - | A2xx internal: incremental instruction update. |
| 0x58 | CP_EVENT_WRITE_SHD | A2XX | - | A2xx: generate a VS/PS done event. |
| 0x58 | CP_MEMORY_MAP_UPDATE | A8XX- | - | A8xx: memory map update. |
| 0x59 | CP_BARRIER | A8XX- | - | A8xx: barrier. Payload: main document 10.11. |
| 0x59 | CP_EVENT_WRITE_CFL | A2XX | - | A2xx: generate a cache-flush done event. |
| 0x5b | CP_EVENT_WRITE_ZPD | A2XX | - | A2xx: generate a Z-pass done event. |
| 0x5c | CP_CONTEXT_REG_BUNCH | A5XX- | - | Write a list of (register, value) pairs to context registers. |
| 0x5c | CP_WAIT_UNTIL_READ | A2XX-A4XX | - | Wait until a read completes. |
| 0x5d | CP_NON_CONTEXT_REG_BUNCH | A7XX- | - | A7xx+: write a list of (register, value) pairs to non-context registers. |
| 0x5d | CP_WAIT_IB_PFD_COMPLETE | A2XX-A4XX | - | Wait until base/size writes from an IB_PFD have landed (not implemented in A5xx+ firmware). |
| 0x5e | CP_CONTEXT_UPDATE | all | - | Update the current hardware context if needed. Payload: main document 10.11. |
| 0x5f | CP_SET_PROTECTED_MODE | all | - | Payload 0 disables, 1 enables register protection (privileged streams only). |
| 0x62 | CP_WHERE_AM_I | A5XX- | - | Write the current ring read pointer to the given 64-bit address (RPTR shadow without APRIV). |
| 0x63 | CP_SET_MODE | A6XX- | - | A6xx+: set the mode flags that select which CP_SET_DRAW_STATE groups run; 1 makes groups with the GMEM/SYSMEM masks run immediately. |
| 0x64 | CP_SET_VISIBILITY_OVERRIDE | A5XX- | - | 1 = ignore the visibility stream (draw everything), 0 = use it. |
| 0x65 | CP_SET_MARKER | A6XX- | [CP_SET_MARKER](AdrenoCommandStream.Packets.md#cp_set_marker) | A6xx+: tell the CP the current render mode (direct, binning, GMEM tile, ...) or the IFPC mode. |
| 0x66 | CP_SET_SECURE_MODE | all | - | Switch the GPU between secure (1) and non-secure (0) mode; needs a loaded zap shader. |
| 0x69 | CP_PREEMPT_ENABLE_GLOBAL | A5XX | - | A5xx: enable/disable/defer the global preemption model. |
| 0x6a | CP_PREEMPT_ENABLE_LOCAL | A5XX | - | A5xx: enable/disable local preemption. |
| 0x6b | CP_CONTEXT_SWITCH_YIELD | A5XX- | - | A5xx+: preemption point; dwords 1-2 optional address written with dword 3 on preempt; dword 4 IRQ flag. |
| 0x6c | CP_PREEMPT_DISABLE | A6XX | - | A6xx: payload 1 disables, 0 re-enables preemption. |
| 0x6c | CP_SCOPE_CNTL | A7XX- | [CP_SCOPE_CNTL](AdrenoCommandStream.Packets.md#cp_scope_cntl) | A7xx+: scope control (disable preemption in a scope). Payload: main document 10.11. |
| 0x6c | CP_SET_RENDER_MODE | A5XX | [CP_SET_RENDER_MODE](AdrenoCommandStream.Packets.md#cp_set_render_mode) | A5xx: tell the CP the render mode (bypass, binning, GMEM, 2D) and the context-save buffers. |
| 0x6d | CP_REG_WRITE | A6XX | [CP_REG_WRITE](AdrenoCommandStream.Packets.md#cp_reg_write) | A6xx: register write with firmware tracking of selected registers (TRACKER field). |
| 0x6e | CP_COMPUTE_CHECKPOINT | A5XX | [CP_COMPUTE_CHECKPOINT](AdrenoCommandStream.Packets.md#cp_compute_checkpoint) | A5xx: compute checkpoint for preemption. |
| 0x6f | CP_BOOTSTRAP_UCODE | all | - | Bootstrap microcode load. Payload: main document 10.11. |
| 0x70 | CP_WAIT_TWO_REGS | A6XX | [CP_WAIT_TWO_REGS](AdrenoCommandStream.Packets.md#cp_wait_two_regs) | A6xx: wait until REG0 != 0 or REG1 != REF. |
| 0x71 | CP_TEST_TWO_MEMS | all | - | Test two memory locations against values. Payload: main document 10.11. |
| 0x72 | CP_REG_TO_MEM_OFFSET_REG | A6XX- | [CP_REG_TO_MEM_OFFSET_REG](AdrenoCommandStream.Packets.md#cp_reg_to_mem_offset_reg) | A6xx+: CP_REG_TO_MEM with the destination offset taken from one or two registers or scratch. |
| 0x73 | CP_MEM_TO_MEM | A5XX- | [CP_MEM_TO_MEM](AdrenoCommandStream.Packets.md#cp_mem_to_mem) | A5xx+: dst = sum of up to N source values (each optionally negated), 32- or 64-bit. |
| 0x74 | CP_REG_TO_MEM_OFFSET_MEM | A6XX- | [CP_REG_TO_MEM_OFFSET_MEM](AdrenoCommandStream.Packets.md#cp_reg_to_mem_offset_mem) | A6xx+: CP_REG_TO_MEM with the destination offset read from memory. |
| 0x74 | CP_WIDE_REG_WRITE | A4XX | - | A4xx: write a register whose offset does not fit a type-0 header. Payload: main document 10.11. |
| 0x75 | CP_MEMCPY | A6XX- | [CP_MEMCPY](AdrenoCommandStream.Packets.md#cp_memcpy) | A6xx+: copy DWORDS dwords from SRC to DST. |
| 0x78 | CP_REG_WR_NO_CTXT | all | - | Write a register ignoring context state for context registers. Payload: main document 10.11. |
| 0x7a | CP_SEND_ME_TO_AQE | A7XX- | [CP_SEND_ME_TO_AQE](AdrenoCommandStream.Packets.md#cp_send_me_to_aqe) | A7xx+: forward the packet to the AQE (ray tracing / mesh dispatch). |
| 0x7c | CP_SET_MVIZ_DATA | A7XX- | [CP_SET_MVIZ_DATA](AdrenoCommandStream.Packets.md#cp_set_mviz_data) | A7xx+: internal packet from AQE setting the mesh visibility buffer. |
| 0x7f | CP_FIXED_STRIDE_DRAW_TABLE | A7XX- | [CP_FIXED_STRIDE_DRAW_TABLE](AdrenoCommandStream.Packets.md#cp_fixed_stride_draw_table) | A7xx+: run an array of fixed-stride single-draw command buffers, skipping invisible ones. |

## Events (CP_EVENT_WRITE / CP_EVENT_WRITE7 EVENT field, bits 7:0)

Event numbers were also reused between generations; the Generations column says which meaning applies.

| Value | Name | Generations |
|---|---|---|
| 0x00 | VS_DEALLOC | A2XX-A5XX |
| 0x01 | PS_DEALLOC | A2XX-A5XX |
| 0x01 | DUMMY_EVENT | A7XX- |
| 0x02 | VS_DONE_TS | A2XX-A5XX |
| 0x03 | PS_DONE_TS | A2XX-A5XX |
| 0x04 | CACHE_FLUSH_TS | all |
| 0x05 | CONTEXT_DONE | all |
| 0x06 | CACHE_FLUSH | A2XX-A4XX |
| 0x07 | VIZQUERY_START | A2XX |
| 0x07 | HLSQ_FLUSH | A3XX-A4XX |
| 0x08 | VIZQUERY_END | A2XX |
| 0x08 | WT_DONE_TS | A5XX-A6XX |
| 0x09 | SC_WAIT_WC | A2XX |
| 0x09 | WRITE_PRIMITIVE_COUNTS | A5XX- |
| 0x0b | START_PRIMITIVE_CTRS | A5XX- |
| 0x0c | STOP_PRIMITIVE_CTRS | A5XX- |
| 0x0d | RST_PIX_CNT | A2XX-A4XX |
| 0x0d | START_FRAGMENT_CTRS | A5XX- |
| 0x0e | RST_VTX_CNT | A2XX-A4XX |
| 0x0e | STOP_FRAGMENT_CTRS | A5XX- |
| 0x0f | TILE_FLUSH | A2XX-A4XX |
| 0x0f | START_COMPUTE_CTRS | A5XX- |
| 0x10 | STAT_EVENT | A2XX-A4XX |
| 0x10 | STOP_COMPUTE_CTRS | A5XX- |
| 0x11 | FLUSH_SO_0 | A5XX- |
| 0x12 | FLUSH_SO_1 | A5XX- |
| 0x13 | FLUSH_SO_2 | A5XX- |
| 0x14 | CACHE_FLUSH_AND_INV_TS_EVENT | A2XX-A4XX |
| 0x14 | FLUSH_SO_3 | A5XX- |
| 0x15 | ZPASS_DONE | all |
| 0x16 | CACHE_FLUSH_AND_INV_EVENT | A2XX |
| 0x16 | RB_DONE_TS | A3XX- |
| 0x17 | PERFCOUNTER_START | A2XX-A4XX |
| 0x18 | PERFCOUNTER_STOP | A2XX-A4XX |
| 0x18 | PC_CCU_INVALIDATE_DEPTH | A5XX-A6XX |
| 0x18 | CCU_INVALIDATE_DEPTH | A7XX- |
| 0x19 | PC_CCU_INVALIDATE_COLOR | A5XX-A6XX |
| 0x19 | CCU_INVALIDATE_COLOR | A7XX- |
| 0x1a | PC_CCU_RESOLVE_TS | A6XX |
| 0x1a | CCU_RESOLVE_CLEAN | A7XX- |
| 0x1b | VS_FETCH_DONE | A2XX-A5XX |
| 0x1b | CCH_FAST_CLEAR_CLEAN | A8XX- |
| 0x1c | FACENESS_FLUSH | A2XX-A4XX |
| 0x1c | PC_CCU_FLUSH_DEPTH_TS | A5XX-A6XX |
| 0x1c | CCU_FLUSH_DEPTH | A7XX- |
| 0x1d | PC_CCU_FLUSH_COLOR_TS | A5XX-A6XX |
| 0x1d | CCU_FLUSH_COLOR | A7XX- |
| 0x1e | CCU_RESOLVE | A5XX- |
| 0x1f | CCU_END_RESOLVE_GROUP | A7XX- |
| 0x20 | CCU_CLEAN_DEPTH | A7XX- |
| 0x21 | CCU_CLEAN_COLOR | A7XX- |
| 0x24 | LRZ_FLIP_BUFFER | A7XX- |
| 0x25 | LRZ_CLEAR | A5XX- |
| 0x26 | LRZ_FLUSH_INVALIDATE | A5XX-A6XX |
| 0x26 | LRZ_CACHE_FLUSH | A7XX- |
| 0x27 | BLIT_OP_FILL_2D | A5XX-A6XX |
| 0x28 | BLIT_OP_COPY_2D | A5XX-A6XX |
| 0x28 | LRZ_CACHE_INVALIDATE | A7XX- |
| 0x29 | LRZ_Q_CACHE_INVALIDATE | A7XX- |
| 0x2a | BLIT_OP_SCALE_2D | A5XX- |
| 0x2b | CONTEXT_DONE_2D | A5XX- |
| 0x2c | VSC_BINNING_START | A5XX- |
| 0x2d | VSC_BINNING_END | A5XX- |
| 0x30 | CACHE_RESET | A7XX- |
| 0x31 | CACHE_INVALIDATE | A6XX |
| 0x31 | CACHE_CLEAN | A7XX- |
| 0x32 | CACHE_FLUSH7 | A7XX- |
| 0x33 | CACHE_INVALIDATE7 | A7XX- |
| 0x35 | SUBPASS_FENCE | A7XX- |
| 0x36 | SUBPASS_SLICE_FENCE | A8XX- |
| 0x3d | DEPTH_BUFFER_FLIP | A8XX- |
| 0x3f | DEBUG_LABEL | A6XX- |

## Other enums used by draw packets

### Enum `pc_di_primtype`

| Value | Name | Generations |
|---|---|---|
| 0 | DI_PT_NONE | all |
| 1 | DI_PT_POINTLIST_PSIZE | all |
| 2 | DI_PT_LINELIST | all |
| 3 | DI_PT_LINESTRIP | all |
| 4 | DI_PT_TRILIST | all |
| 5 | DI_PT_TRIFAN | all |
| 6 | DI_PT_TRISTRIP | all |
| 7 | DI_PT_LINELOOP | all |
| 8 | DI_PT_RECTLIST | all |
| 9 | DI_PT_POINTLIST | all |
| 0xa | DI_PT_LINE_ADJ | all |
| 0xb | DI_PT_LINESTRIP_ADJ | all |
| 0xc | DI_PT_TRI_ADJ | all |
| 0xd | DI_PT_TRISTRIP_ADJ | all |
| 0x1f | DI_PT_PATCHES0 | all |
| 0x20 | DI_PT_PATCHES1 | all |
| 0x21 | DI_PT_PATCHES2 | all |
| 0x22 | DI_PT_PATCHES3 | all |
| 0x23 | DI_PT_PATCHES4 | all |
| 0x24 | DI_PT_PATCHES5 | all |
| 0x25 | DI_PT_PATCHES6 | all |
| 0x26 | DI_PT_PATCHES7 | all |
| 0x27 | DI_PT_PATCHES8 | all |
| 0x28 | DI_PT_PATCHES9 | all |
| 0x29 | DI_PT_PATCHES10 | all |
| 0x2a | DI_PT_PATCHES11 | all |
| 0x2b | DI_PT_PATCHES12 | all |
| 0x2c | DI_PT_PATCHES13 | all |
| 0x2d | DI_PT_PATCHES14 | all |
| 0x2e | DI_PT_PATCHES15 | all |
| 0x2f | DI_PT_PATCHES16 | all |
| 0x30 | DI_PT_PATCHES17 | all |
| 0x31 | DI_PT_PATCHES18 | all |
| 0x32 | DI_PT_PATCHES19 | all |
| 0x33 | DI_PT_PATCHES20 | all |
| 0x34 | DI_PT_PATCHES21 | all |
| 0x35 | DI_PT_PATCHES22 | all |
| 0x36 | DI_PT_PATCHES23 | all |
| 0x37 | DI_PT_PATCHES24 | all |
| 0x38 | DI_PT_PATCHES25 | all |
| 0x39 | DI_PT_PATCHES26 | all |
| 0x3a | DI_PT_PATCHES27 | all |
| 0x3b | DI_PT_PATCHES28 | all |
| 0x3c | DI_PT_PATCHES29 | all |
| 0x3d | DI_PT_PATCHES30 | all |
| 0x3e | DI_PT_PATCHES31 | all |

### Enum `pc_di_src_sel`

| Value | Name | Generations |
|---|---|---|
| 0 | DI_SRC_SEL_DMA | all |
| 1 | DI_SRC_SEL_IMMEDIATE | all |
| 2 | DI_SRC_SEL_AUTO_INDEX | all |
| 3 | DI_SRC_SEL_AUTO_XFB | all |

### Enum `pc_di_face_cull_sel`

| Value | Name | Generations |
|---|---|---|
| 0 | DI_FACE_CULL_NONE | all |
| 1 | DI_FACE_CULL_FETCH | all |
| 2 | DI_FACE_BACKFACE_CULL | all |
| 3 | DI_FACE_FRONTFACE_CULL | all |

### Enum `pc_di_index_size`

| Value | Name | Generations |
|---|---|---|
| 0 | INDEX_SIZE_IGN | all |
| 0 | INDEX_SIZE_16_BIT | all |
| 1 | INDEX_SIZE_32_BIT | all |
| 2 | INDEX_SIZE_8_BIT | all |
| (none) | INDEX_SIZE_INVALID | all |

### Enum `pc_di_vis_cull_mode`

| Value | Name | Generations |
|---|---|---|
| 0 | IGNORE_VISIBILITY | all |
| 1 | USE_VISIBILITY | all |

### Enum `a4xx_index_size`

| Value | Name | Generations |
|---|---|---|
| 0 | INDEX4_SIZE_8_BIT | all |
| 1 | INDEX4_SIZE_16_BIT | all |
| 2 | INDEX4_SIZE_32_BIT | all |

### Enum `a6xx_patch_type`

| Value | Name | Generations |
|---|---|---|
| 0 | TESS_QUADS | all |
| 1 | TESS_TRIANGLES | all |
| 2 | TESS_ISOLINES | all |

### Enum `adreno_pm4_packet_type`

| Value | Name | Generations |
|---|---|---|
| 0x00000000 | CP_TYPE0_PKT | all |
| 0x40000000 | CP_TYPE1_PKT | all |
| 0x40000000 | CP_TYPE4_PKT | all |
| 0x70000000 | CP_TYPE7_PKT | all |
| 0x80000000 | CP_TYPE2_PKT | all |
| 0xc0000000 | CP_TYPE3_PKT | all |

### Enum `cp_cond_function`

| Value | Name | Generations |
|---|---|---|
| 0 | WRITE_ALWAYS | all |
| 1 | WRITE_LT | all |
| 2 | WRITE_LE | all |
| 3 | WRITE_EQ | all |
| 4 | WRITE_NE | all |
| 5 | WRITE_GE | all |
| 6 | WRITE_GT | all |

### Enum `poll_memory_type`

| Value | Name | Generations |
|---|---|---|
| 0 | POLL_REGISTER | all |
| 1 | POLL_MEMORY | all |
| 2 | POLL_SCRATCH | all |
| 3 | POLL_ON_CHIP | A7XX- |
| 4 | POLL_SYSTEM_VARIABLE | A8XX- |

### Enum `a7xx_abs_mask_mode`

| Value | Name | Generations |
|---|---|---|
| 0x0 | NO_ABS_MASK | all |
| 0x1 | ABS_MASK | all |

### Enum `aqe_opcode`

| Value | Name | Generations |
|---|---|---|
| 1 | AQE_TRACE_RAYS_0 | all |
| 2 | AQE_TRACE_RAYS_1 | all |
| 3 | AQE_TRACE_RAYS_INDIRECT2 | all |
| 4 | AQE_TRACE_RAYS_INDIRECT | all |
| 5 | AQE_DISPATCH_MESH | all |
| 7 | AQE_DISPATCH_MESH_INDIRECT | all |
