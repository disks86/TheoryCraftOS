# amdgpu core: MES scheduler API structures

Generated from the Linux tree at commit `21eda3ea` (7.4-rc7) by a script; see [AmdgpuCore.md](AmdgpuCore.md) for the prose. Offsets and
sizes are in bytes, little-endian, computed from the declarations with the headers' packing: the v11 header uses `pack(4)`, so a 64-bit
member there is only 4-byte aligned (for example `ADD_QUEUE.trap_handler_addr` at 0x084), and the v12 header uses `pack(8)` (natural
alignment). The offsets and sizes below were checked by compiling them against the headers. Every command is one 64-dword (256-byte)
frame; the unions below are padded to that size by their `max_dwords_in_api` member, which is left out of the tables.

Sources: `drivers/gpu/drm/amd/include/mes_v11_api_def.h` (MES for GC 11.x), `mes_v12_api_def.h` (GC 12.x).

## MES API v11

### Constants

| Name | Value |
|------|-------|
| `MES_API_VERSION` | `1` |
| `AMDGPU_MES_LOG_BUFFER_SIZE` | `0x4000` |

`API_FRAME_SIZE_IN_DWORDS` = 64

`API_NUMBER_OF_COMMAND_MAX` = 32

### enum `MES_API_TYPE`

| Name | Value |
|------|------:|
| `MES_API_TYPE_SCHEDULER` | 1 |
| `MES_API_TYPE_MAX` | 2 |

### enum `MES_SCH_API_OPCODE`

| Name | Value |
|------|------:|
| `MES_SCH_API_SET_HW_RSRC` | 0 |
| `MES_SCH_API_SET_SCHEDULING_CONFIG` | 1 |
| `MES_SCH_API_ADD_QUEUE` | 2 |
| `MES_SCH_API_REMOVE_QUEUE` | 3 |
| `MES_SCH_API_PERFORM_YIELD` | 4 |
| `MES_SCH_API_SET_GANG_PRIORITY_LEVEL` | 5 |
| `MES_SCH_API_SUSPEND` | 6 |
| `MES_SCH_API_RESUME` | 7 |
| `MES_SCH_API_RESET` | 8 |
| `MES_SCH_API_SET_LOG_BUFFER` | 9 |
| `MES_SCH_API_CHANGE_GANG_PRORITY` | 10 |
| `MES_SCH_API_QUERY_SCHEDULER_STATUS` | 11 |
| `MES_SCH_API_PROGRAM_GDS` | 12 |
| `MES_SCH_API_SET_DEBUG_VMID` | 13 |
| `MES_SCH_API_MISC` | 14 |
| `MES_SCH_API_UPDATE_ROOT_PAGE_TABLE` | 15 |
| `MES_SCH_API_AMD_LOG` | 16 |
| `MES_SCH_API_SET_HW_RSRC_1` | 19 |
| `MES_SCH_API_MAX` | 255 |

### enum `MES_AMD_PRIORITY_LEVEL`

| Name | Value |
|------|------:|
| `AMD_PRIORITY_LEVEL_LOW` | 0 |
| `AMD_PRIORITY_LEVEL_NORMAL` | 1 |
| `AMD_PRIORITY_LEVEL_MEDIUM` | 2 |
| `AMD_PRIORITY_LEVEL_HIGH` | 3 |
| `AMD_PRIORITY_LEVEL_REALTIME` | 4 |
| `AMD_PRIORITY_NUM_LEVELS` | 5 |

### enum `MES_QUEUE_TYPE`

| Name | Value |
|------|------:|
| `MES_QUEUE_TYPE_GFX` | 0 |
| `MES_QUEUE_TYPE_COMPUTE` | 1 |
| `MES_QUEUE_TYPE_SDMA` | 2 |
| `MES_QUEUE_TYPE_MAX` | 3 |

`MAX_COMPUTE_PIPES` = 8

`MAX_GFX_PIPES` = 2

`MAX_SDMA_PIPES` = 2

`MAX_COMPUTE_HQD_PER_PIPE` = 8

`MAX_GFX_HQD_PER_PIPE` = 8

`MAX_SDMA_HQD_PER_PIPE` = 10

`MAX_SDMA_HQD_PER_PIPE_11_0` = 8

`MAX_QUEUES_IN_A_GANG` = 8

### enum `VM_HUB_TYPE`

| Name | Value |
|------|------:|
| `VM_HUB_TYPE_GC` | 0 |
| `VM_HUB_TYPE_MM` | 1 |
| `VM_HUB_TYPE_MAX` | 2 |

`VMID_INVALID` = 65535

`MAX_VMID_GCHUB` = 16

`MAX_VMID_MMHUB` = 16

### enum `SET_DEBUG_VMID_OPERATIONS`

| Name | Value |
|------|------:|
| `DEBUG_VMID_OP_PROGRAM` | 0 |
| `DEBUG_VMID_OP_ALLOCATE` | 1 |
| `DEBUG_VMID_OP_RELEASE` | 2 |

### enum `MES_LOG_OPERATION`

| Name | Value |
|------|------:|
| `MES_LOG_OPERATION_CONTEXT_STATE_CHANGE` | 0 |
| `MES_LOG_OPERATION_QUEUE_NEW_WORK` | 1 |
| `MES_LOG_OPERATION_QUEUE_UNWAIT_SYNC_OBJECT` | 2 |
| `MES_LOG_OPERATION_QUEUE_NO_MORE_WORK` | 3 |
| `MES_LOG_OPERATION_QUEUE_WAIT_SYNC_OBJECT` | 4 |
| `MES_LOG_OPERATION_QUEUE_INVALID` | 15 |

### enum `MES_LOG_CONTEXT_STATE`

| Name | Value |
|------|------:|
| `MES_LOG_CONTEXT_STATE_IDLE` | 0 |
| `MES_LOG_CONTEXT_STATE_RUNNING` | 1 |
| `MES_LOG_CONTEXT_STATE_READY` | 2 |
| `MES_LOG_CONTEXT_STATE_READY_STANDBY` | 3 |
| `MES_LOG_CONTEXT_STATE_INVALID` | 15 |

### enum `MES_SWIP_TO_HWIP_DEF`

| Name | Value |
|------|------:|
| `MES_MAX_HWIP_SEGMENT` | 8 |

### enum `MES_API_QUERY_MES_OPCODE`

| Name | Value |
|------|------:|
| `MES_API_QUERY_MES__GET_CTX_ARRAY_SIZE` | 0 |
| `MES_API_QUERY_MES__GET_CAPS` | 0 |
| `MES_API_QUERY_MES__CHECK_HEALTHY` | 1 |
| `MES_API_QUERY_MES__MAX` | 2 |

`QUERY_MES_MAX_SIZE_IN_DWORDS` = 20

### enum `MESAPI_MISC_OPCODE`

| Name | Value |
|------|------:|
| `MESAPI_MISC__WRITE_REG` | 0 |
| `MESAPI_MISC__INV_GART` | 1 |
| `MESAPI_MISC__QUERY_STATUS` | 2 |
| `MESAPI_MISC__READ_REG` | 3 |
| `MESAPI_MISC__WAIT_REG_MEM` | 4 |
| `MESAPI_MISC__SET_SHADER_DEBUGGER` | 5 |
| `MESAPI_MISC__NOTIFY_WORK_ON_UNMAPPED_QUEUE` | 6 |
| `MESAPI_MISC__NOTIFY_TO_UNMAP_PROCESSES` | 7 |
| `MESAPI_MISC__CHANGE_CONFIG` | 8 |
| `MESAPI_MISC__LAUNCH_CLEANER_SHADER` | 9 |
| `MESAPI_MISC__SETUP_MES_DBGEXT` | 10 |
| `MESAPI_MISC__MAX` | 11 |

`MISC_DATA_MAX_SIZE_IN_DWORDS` = 20

### enum `WRM_OPERATION`

| Name | Value |
|------|------:|
| `WRM_OPERATION__WAIT_REG_MEM` | 0 |
| `WRM_OPERATION__WR_WAIT_WR_REG` | 1 |
| `WRM_OPERATION__MAX` | 2 |

### enum `MESAPI_MISC__CHANGE_CONFIG_OPTION`

| Name | Value |
|------|------:|
| `MESAPI_MISC__CHANGE_CONFIG_OPTION_LIMIT_SINGLE_PROCESS` | 0 |
| `MESAPI_MISC__CHANGE_CONFIG_OPTION_ENABLE_HWS_LOGGING_BUFFER` | 1 |
| `MESAPI_MISC__CHANGE_CONFIG_OPTION_CHANGE_TDR_CONFIG` | 2 |
| `MESAPI_MISC__CHANGE_CONFIG_OPTION_MAX` | 31 |

### union `MES_API_HEADER` (4 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `type` | [3:0] |
| 0x000 | 4 | uint32_t | `opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `u32All` |  |

### struct `MES_API_STATUS` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `api_completion_fence_addr` |  |
| 0x008 | 8 | uint64_t | `api_completion_fence_value` |  |

### struct `MES_LOG_CONTEXT_STATE_CHANGE` (12 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | void * | `h_context` |  |
| 0x008 | 4 | enum MES_LOG_CONTEXT_STATE | `new_context_state` |  |

### struct `MES_LOG_QUEUE_NEW_WORK` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_queue` |  |
| 0x008 | 8 | uint64_t | `reserved` |  |

### struct `MES_LOG_QUEUE_UNWAIT_SYNC_OBJECT` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_queue` |  |
| 0x008 | 8 | uint64_t | `h_sync_object` |  |

### struct `MES_LOG_QUEUE_NO_MORE_WORK` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_queue` |  |
| 0x008 | 8 | uint64_t | `reserved` |  |

### struct `MES_LOG_QUEUE_WAIT_SYNC_OBJECT` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_queue` |  |
| 0x008 | 8 | uint64_t | `h_sync_object` |  |

### struct `MES_LOG_ENTRY_HEADER` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `first_free_entry_index` |  |
| 0x004 | 4 | uint32_t | `wraparound_count` |  |
| 0x008 | 8 | uint64_t | `number_of_entries` |  |
| 0x010 | 16 | uint64_t[2] | `reserved` |  |

