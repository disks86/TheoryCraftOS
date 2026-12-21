# PowerVR Rogue: firmware interface structure layouts

Companion to [PowerVrRogue.md](PowerVrRogue.md). Generated from the Linux `drivers/gpu/drm/imagination/pvr_rogue_fwif*.h`
headers (Linux 7.4-rc7, commit 21eda3ea). Offsets and sizes were computed by compiling the headers for a 64-bit
little-endian host, which is the layout the headers' own size checks pin down; the firmware and the host share it.
Every structure here lives in GPU memory mapped into the firmware heap; `u32 ..._fw_addr` fields hold *firmware*
addresses (see PowerVrRogue.md, "Firmware addresses"), `aligned_u64` / `u64 ..._dev_addr` fields hold GPU virtual
addresses. `bool` is one byte; where a `bool` is followed by `__aligned(4)` it occupies a 4-byte slot. Enums are 4 bytes.
Array dimensions are shown after macro expansion. Nested members are listed with their full path.

## Shared structures (host, firmware, user space) (`pvr_rogue_fwif_shared.h`)

### struct rogue_fwif_dma_addr

Size 16 bytes (0x10), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | dev_addr |
| 0x008 | 4 | `u32` | fw_addr |
| 0x00C | 4 | `u32` | padding |

### struct rogue_fwif_ufo

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | addr |
| 0x004 | 4 | `u32` | value |

### struct rogue_fwif_sync_checkpoint

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | state |
| 0x004 | 4 | `u32` | fw_ref_count |

### struct rogue_fwif_cleanup_ctl

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | submitted_commands |
| 0x004 | 4 | `u32` | executed_commands |

### struct rogue_fwif_cmd_common

Size 4 bytes (0x4), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | frame_num |

### struct rogue_fwif_cmd_geom_frag_shared

Size 16 bytes (0x10), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `struct rogue_fwif_cmd_common` | cmn |
| 0x004 | 4 | `u32` | hwrt_data_fw_addr |
| 0x008 | 8 | `u32 [(2)]` | pr_buffer_fw_addr |

### struct rogue_fwif_cccb_ctl

Size 32 bytes (0x20), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | write_offset |
| 0x004 | 4 | `u32` | read_offset |
| 0x008 | 4 | `u32` | dep_offset |
| 0x00C | 4 | `u32` | wrap_mask |
| 0x010 | 4 | `u32` | read_offset2 |
| 0x014 | 4 | `u32` | read_offset3 |
| 0x018 | 4 | `u32` | read_offset4 |
| 0x01C | 4 | `u32` | padding |

### struct rogue_fwif_geom_registers_caswitch