### struct `MES_LOG_ENTRY_DATA` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `gpu_time_stamp` |  |
| 0x008 | 4 | uint32_t | `operation_type` |  |
| 0x00C | 4 | uint32_t | `reserved_operation_type_bits` |  |
| 0x010 | 12 | struct MES_LOG_CONTEXT_STATE_CHANGE | `context_state_change` |  |
| 0x010 | 8 | void * | `context_state_change.h_context` |  |
| 0x018 | 4 | enum MES_LOG_CONTEXT_STATE | `context_state_change.new_context_state` |  |
| 0x010 | 16 | struct MES_LOG_QUEUE_NEW_WORK | `queue_new_work` |  |
| 0x010 | 8 | uint64_t | `queue_new_work.h_queue` |  |
| 0x018 | 8 | uint64_t | `queue_new_work.reserved` |  |
| 0x010 | 16 | struct MES_LOG_QUEUE_UNWAIT_SYNC_OBJECT | `queue_unwait_sync_object` |  |
| 0x010 | 8 | uint64_t | `queue_unwait_sync_object.h_queue` |  |
| 0x018 | 8 | uint64_t | `queue_unwait_sync_object.h_sync_object` |  |
| 0x010 | 16 | struct MES_LOG_QUEUE_NO_MORE_WORK | `queue_no_more_work` |  |
| 0x010 | 8 | uint64_t | `queue_no_more_work.h_queue` |  |
| 0x018 | 8 | uint64_t | `queue_no_more_work.reserved` |  |
| 0x010 | 16 | struct MES_LOG_QUEUE_WAIT_SYNC_OBJECT | `queue_wait_sync_object` |  |
| 0x010 | 8 | uint64_t | `queue_wait_sync_object.h_queue` |  |
| 0x018 | 8 | uint64_t | `queue_wait_sync_object.h_sync_object` |  |
| 0x010 | 16 | uint64_t[2] | `all` |  |

### struct `MES_LOG_BUFFER` (64 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 32 | struct MES_LOG_ENTRY_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.first_free_entry_index` |  |
| 0x004 | 4 | uint32_t | `header.wraparound_count` |  |
| 0x008 | 8 | uint64_t | `header.number_of_entries` |  |
| 0x010 | 16 | uint64_t[2] | `header.reserved` |  |
| 0x020 | 32 | struct MES_LOG_ENTRY_DATA[1] | `entries` |  |

### union `MESAPI_SET_HW_RESOURCES` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `vmid_mask_mmhub` |  |
| 0x008 | 4 | uint32_t | `vmid_mask_gfxhub` |  |
| 0x00C | 4 | uint32_t | `gds_size` |  |
| 0x010 | 4 | uint32_t | `paging_vmid` |  |
| 0x014 | 32 | uint32_t[8] | `compute_hqd_mask` |  |
| 0x034 | 8 | uint32_t[2] | `gfx_hqd_mask` |  |
| 0x03C | 8 | uint32_t[2] | `sdma_hqd_mask` |  |
| 0x044 | 20 | uint32_t[5] | `aggregated_doorbells` |  |
| 0x058 | 8 | uint64_t | `g_sch_ctx_gpu_mc_ptr` |  |
| 0x060 | 8 | uint64_t | `query_status_fence_gpu_mc_ptr` |  |
| 0x068 | 32 | uint32_t[8] | `gc_base` |  |
| 0x088 | 32 | uint32_t[8] | `mmhub_base` |  |
| 0x0A8 | 32 | uint32_t[8] | `osssys_base` |  |
| 0x0C8 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x0C8 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x0D0 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x0D8 | 4 | uint32_t | `disable_reset` | [0] |
| 0x0D8 | 4 | uint32_t | `use_different_vmid_compute` | [1] |
| 0x0D8 | 4 | uint32_t | `disable_mes_log` | [2] |
| 0x0D8 | 4 | uint32_t | `apply_mmhub_pgvm_invalidate_ack_loss_wa` | [3] |
| 0x0D8 | 4 | uint32_t | `apply_grbm_remote_register_dummy_read_wa` | [4] |
| 0x0D8 | 4 | uint32_t | `second_gfx_pipe_enabled` | [5] |
| 0x0D8 | 4 | uint32_t | `enable_level_process_quantum_check` | [6] |
| 0x0D8 | 4 | uint32_t | `legacy_sch_mode` | [7] |
| 0x0D8 | 4 | uint32_t | `disable_add_queue_wptr_mc_addr` | [8] |
| 0x0D8 | 4 | uint32_t | `enable_mes_event_int_logging` | [9] |
| 0x0D8 | 4 | uint32_t | `enable_reg_active_poll` | [10] |
| 0x0D8 | 4 | uint32_t | `use_disable_queue_in_legacy_uq_preemption` | [11] |
| 0x0D8 | 4 | uint32_t | `send_write_data` | [12] |
| 0x0D8 | 4 | uint32_t | `os_tdr_timeout_override` | [13] |
| 0x0D8 | 4 | uint32_t | `use_rs64mem_for_proc_gang_ctx` | [14] |
| 0x0D8 | 4 | uint32_t | `use_add_queue_unmap_flag_addr` | [15] |
| 0x0D8 | 4 | uint32_t | `enable_mes_sch_stb_log` | [16] |
| 0x0D8 | 4 | uint32_t | `limit_single_process` | [17] |
| 0x0D8 | 4 | uint32_t | `is_strix_tmz_wa_enabled` | [18] |
| 0x0D8 | 4 | uint32_t | `enable_lr_compute_wa` | [20:19] |
| 0x0D8 | 4 | uint32_t | `enable_compute_pipe_reset` | [21] |
| 0x0D8 | 4 | uint32_t | `reserved` | [31:22] |
| 0x0D8 | 4 | uint32_t | `uint32_t_all` |  |
| 0x0DC | 4 | uint32_t | `oversubscription_timer` |  |
| 0x0E0 | 8 | uint64_t | `doorbell_info` |  |
| 0x0E8 | 8 | uint64_t | `event_intr_history_gpu_mc_ptr` |  |
| 0x0F0 | 8 | uint64_t | `timestamp` |  |
| 0x0F8 | 4 | uint32_t | `os_tdr_timeout_in_sec` |  |

### union `MESAPI_SET_HW_RESOURCES_1` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x004 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x00C | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x014 | 8 | uint64_t | `timestamp` |  |
| 0x01C | 4 | uint32_t | `enable_mes_info_ctx` | [0] |
| 0x01C | 4 | uint32_t | `reserved` | [31:1] |
| 0x01C | 4 | uint32_t | `uint32_all` |  |
| 0x020 | 8 | uint64_t | `mes_info_ctx_mc_addr` |  |
| 0x028 | 4 | uint32_t | `mes_info_ctx_size` |  |
| 0x02C | 8 | uint64_t | `reserved1` |  |
| 0x034 | 8 | uint64_t | `cleaner_shader_fence_mc_addr` |  |

### union `MESAPI__ADD_QUEUE` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `process_id` |  |
| 0x008 | 8 | uint64_t | `page_table_base_addr` |  |
| 0x010 | 8 | uint64_t | `process_va_start` |  |
| 0x018 | 8 | uint64_t | `process_va_end` |  |
| 0x020 | 8 | uint64_t | `process_quantum` |  |
| 0x028 | 8 | uint64_t | `process_context_addr` |  |
| 0x030 | 8 | uint64_t | `gang_quantum` |  |
| 0x038 | 8 | uint64_t | `gang_context_addr` |  |
| 0x040 | 4 | uint32_t | `inprocess_gang_priority` |  |
| 0x044 | 4 | enum MES_AMD_PRIORITY_LEVEL | `gang_global_priority_level` |  |
| 0x048 | 4 | uint32_t | `doorbell_offset` |  |
| 0x04C | 8 | uint64_t | `mqd_addr` |  |
| 0x054 | 8 | uint64_t | `wptr_addr` |  |
| 0x05C | 8 | uint64_t | `h_context` |  |
| 0x064 | 8 | uint64_t | `h_queue` |  |
| 0x06C | 4 | enum MES_QUEUE_TYPE | `queue_type` |  |
| 0x070 | 4 | uint32_t | `gds_base` |  |
| 0x074 | 4 | uint32_t | `gds_size` |  |
| 0x078 | 4 | uint32_t | `gws_base` |  |
| 0x07C | 4 | uint32_t | `gws_size` |  |
| 0x080 | 4 | uint32_t | `oa_mask` |  |
| 0x084 | 8 | uint64_t | `trap_handler_addr` |  |
| 0x08C | 4 | uint32_t | `vm_context_cntl` |  |
| 0x090 | 4 | uint32_t | `paging` | [0] |
| 0x090 | 4 | uint32_t | `debug_vmid` | [4:1] |
| 0x090 | 4 | uint32_t | `program_gds` | [5] |
| 0x090 | 4 | uint32_t | `is_gang_suspended` | [6] |
| 0x090 | 4 | uint32_t | `is_tmz_queue` | [7] |
| 0x090 | 4 | uint32_t | `map_kiq_utility_queue` | [8] |
| 0x090 | 4 | uint32_t | `is_kfd_process` | [9] |
| 0x090 | 4 | uint32_t | `trap_en` | [10] |
| 0x090 | 4 | uint32_t | `is_aql_queue` | [11] |
| 0x090 | 4 | uint32_t | `skip_process_ctx_clear` | [12] |
| 0x090 | 4 | uint32_t | `map_legacy_kq` | [13] |
| 0x090 | 4 | uint32_t | `exclusively_scheduled` | [14] |
| 0x090 | 4 | uint32_t | `is_long_running` | [15] |
| 0x090 | 4 | uint32_t | `is_dwm_queue` | [16] |
| 0x090 | 4 | uint32_t | `is_video_blit_queue` | [17] |
| 0x090 | 4 | uint32_t | `reserved` | [31:18] |
| 0x094 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x094 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x09C | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x0A4 | 8 | uint64_t | `tma_addr` |  |
| 0x0AC | 4 | uint32_t | `sch_id` |  |
| 0x0B0 | 8 | uint64_t | `timestamp` |  |
| 0x0B8 | 4 | uint32_t | `process_context_array_index` |  |
| 0x0BC | 4 | uint32_t | `gang_context_array_index` |  |
| 0x0C0 | 4 | uint32_t | `pipe_id` |  |
| 0x0C4 | 4 | uint32_t | `queue_id` |  |
| 0x0C8 | 4 | uint32_t | `alignment_mode_setting` |  |
| 0x0CC | 4 | uint32_t | `full_sh_mem_config_data` |  |
| 0x0D0 | 8 | uint64_t | `unmap_flag_addr` |  |

### union `MESAPI__REMOVE_QUEUE` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `doorbell_offset` |  |
| 0x008 | 8 | uint64_t | `gang_context_addr` |  |
| 0x010 | 4 | uint32_t | `unmap_legacy_gfx_queue` | [0] |
| 0x010 | 4 | uint32_t | `unmap_kiq_utility_queue` | [1] |
| 0x010 | 4 | uint32_t | `preempt_legacy_gfx_queue` | [2] |
| 0x010 | 4 | uint32_t | `unmap_legacy_queue` | [3] |
| 0x010 | 4 | uint32_t | `remove_queue_after_reset` | [4] |
| 0x010 | 4 | uint32_t | `reserved` | [31:5] |
| 0x014 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x014 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x01C | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x024 | 4 | uint32_t | `pipe_id` |  |
| 0x028 | 4 | uint32_t | `queue_id` |  |
| 0x02C | 8 | uint64_t | `tf_addr` |  |
| 0x034 | 4 | uint32_t | `tf_data` |  |
| 0x038 | 4 | enum MES_QUEUE_TYPE | `queue_type` |  |
| 0x03C | 8 | uint64_t | `timestamp` |  |
| 0x044 | 4 | uint32_t | `gang_context_array_index` |  |

### union `MESAPI__SET_SCHEDULING_CONFIG` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 40 | uint64_t[5] | `grace_period_other_levels` |  |
| 0x02C | 40 | uint64_t[5] | `process_quantum_for_level` |  |
| 0x054 | 40 | uint64_t[5] | `process_grace_period_same_level` |  |
| 0x07C | 4 | uint32_t | `normal_yield_percent` |  |
| 0x080 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x080 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x088 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

### union `MESAPI__PERFORM_YIELD` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `dummy` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

### union `MESAPI__CHANGE_GANG_PRIORITY_LEVEL` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `inprocess_gang_priority` |  |
| 0x008 | 4 | enum MES_AMD_PRIORITY_LEVEL | `gang_global_priority_level` |  |
| 0x00C | 8 | uint64_t | `gang_quantum` |  |
| 0x014 | 8 | uint64_t | `gang_context_addr` |  |
| 0x01C | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x01C | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x024 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

### union `MESAPI__SUSPEND` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `suspend_all_gangs` | [0] |
| 0x004 | 4 | uint32_t | `reserved` | [31:1] |
| 0x008 | 8 | uint64_t | `gang_context_addr` |  |
| 0x010 | 8 | uint64_t | `suspend_fence_addr` |  |
| 0x018 | 4 | uint32_t | `suspend_fence_value` |  |
| 0x01C | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x01C | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x024 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x02C | 4 | uint32_t | `doorbell_offset` |  |

### union `MESAPI__RESUME` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `resume_all_gangs` | [0] |
| 0x004 | 4 | uint32_t | `reserved` | [31:1] |
| 0x008 | 8 | uint64_t | `gang_context_addr` |  |
| 0x010 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x018 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x020 | 4 | uint32_t | `doorbell_offset` |  |

### union `MESAPI__RESET` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `reset_queue_only` | [0] |
| 0x004 | 4 | uint32_t | `hang_detect_then_reset` | [1] |
| 0x004 | 4 | uint32_t | `hang_detect_only` | [2] |
| 0x004 | 4 | uint32_t | `reset_legacy_gfx` | [3] |
| 0x004 | 4 | uint32_t | `reserved` | [31:4] |
| 0x008 | 8 | uint64_t | `gang_context_addr` |  |
| 0x010 | 4 | uint32_t | `doorbell_offset` |  |
| 0x014 | 8 | uint64_t | `doorbell_offset_addr` |  |
| 0x01C | 4 | enum MES_QUEUE_TYPE | `queue_type` |  |
| 0x020 | 4 | uint32_t | `pipe_id_lp` |  |
| 0x024 | 4 | uint32_t | `queue_id_lp` |  |
| 0x028 | 4 | uint32_t | `vmid_id_lp` |  |
| 0x02C | 8 | uint64_t | `mqd_mc_addr_lp` |  |
| 0x034 | 4 | uint32_t | `doorbell_offset_lp` |  |
| 0x038 | 8 | uint64_t | `wptr_addr_lp` |  |
| 0x040 | 4 | uint32_t | `pipe_id_hp` |  |
| 0x044 | 4 | uint32_t | `queue_id_hp` |  |
| 0x048 | 4 | uint32_t | `vmid_id_hp` |  |
| 0x04C | 8 | uint64_t | `mqd_mc_addr_hp` |  |
| 0x054 | 4 | uint32_t | `doorbell_offset_hp` |  |
| 0x058 | 8 | uint64_t | `wptr_addr_hp` |  |
| 0x060 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x060 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x068 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

### union `MESAPI__SET_LOGGING_BUFFER` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | enum MES_QUEUE_TYPE | `log_type` |  |
| 0x008 | 8 | uint64_t | `logging_buffer_addr` |  |
| 0x010 | 4 | uint32_t | `number_of_entries` |  |
| 0x014 | 4 | uint32_t | `interrupt_entry` |  |
| 0x018 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x018 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

### struct `MES_API_QUERY_MES__CTX_ARRAY_SIZE` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `proc_ctx_array_size_addr` |  |
| 0x008 | 8 | uint64_t | `gang_ctx_array_size_addr` |  |

### struct `MES_API_QUERY_MES__HEALTHY_CHECK` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `healthy_addr` |  |

### struct `MES_API_QUERY_MES__CAPS` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `proc_ctx_array_size_addr` |  |
| 0x008 | 8 | uint64_t | `gang_ctx_array_size_addr` |  |
| 0x010 | 8 | uint64_t | `features_enablement_addr` |  |

### union `MESAPI__QUERY_MES_STATUS` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | enum MES_API_QUERY_MES_OPCODE | `subopcode` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 8 | uint64_t | `timestamp` |  |
| 0x020 | 16 | struct MES_API_QUERY_MES__CTX_ARRAY_SIZE | `ctx_array_size` |  |
| 0x020 | 8 | uint64_t | `ctx_array_size.proc_ctx_array_size_addr` |  |
| 0x028 | 8 | uint64_t | `ctx_array_size.gang_ctx_array_size_addr` |  |
| 0x020 | 24 | struct MES_API_QUERY_MES__CAPS | `caps` |  |
| 0x020 | 8 | uint64_t | `caps.proc_ctx_array_size_addr` |  |
| 0x028 | 8 | uint64_t | `caps.gang_ctx_array_size_addr` |  |
| 0x030 | 8 | uint64_t | `caps.features_enablement_addr` |  |
| 0x020 | 8 | struct MES_API_QUERY_MES__HEALTHY_CHECK | `healthy_check` |  |
| 0x020 | 8 | uint64_t | `healthy_check.healthy_addr` |  |
| 0x020 | 80 | uint32_t[20] | `data` |  |

### union `MESAPI__PROGRAM_GDS` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 8 | uint64_t | `process_context_addr` |  |
| 0x00C | 4 | uint32_t | `gds_base` |  |
| 0x010 | 4 | uint32_t | `gds_size` |  |
| 0x014 | 4 | uint32_t | `gws_base` |  |
| 0x018 | 4 | uint32_t | `gws_size` |  |
| 0x01C | 4 | uint32_t | `oa_mask` |  |
| 0x020 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x028 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

### union `MESAPI__SET_DEBUG_VMID` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x004 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x00C | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x014 | 4 | struct | `flags` |  |
| 0x014 | 4 | uint32_t | `flags.use_gds` | [0] |
| 0x014 | 4 | uint32_t | `flags.operation` | [2:1] |
| 0x014 | 4 | uint32_t | `flags.reserved` | [31:3] |
| 0x014 | 4 | uint32_t | `u32All` |  |
| 0x018 | 4 | uint32_t | `reserved` |  |
| 0x01C | 4 | uint32_t | `debug_vmid` |  |
| 0x020 | 8 | uint64_t | `process_context_addr` |  |
| 0x028 | 8 | uint64_t | `page_table_base_addr` |  |
| 0x030 | 8 | uint64_t | `process_va_start` |  |
| 0x038 | 8 | uint64_t | `process_va_end` |  |
| 0x040 | 4 | uint32_t | `gds_base` |  |
| 0x044 | 4 | uint32_t | `gds_size` |  |
| 0x048 | 4 | uint32_t | `gws_base` |  |
| 0x04C | 4 | uint32_t | `gws_size` |  |
| 0x050 | 4 | uint32_t | `oa_mask` |  |
| 0x054 | 8 | uint64_t | `output_addr` |  |

### struct `WRITE_REG` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `reg_offset` |  |
| 0x004 | 4 | uint32_t | `reg_value` |  |

### struct `READ_REG` (12 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `reg_offset` |  |
| 0x004 | 8 | uint64_t | `buffer_addr` |  |

### struct `WAIT_REG_MEM` (20 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | enum WRM_OPERATION | `op` |  |
| 0x004 | 4 | uint32_t | `reference` |  |
| 0x008 | 4 | uint32_t | `mask` |  |
| 0x00C | 4 | uint32_t | `reg_offset1` |  |
| 0x010 | 4 | uint32_t | `reg_offset2` |  |

### struct `INV_GART` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `inv_range_va_start` |  |
| 0x008 | 8 | uint64_t | `inv_range_size` |  |

### struct `QUERY_STATUS` (4 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `context_id` |  |

### struct `SET_SHADER_DEBUGGER` (36 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `process_context_addr` |  |
| 0x008 | 4 | union | `flags` |  |
| 0x008 | 4 | uint32_t | `flags.single_memop` | [0] |
| 0x008 | 4 | uint32_t | `flags.single_alu_op` | [1] |
| 0x008 | 4 | uint32_t | `flags.reserved` | [30:2] |
| 0x008 | 4 | uint32_t | `flags.process_ctx_flush` | [31] |
| 0x008 | 4 | uint32_t | `flags.u32all` |  |
| 0x00C | 4 | uint32_t | `spi_gdbg_per_vmid_cntl` |  |
| 0x010 | 16 | uint32_t[4] | `tcp_watch_cntl` |  |
| 0x020 | 4 | uint32_t | `trap_en` |  |

### struct `CHANGE_CONFIG` (20 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | enum MESAPI_MISC__CHANGE_CONFIG_OPTION | `opcode` |  |
| 0x004 | 8 | union | `option` |  |
| 0x004 | 8 | struct | `option.bits` |  |
| 0x004 | 4 | uint32_t | `option.bits.limit_single_process` | [0] |
| 0x004 | 4 | uint32_t | `option.bits.enable_hws_logging_buffer` | [1] |
| 0x008 | 4 | uint32_t | `option.bits.reserved` | [30:0] |
| 0x004 | 4 | uint32_t | `option.all` |  |
| 0x00C | 8 | struct | `tdr_config` |  |
| 0x00C | 4 | uint32_t | `tdr_config.tdr_level` |  |
| 0x010 | 4 | uint32_t | `tdr_config.tdr_delay` |  |