Size 184 bytes (0xB8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u64` | geom_reg_vdm_context_state_base_addr |
| 0x008 | 8 | `u64` | geom_reg_vdm_context_state_resume_addr |
| 0x010 | 8 | `u64` | geom_reg_ta_context_state_base_addr |
| 0x018 | 160 | `struct {...} [2]` | geom_state |
| 0x018 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_store_task0 |
| 0x020 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_store_task1 |
| 0x028 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_store_task2 |
| 0x030 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_resume_task0 |
| 0x038 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_resume_task1 |
| 0x040 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_resume_task2 |
| 0x048 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_store_task3 |
| 0x050 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_store_task4 |
| 0x058 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_resume_task3 |
| 0x060 | 8 | `u64` | geom_state[0].geom_reg_vdm_context_resume_task4 |

### struct rogue_fwif_cdm_registers_cswitch

Size 56 bytes (0x38), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u64` | cdmreg_cdm_context_pds0 |
| 0x008 | 8 | `u64` | cdmreg_cdm_context_pds1 |
| 0x010 | 8 | `u64` | cdmreg_cdm_terminate_pds |
| 0x018 | 8 | `u64` | cdmreg_cdm_terminate_pds1 |
| 0x020 | 8 | `u64` | cdmreg_cdm_resume_pds0 |
| 0x028 | 8 | `u64` | cdmreg_cdm_context_pds0_b |
| 0x030 | 8 | `u64` | cdmreg_cdm_resume_pds0_b |

### struct rogue_fwif_static_rendercontext_state

Size 368 bytes (0x170), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 368 | `struct rogue_fwif_geom_registers_caswitch [2U]` | ctxswitch_regs |

### struct rogue_fwif_static_computecontext_state

Size 56 bytes (0x38), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 56 | `struct rogue_fwif_cdm_registers_cswitch` | ctxswitch_regs |

### struct rogue_fwif_prbuffer

Size 32 bytes (0x20), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | buffer_id |
| 0x004 | 1 | `_Bool` | on_demand |
| 0x008 | 4 | `enum rogue_fwif_prbuffer_state` | state |
| 0x010 | 8 | `struct rogue_fwif_cleanup_ctl` | cleanup_sate |
| 0x018 | 4 | `u32` | prbuffer_flags |

### struct rogue_context_reset_reason_data

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | reset_reason |
| 0x004 | 4 | `u32` | reset_ext_job_ref |

## Kernel-firmware structures (`pvr_rogue_fwif.h`)

### struct rogue_fwif_file_info_buf

Size 408 bytes (0x198), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 200 | `char [200U]` | path |
| 0x0C8 | 200 | `char [200U]` | info |
| 0x190 | 4 | `u32` | line_num |
| 0x194 | 4 | `u32` | padding |

### struct rogue_fwif_tracebuf_space

Size 424 bytes (0x1A8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | trace_pointer |
| 0x004 | 4 | `u32` | trace_buffer_fw_addr |
| 0x008 | 8 | `u32*` | trace_buffer |
| 0x010 | 408 | `struct rogue_fwif_file_info_buf` | assert_buf |

### struct rogue_fw_fault_info

Size 432 bytes (0x1B0), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | cr_timer |
| 0x008 | 8 | `aligned_u64` | os_timer |
| 0x010 | 4 | `u32` | data |
| 0x014 | 4 | `u32` | reserved |
| 0x018 | 408 | `struct rogue_fwif_file_info_buf` | fault_buf |

### struct rogue_fwif_os_runtime_flags

Size 4 bytes (0x4), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| - | 3 bit | unsigned int | os_state (bit field) |
| - | 1 bit | unsigned int | fl_ok (bit field) |
| - | 1 bit | unsigned int | fl_grow_pending (bit field) |
| - | 1 bit | unsigned int | isolated_os (bit field) |
| - | 26 bit | unsigned int | reserved (bit field) |

### struct rogue_fwif_slr_entry

Size 48 bytes (0x30), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | timestamp |
| 0x008 | 4 | `u32` | fw_ctx_addr |
| 0x00C | 4 | `u32` | num_ufos |
| 0x010 | 30 | `char [30]` | ccb_name |
| 0x02E | 2 | `char [2]` | padding |

### struct rogue_fwif_tracebuf

Size 864 bytes (0x360), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | log_type |
| 0x008 | 848 | `struct rogue_fwif_tracebuf_space [2]` | tracebuf |
| 0x358 | 4 | `u32` | tracebuf_size_in_dwords |
| 0x35C | 4 | `u32` | tracebuf_flags |

### struct rogue_fwif_sysdata

Size 3624 bytes (0xE28), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | config_flags |
| 0x004 | 4 | `u32` | config_flags_ext |
| 0x008 | 4 | `enum rogue_fwif_pow_state` | pow_state |
| 0x00C | 4 | `u32` | hw_perf_ridx |
| 0x010 | 4 | `u32` | hw_perf_widx |
| 0x014 | 4 | `u32` | hw_perf_wrap_count |
| 0x018 | 4 | `u32` | hw_perf_size |
| 0x01C | 4 | `u32` | hw_perf_drop_count |
| 0x020 | 4 | `u32` | hw_perf_ut |
| 0x024 | 4 | `u32` | first_drop_ordinal |
| 0x028 | 4 | `u32` | last_drop_ordinal |
| 0x02C | 32 | `struct rogue_fwif_os_runtime_flags [(8U)]` | os_runtime_flags_mirror |
| 0x050 | 3456 | `struct rogue_fw_fault_info [(8U)]` | fault_info |
| 0xDD0 | 4 | `u32` | fw_faults |
| 0xDD4 | 8 | `u32 [2]` | cr_poll_addr |
| 0xDDC | 8 | `u32 [2]` | cr_poll_mask |
| 0xDE4 | 8 | `u32 [2]` | cr_poll_count |
| 0xDF0 | 8 | `aligned_u64` | start_idle_time |
| 0xDF8 | 4 | `u32` | hwr_state_flags |
| 0xDFC | 36 | `u32 [((8) + 1U)]` | hwr_recovery_flags |
| 0xE20 | 4 | `u32` | fw_sys_data_flags |
| 0xE24 | 4 | `u32` | mc_config |

### struct rogue_fwif_osdata

Size 584 bytes (0x248), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | fw_os_config_flags |
| 0x004 | 4 | `u32` | fw_sync_check_mark |
| 0x008 | 4 | `u32` | host_sync_check_mark |
| 0x00C | 4 | `u32` | forced_updates_requested |
| 0x010 | 1 | `u8` | slr_log_wp |
| 0x018 | 48 | `struct rogue_fwif_slr_entry` | slr_log_first |
| 0x048 | 480 | `struct rogue_fwif_slr_entry [10]` | slr_log |
| 0x228 | 8 | `aligned_u64` | last_forced_update_time |
| 0x230 | 8 | `u32 [2]` | interrupt_count |
| 0x238 | 4 | `u32` | kccb_cmds_executed |
| 0x23C | 4 | `u32` | power_sync_fw_addr |
| 0x240 | 4 | `u32` | fw_os_data_flags |
| 0x244 | 4 | `u32` | padding |

### struct rogue_bifinfo

Size 32 bytes (0x20), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | bif_req_status |
| 0x008 | 8 | `aligned_u64` | bif_mmu_status |
| 0x010 | 8 | `aligned_u64` | pc_address |
| 0x018 | 8 | `aligned_u64` | reserved |

### struct rogue_eccinfo

Size 4 bytes (0x4), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | fault_gpu |

### struct rogue_mmuinfo

Size 32 bytes (0x20), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 16 | `aligned_u64 [2]` | mmu_status |
| 0x010 | 8 | `aligned_u64` | pc_address |
| 0x018 | 8 | `aligned_u64` | reserved |

### struct rogue_pollinfo

Size 24 bytes (0x18), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | thread_num |
| 0x004 | 4 | `u32` | cr_poll_addr |
| 0x008 | 4 | `u32` | cr_poll_mask |
| 0x00C | 4 | `u32` | cr_poll_last_value |
| 0x010 | 8 | `aligned_u64` | reserved |

### struct rogue_tlbinfo

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | bad_addr |
| 0x004 | 4 | `u32` | entry_lo |

### struct rogue_hwrinfo

Size 136 bytes (0x88), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 32 | `union {...}` | hwr_data |
| 0x000 | 32 | `struct rogue_bifinfo` | hwr_data.bif_info |
| 0x000 | 32 | `struct rogue_mmuinfo` | hwr_data.mmu_info |
| 0x000 | 24 | `struct rogue_pollinfo` | hwr_data.poll_info |
| 0x000 | 8 | `struct rogue_tlbinfo` | hwr_data.tlb_info |
| 0x000 | 4 | `struct rogue_eccinfo` | hwr_data.ecc_info |
| 0x020 | 8 | `aligned_u64` | cr_timer |
| 0x028 | 8 | `aligned_u64` | os_timer |
| 0x030 | 4 | `u32` | frame_num |
| 0x034 | 4 | `u32` | pid |
| 0x038 | 4 | `u32` | active_hwrt_data |
| 0x03C | 4 | `u32` | hwr_number |
| 0x040 | 4 | `u32` | event_status |
| 0x044 | 4 | `u32` | hwr_recovery_flags |
| 0x048 | 4 | `enum rogue_hwrtype` | hwr_type |
| 0x04C | 4 | `u32` | dm |
| 0x050 | 4 | `u32` | core_id |
| 0x058 | 8 | `aligned_u64` | cr_time_of_kick |
| 0x060 | 8 | `aligned_u64` | cr_time_hw_reset_start |
| 0x068 | 8 | `aligned_u64` | cr_time_hw_reset_finish |
| 0x070 | 8 | `aligned_u64` | cr_time_freelist_ready |
| 0x078 | 16 | `aligned_u64 [2]` | reserved |

### struct rogue_fwif_hwrinfobuf

Size 2336 bytes (0x920), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 2176 | `struct rogue_hwrinfo [(8U + 8U)]` | hwr_info |
| 0x880 | 4 | `u32` | hwr_counter |
| 0x884 | 4 | `u32` | write_index |
| 0x888 | 4 | `u32` | dd_req_count |
| 0x88C | 4 | `u32` | hwr_info_buf_flags |
| 0x890 | 36 | `u32 [((8) + 1U)]` | hwr_dm_locked_up_count |
| 0x8B4 | 36 | `u32 [((8) + 1U)]` | hwr_dm_overran_count |
| 0x8D8 | 36 | `u32 [((8) + 1U)]` | hwr_dm_recovered_count |
| 0x8FC | 36 | `u32 [((8) + 1U)]` | hwr_dm_false_detect_count |

### struct rogue_fw_register_list

Size 8 bytes (0x8), alignment 2.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 2 | `u16` | reg_num |
| 0x002 | 2 | `u16` | indirect_reg_num |
| 0x004 | 2 | `u16` | indirect_start_val |
| 0x006 | 2 | `u16` | indirect_end_val |

### struct rogue_fwif_dllist_node

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | p |
| 0x004 | 4 | `u32` | n |

### struct rogue_fwif_fwmemcontext

Size 32 bytes (0x20), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | pc_dev_paddr |
| 0x008 | 4 | `u32` | page_cat_base_reg_set |
| 0x00C | 4 | `u32` | breakpoint_addr |
| 0x010 | 4 | `u32` | bp_handler_addr |
| 0x014 | 4 | `u32` | breakpoint_ctl |
| 0x018 | 4 | `u32` | fw_mem_ctx_flags |
| 0x01C | 4 | `u32` | padding |

### struct rogue_fwif_geom_ctx_state_per_geom

Size 40 bytes (0x28), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | geom_reg_vdm_call_stack_pointer |
| 0x008 | 8 | `aligned_u64` | geom_reg_vdm_call_stack_pointer_init |
| 0x010 | 16 | `u32 [4]` | geom_reg_vbs_so_prim |
| 0x020 | 2 | `u16` | geom_current_idx |
| 0x022 | 6 | `u16 [3]` | padding |

### struct rogue_fwif_geom_ctx_state

Size 160 bytes (0xA0), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 160 | `struct rogue_fwif_geom_ctx_state_per_geom [4]` | geom_core |

### struct rogue_fwif_frag_ctx_state

Size 16 bytes (0x10), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | frag_reg_pm_deallocated_mask_status |
| 0x004 | 4 | `u32` | frag_reg_dm_pds_mtilefree_status |
| 0x008 | 4 | `u32` | ctx_state_flags |
| 0x00C | 0 | `u32 []` | frag_reg_isp_store |

### struct rogue_fwif_compute_ctx_state

Size 4 bytes (0x4), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | ctx_state_flags |

### struct rogue_fwif_fwcommoncontext

Size 152 bytes (0x98), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | ccbctl_fw_addr |
| 0x004 | 4 | `u32` | ccb_fw_addr |
| 0x008 | 16 | `struct rogue_fwif_dma_addr` | ccb_meta_dma_addr |
| 0x018 | 4 | `u32` | context_state_addr |
| 0x01C | 4 | `u32` | fw_com_ctx_flags |
| 0x020 | 4 | `u32` | priority |
| 0x024 | 4 | `u32` | priority_seq_num |
| 0x028 | 4 | `u32` | rf_cmd_addr |
| 0x02C | 1 | `_Bool` | stats_pending |
| 0x030 | 4 | `s32` | stats_num_stores |
| 0x034 | 4 | `s32` | stats_num_out_of_memory |
| 0x038 | 4 | `s32` | stats_num_partial_renders |
| 0x03C | 4 | `u32` | dm |
| 0x040 | 8 | `aligned_u64` | wait_signal_address |
| 0x048 | 8 | `struct rogue_fwif_dllist_node` | wait_signal_node |
| 0x050 | 8 | `struct rogue_fwif_dllist_node` | buf_stalled_node |
| 0x058 | 8 | `aligned_u64` | cbuf_queue_ctrl_addr |
| 0x060 | 8 | `aligned_u64` | robustness_address |
| 0x068 | 4 | `u32` | max_deadline_ms |
| 0x06C | 1 | `_Bool` | read_offset_needs_reset |
| 0x070 | 8 | `struct rogue_fwif_dllist_node` | waiting_node |
| 0x078 | 8 | `struct rogue_fwif_dllist_node` | run_node |
| 0x080 | 8 | `struct rogue_fwif_ufo` | last_failed_ufo |
| 0x088 | 4 | `u32` | fw_mem_context_fw_addr |
| 0x08C | 4 | `u32` | server_common_context_id |
| 0x090 | 4 | `u32` | pid |
| 0x094 | 1 | `_Bool` | geom_oom_disabled |

### struct rogue_fwif_fwrendercontext

Size 680 bytes (0x2A8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 152 | `struct rogue_fwif_fwcommoncontext` | geom_context |
| 0x098 | 152 | `struct rogue_fwif_fwcommoncontext` | frag_context |
| 0x130 | 368 | `struct rogue_fwif_static_rendercontext_state` | static_render_context_state |
| 0x2A0 | 4 | `u32` | work_est_ccb_submitted |
| 0x2A4 | 4 | `u32` | fw_render_ctx_flags |

### struct rogue_fwif_fwcomputecontext

Size 232 bytes (0xE8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 152 | `struct rogue_fwif_fwcommoncontext` | cdm_context |
| 0x098 | 56 | `struct rogue_fwif_static_computecontext_state` | static_compute_context_state |
| 0x0D0 | 4 | `u32` | work_est_ccb_submitted |
| 0x0D4 | 4 | `u32` | compute_ctx_flags |
| 0x0D8 | 4 | `u32` | wgp_state |
| 0x0DC | 4 | `u32` | wgp_checksum |
| 0x0E0 | 4 | `u32` | core_mask_a |
| 0x0E4 | 4 | `u32` | core_mask_b |

### struct rogue_fwif_fwtdmcontext

Size 160 bytes (0xA0), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 152 | `struct rogue_fwif_fwcommoncontext` | tdm_context |
| 0x098 | 4 | `u32` | work_est_ccb_submitted |

### struct rogue_fwif_fwtransfercontext

Size 152 bytes (0x98), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 152 | `struct rogue_fwif_fwcommoncontext` | tq_context |

### struct rogue_fwif_ccb_ctl

Size 144 bytes (0x90), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | write_offset |
| 0x004 | 124 | `u8 [128 - sizeof(u32)]` | padding |
| 0x080 | 4 | `u32` | read_offset |
| 0x084 | 4 | `u32` | wrap_mask |
| 0x088 | 4 | `u32` | cmd_size |
| 0x08C | 4 | `u32` | padding2 |

### struct rogue_fwif_mmucachedata

Size 12 bytes (0xC), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | cache_flags |
| 0x004 | 4 | `u32` | mmu_cache_sync_fw_addr |
| 0x008 | 4 | `u32` | mmu_cache_sync_update_value |

### struct rogue_fwif_bpdata

Size 32 bytes (0x20), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | fw_mem_context_fw_addr |
| 0x004 | 4 | `u32` | bp_addr |
| 0x008 | 4 | `u32` | bp_handler_addr |
| 0x00C | 4 | `u32` | bp_dm |
| 0x010 | 4 | `u32` | bp_data_flags |
| 0x014 | 4 | `u32` | temp_regs |
| 0x018 | 4 | `u32` | shared_regs |
| 0x01C | 4 | `u32` | dm |

### struct rogue_fwif_kccb_cmd_kick_data

Size 32 bytes (0x20), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | context_fw_addr |
| 0x004 | 4 | `u32` | client_woff_update |
| 0x008 | 4 | `u32` | client_wrap_mask_update |
| 0x00C | 4 | `u32` | num_cleanup_ctl |
| 0x010 | 12 | `u32 [((2) + 1U)]` | cleanup_ctl_fw_addr |
| 0x01C | 4 | `u32` | work_est_cmd_header_offset |

### struct rogue_fwif_kccb_cmd_combined_geom_frag_kick_data

Size 64 bytes (0x40), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 32 | `struct rogue_fwif_kccb_cmd_kick_data` | geom_cmd_kick_data |
| 0x020 | 32 | `struct rogue_fwif_kccb_cmd_kick_data` | frag_cmd_kick_data |

### struct rogue_fwif_kccb_cmd_force_update_data

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | context_fw_addr |
| 0x004 | 4 | `u32` | ccb_fence_offset |

### struct rogue_fwif_cleanup_request

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_cleanup_type` | cleanup_type |
| 0x004 | 4 | `union {...}` | cleanup_data |
| 0x004 | 4 | `u32` | cleanup_data.context_fw_addr |
| 0x004 | 4 | `u32` | cleanup_data.hwrt_data_fw_addr |
| 0x004 | 4 | `u32` | cleanup_data.freelist_fw_addr |
| 0x004 | 4 | `u32` | cleanup_data.zs_buffer_fw_addr |

### struct rogue_fwif_power_request

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_power_type` | pow_type |
| 0x004 | 4 | `union {...}` | power_req_data |
| 0x004 | 4 | `u32` | power_req_data.num_of_dusts |
| 0x004 | 1 | `_Bool` | power_req_data.forced |
| 0x004 | 4 | `enum rogue_fwif_power_force_idle_type` | power_req_data.pow_request_type |

### struct rogue_fwif_slcflushinvaldata

Size 32 bytes (0x20), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | context_fw_addr |
| 0x004 | 1 | `_Bool` | inval |
| 0x008 | 1 | `_Bool` | dm_context |
| 0x010 | 8 | `aligned_u64` | address |
| 0x018 | 8 | `aligned_u64` | size |

### struct rogue_fwif_hwperf_ctrl

Size 16 bytes (0x10), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_hwperf_update_config` | opcode |
| 0x008 | 8 | `aligned_u64` | mask |

### struct rogue_fwif_hwperf_config_enable_blks

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | num_blocks |
| 0x004 | 4 | `u32` | block_configs_fw_addr |

### struct rogue_fwif_hwperf_config_da_blks

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | num_blocks |
| 0x004 | 4 | `u32` | block_configs_fw_addr |

### struct rogue_fwif_coreclkspeedchange_data

Size 4 bytes (0x4), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | new_clock_speed |

### struct rogue_fwif_hwperf_ctrl_blks

Size 40 bytes (0x28), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 1 | `_Bool` | enable |
| 0x004 | 4 | `u32` | num_blocks |
| 0x008 | 32 | `u16 [16]` | block_ids |

### struct rogue_fwif_hwperf_select_custom_cntrs

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 2 | `u16` | custom_block |
| 0x002 | 2 | `u16` | num_counters |
| 0x004 | 4 | `u32` | custom_counter_ids_fw_addr |

### struct rogue_fwif_zsbuffer_backing_data

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | zs_buffer_fw_addr |
| 0x004 | 1 | `_Bool` | done |

### struct rogue_fwif_freelist_gs_data

Size 16 bytes (0x10), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | freelist_fw_addr |
| 0x004 | 4 | `u32` | delta_pages |
| 0x008 | 4 | `u32` | new_pages |
| 0x00C | 4 | `u32` | ready_pages |

### struct rogue_fwif_freelists_reconstruction_data

Size 76 bytes (0x4C), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | freelist_count |
| 0x004 | 72 | `u32 [(3 * 3 * 2U)]` | freelist_ids |

### struct rogue_fwif_write_offset_update_data

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | context_fw_addr |

### struct pdvfs_opp

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | volt |
| 0x004 | 4 | `u32` | freq |

### struct rogue_fwif_pdvfs_opp

Size 136 bytes (0x88), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 128 | `struct pdvfs_opp [16]` | opp_values |
| 0x080 | 4 | `u32` | min_opp_point |
| 0x084 | 4 | `u32` | max_opp_point |

### struct rogue_fwif_pdvfs_max_freq_data

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | max_opp_point |

### struct rogue_fwif_pdvfs_min_freq_data

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | min_opp_point |

### struct rogue_fwif_reg_cfg_rec

Size 24 bytes (0x18), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u64` | sddr |
| 0x008 | 8 | `u64` | mask |
| 0x010 | 8 | `u64` | value |

### struct rogue_fwif_regconfig_data

Size 32 bytes (0x20), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_regdata_cmd_type` | cmd_type |
| 0x004 | 4 | `enum rogue_fwif_reg_cfg_type` | reg_config_type |
| 0x008 | 24 | `struct rogue_fwif_reg_cfg_rec` | reg_config |

### struct rogue_fwif_reg_cfg

Size 12296 bytes (0x3008), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u8 [((((u32)ROGUE_FWIF_REG_CFG_TYPE_ALL)+(sizeof(u32))-1)&~((sizeof(u32))-1))]` | num_regs_type |
| 0x008 | 12288 | `struct rogue_fwif_reg_cfg_rec [512]` | reg_configs |

### struct rogue_fwif_os_state_change_data

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | osid |
| 0x004 | 4 | `enum rogue_fwif_os_state_change` | new_os_state |

### struct rogue_fwif_counter_dump_data

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_counter_dump_request` | counter_dump_request |

### struct rogue_fwif_kccb_cmd

Size 88 bytes (0x58), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_kccb_cmd_type` | cmd_type |
| 0x004 | 4 | `u32` | kccb_flags |
| 0x008 | 80 | `union {...}` | cmd_data |
| 0x008 | 32 | `struct rogue_fwif_kccb_cmd_kick_data` | cmd_data.cmd_kick_data |
| 0x008 | 64 | `struct rogue_fwif_kccb_cmd_combined_geom_frag_kick_data` | cmd_data.combined_geom_frag_cmd_kick_data |
| 0x008 | 12 | `struct rogue_fwif_mmucachedata` | cmd_data.mmu_cache_data |
| 0x008 | 32 | `struct rogue_fwif_bpdata` | cmd_data.bp_data |
| 0x008 | 32 | `struct rogue_fwif_slcflushinvaldata` | cmd_data.slc_flush_inval_data |
| 0x008 | 8 | `struct rogue_fwif_cleanup_request` | cmd_data.cleanup_data |
| 0x008 | 8 | `struct rogue_fwif_power_request` | cmd_data.pow_data |
| 0x008 | 16 | `struct rogue_fwif_hwperf_ctrl` | cmd_data.hw_perf_ctrl |
| 0x008 | 8 | `struct rogue_fwif_hwperf_config_enable_blks` | cmd_data.hw_perf_cfg_enable_blks |
| 0x008 | 40 | `struct rogue_fwif_hwperf_ctrl_blks` | cmd_data.hw_perf_ctrl_blks |
| 0x008 | 8 | `struct rogue_fwif_hwperf_select_custom_cntrs` | cmd_data.hw_perf_select_cstm_cntrs |
| 0x008 | 8 | `struct rogue_fwif_hwperf_config_da_blks` | cmd_data.hw_perf_cfg_da_blks |
| 0x008 | 4 | `struct rogue_fwif_coreclkspeedchange_data` | cmd_data.core_clk_speed_change_data |
| 0x008 | 8 | `struct rogue_fwif_zsbuffer_backing_data` | cmd_data.zs_buffer_backing_data |
| 0x008 | 16 | `struct rogue_fwif_freelist_gs_data` | cmd_data.free_list_gs_data |
| 0x008 | 76 | `struct rogue_fwif_freelists_reconstruction_data` | cmd_data.free_lists_reconstruction_data |
| 0x008 | 32 | `struct rogue_fwif_regconfig_data` | cmd_data.reg_config_data |
| 0x008 | 8 | `struct rogue_fwif_write_offset_update_data` | cmd_data.write_offset_update_data |
| 0x008 | 8 | `struct rogue_fwif_pdvfs_max_freq_data` | cmd_data.pdvfs_max_freq_data |
| 0x008 | 8 | `struct rogue_fwif_pdvfs_min_freq_data` | cmd_data.pdvfs_min_freq_data |
| 0x008 | 8 | `struct rogue_fwif_os_state_change_data` | cmd_data.cmd_os_online_state_data |
| 0x008 | 4 | `u32` | cmd_data.tbi_buffer_fw_addr |
| 0x008 | 8 | `struct rogue_fwif_counter_dump_data` | cmd_data.counter_dump_config_data |
| 0x008 | 8 | `struct rogue_fwif_kccb_cmd_force_update_data` | cmd_data.force_update_data |

### struct rogue_fwif_fwccb_cmd_zsbuffer_backing_data

Size 4 bytes (0x4), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | zs_buffer_id |

### struct rogue_fwif_fwccb_cmd_freelist_gs_data

Size 4 bytes (0x4), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | freelist_id |

### struct rogue_fwif_fwccb_cmd_freelists_reconstruction_data

Size 80 bytes (0x50), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | freelist_count |
| 0x004 | 4 | `u32` | hwr_counter |
| 0x008 | 72 | `u32 [(3 * 3 * 2U)]` | freelist_ids |

### struct rogue_fwif_fwccb_cmd_context_reset_data

Size 40 bytes (0x28), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | server_common_context_id |
| 0x004 | 4 | `u32` | reset_reason |
| 0x008 | 4 | `u32` | dm |
| 0x00C | 4 | `u32` | reset_job_ref |
| 0x010 | 4 | `u32` | flags |
| 0x018 | 8 | `aligned_u64` | pc_address |
| 0x020 | 8 | `aligned_u64` | fault_address |

### struct rogue_fwif_fwccb_cmd_fw_pagefault_data

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u64` | fw_fault_addr |

### struct rogue_fwif_fwccb_cmd_update_stats_data

Size 12 bytes (0xC), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_fwccb_cmd_update_stats_type` | element_to_update |
| 0x004 | 4 | `u32` | pid_owner |
| 0x008 | 4 | `s32` | adjustment_value |

### struct rogue_fwif_fwccb_cmd_core_clk_rate_change_data

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | core_clk_rate |

### struct rogue_fwif_fwccb_cmd

Size 88 bytes (0x58), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_fwccb_cmd_type` | cmd_type |
| 0x004 | 4 | `u32` | fwccb_flags |
| 0x008 | 80 | `union {...}` | cmd_data |
| 0x008 | 4 | `struct rogue_fwif_fwccb_cmd_zsbuffer_backing_data` | cmd_data.cmd_zs_buffer_backing |
| 0x008 | 4 | `struct rogue_fwif_fwccb_cmd_freelist_gs_data` | cmd_data.cmd_free_list_gs |
| 0x008 | 80 | `struct rogue_fwif_fwccb_cmd_freelists_reconstruction_data` | cmd_data.cmd_freelists_reconstruction |
| 0x008 | 40 | `struct rogue_fwif_fwccb_cmd_context_reset_data` | cmd_data.cmd_context_reset_notification |
| 0x008 | 12 | `struct rogue_fwif_fwccb_cmd_update_stats_data` | cmd_data.cmd_update_stats_data |
| 0x008 | 8 | `struct rogue_fwif_fwccb_cmd_core_clk_rate_change_data` | cmd_data.cmd_core_clk_rate_change |
| 0x008 | 8 | `struct rogue_fwif_fwccb_cmd_fw_pagefault_data` | cmd_data.cmd_fw_pagefault |

### struct rogue_fwif_workest_fwccb_cmd

Size 8 bytes (0x8), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 2 | `u16` | return_data_index |
| 0x004 | 4 | `u32` | cycles_taken |

### struct rogue_fwif_workest_kick_data

Size 24 bytes (0x18), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 2 | `u16` | return_data_index |
| 0x008 | 4 | `u32` | cycles_prediction |
| 0x010 | 8 | `aligned_u64` | deadline |

### struct rogue_fwif_ccb_cmd_header

Size 40 bytes (0x28), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | cmd_type |
| 0x004 | 4 | `u32` | cmd_size |
| 0x008 | 4 | `u32` | ext_job_ref |
| 0x00C | 4 | `u32` | int_job_ref |
| 0x010 | 24 | `struct rogue_fwif_workest_kick_data` | work_est_kick_data |

### struct rogue_fwif_cmd_priority

Size 4 bytes (0x4), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `s32` | priority |

### struct rogue_fwif_sigbuf_ctl

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | buffer_fw_addr |
| 0x004 | 4 | `u32` | left_size_in_regs |

### struct rogue_fwif_counter_dump_ctl

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | buffer_fw_addr |
| 0x004 | 4 | `u32` | size_in_dwords |

### struct rogue_fwif_firmware_gcov_ctl

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | buffer_fw_addr |
| 0x004 | 4 | `u32` | size |

### struct rogue_fwif_compchecks_bvnc

Size 16 bytes (0x10), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | layout_version |
| 0x008 | 8 | `aligned_u64` | bvnc |

### struct rogue_fwif_init_options

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 1 | `u8` | os_count_support |
| 0x001 | 7 | `u8 [7]` | padding |

### struct rogue_fwif_compchecks

Size 64 bytes (0x40), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 16 | `struct rogue_fwif_compchecks_bvnc` | hw_bvnc |
| 0x010 | 16 | `struct rogue_fwif_compchecks_bvnc` | fw_bvnc |
| 0x020 | 4 | `u32` | fw_processor_version |
| 0x024 | 4 | `u32` | ddk_version |
| 0x028 | 4 | `u32` | ddk_build |
| 0x02C | 4 | `u32` | build_options |
| 0x030 | 8 | `struct rogue_fwif_init_options` | init_options |
| 0x038 | 1 | `_Bool` | updated |
| 0x03C | 4 | `u32` | padding |

### struct rogue_fwif_runtime_cfg

Size 72 bytes (0x48), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | active_pm_latency_ms |
| 0x004 | 4 | `u32` | runtime_cfg_flags |
| 0x008 | 1 | `_Bool` | active_pm_latency_persistant |
| 0x00C | 4 | `u32` | core_clock_speed |
| 0x010 | 4 | `u32` | default_dusts_num_init |
| 0x014 | 4 | `u32` | phr_mode |
| 0x018 | 4 | `u32` | hcs_deadline_ms |
| 0x01C | 4 | `u32` | wdg_period_us |
| 0x020 | 32 | `u32 [(8U)]` | osid_priority |
| 0x040 | 4 | `u32` | hwperf_buf_fw_addr |
| 0x044 | 1 | `_Bool` | padding |

### struct rogue_fwif_connection_ctl

Size 16 bytes (0x10), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `enum rogue_fwif_connection_fw_state` | connection_fw_state |
| 0x004 | 4 | `enum rogue_fwif_connection_os_state` | connection_os_state |
| 0x008 | 4 | `u32` | alive_fw_token |
| 0x00C | 4 | `u32` | alive_os_token |

### struct rogue_fwif_osinit

Size 104 bytes (0x68), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | kernel_ccbctl_fw_addr |
| 0x004 | 4 | `u32` | kernel_ccb_fw_addr |
| 0x008 | 4 | `u32` | kernel_ccb_rtn_slots_fw_addr |
| 0x00C | 4 | `u32` | firmware_ccbctl_fw_addr |
| 0x010 | 4 | `u32` | firmware_ccb_fw_addr |
| 0x014 | 4 | `u32` | work_est_firmware_ccbctl_fw_addr |
| 0x018 | 4 | `u32` | work_est_firmware_ccb_fw_addr |
| 0x01C | 4 | `u32` | rogue_fwif_hwr_info_buf_ctl_fw_addr |
| 0x020 | 4 | `u32` | hwr_debug_dump_limit |
| 0x024 | 4 | `u32` | fw_os_data_fw_addr |
| 0x028 | 64 | `struct rogue_fwif_compchecks` | rogue_comp_checks |

### struct rogue_hwperf_bvnc_block

Size 8 bytes (0x8), alignment 2.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 2 | `u16` | block_id |
| 0x002 | 2 | `u16` | num_counters |
| 0x004 | 2 | `u16` | num_blocks |
| 0x006 | 2 | `u16` | reserved |

### struct rogue_hwperf_bvnc

Size 160 bytes (0xA0), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 24 | `char [(24)]` | bvnc_string |
| 0x018 | 4 | `u32` | bvnc_km_feature_flags |
| 0x01C | 2 | `u16` | num_bvnc_blocks |
| 0x01E | 2 | `u16` | bvnc_gpu_cores |
| 0x020 | 128 | `struct rogue_hwperf_bvnc_block [(16U)]` | bvnc_blocks |

### struct rogue_fwif_sysinit

Size 544 bytes (0x220), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | fault_phys_addr |
| 0x008 | 8 | `aligned_u64` | pds_exec_base |
| 0x010 | 8 | `aligned_u64` | usc_exec_base |
| 0x018 | 8 | `aligned_u64` | fbcdc_state_table_base |
| 0x020 | 8 | `aligned_u64` | fbcdc_large_state_table_base |
| 0x028 | 8 | `aligned_u64` | texture_heap_base |
| 0x030 | 8 | `u64` | hw_perf_filter |
| 0x038 | 8 | `aligned_u64` | slc3_fence_dev_addr |
| 0x040 | 16 | `u32 [ROGUE_FWIF_TPU_DM_LAST]` | tpu_trilinear_frac_mask |
| 0x050 | 72 | `struct rogue_fwif_sigbuf_ctl [((8) + 1U)]` | sigbuf_ctl |
| 0x098 | 136 | `struct rogue_fwif_pdvfs_opp` | pdvfs_opp_info |
| 0x120 | 16 | `struct rogue_fwif_dma_addr` | coremem_data_store |
| 0x130 | 8 | `struct rogue_fwif_counter_dump_ctl` | counter_dump_ctl |
| 0x138 | 4 | `u32` | filter_flags |
| 0x13C | 4 | `u32` | runtime_cfg_fw_addr |
| 0x140 | 4 | `u32` | trace_buf_ctl_fw_addr |
| 0x144 | 4 | `u32` | fw_sys_data_fw_addr |
| 0x148 | 4 | `u32` | gpu_util_fw_cb_ctl_fw_addr |
| 0x14C | 4 | `u32` | reg_cfg_fw_addr |
| 0x150 | 4 | `u32` | hwperf_ctl_fw_addr |
| 0x154 | 4 | `u32` | align_checks |
| 0x158 | 4 | `u32` | initial_core_clock_speed |
| 0x15C | 4 | `u32` | active_pm_latency_ms |
| 0x160 | 1 | `_Bool` | firmware_started |
| 0x164 | 4 | `u32` | marker_val |
| 0x168 | 4 | `u32` | firmware_started_timestamp |
| 0x16C | 4 | `u32` | jones_disable_mask |
| 0x170 | 4 | `enum fw_perf_conf` | firmware_perf |
| 0x174 | 4 | `u32` | core_clock_rate_fw_addr |
| 0x178 | 4 | `enum rogue_fwif_gpio_val_mode` | gpio_validation_mode |
| 0x17C | 160 | `struct rogue_hwperf_bvnc` | bvnc_km_feature_flags |
| 0x21C | 4 | `u32` | tfbc_compression_control |

### struct rogue_fwif_time_corr

Size 40 bytes (0x28), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | os_timestamp |
| 0x008 | 8 | `aligned_u64` | os_mono_timestamp |
| 0x010 | 8 | `aligned_u64` | cr_timestamp |
| 0x018 | 8 | `aligned_u64` | cr_delta_to_os_delta_kns |
| 0x020 | 4 | `u32` | core_clock_speed |
| 0x024 | 4 | `u32` | reserved |

### struct rogue_fwif_gpu_util_fwcb

Size 10280 bytes (0x2828), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 10240 | `struct rogue_fwif_time_corr [256U]` | time_corr |
| 0x2800 | 4 | `u32` | time_corr_seq_count |
| 0x2804 | 4 | `u32` | gpu_util_flags |
| 0x2808 | 8 | `aligned_u64` | last_word |
| 0x2810 | 24 | `aligned_u64 [3U]` | stats_counters |

### struct rogue_fwif_rta_ctl

Size 32 bytes (0x20), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | render_target_index |
| 0x004 | 4 | `u32` | current_render_target |
| 0x008 | 4 | `u32` | active_render_targets |
| 0x00C | 4 | `u32` | cumul_active_render_targets |
| 0x010 | 4 | `u32` | valid_render_targets_fw_addr |
| 0x014 | 4 | `u32` | rta_num_partial_renders_fw_addr |
| 0x018 | 4 | `u32` | max_rts |
| 0x01C | 4 | `u32` | rta_ctl_flags |

### struct rogue_fwif_freelist

Size 64 bytes (0x40), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | freelist_dev_addr |
| 0x008 | 8 | `aligned_u64` | current_dev_addr |
| 0x010 | 4 | `u32` | current_stack_top |
| 0x014 | 4 | `u32` | max_pages |
| 0x018 | 4 | `u32` | grow_pages |
| 0x01C | 4 | `u32` | current_pages |
| 0x020 | 4 | `u32` | allocated_page_count |
| 0x024 | 4 | `u32` | allocated_mmu_page_count |
| 0x028 | 4 | `u32` | freelist_id |
| 0x02C | 1 | `_Bool` | grow_pending |
| 0x030 | 4 | `u32` | ready_pages |
| 0x034 | 4 | `u32` | freelist_flags |
| 0x038 | 4 | `u32` | pm_global_pb |
| 0x03C | 4 | `u32` | padding |

### struct rogue_fwif_hwrtdata_common

Size 88 bytes (0x58), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 1 | `_Bool` | geom_caches_need_zeroing |
| 0x004 | 4 | `u32` | screen_pixel_max |
| 0x008 | 8 | `aligned_u64` | multi_sample_ctl |
| 0x010 | 8 | `u64` | flipped_multi_sample_ctl |
| 0x018 | 4 | `u32` | tpc_stride |
| 0x01C | 4 | `u32` | tpc_size |
| 0x020 | 4 | `u32` | te_screen |
| 0x024 | 4 | `u32` | mtile_stride |
| 0x028 | 4 | `u32` | teaa |
| 0x02C | 4 | `u32` | te_mtile1 |
| 0x030 | 4 | `u32` | te_mtile2 |
| 0x034 | 4 | `u32` | isp_merge_lower_x |
| 0x038 | 4 | `u32` | isp_merge_lower_y |
| 0x03C | 4 | `u32` | isp_merge_upper_x |
| 0x040 | 4 | `u32` | isp_merge_upper_y |
| 0x044 | 4 | `u32` | isp_merge_scale_x |
| 0x048 | 4 | `u32` | isp_merge_scale_y |
| 0x04C | 4 | `u32` | rgn_header_size |
| 0x050 | 4 | `u32` | isp_mtile_size |
| 0x054 | 4 | `u32` | padding |

### struct rogue_fwif_hwrtdata

Size 384 bytes (0x180), alignment 64.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `aligned_u64` | pm_mlist_dev_addr |
| 0x008 | 32 | `aligned_u64 [4]` | vce_cat_base |
| 0x028 | 32 | `aligned_u64 [4]` | vce_last_cat_base |
| 0x048 | 32 | `aligned_u64 [4]` | te_cat_base |
| 0x068 | 32 | `aligned_u64 [4]` | te_last_cat_base |
| 0x088 | 8 | `aligned_u64` | alist_cat_base |
| 0x090 | 8 | `aligned_u64` | alist_last_cat_base |
| 0x098 | 8 | `aligned_u64` | pm_alist_stack_pointer |
| 0x0A0 | 4 | `u32` | pm_mlist_stack_pointer |
| 0x0A4 | 4 | `u32` | hwrt_data_common_fw_addr |
| 0x0A8 | 4 | `u32` | hwrt_data_flags |
| 0x0AC | 4 | `enum rogue_fwif_rtdata_state` | state |
| 0x0B0 | 12 | `u32 [3]` | freelists_fw_addr |
| 0x0BC | 12 | `u32 [3]` | freelist_hwr_snapshot |
| 0x0C8 | 8 | `aligned_u64` | vheap_table_dev_addr |
| 0x0D0 | 32 | `struct rogue_fwif_rta_ctl` | rta_ctl |
| 0x0F0 | 8 | `aligned_u64` | tail_ptrs_dev_addr |
| 0x0F8 | 8 | `aligned_u64` | macrotile_array_dev_addr |
| 0x100 | 8 | `aligned_u64` | rgn_header_dev_addr |
| 0x108 | 8 | `aligned_u64` | rtc_dev_addr |
| 0x110 | 4 | `u32` | owner_geom_not_used_by_host |
| 0x114 | 1 | `_Bool` | geom_caches_need_zeroing |
| 0x140 | 8 | `struct rogue_fwif_cleanup_ctl` | cleanup_state |

## Job command structures (user space builds these, kernel copies into the CCCB) (`pvr_rogue_fwif_client.h`)

### struct rogue_fwif_geom_regs

Size 64 bytes (0x40), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u64` | vdm_ctrl_stream_base |
| 0x008 | 8 | `u64` | tpu_border_colour_table |
| 0x010 | 8 | `u64` | vdm_draw_indirect0 |
| 0x018 | 4 | `u32` | vdm_draw_indirect1 |
| 0x01C | 4 | `u32` | ppp_ctrl |
| 0x020 | 4 | `u32` | te_psg |
| 0x024 | 4 | `u32` | tpu |
| 0x028 | 4 | `u32` | vdm_context_resume_task0_size |
| 0x02C | 4 | `u32` | vdm_context_resume_task3_size |
| 0x030 | 4 | `u32` | pds_ctrl |
| 0x034 | 4 | `u32` | view_idx |
| 0x038 | 4 | `u32` | pds_coeff_free_prog |
| 0x03C | 4 | `u32` | padding |

### struct rogue_fwif_dummy_rgnhdr_init_geom_regs

Size 8 bytes (0x8), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u64` | te_psgregion_addr |

### struct rogue_fwif_cmd_geom

Size 112 bytes (0x70), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 16 | `struct rogue_fwif_cmd_geom_frag_shared` | cmd_shared |
| 0x010 | 64 | `struct rogue_fwif_geom_regs` | regs |
| 0x050 | 4 | `u32` | flags |
| 0x054 | 8 | `struct rogue_fwif_ufo` | partial_render_geom_frag_fence |
| 0x060 | 8 | `struct rogue_fwif_dummy_rgnhdr_init_geom_regs` | dummy_rgnhdr_init_geom_regs |
| 0x068 | 4 | `u32` | brn61484_66333_live_rt |
| 0x06C | 4 | `u32` | padding |

### struct rogue_fwif_frag_regs

Size 448 bytes (0x1C0), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | usc_pixel_output_ctrl |
| 0x004 | 32 | `u32 [8U]` | usc_clear_register |
| 0x024 | 4 | `u32` | isp_bgobjdepth |
| 0x028 | 4 | `u32` | isp_bgobjvals |
| 0x02C | 4 | `u32` | isp_aa |
| 0x030 | 4 | `u32` | isp_xtp_pipe_enable |
| 0x034 | 4 | `u32` | isp_ctl |
| 0x038 | 4 | `u32` | tpu |
| 0x03C | 4 | `u32` | event_pixel_pds_info |
| 0x040 | 4 | `u32` | pixel_phantom |
| 0x044 | 4 | `u32` | view_idx |
| 0x048 | 4 | `u32` | event_pixel_pds_data |
| 0x04C | 4 | `u32` | brn65101_event_pixel_pds_data |
| 0x050 | 4 | `u32` | isp_oclqry_stride |
| 0x054 | 4 | `u32` | isp_zls_pixels |
| 0x058 | 4 | `u32` | rgx_cr_blackpearl_fix |
| 0x060 | 8 | `aligned_u64` | isp_scissor_base |
| 0x068 | 8 | `u64` | isp_dbias_base |
| 0x070 | 8 | `u64` | isp_oclqry_base |
| 0x078 | 8 | `u64` | isp_zlsctl |
| 0x080 | 8 | `u64` | isp_zload_store_base |
| 0x088 | 8 | `u64` | isp_stencil_load_store_base |
| 0x090 | 8 | `u64` | fb_cdc_zls |
| 0x098 | 192 | `u64 [8U][3U]` | pbe_word |
| 0x158 | 8 | `u64` | tpu_border_colour_table |
| 0x160 | 24 | `u64 [3U]` | pds_bgnd |
| 0x178 | 24 | `u64 [3U]` | pds_bgnd_brn65101 |
| 0x190 | 24 | `u64 [3U]` | pds_pr_bgnd |
| 0x1A8 | 8 | `u64` | isp_dummy_stencil_store_base |
| 0x1B0 | 8 | `u64` | isp_dummy_depth_store_base |
| 0x1B8 | 4 | `u32` | rgnhdr_single_rt_size |
| 0x1BC | 4 | `u32` | rgnhdr_scratch_offset |

### struct rogue_fwif_cmd_frag

Size 480 bytes (0x1E0), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 16 | `struct rogue_fwif_cmd_geom_frag_shared` | cmd_shared |
| 0x010 | 448 | `struct rogue_fwif_frag_regs` | regs |
| 0x1D0 | 4 | `u32` | flags |
| 0x1D4 | 4 | `u32` | zls_stride |
| 0x1D8 | 4 | `u32` | sls_stride |
| 0x1DC | 4 | `u32` | execute_count |

### struct rogue_fwif_compute_regs

Size 72 bytes (0x48), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u64` | tpu_border_colour_table |
| 0x008 | 8 | `u64` | cdm_cb_queue |
| 0x010 | 8 | `u64` | cdm_cb_base |
| 0x018 | 8 | `u64` | cdm_cb |
| 0x020 | 8 | `u64` | cdm_ctrl_stream_base |
| 0x028 | 8 | `u64` | cdm_context_state_base_addr |
| 0x030 | 4 | `u32` | tpu |
| 0x034 | 4 | `u32` | cdm_resume_pds1 |
| 0x038 | 4 | `u32` | cdm_item |
| 0x03C | 4 | `u32` | compute_cluster |
| 0x040 | 4 | `u32` | tpu_tag_cdm_ctrl |
| 0x044 | 4 | `u32` | padding |

### struct rogue_fwif_cmd_compute

Size 96 bytes (0x60), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `struct rogue_fwif_cmd_common` | common |
| 0x008 | 72 | `struct rogue_fwif_compute_regs` | regs |
| 0x050 | 4 | `u32` | flags |
| 0x054 | 4 | `u32` | num_temp_regions |
| 0x058 | 4 | `u32` | stream_start_offset |
| 0x05C | 4 | `u32` | execute_count |

### struct rogue_fwif_transfer_regs

Size 176 bytes (0xB0), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | isp_bgobjvals |
| 0x004 | 4 | `u32` | usc_pixel_output_ctrl |
| 0x008 | 4 | `u32` | usc_clear_register0 |
| 0x00C | 4 | `u32` | usc_clear_register1 |
| 0x010 | 4 | `u32` | usc_clear_register2 |
| 0x014 | 4 | `u32` | usc_clear_register3 |
| 0x018 | 4 | `u32` | isp_mtile_size |
| 0x01C | 4 | `u32` | isp_render_origin |
| 0x020 | 4 | `u32` | isp_ctl |
| 0x024 | 4 | `u32` | isp_xtp_pipe_enable |
| 0x028 | 4 | `u32` | isp_aa |
| 0x02C | 4 | `u32` | event_pixel_pds_info |
| 0x030 | 4 | `u32` | event_pixel_pds_code |
| 0x034 | 4 | `u32` | event_pixel_pds_data |
| 0x038 | 4 | `u32` | isp_render |
| 0x03C | 4 | `u32` | isp_rgn |
| 0x040 | 4 | `u32` | frag_screen |
| 0x048 | 8 | `aligned_u64` | pds_bgnd0_base |
| 0x050 | 8 | `u64` | pds_bgnd1_base |
| 0x058 | 8 | `u64` | pds_bgnd3_sizeinfo |
| 0x060 | 8 | `u64` | isp_mtile_base |
| 0x068 | 72 | `u64 [3U * 3]` | pbe_wordx_mrty |

### struct rogue_fwif_cmd_transfer

Size 192 bytes (0xC0), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `struct rogue_fwif_cmd_common` | common |
| 0x008 | 176 | `struct rogue_fwif_transfer_regs` | regs |
| 0x0B8 | 4 | `u32` | flags |
| 0x0BC | 4 | `u32` | padding |

## Reset framework (`pvr_rogue_fwif_resetframework.h`)

### struct rogue_fwif_rf_registers

Size 24 bytes (0x18), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 8 | `u64` | cdmreg_cdm_cb_base |
| 0x000 | 8 | `u64` | cdmreg_cdm_ctrl_stream_base |
| 0x008 | 8 | `u64` | cdmreg_cdm_cb_queue |
| 0x010 | 8 | `u64` | cdmreg_cdm_cb |

### struct rogue_fwif_rf_cmd

Size 24 bytes (0x18), alignment 8.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 24 | `struct rogue_fwif_rf_registers` | fw_registers |


## MIPS firmware state (`pvr_rogue_mips.h`)

Written by MIPS firmware into its own data when it takes an exception, for the host to read in a debug dump. Offsets are pinned by
the header's own size checks (16 TLB entries, 32 remap entries). Added by hand from those checks; not used by the Linux driver's
normal paths.

### struct rogue_mips_tlb_entry

Size 16 bytes (0x10), alignment 4.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | tlb_page_mask |
| 0x004 | 4 | `u32` | tlb_hi |
| 0x008 | 4 | `u32` | tlb_lo0 |
| 0x00C | 4 | `u32` | tlb_lo1 |

### struct rogue_mips_remap_entry

Size 12 bytes (0xC), alignment 4. Input and output addresses are 4 KiB aligned.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | remap_addr_in |
| 0x004 | 4 | `u32` | remap_addr_out |
| 0x008 | 4 | `u32` | remap_region_size |

### struct rogue_mips_state

Size 684 bytes (0x2AC), alignment 4. `error_state` must stay the first member.

| Offset | Size | Type | Member |
|-------:|-----:|------|--------|
| 0x000 | 4 | `u32` | error_state |
| 0x004 | 4 | `u32` | error_epc |
| 0x008 | 4 | `u32` | status_register |
| 0x00C | 4 | `u32` | cause_register |
| 0x010 | 4 | `u32` | bad_register |
| 0x014 | 4 | `u32` | epc |
| 0x018 | 4 | `u32` | sp |
| 0x01C | 4 | `u32` | debug |
| 0x020 | 4 | `u32` | depc |
| 0x024 | 4 | `u32` | bad_instr |
| 0x028 | 4 | `u32` | unmapped_address |
| 0x02C | 256 | `struct rogue_mips_tlb_entry[16]` | tlb |
| 0x12C | 384 | `struct rogue_mips_remap_entry[32]` | remap |