### struct `MES_DBGEXT_INIT_DATA` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `dbg_ext_mc_addr` |  |
| 0x008 | 8 | uint64_t | `trigger_interrupt_per_new_msg` | [0] |
| 0x008 | 8 | uint64_t | `reserved` | [63:1] |
| 0x008 | 8 | uint64_t | `u64_all` |  |

### union `MESAPI__MISC` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | enum MESAPI_MISC_OPCODE | `opcode` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 8 | struct WRITE_REG | `write_reg` |  |
| 0x018 | 4 | uint32_t | `write_reg.reg_offset` |  |
| 0x01C | 4 | uint32_t | `write_reg.reg_value` |  |
| 0x018 | 16 | struct INV_GART | `inv_gart` |  |
| 0x018 | 8 | uint64_t | `inv_gart.inv_range_va_start` |  |
| 0x020 | 8 | uint64_t | `inv_gart.inv_range_size` |  |
| 0x018 | 4 | struct QUERY_STATUS | `query_status` |  |
| 0x018 | 4 | uint32_t | `query_status.context_id` |  |
| 0x018 | 12 | struct READ_REG | `read_reg` |  |
| 0x018 | 4 | uint32_t | `read_reg.reg_offset` |  |
| 0x01C | 8 | uint64_t | `read_reg.buffer_addr` |  |
| 0x018 | 20 | struct WAIT_REG_MEM | `wait_reg_mem` |  |
| 0x018 | 4 | enum WRM_OPERATION | `wait_reg_mem.op` |  |
| 0x01C | 4 | uint32_t | `wait_reg_mem.reference` |  |
| 0x020 | 4 | uint32_t | `wait_reg_mem.mask` |  |
| 0x024 | 4 | uint32_t | `wait_reg_mem.reg_offset1` |  |
| 0x028 | 4 | uint32_t | `wait_reg_mem.reg_offset2` |  |
| 0x018 | 36 | struct SET_SHADER_DEBUGGER | `set_shader_debugger` |  |
| 0x018 | 8 | uint64_t | `set_shader_debugger.process_context_addr` |  |
| 0x020 | 4 | union | `set_shader_debugger.flags` |  |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.single_memop` | [0] |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.single_alu_op` | [1] |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.reserved` | [30:2] |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.process_ctx_flush` | [31] |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.u32all` |  |
| 0x024 | 4 | uint32_t | `set_shader_debugger.spi_gdbg_per_vmid_cntl` |  |
| 0x028 | 16 | uint32_t[4] | `set_shader_debugger.tcp_watch_cntl` |  |
| 0x038 | 4 | uint32_t | `set_shader_debugger.trap_en` |  |
| 0x018 | 4 | enum MES_AMD_PRIORITY_LEVEL | `queue_sch_level` |  |
| 0x018 | 20 | struct CHANGE_CONFIG | `change_config` |  |
| 0x018 | 4 | enum MESAPI_MISC__CHANGE_CONFIG_OPTION | `change_config.opcode` |  |
| 0x01C | 8 | union | `change_config.option` |  |
| 0x01C | 8 | struct | `change_config.option.bits` |  |
| 0x01C | 4 | uint32_t | `change_config.option.bits.limit_single_process` | [0] |
| 0x01C | 4 | uint32_t | `change_config.option.bits.enable_hws_logging_buffer` | [1] |
| 0x020 | 4 | uint32_t | `change_config.option.bits.reserved` | [30:0] |
| 0x01C | 4 | uint32_t | `change_config.option.all` |  |
| 0x024 | 8 | struct | `change_config.tdr_config` |  |
| 0x024 | 4 | uint32_t | `change_config.tdr_config.tdr_level` |  |
| 0x028 | 4 | uint32_t | `change_config.tdr_config.tdr_delay` |  |
| 0x018 | 16 | struct MES_DBGEXT_INIT_DATA | `dbgext_init_data` |  |
| 0x018 | 8 | uint64_t | `dbgext_init_data.dbg_ext_mc_addr` |  |
| 0x020 | 8 | uint64_t | `dbgext_init_data.trigger_interrupt_per_new_msg` | [0] |
| 0x020 | 8 | uint64_t | `dbgext_init_data.reserved` | [63:1] |
| 0x020 | 8 | uint64_t | `dbgext_init_data.u64_all` |  |
| 0x018 | 80 | uint32_t[20] | `data` |  |

### union `MESAPI__UPDATE_ROOT_PAGE_TABLE` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 8 | uint64_t | `page_table_base_addr` |  |
| 0x00C | 8 | uint64_t | `process_context_addr` |  |
| 0x014 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x014 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x01C | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

### union `MESAPI_AMD_LOG` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 8 | uint64_t | `p_buffer_memory` |  |
| 0x00C | 8 | uint64_t | `p_buffer_size_used` |  |
| 0x014 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x014 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x01C | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

## MES API v12

### Constants

| Name | Value |
|------|-------|
| `MES_API_VERSION` | `0x14` |
| `AMDGPU_MES_LOG_BUFFER_SIZE` | `0xC000` |

`API_FRAME_SIZE_IN_DWORDS` = 64

`API_NUMBER_OF_COMMAND_MAX` = 32

### enum `MES_API_TYPE`

| Name | Value |
|------|------:|
| `MES_API_TYPE_SCHEDULER` | 1 |
| `MES_API_TYPE_MAX` | 2 |

### enum `MES_SCH_API_OPCODE`

| Name | Value |
|------|------:|
| `MES_SCH_API_SET_HW_RSRC` | 0 |
| `MES_SCH_API_SET_SCHEDULING_CONFIG` | 1 |
| `MES_SCH_API_ADD_QUEUE` | 2 |
| `MES_SCH_API_REMOVE_QUEUE` | 3 |
| `MES_SCH_API_PERFORM_YIELD` | 4 |
| `MES_SCH_API_SET_GANG_PRIORITY_LEVEL` | 5 |
| `MES_SCH_API_SUSPEND` | 6 |
| `MES_SCH_API_RESUME` | 7 |
| `MES_SCH_API_RESET` | 8 |
| `MES_SCH_API_SET_LOG_BUFFER` | 9 |
| `MES_SCH_API_CHANGE_GANG_PRORITY` | 10 |
| `MES_SCH_API_QUERY_SCHEDULER_STATUS` | 11 |
| `MES_SCH_API_SET_DEBUG_VMID` | 13 |
| `MES_SCH_API_MISC` | 14 |
| `MES_SCH_API_UPDATE_ROOT_PAGE_TABLE` | 15 |
| `MES_SCH_API_AMD_LOG` | 16 |
| `MES_SCH_API_SET_SE_MODE` | 17 |
| `MES_SCH_API_SET_GANG_SUBMIT` | 18 |
| `MES_SCH_API_SET_HW_RSRC_1` | 19 |
| `MES_SCH_API_INV_TLBS` | 20 |
| `MES_SCH_API_MAX` | 255 |

### enum `MES_RRMT_MODE`

| Name | Value |
|------|------:|
| `MES_RRMT_MODE_LOCAL_XCD` | 0 |
| `MES_RRMT_MODE_LOCAL_REMOTE_AID` | 1 |
| `MES_RRMT_MODE_REMOTE_XCD` | 2 |
| `MES_RRMT_MODE_REMOTE_MID` | 3 |

### enum `MES_AMD_PRIORITY_LEVEL`

| Name | Value |
|------|------:|
| `AMD_PRIORITY_LEVEL_LOW` | 0 |
| `AMD_PRIORITY_LEVEL_NORMAL` | 1 |
| `AMD_PRIORITY_LEVEL_MEDIUM` | 2 |
| `AMD_PRIORITY_LEVEL_HIGH` | 3 |
| `AMD_PRIORITY_LEVEL_REALTIME` | 4 |
| `AMD_PRIORITY_NUM_LEVELS` | 5 |

### enum `MES_QUEUE_TYPE`

| Name | Value |
|------|------:|
| `MES_QUEUE_TYPE_GFX` | 0 |
| `MES_QUEUE_TYPE_COMPUTE` | 1 |
| `MES_QUEUE_TYPE_SDMA` | 2 |
| `MES_QUEUE_TYPE_MAX` | 3 |
| `MES_QUEUE_TYPE_SCHQ` | 3 |

`MES_SCH_ERROR_CODE_HEADER_SHIFT_12` = 8

`MES_SCH_ERROR_CODE_MISC_OP_SHIFT_12` = 16

`MES_ERROR_CATEGORY_SHIFT_12` = 24

`MES_API_STATUS_ERROR_SHIFT_12` = 31

### enum `MES_ERROR_CATEGORY_CODE_12`

| Name | Value |
|------|------:|
| `MES_ERROR_API` | 1 |
| `MES_ERROR_SCHEDULING` | 2 |
| `MES_ERROR_UNKNOWN` | 3 |

`MAX_COMPUTE_PIPES` = 8

`MAX_GFX_PIPES` = 2

`MAX_SDMA_PIPES` = 2

`MAX_COMPUTE_HQD_PER_PIPE` = 8

`MAX_GFX_HQD_PER_PIPE` = 8

`MAX_SDMA_HQD_PER_PIPE` = 10

`MAX_SDMA_HQD_PER_PIPE_11_0` = 8

`MAX_QUEUES_IN_A_GANG` = 8

### enum `VM_HUB_TYPE`

| Name | Value |
|------|------:|
| `VM_HUB_TYPE_GC` | 0 |
| `VM_HUB_TYPE_MM` | 1 |
| `VM_HUB_TYPE_MAX` | 2 |

`VMID_INVALID` = 65535

`MAX_VMID_GCHUB` = 16

`MAX_VMID_MMHUB` = 16

### enum `SET_DEBUG_VMID_OPERATIONS`

| Name | Value |
|------|------:|
| `DEBUG_VMID_OP_PROGRAM` | 0 |
| `DEBUG_VMID_OP_ALLOCATE` | 1 |
| `DEBUG_VMID_OP_RELEASE` | 2 |
| `DEBUG_VMID_OP_VM_SETUP` | 3 |

### enum `MES_MS_LOG_CONTEXT_STATE`

| Name | Value |
|------|------:|
| `MES_LOG_CONTEXT_STATE_IDLE` | 0 |
| `MES_LOG_CONTEXT_STATE_RUNNING` | 1 |
| `MES_LOG_CONTEXT_STATE_READY` | 2 |
| `MES_LOG_CONTEXT_STATE_READY_STANDBY` | 3 |
| `MES_LOG_CONTEXT_STATE_INVALID` | 15 |

### enum `MES_MS_LOG_OPERATION`

| Name | Value |
|------|------:|
| `MES_LOG_OPERATION_CONTEXT_STATE_CHANGE` | 0 |
| `MES_LOG_OPERATION_QUEUE_NEW_WORK` | 1 |
| `MES_LOG_OPERATION_QUEUE_UNWAIT_SYNC_OBJECT` | 2 |
| `MES_LOG_OPERATION_QUEUE_NO_MORE_WORK` | 3 |
| `MES_LOG_OPERATION_QUEUE_WAIT_SYNC_OBJECT` | 4 |
| `MES_LOG_OPERATION_QUEUE_INVALID` | 15 |

### enum `MES_SWIP_TO_HWIP_DEF`

| Name | Value |
|------|------:|
| `MES_MAX_HWIP_SEGMENT` | 8 |

### enum `MES_API_QUERY_MES_OPCODE`

| Name | Value |
|------|------:|
| `MES_API_QUERY_MES__GET_CTX_ARRAY_SIZE` | 0 |
| `MES_API_QUERY_MES__CHECK_HEALTHY` | 1 |
| `MES_API_QUERY_MES__MAX` | 2 |

`QUERY_MES_MAX_SIZE_IN_DWORDS` = 20

### enum `MESAPI_MISC_OPCODE`

| Name | Value |
|------|------:|
| `MESAPI_MISC__WRITE_REG` | 0 |
| `MESAPI_MISC__INV_GART` | 1 |
| `MESAPI_MISC__QUERY_STATUS` | 2 |
| `MESAPI_MISC__READ_REG` | 3 |
| `MESAPI_MISC__WAIT_REG_MEM` | 4 |
| `MESAPI_MISC__SET_SHADER_DEBUGGER` | 5 |
| `MESAPI_MISC__NOTIFY_WORK_ON_UNMAPPED_QUEUE` | 6 |
| `MESAPI_MISC__NOTIFY_TO_UNMAP_PROCESSES` | 7 |
| `MESAPI_MISC__QUERY_HUNG_ENGINE_ID` | 8 |
| `MESAPI_MISC__CHANGE_CONFIG` | 9 |
| `MESAPI_MISC__LAUNCH_CLEANER_SHADER` | 10 |
| `MESAPI_MISC__SETUP_MES_DBGEXT` | 11 |
| `MESAPI_MISC__MAX` | 12 |

`MISC_DATA_MAX_SIZE_IN_DWORDS` = 20

### enum `WRM_OPERATION`

| Name | Value |
|------|------:|
| `WRM_OPERATION__WAIT_REG_MEM` | 0 |
| `WRM_OPERATION__WR_WAIT_WR_REG` | 1 |
| `WRM_OPERATION__MAX` | 2 |

### enum `MESAPI_MISC__CHANGE_CONFIG_OPTION`

| Name | Value |
|------|------:|
| `MESAPI_MISC__CHANGE_CONFIG_OPTION_LIMIT_SINGLE_PROCESS` | 0 |
| `MESAPI_MISC__CHANGE_CONFIG_OPTION_ENABLE_HWS_LOGGING_BUFFER` | 1 |
| `MESAPI_MISC__CHANGE_CONFIG_OPTION_CHANGE_TDR_CONFIG` | 2 |
| `MESAPI_MISC__CHANGE_CONFIG_OPTION_MAX` | 31 |

### enum `MES_SE_MODE`

| Name | Value |
|------|------:|
| `MES_SE_MODE_INVALID` | 0 |
| `MES_SE_MODE_SINGLE_SE` | 1 |
| `MES_SE_MODE_DUAL_SE` | 2 |
| `MES_SE_MODE_LOWER_POWER` | 3 |

### union `MES_API_HEADER` (4 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `type` | [3:0] |
| 0x000 | 4 | uint32_t | `opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `u32All` |  |

### struct `MES_API_STATUS` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `api_completion_fence_addr` |  |
| 0x008 | 8 | uint64_t | `api_completion_fence_value` |  |

### struct `MES_LOG_CONTEXT_STATE_CHANGE` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_context` |  |
| 0x008 | 4 | enum MES_MS_LOG_CONTEXT_STATE | `new_context_state` |  |

### struct `MES_LOG_QUEUE_NEW_WORK` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_queue` |  |
| 0x008 | 8 | uint64_t | `reserved` |  |

### struct `MES_LOG_QUEUE_UNWAIT_SYNC_OBJECT` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_queue` |  |
| 0x008 | 8 | uint64_t | `h_sync_object` |  |

### struct `MES_LOG_QUEUE_NO_MORE_WORK` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_queue` |  |
| 0x008 | 8 | uint64_t | `reserved` |  |

### struct `MES_LOG_QUEUE_WAIT_SYNC_OBJECT` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `h_queue` |  |
| 0x008 | 8 | uint64_t | `h_sync_object` |  |

### struct `MES_LOG_ENTRY_HEADER` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `first_free_entry_index` |  |
| 0x004 | 4 | uint32_t | `wraparound_count` |  |
| 0x008 | 8 | uint64_t | `number_of_entries` |  |
| 0x010 | 16 | uint64_t[2] | `reserved` |  |

### struct `MES_LOG_ENTRY_DATA` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `gpu_time_stamp` |  |
| 0x008 | 4 | uint32_t | `operation_type` |  |
| 0x00C | 4 | uint32_t | `reserved_operation_type_bits` |  |
| 0x010 | 16 | struct MES_LOG_CONTEXT_STATE_CHANGE | `context_state_change` |  |
| 0x010 | 8 | uint64_t | `context_state_change.h_context` |  |
| 0x018 | 4 | enum MES_MS_LOG_CONTEXT_STATE | `context_state_change.new_context_state` |  |
| 0x010 | 16 | struct MES_LOG_QUEUE_NEW_WORK | `queue_new_work` |  |
| 0x010 | 8 | uint64_t | `queue_new_work.h_queue` |  |
| 0x018 | 8 | uint64_t | `queue_new_work.reserved` |  |
| 0x010 | 16 | struct MES_LOG_QUEUE_UNWAIT_SYNC_OBJECT | `queue_unwait_sync_object` |  |
| 0x010 | 8 | uint64_t | `queue_unwait_sync_object.h_queue` |  |
| 0x018 | 8 | uint64_t | `queue_unwait_sync_object.h_sync_object` |  |
| 0x010 | 16 | struct MES_LOG_QUEUE_NO_MORE_WORK | `queue_no_more_work` |  |
| 0x010 | 8 | uint64_t | `queue_no_more_work.h_queue` |  |
| 0x018 | 8 | uint64_t | `queue_no_more_work.reserved` |  |
| 0x010 | 16 | struct MES_LOG_QUEUE_WAIT_SYNC_OBJECT | `queue_wait_sync_object` |  |
| 0x010 | 8 | uint64_t | `queue_wait_sync_object.h_queue` |  |
| 0x018 | 8 | uint64_t | `queue_wait_sync_object.h_sync_object` |  |
| 0x010 | 16 | uint64_t[2] | `all` |  |

### struct `MES_LOG_BUFFER` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 32 | struct MES_LOG_ENTRY_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.first_free_entry_index` |  |
| 0x004 | 4 | uint32_t | `header.wraparound_count` |  |
| 0x008 | 8 | uint64_t | `header.number_of_entries` |  |
| 0x010 | 16 | uint64_t[2] | `header.reserved` |  |
| 0x020 | 0 | struct MES_LOG_ENTRY_DATA[] | `entries` |  |

### union `MESAPI_SET_HW_RESOURCES` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `vmid_mask_mmhub` |  |
| 0x008 | 4 | uint32_t | `vmid_mask_gfxhub` |  |
| 0x00C | 4 | uint32_t | `gds_size` |  |
| 0x010 | 4 | uint32_t | `paging_vmid` |  |
| 0x014 | 32 | uint32_t[8] | `compute_hqd_mask` |  |
| 0x034 | 8 | uint32_t[2] | `gfx_hqd_mask` |  |
| 0x03C | 8 | uint32_t[2] | `sdma_hqd_mask` |  |
| 0x044 | 20 | uint32_t[5] | `aggregated_doorbells` |  |
| 0x058 | 8 | uint64_t | `g_sch_ctx_gpu_mc_ptr` |  |
| 0x060 | 8 | uint64_t | `query_status_fence_gpu_mc_ptr` |  |
| 0x068 | 32 | uint32_t[8] | `gc_base` |  |
| 0x088 | 32 | uint32_t[8] | `mmhub_base` |  |
| 0x0A8 | 32 | uint32_t[8] | `osssys_base` |  |
| 0x0C8 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x0C8 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x0D0 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x0D8 | 4 | uint32_t | `disable_reset` | [0] |
| 0x0D8 | 4 | uint32_t | `use_different_vmid_compute` | [1] |
| 0x0D8 | 4 | uint32_t | `disable_mes_log` | [2] |
| 0x0D8 | 4 | uint32_t | `apply_mmhub_pgvm_invalidate_ack_loss_wa` | [3] |
| 0x0D8 | 4 | uint32_t | `apply_grbm_remote_register_dummy_read_wa` | [4] |
| 0x0D8 | 4 | uint32_t | `second_gfx_pipe_enabled` | [5] |
| 0x0D8 | 4 | uint32_t | `enable_level_process_quantum_check` | [6] |
| 0x0D8 | 4 | uint32_t | `legacy_sch_mode` | [7] |
| 0x0D8 | 4 | uint32_t | `disable_add_queue_wptr_mc_addr` | [8] |
| 0x0D8 | 4 | uint32_t | `enable_mes_event_int_logging` | [9] |
| 0x0D8 | 4 | uint32_t | `enable_reg_active_poll` | [10] |
| 0x0D8 | 4 | uint32_t | `use_disable_queue_in_legacy_uq_preemption` | [11] |
| 0x0D8 | 4 | uint32_t | `send_write_data` | [12] |
| 0x0D8 | 4 | uint32_t | `os_tdr_timeout_override` | [13] |
| 0x0D8 | 4 | uint32_t | `use_rs64mem_for_proc_gang_ctx` | [14] |
| 0x0D8 | 4 | uint32_t | `halt_on_misaligned_access` | [15] |
| 0x0D8 | 4 | uint32_t | `use_add_queue_unmap_flag_addr` | [16] |
| 0x0D8 | 4 | uint32_t | `enable_mes_sch_stb_log` | [17] |
| 0x0D8 | 4 | uint32_t | `limit_single_process` | [18] |
| 0x0D8 | 4 | uint32_t | `unmapped_doorbell_handling` | [20:19] |
| 0x0D8 | 4 | uint32_t | `enable_mes_fence_int` | [21] |
| 0x0D8 | 4 | uint32_t | `enable_lr_compute_wa` | [23:22] |
| 0x0D8 | 4 | uint32_t | `enable_compute_pipe_reset` | [24] |
| 0x0D8 | 4 | uint32_t | `reserved` | [31:25] |
| 0x0D8 | 4 | uint32_t | `uint32_all` |  |
| 0x0DC | 4 | uint32_t | `oversubscription_timer` |  |
| 0x0E0 | 8 | uint64_t | `doorbell_info` |  |
| 0x0E8 | 8 | uint64_t | `event_intr_history_gpu_mc_ptr` |  |
| 0x0F0 | 8 | uint64_t | `timestamp` |  |
| 0x0F8 | 4 | uint32_t | `os_tdr_timeout_in_sec` |  |

### union `MESAPI_SET_HW_RESOURCES_1` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 8 | uint64_t | `timestamp` |  |
| 0x020 | 4 | uint32_t | `enable_mes_debug_ctx` | [0] |
| 0x020 | 4 | uint32_t | `mes_coop_mode` | [1] |
| 0x020 | 4 | uint32_t | `reserved` | [31:2] |
| 0x020 | 4 | uint32_t | `uint32_all` |  |
| 0x028 | 8 | uint64_t | `mes_debug_ctx_mc_addr` |  |
| 0x030 | 4 | uint32_t | `mes_debug_ctx_size` |  |
| 0x034 | 4 | uint32_t | `mes_kiq_unmap_timeout` |  |
| 0x038 | 8 | uint64_t | `coop_sch_shared_mc_addr` |  |
| 0x040 | 8 | uint64_t | `cleaner_shader_fence_mc_addr` |  |

### union `MESAPI__ADD_QUEUE` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `process_id` |  |
| 0x008 | 8 | uint64_t | `page_table_base_addr` |  |
| 0x010 | 8 | uint64_t | `process_va_start` |  |
| 0x018 | 8 | uint64_t | `process_va_end` |  |
| 0x020 | 8 | uint64_t | `process_quantum` |  |
| 0x028 | 8 | uint64_t | `process_context_addr` |  |
| 0x030 | 8 | uint64_t | `gang_quantum` |  |
| 0x038 | 8 | uint64_t | `gang_context_addr` |  |
| 0x040 | 4 | uint32_t | `inprocess_gang_priority` |  |
| 0x044 | 4 | enum MES_AMD_PRIORITY_LEVEL | `gang_global_priority_level` |  |
| 0x048 | 4 | uint32_t | `doorbell_offset` |  |
| 0x050 | 8 | uint64_t | `mqd_addr` |  |
| 0x058 | 8 | uint64_t | `wptr_addr` |  |
| 0x060 | 8 | uint64_t | `h_context` |  |
| 0x068 | 8 | uint64_t | `h_queue` |  |
| 0x070 | 4 | enum MES_QUEUE_TYPE | `queue_type` |  |
| 0x074 | 4 | uint32_t | `gds_base` |  |
| 0x078 | 4 | uint32_t | `gds_size` |  |
| 0x078 | 4 | uint32_t | `kfd_queue_size` |  |
| 0x07C | 4 | uint32_t | `gws_base` |  |
| 0x080 | 4 | uint32_t | `gws_size` |  |
| 0x084 | 4 | uint32_t | `oa_mask` |  |
| 0x088 | 8 | uint64_t | `trap_handler_addr` |  |
| 0x090 | 4 | uint32_t | `vm_context_cntl` |  |
| 0x094 | 4 | uint32_t | `paging` | [0] |
| 0x094 | 4 | uint32_t | `debug_vmid` | [4:1] |
| 0x094 | 4 | uint32_t | `program_gds` | [5] |
| 0x094 | 4 | uint32_t | `is_gang_suspended` | [6] |
| 0x094 | 4 | uint32_t | `is_tmz_queue` | [7] |
| 0x094 | 4 | uint32_t | `map_kiq_utility_queue` | [8] |
| 0x094 | 4 | uint32_t | `is_kfd_process` | [9] |
| 0x094 | 4 | uint32_t | `trap_en` | [10] |
| 0x094 | 4 | uint32_t | `is_aql_queue` | [11] |
| 0x094 | 4 | uint32_t | `skip_process_ctx_clear` | [12] |
| 0x094 | 4 | uint32_t | `map_legacy_kq` | [13] |
| 0x094 | 4 | uint32_t | `exclusively_scheduled` | [14] |
| 0x094 | 4 | uint32_t | `is_long_running` | [15] |
| 0x094 | 4 | uint32_t | `is_dwm_queue` | [16] |
| 0x094 | 4 | uint32_t | `reserved` | [31:17] |
| 0x098 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x098 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x0A0 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x0A8 | 8 | uint64_t | `tma_addr` |  |
| 0x0B0 | 4 | uint32_t | `sch_id` |  |
| 0x0B8 | 8 | uint64_t | `timestamp` |  |
| 0x0C0 | 4 | uint32_t | `process_context_array_index` |  |
| 0x0C4 | 4 | uint32_t | `gang_context_array_index` |  |
| 0x0C8 | 4 | uint32_t | `pipe_id` |  |
| 0x0CC | 4 | uint32_t | `queue_id` |  |
| 0x0D0 | 4 | uint32_t | `alignment_mode_setting` |  |
| 0x0D4 | 4 | uint32_t | `full_sh_mem_config_data` |  |

### union `MESAPI__REMOVE_QUEUE` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `doorbell_offset` |  |
| 0x008 | 8 | uint64_t | `gang_context_addr` |  |
| 0x010 | 4 | uint32_t | `reserved01` | [0] |
| 0x010 | 4 | uint32_t | `unmap_kiq_utility_queue` | [1] |
| 0x010 | 4 | uint32_t | `preempt_legacy_gfx_queue` | [2] |
| 0x010 | 4 | uint32_t | `unmap_legacy_queue` | [3] |
| 0x010 | 4 | uint32_t | `remove_queue_after_reset` | [4] |
| 0x010 | 4 | uint32_t | `reserved` | [31:5] |
| 0x018 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x018 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x028 | 4 | uint32_t | `pipe_id` |  |
| 0x02C | 4 | uint32_t | `queue_id` |  |
| 0x030 | 8 | uint64_t | `tf_addr` |  |
| 0x038 | 4 | uint32_t | `tf_data` |  |
| 0x03C | 4 | enum MES_QUEUE_TYPE | `queue_type` |  |
| 0x040 | 8 | uint64_t | `timestamp` |  |
| 0x048 | 4 | uint32_t | `gang_context_array_index` |  |

### union `MESAPI__SET_SCHEDULING_CONFIG` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x008 | 40 | uint64_t[5] | `grace_period_other_levels` |  |
| 0x030 | 40 | uint64_t[5] | `process_quantum_for_level` |  |
| 0x058 | 40 | uint64_t[5] | `process_grace_period_same_level` |  |
| 0x080 | 4 | uint32_t | `normal_yield_percent` |  |
| 0x088 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x088 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x090 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x098 | 8 | uint64_t | `timestamp` |  |

### union `MESAPI__PERFORM_YIELD` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `dummy` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 8 | uint64_t | `timestamp` |  |

### union `MESAPI__CHANGE_GANG_PRIORITY_LEVEL` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `inprocess_gang_priority` |  |
| 0x008 | 4 | enum MES_AMD_PRIORITY_LEVEL | `gang_global_priority_level` |  |
| 0x010 | 8 | uint64_t | `gang_quantum` |  |
| 0x018 | 8 | uint64_t | `gang_context_addr` |  |
| 0x020 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x028 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x030 | 4 | uint32_t | `doorbell_offset` |  |
| 0x038 | 8 | uint64_t | `timestamp` |  |
| 0x040 | 4 | uint32_t | `gang_context_array_index` |  |
| 0x044 | 4 | uint32_t | `queue_quantum_scale` | [1:0] |
| 0x044 | 4 | uint32_t | `queue_quantum_duration` | [9:2] |
| 0x044 | 4 | uint32_t | `apply_quantum_all_processes` | [10] |
| 0x044 | 4 | uint32_t | `reserved` | [31:11] |

### union `MESAPI__SUSPEND` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `suspend_all_gangs` | [0] |
| 0x004 | 4 | uint32_t | `query_status` | [1] |
| 0x004 | 4 | uint32_t | `suspend_all_sdma_gangs` | [2] |
| 0x004 | 4 | uint32_t | `reserved` | [31:3] |
| 0x008 | 8 | uint64_t | `gang_context_addr` |  |
| 0x010 | 8 | uint64_t | `suspend_fence_addr` |  |
| 0x018 | 4 | uint32_t | `suspend_fence_value` |  |
| 0x020 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x028 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x030 | 4 | uint32_t | `return_value` |  |
| 0x030 | 4 | uint32_t | `sch_id` |  |
| 0x034 | 4 | uint32_t | `doorbell_offset` |  |
| 0x038 | 8 | uint64_t | `timestamp` |  |
| 0x040 | 4 | enum MES_QUEUE_TYPE | `legacy_uq_type` |  |
| 0x044 | 4 | enum MES_AMD_PRIORITY_LEVEL | `legacy_uq_priority_level` |  |
| 0x048 | 4 | uint32_t | `gang_context_array_index` |  |

### union `MESAPI__RESUME` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `resume_all_gangs` | [0] |
| 0x004 | 4 | uint32_t | `reserved` | [31:1] |
| 0x008 | 8 | uint64_t | `gang_context_addr` |  |
| 0x010 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x018 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x020 | 4 | uint32_t | `doorbell_offset` |  |
| 0x028 | 8 | uint64_t | `timestamp` |  |
| 0x030 | 4 | uint32_t | `gang_context_array_index` |  |

### union `MESAPI__RESET` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | uint32_t | `reset_queue_only` | [0] |
| 0x004 | 4 | uint32_t | `hang_detect_then_reset` | [1] |
| 0x004 | 4 | uint32_t | `hang_detect_only` | [2] |
| 0x004 | 4 | uint32_t | `reset_legacy_gfx` | [3] |
| 0x004 | 4 | uint32_t | `use_connected_queue_index` | [4] |
| 0x004 | 4 | uint32_t | `use_connected_queue_index_p1` | [5] |
| 0x004 | 4 | uint32_t | `reserved` | [31:6] |
| 0x008 | 8 | uint64_t | `gang_context_addr` |  |
| 0x010 | 4 | uint32_t | `doorbell_offset` |  |
| 0x018 | 8 | uint64_t | `doorbell_offset_addr` |  |
| 0x020 | 4 | enum MES_QUEUE_TYPE | `queue_type` |  |
| 0x024 | 4 | uint32_t | `pipe_id_lp` |  |
| 0x028 | 4 | uint32_t | `queue_id_lp` |  |
| 0x02C | 4 | uint32_t | `vmid_id_lp` |  |
| 0x030 | 8 | uint64_t | `mqd_mc_addr_lp` |  |
| 0x038 | 4 | uint32_t | `doorbell_offset_lp` |  |
| 0x040 | 8 | uint64_t | `wptr_addr_lp` |  |
| 0x048 | 4 | uint32_t | `pipe_id_hp` |  |
| 0x04C | 4 | uint32_t | `queue_id_hp` |  |
| 0x050 | 4 | uint32_t | `vmid_id_hp` |  |
| 0x058 | 8 | uint64_t | `mqd_mc_addr_hp` |  |
| 0x060 | 4 | uint32_t | `doorbell_offset_hp` |  |
| 0x068 | 8 | uint64_t | `wptr_addr_hp` |  |
| 0x070 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x070 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x078 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x080 | 4 | uint32_t | `active_vmids` |  |
| 0x088 | 8 | uint64_t | `timestamp` |  |
| 0x090 | 4 | uint32_t | `gang_context_array_index` |  |
| 0x094 | 4 | uint32_t | `connected_queue_index` |  |
| 0x098 | 4 | uint32_t | `connected_queue_index_p1` |  |

### union `MESAPI__SET_LOGGING_BUFFER` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | enum MES_QUEUE_TYPE | `log_type` |  |
| 0x008 | 8 | uint64_t | `logging_buffer_addr` |  |
| 0x010 | 4 | uint32_t | `number_of_entries` |  |
| 0x014 | 4 | uint32_t | `interrupt_entry` |  |
| 0x018 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x018 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x028 | 8 | uint64_t | `timestamp` |  |
| 0x030 | 4 | uint32_t | `vmid` |  |

### struct `MES_API_QUERY_MES__CTX_ARRAY_SIZE` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `proc_ctx_array_size_addr` |  |
| 0x008 | 8 | uint64_t | `gang_ctx_array_size_addr` |  |

### struct `MES_API_QUERY_MES__HEALTHY_CHECK` (8 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `healthy_addr` |  |

### union `MESAPI__QUERY_MES_STATUS` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | enum MES_API_QUERY_MES_OPCODE | `subopcode` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 8 | uint64_t | `timestamp` |  |
| 0x020 | 16 | struct MES_API_QUERY_MES__CTX_ARRAY_SIZE | `ctx_array_size` |  |
| 0x020 | 8 | uint64_t | `ctx_array_size.proc_ctx_array_size_addr` |  |
| 0x028 | 8 | uint64_t | `ctx_array_size.gang_ctx_array_size_addr` |  |
| 0x020 | 8 | struct MES_API_QUERY_MES__HEALTHY_CHECK | `healthy_check` |  |
| 0x020 | 8 | uint64_t | `healthy_check.healthy_addr` |  |
| 0x020 | 80 | uint32_t[20] | `data` |  |

### union `MESAPI__SET_DEBUG_VMID` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 4 | struct | `flags` |  |
| 0x018 | 4 | uint32_t | `flags.use_gds` | [0] |
| 0x018 | 4 | uint32_t | `flags.operation` | [2:1] |
| 0x018 | 4 | uint32_t | `flags.reserved` | [31:3] |
| 0x018 | 4 | uint32_t | `u32All` |  |
| 0x01C | 4 | uint32_t | `reserved` |  |
| 0x020 | 4 | uint32_t | `debug_vmid` |  |
| 0x028 | 8 | uint64_t | `process_context_addr` |  |
| 0x030 | 8 | uint64_t | `page_table_base_addr` |  |
| 0x038 | 8 | uint64_t | `process_va_start` |  |
| 0x040 | 8 | uint64_t | `process_va_end` |  |
| 0x048 | 4 | uint32_t | `gds_base` |  |
| 0x04C | 4 | uint32_t | `gds_size` |  |
| 0x050 | 4 | uint32_t | `gws_base` |  |
| 0x054 | 4 | uint32_t | `gws_size` |  |
| 0x058 | 4 | uint32_t | `oa_mask` |  |
| 0x060 | 8 | uint64_t | `output_addr` |  |
| 0x068 | 8 | uint64_t | `timestamp` |  |
| 0x070 | 4 | uint32_t | `process_vm_cntl` |  |
| 0x074 | 4 | enum MES_QUEUE_TYPE | `queue_type` |  |
| 0x078 | 4 | uint32_t | `process_context_array_index` |  |
| 0x07C | 4 | uint32_t | `alignment_mode_setting` |  |
| 0x080 | 4 | uint32_t | `full_sh_mem_config_data` |  |

### struct `RRMT_OPTION` (4 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `mode` | [3:0] |
| 0x000 | 4 | uint32_t | `mid_die_id` | [7:4] |
| 0x000 | 4 | uint32_t | `xcd_die_id` | [11:8] |
| 0x000 | 4 | uint32_t | `all` |  |

### struct `WRITE_REG` (12 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `reg_offset` |  |
| 0x004 | 4 | uint32_t | `reg_value` |  |
| 0x008 | 4 | struct RRMT_OPTION | `rrmt_opt` |  |
| 0x008 | 4 | uint32_t | `rrmt_opt.mode` | [3:0] |
| 0x008 | 4 | uint32_t | `rrmt_opt.mid_die_id` | [7:4] |
| 0x008 | 4 | uint32_t | `rrmt_opt.xcd_die_id` | [11:8] |
| 0x008 | 4 | uint32_t | `rrmt_opt.all` |  |

### struct `READ_REG` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `reg_offset` |  |
| 0x008 | 8 | uint64_t | `buffer_addr` |  |
| 0x010 | 4 | union | `option` |  |
| 0x010 | 4 | struct | `option.bits` |  |
| 0x010 | 4 | uint32_t | `option.bits.read64Bits` | [0] |
| 0x010 | 4 | uint32_t | `option.bits.reserved` | [31:1] |
| 0x010 | 4 | uint32_t | `option.all` |  |
| 0x014 | 4 | struct RRMT_OPTION | `rrmt_opt` |  |
| 0x014 | 4 | uint32_t | `rrmt_opt.mode` | [3:0] |
| 0x014 | 4 | uint32_t | `rrmt_opt.mid_die_id` | [7:4] |
| 0x014 | 4 | uint32_t | `rrmt_opt.xcd_die_id` | [11:8] |
| 0x014 | 4 | uint32_t | `rrmt_opt.all` |  |

### struct `INV_GART` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `inv_range_va_start` |  |
| 0x008 | 8 | uint64_t | `inv_range_size` |  |

### struct `QUERY_STATUS` (4 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | uint32_t | `context_id` |  |

### struct `WAIT_REG_MEM` (28 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | enum WRM_OPERATION | `op` |  |
| 0x004 | 4 | uint32_t | `reference` |  |
| 0x008 | 4 | uint32_t | `mask` |  |
| 0x00C | 4 | uint32_t | `reg_offset1` |  |
| 0x010 | 4 | uint32_t | `reg_offset2` |  |
| 0x014 | 4 | struct RRMT_OPTION | `rrmt_opt1` |  |
| 0x014 | 4 | uint32_t | `rrmt_opt1.mode` | [3:0] |
| 0x014 | 4 | uint32_t | `rrmt_opt1.mid_die_id` | [7:4] |
| 0x014 | 4 | uint32_t | `rrmt_opt1.xcd_die_id` | [11:8] |
| 0x014 | 4 | uint32_t | `rrmt_opt1.all` |  |
| 0x018 | 4 | struct RRMT_OPTION | `rrmt_opt2` |  |
| 0x018 | 4 | uint32_t | `rrmt_opt2.mode` | [3:0] |
| 0x018 | 4 | uint32_t | `rrmt_opt2.mid_die_id` | [7:4] |
| 0x018 | 4 | uint32_t | `rrmt_opt2.xcd_die_id` | [11:8] |
| 0x018 | 4 | uint32_t | `rrmt_opt2.all` |  |

### struct `SET_SHADER_DEBUGGER` (40 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `process_context_addr` |  |
| 0x008 | 4 | union | `flags` |  |
| 0x008 | 4 | uint32_t | `flags.single_memop` | [0] |
| 0x008 | 4 | uint32_t | `flags.single_alu_op` | [1] |
| 0x008 | 4 | uint32_t | `flags.lds_oor_reporting` | [2] |
| 0x008 | 4 | uint32_t | `flags.reserved` | [31:3] |
| 0x008 | 4 | uint32_t | `flags.u32all` |  |
| 0x00C | 4 | uint32_t | `spi_gdbg_per_vmid_cntl` |  |
| 0x010 | 16 | uint32_t[4] | `tcp_watch_cntl` |  |
| 0x020 | 4 | uint32_t | `trap_en` |  |

### struct `SET_GANG_SUBMIT` (24 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `gang_context_addr` |  |
| 0x008 | 8 | uint64_t | `slave_gang_context_addr` |  |
| 0x010 | 4 | uint32_t | `gang_context_array_index` |  |
| 0x014 | 4 | uint32_t | `slave_gang_context_array_index` |  |

### struct `CHANGE_CONFIG` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | enum MESAPI_MISC__CHANGE_CONFIG_OPTION | `opcode` |  |
| 0x004 | 4 | union | `option` |  |
| 0x004 | 4 | struct | `option.bits` |  |
| 0x004 | 4 | uint32_t | `option.bits.limit_single_process` | [0] |
| 0x004 | 4 | uint32_t | `option.bits.enable_hws_logging_buffer` | [1] |
| 0x004 | 4 | uint32_t | `option.bits.reserved` | [31:2] |
| 0x004 | 4 | uint32_t | `option.all` |  |
| 0x008 | 8 | struct | `tdr_config` |  |
| 0x008 | 4 | uint32_t | `tdr_config.tdr_level` |  |
| 0x00C | 4 | uint32_t | `tdr_config.tdr_delay` |  |

### struct `MES_DBGEXT_INIT_DATA` (16 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 8 | uint64_t | `dbg_ext_mc_addr` |  |
| 0x008 | 8 | uint64_t | `trigger_interrupt_per_new_msg` | [0] |
| 0x008 | 8 | uint64_t | `reserved` | [63:1] |
| 0x008 | 8 | uint64_t | `u64_all` |  |

### union `MESAPI__MISC` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | enum MESAPI_MISC_OPCODE | `opcode` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 12 | struct WRITE_REG | `write_reg` |  |
| 0x018 | 4 | uint32_t | `write_reg.reg_offset` |  |
| 0x01C | 4 | uint32_t | `write_reg.reg_value` |  |
| 0x020 | 4 | struct RRMT_OPTION | `write_reg.rrmt_opt` |  |
| 0x020 | 4 | uint32_t | `write_reg.rrmt_opt.mode` | [3:0] |
| 0x020 | 4 | uint32_t | `write_reg.rrmt_opt.mid_die_id` | [7:4] |
| 0x020 | 4 | uint32_t | `write_reg.rrmt_opt.xcd_die_id` | [11:8] |
| 0x020 | 4 | uint32_t | `write_reg.rrmt_opt.all` |  |
| 0x018 | 16 | struct INV_GART | `inv_gart` |  |
| 0x018 | 8 | uint64_t | `inv_gart.inv_range_va_start` |  |
| 0x020 | 8 | uint64_t | `inv_gart.inv_range_size` |  |
| 0x018 | 4 | struct QUERY_STATUS | `query_status` |  |
| 0x018 | 4 | uint32_t | `query_status.context_id` |  |
| 0x018 | 24 | struct READ_REG | `read_reg` |  |
| 0x018 | 4 | uint32_t | `read_reg.reg_offset` |  |
| 0x020 | 8 | uint64_t | `read_reg.buffer_addr` |  |
| 0x028 | 4 | union | `read_reg.option` |  |
| 0x028 | 4 | struct | `read_reg.option.bits` |  |
| 0x028 | 4 | uint32_t | `read_reg.option.bits.read64Bits` | [0] |
| 0x028 | 4 | uint32_t | `read_reg.option.bits.reserved` | [31:1] |
| 0x028 | 4 | uint32_t | `read_reg.option.all` |  |
| 0x02C | 4 | struct RRMT_OPTION | `read_reg.rrmt_opt` |  |
| 0x02C | 4 | uint32_t | `read_reg.rrmt_opt.mode` | [3:0] |
| 0x02C | 4 | uint32_t | `read_reg.rrmt_opt.mid_die_id` | [7:4] |
| 0x02C | 4 | uint32_t | `read_reg.rrmt_opt.xcd_die_id` | [11:8] |
| 0x02C | 4 | uint32_t | `read_reg.rrmt_opt.all` |  |
| 0x018 | 28 | struct WAIT_REG_MEM | `wait_reg_mem` |  |
| 0x018 | 4 | enum WRM_OPERATION | `wait_reg_mem.op` |  |
| 0x01C | 4 | uint32_t | `wait_reg_mem.reference` |  |
| 0x020 | 4 | uint32_t | `wait_reg_mem.mask` |  |
| 0x024 | 4 | uint32_t | `wait_reg_mem.reg_offset1` |  |
| 0x028 | 4 | uint32_t | `wait_reg_mem.reg_offset2` |  |
| 0x02C | 4 | struct RRMT_OPTION | `wait_reg_mem.rrmt_opt1` |  |
| 0x02C | 4 | uint32_t | `wait_reg_mem.rrmt_opt1.mode` | [3:0] |
| 0x02C | 4 | uint32_t | `wait_reg_mem.rrmt_opt1.mid_die_id` | [7:4] |
| 0x02C | 4 | uint32_t | `wait_reg_mem.rrmt_opt1.xcd_die_id` | [11:8] |
| 0x02C | 4 | uint32_t | `wait_reg_mem.rrmt_opt1.all` |  |
| 0x030 | 4 | struct RRMT_OPTION | `wait_reg_mem.rrmt_opt2` |  |
| 0x030 | 4 | uint32_t | `wait_reg_mem.rrmt_opt2.mode` | [3:0] |
| 0x030 | 4 | uint32_t | `wait_reg_mem.rrmt_opt2.mid_die_id` | [7:4] |
| 0x030 | 4 | uint32_t | `wait_reg_mem.rrmt_opt2.xcd_die_id` | [11:8] |
| 0x030 | 4 | uint32_t | `wait_reg_mem.rrmt_opt2.all` |  |
| 0x018 | 40 | struct SET_SHADER_DEBUGGER | `set_shader_debugger` |  |
| 0x018 | 8 | uint64_t | `set_shader_debugger.process_context_addr` |  |
| 0x020 | 4 | union | `set_shader_debugger.flags` |  |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.single_memop` | [0] |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.single_alu_op` | [1] |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.lds_oor_reporting` | [2] |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.reserved` | [31:3] |
| 0x020 | 4 | uint32_t | `set_shader_debugger.flags.u32all` |  |
| 0x024 | 4 | uint32_t | `set_shader_debugger.spi_gdbg_per_vmid_cntl` |  |
| 0x028 | 16 | uint32_t[4] | `set_shader_debugger.tcp_watch_cntl` |  |
| 0x038 | 4 | uint32_t | `set_shader_debugger.trap_en` |  |
| 0x018 | 4 | enum MES_AMD_PRIORITY_LEVEL | `queue_sch_level` |  |
| 0x018 | 16 | struct CHANGE_CONFIG | `change_config` |  |
| 0x018 | 4 | enum MESAPI_MISC__CHANGE_CONFIG_OPTION | `change_config.opcode` |  |
| 0x01C | 4 | union | `change_config.option` |  |
| 0x01C | 4 | struct | `change_config.option.bits` |  |
| 0x01C | 4 | uint32_t | `change_config.option.bits.limit_single_process` | [0] |
| 0x01C | 4 | uint32_t | `change_config.option.bits.enable_hws_logging_buffer` | [1] |
| 0x01C | 4 | uint32_t | `change_config.option.bits.reserved` | [31:2] |
| 0x01C | 4 | uint32_t | `change_config.option.all` |  |
| 0x020 | 8 | struct | `change_config.tdr_config` |  |
| 0x020 | 4 | uint32_t | `change_config.tdr_config.tdr_level` |  |
| 0x024 | 4 | uint32_t | `change_config.tdr_config.tdr_delay` |  |
| 0x018 | 16 | struct MES_DBGEXT_INIT_DATA | `dbgext_init_data` |  |
| 0x018 | 8 | uint64_t | `dbgext_init_data.dbg_ext_mc_addr` |  |
| 0x020 | 8 | uint64_t | `dbgext_init_data.trigger_interrupt_per_new_msg` | [0] |
| 0x020 | 8 | uint64_t | `dbgext_init_data.reserved` | [63:1] |
| 0x020 | 8 | uint64_t | `dbgext_init_data.u64_all` |  |
| 0x018 | 80 | uint32_t[20] | `data` |  |
| 0x068 | 8 | uint64_t | `timestamp` |  |
| 0x070 | 4 | uint32_t | `doorbell_offset` |  |
| 0x074 | 4 | uint32_t | `os_fence` |  |

### union `MESAPI__UPDATE_ROOT_PAGE_TABLE` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x008 | 8 | uint64_t | `page_table_base_addr` |  |
| 0x010 | 8 | uint64_t | `process_context_addr` |  |
| 0x018 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x018 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x028 | 8 | uint64_t | `timestamp` |  |
| 0x030 | 4 | uint32_t | `process_context_array_index` |  |

### union `MESAPI_AMD_LOG` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x008 | 8 | uint64_t | `p_buffer_memory` |  |
| 0x010 | 8 | uint64_t | `p_buffer_size_used` |  |
| 0x018 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x018 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x028 | 8 | uint64_t | `timestamp` |  |

### union `MESAPI__SET_SE_MODE` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x004 | 4 | enum MES_SE_MODE | `new_se_mode` |  |
| 0x008 | 8 | uint64_t | `cpg_ctxt_sync_fence_addr` |  |
| 0x010 | 4 | uint32_t | `cpg_ctxt_sync_fence_value` |  |
| 0x014 | 4 | uint32_t | `log_seq_time` | [0] |
| 0x014 | 4 | uint32_t | `reserved` | [31:1] |
| 0x014 | 4 | uint32_t | `uint32_all` |  |
| 0x018 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x018 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x020 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |

### union `MESAPI__SET_GANG_SUBMIT` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 24 | struct SET_GANG_SUBMIT | `set_gang_submit` |  |
| 0x018 | 8 | uint64_t | `set_gang_submit.gang_context_addr` |  |
| 0x020 | 8 | uint64_t | `set_gang_submit.slave_gang_context_addr` |  |
| 0x028 | 4 | uint32_t | `set_gang_submit.gang_context_array_index` |  |
| 0x02C | 4 | uint32_t | `set_gang_submit.slave_gang_context_array_index` |  |

### struct `INV_TLBS` (32 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 1 | uint8_t | `inv_sel` |  |
| 0x001 | 1 | uint8_t | `flush_type` |  |
| 0x002 | 2 | uint16_t | `inv_sel_id` |  |
| 0x004 | 4 | uint32_t | `hub_id` |  |
| 0x008 | 8 | uint64_t | `inv_range_va_start` |  |
| 0x010 | 8 | uint64_t | `inv_range_size` |  |
| 0x018 | 8 | uint64_t | `reserved` |  |

### union `MESAPI__INV_TLBS` (256 bytes)

| Offset | Size | Type | Field | Bits |
|-------:|-----:|------|-------|------|
| 0x000 | 4 | union MES_API_HEADER | `header` |  |
| 0x000 | 4 | uint32_t | `header.type` | [3:0] |
| 0x000 | 4 | uint32_t | `header.opcode` | [11:4] |
| 0x000 | 4 | uint32_t | `header.dwsize` | [19:12] |
| 0x000 | 4 | uint32_t | `header.reserved` | [31:20] |
| 0x000 | 4 | uint32_t | `header.u32All` |  |
| 0x008 | 16 | struct MES_API_STATUS | `api_status` |  |
| 0x008 | 8 | uint64_t | `api_status.api_completion_fence_addr` |  |
| 0x010 | 8 | uint64_t | `api_status.api_completion_fence_value` |  |
| 0x018 | 32 | struct INV_TLBS | `invalidate_tlbs` |  |
| 0x018 | 1 | uint8_t | `invalidate_tlbs.inv_sel` |  |
| 0x019 | 1 | uint8_t | `invalidate_tlbs.flush_type` |  |
| 0x01A | 2 | uint16_t | `invalidate_tlbs.inv_sel_id` |  |
| 0x01C | 4 | uint32_t | `invalidate_tlbs.hub_id` |  |
| 0x020 | 8 | uint64_t | `invalidate_tlbs.inv_range_va_start` |  |
| 0x028 | 8 | uint64_t | `invalidate_tlbs.inv_range_size` |  |
| 0x030 | 8 | uint64_t | `invalidate_tlbs.reserved` |  |

