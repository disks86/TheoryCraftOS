# AMD Navi 4x: data structures, packets and firmware tables

Companion to [Navi4x.md](Navi4x.md), generated from the Linux tree: `include/v12_structs.h` (queue descriptors),
`include/mes_v12_api_def.h` (scheduler firmware messages), `amdgpu/sdma_v6_0_0_pkt_open.h` (SDMA packets, also used by
SDMA 7.0), `amdgpu/nvd.h` (PM4 packets used by the kernel), `amdgpu/clearstate_gfx12.h` (clear-state values) and
`amdgpu/amdgpu_rlc.h` (firmware ids of the RLC table of contents). All values are little-endian 32-bit words unless a type
says otherwise.

Every row was checked by script against those headers: the MQD layouts, all 42 MES message structures (member order, types, bit
widths and array lengths) and all 106 MES constants, every SDMA packet field (offset, mask and shift; 821 rows), and every PM4
opcode and field define of `nvd.h` (433 rows). The complete GFX12 PM4 packet set, beyond the packets the kernel uses, is in
[Navi4x.Commands.md](Navi4x.Commands.md).

## 1. Memory queue descriptors (MQD)

A queue descriptor is the memory image of one hardware queue's registers. The firmware loads it into the hardware queue
descriptor registers when the queue is mapped and saves it back when the queue is unmapped. Field names follow the
register they mirror (see [Navi4x.KernelRegisters.md](Navi4x.KernelRegisters.md)).

### `v12_gfx_mqd` (512 dwords, 2048 bytes)

| Dword | Byte offset | Field |
|---|---|---|
| 0 | 0x000 | shadow_base_lo |
| 1 | 0x004 | shadow_base_hi |
| 2..3 | 0x008..0x00f | reserved |
| 4 | 0x010 | fw_work_area_base_lo |
| 5 | 0x014 | fw_work_area_base_hi |
| 6 | 0x018 | shadow_initialized |
| 7 | 0x01c | ib_vmid |
| 8..83 | 0x020..0x14f | reserved |
| 84 | 0x150 | checksum_lo |
| 85 | 0x154 | checksum_hi |
| 86 | 0x158 | cp_mqd_query_time_lo |
| 87 | 0x15c | cp_mqd_query_time_hi |
| 88..91 | 0x160..0x16f | reserved |
| 92 | 0x170 | cp_mqd_query_wave_count |
| 93 | 0x174 | cp_mqd_query_gfx_hqd_rptr |
| 94 | 0x178 | cp_mqd_query_gfx_hqd_wptr |
| 95 | 0x17c | cp_mqd_query_gfx_hqd_offset |
| 96..103 | 0x180..0x19f | reserved |
| 104 | 0x1a0 | task_shader_control_buf_addr_lo |
| 105 | 0x1a4 | task_shader_control_buf_addr_hi |
| 106 | 0x1a8 | task_shader_read_rptr_lo |
| 107 | 0x1ac | task_shader_read_rptr_hi |
| 108 | 0x1b0 | task_shader_num_entries |
| 109 | 0x1b4 | task_shader_num_entries_bits |
| 110 | 0x1b8 | task_shader_ring_buffer_addr_lo |
| 111 | 0x1bc | task_shader_ring_buffer_addr_hi |
| 112..127 | 0x1c0..0x1ff | reserved |
| 128 | 0x200 | cp_mqd_base_addr |
| 129 | 0x204 | cp_mqd_base_addr_hi |
| 130 | 0x208 | cp_gfx_hqd_active |
| 131 | 0x20c | cp_gfx_hqd_vmid |
| 132..133 | 0x210..0x217 | reserved |
| 134 | 0x218 | cp_gfx_hqd_queue_priority |
| 135 | 0x21c | cp_gfx_hqd_quantum |
| 136 | 0x220 | cp_gfx_hqd_base |
| 137 | 0x224 | cp_gfx_hqd_base_hi |
| 138 | 0x228 | cp_gfx_hqd_rptr |
| 139 | 0x22c | cp_gfx_hqd_rptr_addr |
| 140 | 0x230 | cp_gfx_hqd_rptr_addr_hi |
| 141 | 0x234 | cp_rb_wptr_poll_addr_lo |
| 142 | 0x238 | cp_rb_wptr_poll_addr_hi |
| 143 | 0x23c | cp_rb_doorbell_control |
| 144 | 0x240 | cp_gfx_hqd_offset |
| 145 | 0x244 | cp_gfx_hqd_cntl |
| 146..147 | 0x248..0x24f | reserved |
| 148 | 0x250 | cp_gfx_hqd_csmd_rptr |
| 149 | 0x254 | cp_gfx_hqd_wptr |
| 150 | 0x258 | cp_gfx_hqd_wptr_hi |
| 151..155 | 0x25c..0x26f | reserved |
| 156 | 0x270 | cp_gfx_hqd_mapped |
| 157 | 0x274 | cp_gfx_hqd_que_mgr_control |
| 158..159 | 0x278..0x27f | reserved |
| 160 | 0x280 | cp_gfx_hqd_hq_status0 |
| 161 | 0x284 | cp_gfx_hqd_hq_control0 |
| 162 | 0x288 | cp_gfx_mqd_control |
| 163..271 | 0x28c..0x43f | reserved |
| 272 | 0x440 | dfwx_flags |
| 273 | 0x444 | dfwx_slot |
| 274 | 0x448 | dfwx_client_data_addr_lo |
| 275 | 0x44c | dfwx_client_data_addr_hi |
| 276..509 | 0x450..0x7f7 | reserved |
| 510 | 0x7f8 | fence_address_lo |
| 511 | 0x7fc | fence_address_hi |

### `v12_sdma_mqd` (128 dwords, 512 bytes)

| Dword | Byte offset | Field |
|---|---|---|
| 0 | 0x000 | sdmax_rlcx_rb_cntl |
| 1 | 0x004 | sdmax_rlcx_rb_base |
| 2 | 0x008 | sdmax_rlcx_rb_base_hi |
| 3 | 0x00c | sdmax_rlcx_rb_rptr |
| 4 | 0x010 | sdmax_rlcx_rb_rptr_hi |
| 5 | 0x014 | sdmax_rlcx_rb_wptr |
| 6 | 0x018 | sdmax_rlcx_rb_wptr_hi |
| 7 | 0x01c | sdmax_rlcx_rb_rptr_addr_lo |
| 8 | 0x020 | sdmax_rlcx_rb_rptr_addr_hi |
| 9 | 0x024 | sdmax_rlcx_ib_cntl |
| 10 | 0x028 | sdmax_rlcx_ib_rptr |
| 11 | 0x02c | sdmax_rlcx_ib_offset |
| 12 | 0x030 | sdmax_rlcx_ib_base_lo |
| 13 | 0x034 | sdmax_rlcx_ib_base_hi |
| 14 | 0x038 | sdmax_rlcx_ib_size |
| 15 | 0x03c | sdmax_rlcx_doorbell |
| 16 | 0x040 | sdmax_rlcx_doorbell_log |
| 17 | 0x044 | sdmax_rlcx_doorbell_offset |
| 18 | 0x048 | sdmax_rlcx_csa_addr_lo |
| 19 | 0x04c | sdmax_rlcx_csa_addr_hi |
| 20 | 0x050 | sdmax_rlcx_sched_cntl |
| 21 | 0x054 | sdmax_rlcx_ib_sub_remain |
| 22 | 0x058 | sdmax_rlcx_preempt |
| 23 | 0x05c | sdmax_rlcx_dummy_reg |
| 24 | 0x060 | sdmax_rlcx_rb_wptr_poll_addr_lo |
| 25 | 0x064 | sdmax_rlcx_rb_wptr_poll_addr_hi |
| 26 | 0x068 | sdmax_rlcx_rb_aql_cntl |
| 27 | 0x06c | sdmax_rlcx_minor_ptr_update |
| 28 | 0x070 | sdmax_rlcx_mcu_dbg0 |
| 29 | 0x074 | sdmax_rlcx_mcu_dbg1 |
| 30 | 0x078 | sdmax_rlcx_context_switch_status |
| 31 | 0x07c | sdmax_rlcx_midcmd_cntl |
| 32 | 0x080 | sdmax_rlcx_midcmd_data0 |
| 33 | 0x084 | sdmax_rlcx_midcmd_data1 |
| 34 | 0x088 | sdmax_rlcx_midcmd_data2 |
| 35 | 0x08c | sdmax_rlcx_midcmd_data3 |
| 36 | 0x090 | sdmax_rlcx_midcmd_data4 |
| 37 | 0x094 | sdmax_rlcx_midcmd_data5 |
| 38 | 0x098 | sdmax_rlcx_midcmd_data6 |
| 39 | 0x09c | sdmax_rlcx_midcmd_data7 |
| 40 | 0x0a0 | sdmax_rlcx_midcmd_data8 |
| 41 | 0x0a4 | sdmax_rlcx_midcmd_data9 |
| 42 | 0x0a8 | sdmax_rlcx_midcmd_data10 |
| 43 | 0x0ac | sdmax_rlcx_wait_unsatisfied_thd |
| 44 | 0x0b0 | sdmax_rlcx_mqd_base_addr_lo |
| 45 | 0x0b4 | sdmax_rlcx_mqd_base_addr_hi |
| 46 | 0x0b8 | sdmax_rlcx_mqd_control |
| 47..125 | 0x0bc..0x1f7 | reserved |
| 126 | 0x1f8 | sdma_engine_id (driver bookkeeping, not read by the hardware) |
| 127 | 0x1fc | sdma_queue_id (driver bookkeeping, not read by the hardware) |

### `v12_compute_mqd` (512 dwords, 2048 bytes)

| Dword | Byte offset | Field |
|---|---|---|
| 0 | 0x000 | header |
| 1 | 0x004 | compute_dispatch_initiator |
| 2 | 0x008 | compute_dim_x |
| 3 | 0x00c | compute_dim_y |
| 4 | 0x010 | compute_dim_z |
| 5 | 0x014 | compute_start_x |
| 6 | 0x018 | compute_start_y |
| 7 | 0x01c | compute_start_z |
| 8 | 0x020 | compute_num_thread_x |
| 9 | 0x024 | compute_num_thread_y |
| 10 | 0x028 | compute_num_thread_z |
| 11 | 0x02c | compute_pipelinestat_enable |
| 12 | 0x030 | compute_perfcount_enable |
| 13 | 0x034 | compute_pgm_lo |
| 14 | 0x038 | compute_pgm_hi |
| 15 | 0x03c | compute_dispatch_pkt_addr_lo |
| 16 | 0x040 | compute_dispatch_pkt_addr_hi |
| 17 | 0x044 | compute_dispatch_scratch_base_lo |
| 18 | 0x048 | compute_dispatch_scratch_base_hi |
| 19 | 0x04c | compute_pgm_rsrc1 |
| 20 | 0x050 | compute_pgm_rsrc2 |
| 21 | 0x054 | compute_vmid |
| 22 | 0x058 | compute_resource_limits |
| 23 | 0x05c | compute_static_thread_mgmt_se0 |
| 24 | 0x060 | compute_static_thread_mgmt_se1 |
| 25 | 0x064 | compute_tmpring_size |
| 26 | 0x068 | compute_static_thread_mgmt_se2 |
| 27 | 0x06c | compute_static_thread_mgmt_se3 |
| 28 | 0x070 | compute_restart_x |
| 29 | 0x074 | compute_restart_y |
| 30 | 0x078 | compute_restart_z |
| 31 | 0x07c | compute_thread_trace_enable |
| 32 | 0x080 | compute_misc_reserved |
| 33 | 0x084 | compute_dispatch_id |
| 34 | 0x088 | compute_threadgroup_id |
| 35 | 0x08c | compute_req_ctrl |
| 36 | 0x090 | reserved_36 |
| 37 | 0x094 | compute_user_accum_0 |
| 38 | 0x098 | compute_user_accum_1 |
| 39 | 0x09c | compute_user_accum_2 |
| 40 | 0x0a0 | compute_user_accum_3 |
| 41 | 0x0a4 | compute_pgm_rsrc3 |
| 42 | 0x0a8 | compute_ddid_index |
| 43 | 0x0ac | compute_shader_chksum |
| 44 | 0x0b0 | compute_static_thread_mgmt_se4 |
| 45 | 0x0b4 | compute_static_thread_mgmt_se5 |
| 46 | 0x0b8 | compute_static_thread_mgmt_se6 |
| 47 | 0x0bc | compute_static_thread_mgmt_se7 |
| 48 | 0x0c0 | compute_dispatch_interleave |
| 49 | 0x0c4 | compute_relaunch |
| 50 | 0x0c8 | compute_wave_restore_addr_lo |
| 51 | 0x0cc | compute_wave_restore_addr_hi |
| 52 | 0x0d0 | compute_wave_restore_control |
| 53..58 | 0x0d4..0x0eb | reserved |
| 59 | 0x0ec | compute_static_thread_mgmt_se8 |
| 60..64 | 0x0f0..0x103 | reserved |
| 65 | 0x104 | compute_user_data_0 |
| 66 | 0x108 | compute_user_data_1 |
| 67 | 0x10c | compute_user_data_2 |
| 68 | 0x110 | compute_user_data_3 |
| 69 | 0x114 | compute_user_data_4 |
| 70 | 0x118 | compute_user_data_5 |
| 71 | 0x11c | compute_user_data_6 |
| 72 | 0x120 | compute_user_data_7 |
| 73 | 0x124 | compute_user_data_8 |
| 74 | 0x128 | compute_user_data_9 |
| 75 | 0x12c | compute_user_data_10 |
| 76 | 0x130 | compute_user_data_11 |
| 77 | 0x134 | compute_user_data_12 |
| 78 | 0x138 | compute_user_data_13 |
| 79 | 0x13c | compute_user_data_14 |
| 80 | 0x140 | compute_user_data_15 |
| 81 | 0x144 | cp_compute_csinvoc_count_lo |
| 82 | 0x148 | cp_compute_csinvoc_count_hi |
| 83..85 | 0x14c..0x157 | reserved |
| 86 | 0x158 | cp_mqd_query_time_lo |
| 87 | 0x15c | cp_mqd_query_time_hi |
| 88 | 0x160 | cp_mqd_connect_start_time_lo |
| 89 | 0x164 | cp_mqd_connect_start_time_hi |
| 90 | 0x168 | cp_mqd_connect_end_time_lo |
| 91 | 0x16c | cp_mqd_connect_end_time_hi |
| 92 | 0x170 | cp_mqd_connect_end_wf_count |
| 93 | 0x174 | cp_mqd_connect_end_pq_rptr |
| 94 | 0x178 | cp_mqd_connect_end_pq_wptr |
| 95 | 0x17c | cp_mqd_connect_end_ib_rptr |
| 96 | 0x180 | cp_mqd_readindex_lo |
| 97 | 0x184 | cp_mqd_readindex_hi |
| 98 | 0x188 | cp_mqd_save_start_time_lo |
| 99 | 0x18c | cp_mqd_save_start_time_hi |
| 100 | 0x190 | cp_mqd_save_end_time_lo |
| 101 | 0x194 | cp_mqd_save_end_time_hi |
| 102 | 0x198 | cp_mqd_restore_start_time_lo |
| 103 | 0x19c | cp_mqd_restore_start_time_hi |
| 104 | 0x1a0 | cp_mqd_restore_end_time_lo |
| 105 | 0x1a4 | cp_mqd_restore_end_time_hi |
| 106 | 0x1a8 | disable_queue |
| 107..113 | 0x1ac..0x1c7 | reserved |
| 114 | 0x1c8 | cp_pq_exe_status_lo |
| 115 | 0x1cc | cp_pq_exe_status_hi |
| 116 | 0x1d0 | cp_packet_id_lo |
| 117 | 0x1d4 | cp_packet_id_hi |
| 118 | 0x1d8 | cp_packet_exe_status_lo |
| 119 | 0x1dc | cp_packet_exe_status_hi |
| 120..123 | 0x1e0..0x1ef | reserved |
| 124 | 0x1f0 | ctx_save_base_addr_lo |
| 125 | 0x1f4 | ctx_save_base_addr_hi |
| 126..127 | 0x1f8..0x1ff | reserved |
| 128 | 0x200 | cp_mqd_base_addr_lo |
| 129 | 0x204 | cp_mqd_base_addr_hi |
| 130 | 0x208 | cp_hqd_active |
| 131 | 0x20c | cp_hqd_vmid |
| 132 | 0x210 | cp_hqd_persistent_state |
| 133 | 0x214 | cp_hqd_pipe_priority |
| 134 | 0x218 | cp_hqd_queue_priority |
| 135 | 0x21c | cp_hqd_quantum |
| 136 | 0x220 | cp_hqd_pq_base_lo |
| 137 | 0x224 | cp_hqd_pq_base_hi |
| 138 | 0x228 | cp_hqd_pq_rptr |
| 139 | 0x22c | cp_hqd_pq_rptr_report_addr_lo |
| 140 | 0x230 | cp_hqd_pq_rptr_report_addr_hi |
| 141 | 0x234 | cp_hqd_pq_wptr_poll_addr_lo |
| 142 | 0x238 | cp_hqd_pq_wptr_poll_addr_hi |
| 143 | 0x23c | cp_hqd_pq_doorbell_control |
| 144 | 0x240 | reserved_144 |
| 145 | 0x244 | cp_hqd_pq_control |
| 146 | 0x248 | cp_hqd_ib_base_addr_lo |
| 147 | 0x24c | cp_hqd_ib_base_addr_hi |
| 148 | 0x250 | cp_hqd_ib_rptr |
| 149 | 0x254 | cp_hqd_ib_control |
| 150 | 0x258 | cp_hqd_iq_timer |
| 151 | 0x25c | cp_hqd_iq_rptr |
| 152 | 0x260 | cp_hqd_dequeue_request |
| 153 | 0x264 | cp_hqd_dma_offload |
| 154 | 0x268 | cp_hqd_sema_cmd |
| 155 | 0x26c | cp_hqd_msg_type |
| 156 | 0x270 | cp_hqd_atomic0_preop_lo |
| 157 | 0x274 | cp_hqd_atomic0_preop_hi |
| 158 | 0x278 | cp_hqd_atomic1_preop_lo |
| 159 | 0x27c | cp_hqd_atomic1_preop_hi |
| 160 | 0x280 | cp_hqd_hq_status0 |
| 161 | 0x284 | cp_hqd_hq_control0 |
| 162 | 0x288 | cp_mqd_control |
| 163 | 0x28c | cp_hqd_hq_status1 |
| 164 | 0x290 | cp_hqd_hq_control1 |
| 165 | 0x294 | cp_hqd_eop_base_addr_lo |
| 166 | 0x298 | cp_hqd_eop_base_addr_hi |
| 167 | 0x29c | cp_hqd_eop_control |
| 168 | 0x2a0 | cp_hqd_eop_rptr |
| 169 | 0x2a4 | cp_hqd_eop_wptr |
| 170 | 0x2a8 | cp_hqd_eop_done_events |
| 171 | 0x2ac | cp_hqd_ctx_save_base_addr_lo |
| 172 | 0x2b0 | cp_hqd_ctx_save_base_addr_hi |
| 173 | 0x2b4 | cp_hqd_ctx_save_control |
| 174 | 0x2b8 | cp_hqd_cntl_stack_offset |
| 175 | 0x2bc | cp_hqd_cntl_stack_size |
| 176 | 0x2c0 | cp_hqd_wg_state_offset |
| 177 | 0x2c4 | cp_hqd_ctx_save_size |
| 178 | 0x2c8 | reserved_178 |
| 179 | 0x2cc | cp_hqd_error |
| 180 | 0x2d0 | cp_hqd_eop_wptr_mem |
| 181 | 0x2d4 | cp_hqd_aql_control |
| 182 | 0x2d8 | cp_hqd_pq_wptr_lo |
| 183 | 0x2dc | cp_hqd_pq_wptr_hi |
| 184..191 | 0x2e0..0x2ff | reserved |
| 192 | 0x300 | iqtimer_pkt_header |
| 193 | 0x304 | iqtimer_pkt_dw0 |
| 194 | 0x308 | iqtimer_pkt_dw1 |
| 195 | 0x30c | iqtimer_pkt_dw2 |
| 196 | 0x310 | iqtimer_pkt_dw3 |
| 197 | 0x314 | iqtimer_pkt_dw4 |
| 198 | 0x318 | iqtimer_pkt_dw5 |
| 199 | 0x31c | iqtimer_pkt_dw6 |
| 200 | 0x320 | iqtimer_pkt_dw7 |
| 201 | 0x324 | iqtimer_pkt_dw8 |
| 202 | 0x328 | iqtimer_pkt_dw9 |
| 203 | 0x32c | iqtimer_pkt_dw10 |
| 204 | 0x330 | iqtimer_pkt_dw11 |
| 205 | 0x334 | iqtimer_pkt_dw12 |
| 206 | 0x338 | iqtimer_pkt_dw13 |
| 207 | 0x33c | iqtimer_pkt_dw14 |
| 208 | 0x340 | iqtimer_pkt_dw15 |
| 209 | 0x344 | iqtimer_pkt_dw16 |
| 210 | 0x348 | iqtimer_pkt_dw17 |
| 211 | 0x34c | iqtimer_pkt_dw18 |
| 212 | 0x350 | iqtimer_pkt_dw19 |
| 213 | 0x354 | iqtimer_pkt_dw20 |
| 214 | 0x358 | iqtimer_pkt_dw21 |
| 215 | 0x35c | iqtimer_pkt_dw22 |
| 216 | 0x360 | iqtimer_pkt_dw23 |
| 217 | 0x364 | iqtimer_pkt_dw24 |
| 218 | 0x368 | iqtimer_pkt_dw25 |
| 219 | 0x36c | iqtimer_pkt_dw26 |
| 220 | 0x370 | iqtimer_pkt_dw27 |
| 221 | 0x374 | iqtimer_pkt_dw28 |
| 222 | 0x378 | iqtimer_pkt_dw29 |
| 223 | 0x37c | iqtimer_pkt_dw30 |
| 224 | 0x380 | iqtimer_pkt_dw31 |
| 225..227 | 0x384..0x38f | reserved |
| 228 | 0x390 | set_resources_header |
| 229 | 0x394 | set_resources_dw1 |
| 230 | 0x398 | set_resources_dw2 |
| 231 | 0x39c | set_resources_dw3 |
| 232 | 0x3a0 | set_resources_dw4 |
| 233 | 0x3a4 | set_resources_dw5 |
| 234 | 0x3a8 | set_resources_dw6 |
| 235 | 0x3ac | set_resources_dw7 |
| 236..239 | 0x3b0..0x3bf | reserved |
| 240 | 0x3c0 | queue_doorbell_id0 |
| 241 | 0x3c4 | queue_doorbell_id1 |
| 242 | 0x3c8 | queue_doorbell_id2 |
| 243 | 0x3cc | queue_doorbell_id3 |
| 244 | 0x3d0 | queue_doorbell_id4 |
| 245 | 0x3d4 | queue_doorbell_id5 |
| 246 | 0x3d8 | queue_doorbell_id6 |
| 247 | 0x3dc | queue_doorbell_id7 |
| 248 | 0x3e0 | queue_doorbell_id8 |
| 249 | 0x3e4 | queue_doorbell_id9 |
| 250 | 0x3e8 | queue_doorbell_id10 |
| 251 | 0x3ec | queue_doorbell_id11 |
| 252 | 0x3f0 | queue_doorbell_id12 |
| 253 | 0x3f4 | queue_doorbell_id13 |
| 254 | 0x3f8 | queue_doorbell_id14 |
| 255 | 0x3fc | queue_doorbell_id15 |
| 256 | 0x400 | control_buf_addr_lo |
| 257 | 0x404 | control_buf_addr_hi |
| 258 | 0x408 | control_buf_wptr_lo |
| 259 | 0x40c | control_buf_wptr_hi |
| 260 | 0x410 | control_buf_dptr_lo |
| 261 | 0x414 | control_buf_dptr_hi |
| 262 | 0x418 | control_buf_num_entries |
| 263 | 0x41c | draw_ring_addr_lo |
| 264 | 0x420 | draw_ring_addr_hi |
| 265..271 | 0x424..0x43f | reserved |
| 272 | 0x440 | dfwx_flags |
| 273 | 0x444 | dfwx_slot |
| 274 | 0x448 | dfwx_client_data_addr_lo |
| 275 | 0x44c | dfwx_client_data_addr_hi |
| 276..445 | 0x450..0x6f7 | reserved |
| 446 | 0x6f8 | fence_address_lo |
| 447 | 0x6fc | fence_address_hi |
| 448 | 0x700 | gws_0_val |
| 449 | 0x704 | gws_1_val |
| 450 | 0x708 | gws_2_val |
| 451 | 0x70c | gws_3_val |
| 452 | 0x710 | gws_4_val |
| 453 | 0x714 | gws_5_val |
| 454 | 0x718 | gws_6_val |
| 455 | 0x71c | gws_7_val |
| 456 | 0x720 | gws_8_val |
| 457 | 0x724 | gws_9_val |
| 458 | 0x728 | gws_10_val |
| 459 | 0x72c | gws_11_val |
| 460 | 0x730 | gws_12_val |
| 461 | 0x734 | gws_13_val |
| 462 | 0x738 | gws_14_val |
| 463 | 0x73c | gws_15_val |
| 464 | 0x740 | gws_16_val |
| 465 | 0x744 | gws_17_val |
| 466 | 0x748 | gws_18_val |
| 467 | 0x74c | gws_19_val |
| 468 | 0x750 | gws_20_val |
| 469 | 0x754 | gws_21_val |
| 470 | 0x758 | gws_22_val |
| 471 | 0x75c | gws_23_val |
| 472 | 0x760 | gws_24_val |
| 473 | 0x764 | gws_25_val |
| 474 | 0x768 | gws_26_val |
| 475 | 0x76c | gws_27_val |
| 476 | 0x770 | gws_28_val |
| 477 | 0x774 | gws_29_val |
| 478 | 0x778 | gws_30_val |
| 479 | 0x77c | gws_31_val |
| 480 | 0x780 | gws_32_val |
| 481 | 0x784 | gws_33_val |
| 482 | 0x788 | gws_34_val |
| 483 | 0x78c | gws_35_val |
| 484 | 0x790 | gws_36_val |
| 485 | 0x794 | gws_37_val |
| 486 | 0x798 | gws_38_val |
| 487 | 0x79c | gws_39_val |
| 488 | 0x7a0 | gws_40_val |
| 489 | 0x7a4 | gws_41_val |
| 490 | 0x7a8 | gws_42_val |
| 491 | 0x7ac | gws_43_val |
| 492 | 0x7b0 | gws_44_val |
| 493 | 0x7b4 | gws_45_val |
| 494 | 0x7b8 | gws_46_val |
| 495 | 0x7bc | gws_47_val |
| 496 | 0x7c0 | gws_48_val |
| 497 | 0x7c4 | gws_49_val |
| 498 | 0x7c8 | gws_50_val |
| 499 | 0x7cc | gws_51_val |
| 500 | 0x7d0 | gws_52_val |
| 501 | 0x7d4 | gws_53_val |
| 502 | 0x7d8 | gws_54_val |
| 503 | 0x7dc | gws_55_val |
| 504 | 0x7e0 | gws_56_val |
| 505 | 0x7e4 | gws_57_val |
| 506 | 0x7e8 | gws_58_val |
| 507 | 0x7ec | gws_59_val |
| 508 | 0x7f0 | gws_60_val |
| 509 | 0x7f4 | gws_61_val |
| 510 | 0x7f8 | gws_62_val |
| 511 | 0x7fc | gws_63_val |

### `v12_1_compute_mqd` (1024 dwords, 4096 bytes)

| Dword | Byte offset | Field |
|---|---|---|
| 0 | 0x000 | header |
| 1 | 0x004 | compute_dispatch_initiator |
| 2 | 0x008 | compute_dim_x |
| 3 | 0x00c | compute_dim_y |
| 4 | 0x010 | compute_dim_z |
| 5 | 0x014 | compute_start_x |
| 6 | 0x018 | compute_start_y |
| 7 | 0x01c | compute_start_z |
| 8 | 0x020 | compute_num_thread_x |
| 9 | 0x024 | compute_num_thread_y |
| 10 | 0x028 | compute_num_thread_z |
| 11 | 0x02c | compute_pipelinestat_enable |
| 12 | 0x030 | compute_perfcount_enable |
| 13 | 0x034 | compute_pgm_lo |
| 14 | 0x038 | compute_pgm_hi |
| 15 | 0x03c | compute_dispatch_pkt_addr_lo |
| 16 | 0x040 | compute_dispatch_pkt_addr_hi |
| 17 | 0x044 | compute_dispatch_scratch_base_lo |
| 18 | 0x048 | compute_dispatch_scratch_base_hi |
| 19 | 0x04c | compute_pgm_rsrc1 |
| 20 | 0x050 | compute_pgm_rsrc2 |
| 21 | 0x054 | compute_vmid |
| 22 | 0x058 | compute_resource_limits |
| 23 | 0x05c | compute_tmpring_size |
| 24 | 0x060 | compute_restart_x |
| 25 | 0x064 | compute_restart_y |
| 26 | 0x068 | compute_restart_z |
| 27 | 0x06c | compute_thread_trace_enable |
| 28 | 0x070 | compute_misc_reserved |
| 29 | 0x074 | compute_dispatch_id |
| 30 | 0x078 | compute_threadgroup_id |
| 31 | 0x07c | compute_req_ctrl |
| 32 | 0x080 | compute_user_accum_0 |
| 33 | 0x084 | compute_user_accum_1 |
| 34 | 0x088 | compute_user_accum_2 |
| 35 | 0x08c | compute_user_accum_3 |
| 36 | 0x090 | compute_pgm_rsrc3 |
| 37 | 0x094 | compute_ddid_index |
| 38 | 0x098 | compute_shader_chksum |
| 39 | 0x09c | compute_dispatch_interleave |
| 40 | 0x0a0 | compute_current_logical_xcc_id |
| 41 | 0x0a4 | compute_restart_cg_tg_id |
| 42 | 0x0a8 | compute_tg_chunk_size |
| 43 | 0x0ac | compute_restore_tg_chunk_size |
| 44..45 | 0x0b0..0x0b7 | reserved |
| 46 | 0x0b8 | compute_prescaled_dim_x |
| 47 | 0x0bc | compute_prescaled_dim_y |
| 48 | 0x0c0 | compute_prescaled_dim_z |
| 49 | 0x0c4 | compute_static_thread_mgmt_se0 |
| 50 | 0x0c8 | compute_static_thread_mgmt_se1 |
| 51 | 0x0cc | compute_static_thread_mgmt_se2 |
| 52 | 0x0d0 | compute_static_thread_mgmt_se3 |
| 53 | 0x0d4 | compute_static_thread_mgmt_se4 |
| 54 | 0x0d8 | compute_static_thread_mgmt_se5 |
| 55 | 0x0dc | compute_static_thread_mgmt_se6 |
| 56 | 0x0e0 | compute_static_thread_mgmt_se7 |
| 57 | 0x0e4 | compute_static_thread_mgmt_se8 |
| 58..63 | 0x0e8..0x0ff | reserved |
| 64 | 0x100 | tg_counter_id |
| 65 | 0x104 | compute_user_data_0 |
| 66 | 0x108 | compute_user_data_1 |
| 67 | 0x10c | compute_user_data_2 |
| 68 | 0x110 | compute_user_data_3 |
| 69 | 0x114 | compute_user_data_4 |
| 70 | 0x118 | compute_user_data_5 |
| 71 | 0x11c | compute_user_data_6 |
| 72 | 0x120 | compute_user_data_7 |
| 73 | 0x124 | compute_user_data_8 |
| 74 | 0x128 | compute_user_data_9 |
| 75 | 0x12c | compute_user_data_10 |
| 76 | 0x130 | compute_user_data_11 |
| 77 | 0x134 | compute_user_data_12 |
| 78 | 0x138 | compute_user_data_13 |
| 79 | 0x13c | compute_user_data_14 |
| 80 | 0x140 | compute_user_data_15 |
| 81 | 0x144 | compute_user_data_16 |
| 82 | 0x148 | compute_user_data_17 |
| 83 | 0x14c | compute_user_data_18 |
| 84 | 0x150 | compute_user_data_19 |
| 85 | 0x154 | compute_user_data_20 |
| 86 | 0x158 | compute_user_data_21 |
| 87 | 0x15c | compute_user_data_22 |
| 88 | 0x160 | compute_user_data_23 |
| 89 | 0x164 | compute_user_data_24 |
| 90 | 0x168 | compute_user_data_25 |
| 91 | 0x16c | compute_user_data_26 |
| 92 | 0x170 | compute_user_data_27 |
| 93 | 0x174 | compute_user_data_28 |
| 94 | 0x178 | compute_user_data_29 |
| 95 | 0x17c | compute_user_data_30 |
| 96 | 0x180 | compute_user_data_31 |
| 97 | 0x184 | cp_compute_csinvoc_count_lo |
| 98 | 0x188 | cp_compute_csinvoc_count_hi |
| 99..109 | 0x18c..0x1b7 | reserved |
| 110 | 0x1b8 | compute_relaunch |
| 111 | 0x1bc | compute_wave_restore_addr_lo |
| 112 | 0x1c0 | compute_wave_restore_addr_hi |
| 113 | 0x1c4 | compute_relaunch2 |
| 114 | 0x1c8 | cp_pq_exe_status_lo |
| 115 | 0x1cc | cp_pq_exe_status_hi |
| 116 | 0x1d0 | cp_packet_id_lo |
| 117 | 0x1d4 | cp_packet_id_hi |
| 118 | 0x1d8 | cp_packet_exe_status_lo |
| 119 | 0x1dc | cp_packet_exe_status_hi |
| 120..123 | 0x1e0..0x1ef | reserved |
| 124 | 0x1f0 | ctx_save_base_addr_lo |
| 125 | 0x1f4 | ctx_save_base_addr_hi |
| 126..127 | 0x1f8..0x1ff | reserved |
| 128 | 0x200 | cp_mqd_base_addr_lo |
| 129 | 0x204 | cp_mqd_base_addr_hi |
| 130 | 0x208 | cp_hqd_active |
| 131 | 0x20c | cp_hqd_vmid |
| 132 | 0x210 | cp_hqd_persistent_state |
| 133 | 0x214 | cp_hqd_pipe_priority |
| 134 | 0x218 | cp_hqd_queue_priority |
| 135 | 0x21c | cp_hqd_quantum |
| 136 | 0x220 | cp_hqd_pq_base_lo |
| 137 | 0x224 | cp_hqd_pq_base_hi |
| 138 | 0x228 | cp_hqd_pq_rptr |
| 139 | 0x22c | cp_hqd_pq_rptr_report_addr_lo |
| 140 | 0x230 | cp_hqd_pq_rptr_report_addr_hi |
| 141 | 0x234 | cp_hqd_pq_wptr_poll_addr_lo |
| 142 | 0x238 | cp_hqd_pq_wptr_poll_addr_hi |
| 143 | 0x23c | cp_hqd_pq_doorbell_control |
| 144 | 0x240 | reserved_144 |
| 145 | 0x244 | cp_hqd_pq_control |
| 146 | 0x248 | cp_hqd_ib_base_addr_lo |
| 147 | 0x24c | cp_hqd_ib_base_addr_hi |
| 148 | 0x250 | cp_hqd_ib_rptr |
| 149 | 0x254 | cp_hqd_ib_control |
| 150 | 0x258 | cp_hqd_iq_timer |
| 151 | 0x25c | cp_hqd_iq_rptr |
| 152 | 0x260 | cp_hqd_dequeue_request |
| 153 | 0x264 | cp_hqd_dma_offload |
| 154 | 0x268 | cp_hqd_sema_cmd |
| 155 | 0x26c | cp_hqd_msg_type |
| 156 | 0x270 | cp_hqd_atomic0_preop_lo |
| 157 | 0x274 | cp_hqd_atomic0_preop_hi |
| 158 | 0x278 | cp_hqd_atomic1_preop_lo |
| 159 | 0x27c | cp_hqd_atomic1_preop_hi |
| 160 | 0x280 | cp_hqd_hq_status0 |
| 161 | 0x284 | cp_hqd_hq_control0 |
| 162 | 0x288 | cp_mqd_control |
| 163 | 0x28c | cp_hqd_hq_status1 |
| 164 | 0x290 | cp_hqd_hq_control1 |
| 165 | 0x294 | cp_hqd_eop_base_addr_lo |
| 166 | 0x298 | cp_hqd_eop_base_addr_hi |
| 167 | 0x29c | cp_hqd_eop_control |
| 168 | 0x2a0 | cp_hqd_eop_rptr |
| 169 | 0x2a4 | cp_hqd_eop_wptr |
| 170 | 0x2a8 | cp_hqd_eop_done_events |
| 171 | 0x2ac | cp_hqd_ctx_save_base_addr_lo |
| 172 | 0x2b0 | cp_hqd_ctx_save_base_addr_hi |
| 173 | 0x2b4 | cp_hqd_ctx_save_control |
| 174 | 0x2b8 | cp_hqd_cntl_stack_offset |
| 175 | 0x2bc | cp_hqd_cntl_stack_size |
| 176 | 0x2c0 | cp_hqd_wg_state_offset |
| 177 | 0x2c4 | cp_hqd_ctx_save_size |
| 178 | 0x2c8 | reserved_178 |
| 179 | 0x2cc | cp_hqd_error |
| 180 | 0x2d0 | cp_hqd_eop_wptr_mem |
| 181 | 0x2d4 | cp_hqd_aql_control |
| 182 | 0x2d8 | cp_hqd_pq_wptr_lo |
| 183 | 0x2dc | cp_hqd_pq_wptr_hi |
| 184 | 0x2e0 | cp_hqd_suspend_cntl_stack_offset |
| 185 | 0x2e4 | cp_hqd_suspend_cntl_stack_dw_cnt |
| 186 | 0x2e8 | cp_hqd_suspend_wg_state_offset |
| 187 | 0x2ec | cp_hqd_ddid_rptr |
| 188 | 0x2f0 | cp_hqd_ddid_wptr |
| 189 | 0x2f4 | cp_hqd_ddid_inflight_count |
| 190 | 0x2f8 | cp_hqd_ddid_delta_rpt_count |
| 191 | 0x2fc | cp_hqd_dequeue_status |
| 192 | 0x300 | cp_hqd_aql_control_1 |
| 193 | 0x304 | cp_hqd_aql_dispatch_id |
| 194 | 0x308 | cp_hqd_aql_dispatch_id_hi |
| 195 | 0x30c | cp_hqd_kd_base |
| 196 | 0x310 | cp_hqd_kd_base_hi |
| 197 | 0x314 | cp_hqd_kd_cntl |
| 198..224 | 0x318..0x383 | reserved |
| 225 | 0x384 | pm4_target_xcc_in_xcp |
| 226 | 0x388 | cp_mqd_stride_size |
| 227 | 0x38c | xcc_sync_counter |
| 228 | 0x390 | set_resources_header |
| 229 | 0x394 | set_resources_dw1 |
| 230 | 0x398 | set_resources_dw2 |
| 231 | 0x39c | set_resources_dw3 |
| 232 | 0x3a0 | set_resources_dw4 |
| 233 | 0x3a4 | set_resources_dw5 |
| 234 | 0x3a8 | set_resources_dw6 |
| 235 | 0x3ac | set_resources_dw7 |
| 236..255 | 0x3b0..0x3ff | reserved |
| 256 | 0x400 | control_buf_addr_lo |
| 257 | 0x404 | control_buf_addr_hi |
| 258 | 0x408 | control_buf_wptr_lo |
| 259 | 0x40c | control_buf_wptr_hi |
| 260 | 0x410 | control_buf_dptr_lo |
| 261 | 0x414 | control_buf_dptr_hi |
| 262 | 0x418 | draw_ring_addr_lo |
| 263 | 0x41c | draw_ring_addr_hi |
| 264 | 0x420 | control_buf_num_entries |
| 265..271 | 0x424..0x43f | reserved |
| 272 | 0x440 | dfwx_flags |
| 273 | 0x444 | dfwx_slot |
| 274 | 0x448 | dfwx_client_data_addr_lo |
| 275 | 0x44c | dfwx_client_data_addr_hi |
| 276 | 0x450 | dfwx_queue_connect_addr_lo |
| 277 | 0x454 | dfwx_queue_connect_addr_hi |
| 278..287 | 0x458..0x47f | reserved |
| 288 | 0x480 | cp_mqd_query_time_lo |
| 289 | 0x484 | cp_mqd_query_time_hi |
| 290 | 0x488 | cp_mqd_connect_start_time_lo |
| 291 | 0x48c | cp_mqd_connect_start_time_hi |
| 292 | 0x490 | cp_mqd_connect_end_time_lo |
| 293 | 0x494 | cp_mqd_connect_end_time_hi |
| 294 | 0x498 | cp_mqd_connect_end_wf_count |
| 295 | 0x49c | cp_mqd_connect_end_pq_rptr |
| 296 | 0x4a0 | cp_mqd_connect_end_pq_wptr |
| 297 | 0x4a4 | cp_mqd_connect_end_ib_rptr |
| 298 | 0x4a8 | cp_mqd_readindex_lo |
| 299 | 0x4ac | cp_mqd_readindex_hi |
| 300 | 0x4b0 | cp_mqd_save_start_time_lo |
| 301 | 0x4b4 | cp_mqd_save_start_time_hi |
| 302 | 0x4b8 | cp_mqd_save_end_time_lo |
| 303 | 0x4bc | cp_mqd_save_end_time_hi |
| 304 | 0x4c0 | cp_mqd_restore_start_time_lo |
| 305 | 0x4c4 | cp_mqd_restore_start_time_hi |
| 306 | 0x4c8 | cp_mqd_restore_end_time_lo |
| 307 | 0x4cc | cp_mqd_restore_end_time_hi |
| 308 | 0x4d0 | disable_queue |
| 309..383 | 0x4d4..0x5ff | reserved |
| 384 | 0x600 | iqtimer_pkt_header |
| 385 | 0x604 | iqtimer_pkt_dw0 |
| 386 | 0x608 | iqtimer_pkt_dw1 |
| 387 | 0x60c | iqtimer_pkt_dw2 |
| 388 | 0x610 | iqtimer_pkt_dw3 |
| 389 | 0x614 | iqtimer_pkt_dw4 |
| 390 | 0x618 | iqtimer_pkt_dw5 |
| 391 | 0x61c | iqtimer_pkt_dw6 |
| 392 | 0x620 | iqtimer_pkt_dw7 |
| 393 | 0x624 | iqtimer_pkt_dw8 |
| 394 | 0x628 | iqtimer_pkt_dw9 |
| 395 | 0x62c | iqtimer_pkt_dw10 |
| 396 | 0x630 | iqtimer_pkt_dw11 |
| 397 | 0x634 | iqtimer_pkt_dw12 |
| 398 | 0x638 | iqtimer_pkt_dw13 |
| 399 | 0x63c | iqtimer_pkt_dw14 |
| 400 | 0x640 | iqtimer_pkt_dw15 |
| 401 | 0x644 | iqtimer_pkt_dw16 |
| 402 | 0x648 | iqtimer_pkt_dw17 |
| 403 | 0x64c | iqtimer_pkt_dw18 |
| 404 | 0x650 | iqtimer_pkt_dw19 |
| 405 | 0x654 | iqtimer_pkt_dw20 |
| 406 | 0x658 | iqtimer_pkt_dw21 |
| 407 | 0x65c | iqtimer_pkt_dw22 |
| 408 | 0x660 | iqtimer_pkt_dw23 |
| 409 | 0x664 | iqtimer_pkt_dw24 |
| 410 | 0x668 | iqtimer_pkt_dw25 |
| 411 | 0x66c | iqtimer_pkt_dw26 |
| 412 | 0x670 | iqtimer_pkt_dw27 |
| 413 | 0x674 | iqtimer_pkt_dw28 |
| 414 | 0x678 | iqtimer_pkt_dw29 |
| 415 | 0x67c | iqtimer_pkt_dw30 |
| 416 | 0x680 | iqtimer_pkt_dw31 |
| 417..508 | 0x684..0x7f3 | reserved |
| 509 | 0x7f4 | coherent_aql_mtype |
| 510..1023 | 0x7f8..0xfff | reserved |

### `v12_1_mes_mqd` (1024 dwords, 4096 bytes)

| Dword | Byte offset | Field |
|---|---|---|
| 0 | 0x000 | header |
| 1 | 0x004 | compute_dispatch_initiator |
| 2 | 0x008 | compute_dim_x |
| 3 | 0x00c | compute_dim_y |
| 4 | 0x010 | compute_dim_z |
| 5 | 0x014 | compute_start_x |
| 6 | 0x018 | compute_start_y |
| 7 | 0x01c | compute_start_z |
| 8 | 0x020 | compute_num_thread_x |
| 9 | 0x024 | compute_num_thread_y |
| 10 | 0x028 | compute_num_thread_z |
| 11 | 0x02c | compute_pipelinestat_enable |
| 12 | 0x030 | compute_perfcount_enable |
| 13 | 0x034 | compute_pgm_lo |
| 14 | 0x038 | compute_pgm_hi |
| 15 | 0x03c | compute_dispatch_pkt_addr_lo |
| 16 | 0x040 | compute_dispatch_pkt_addr_hi |
| 17 | 0x044 | compute_dispatch_scratch_base_lo |
| 18 | 0x048 | compute_dispatch_scratch_base_hi |
| 19 | 0x04c | compute_pgm_rsrc1 |
| 20 | 0x050 | compute_pgm_rsrc2 |
| 21 | 0x054 | compute_vmid |
| 22 | 0x058 | compute_resource_limits |
| 23 | 0x05c | compute_tmpring_size |
| 24 | 0x060 | compute_restart_x |
| 25 | 0x064 | compute_restart_y |
| 26 | 0x068 | compute_restart_z |
| 27 | 0x06c | compute_thread_trace_enable |
| 28 | 0x070 | compute_misc_reserved |
| 29 | 0x074 | compute_dispatch_id |
| 30 | 0x078 | compute_threadgroup_id |
| 31 | 0x07c | compute_req_ctrl |
| 32 | 0x080 | compute_user_accum_0 |
| 33 | 0x084 | compute_user_accum_1 |
| 34 | 0x088 | compute_user_accum_2 |
| 35 | 0x08c | compute_user_accum_3 |
| 36 | 0x090 | compute_pgm_rsrc3 |
| 37 | 0x094 | compute_ddid_index |
| 38 | 0x098 | compute_shader_chksum |
| 39 | 0x09c | compute_dispatch_interleave |
| 40 | 0x0a0 | compute_current_logical_xcc_id |
| 41 | 0x0a4 | compute_restart_cg_tg_id |
| 42 | 0x0a8 | compute_tg_chunk_size |
| 43 | 0x0ac | compute_restore_tg_chunk_size |
| 44 | 0x0b0 | compute_start_total_lo |
| 45 | 0x0b4 | compute_start_total_hi |
| 46 | 0x0b8 | compute_prescaled_dim_x |
| 47 | 0x0bc | compute_prescaled_dim_y |
| 48 | 0x0c0 | compute_prescaled_dim_z |
| 49 | 0x0c4 | compute_static_thread_mgmt_se0 |
| 50 | 0x0c8 | compute_static_thread_mgmt_se1 |
| 51 | 0x0cc | compute_static_thread_mgmt_se2 |
| 52 | 0x0d0 | compute_static_thread_mgmt_se3 |
| 53 | 0x0d4 | compute_static_thread_mgmt_se4 |
| 54 | 0x0d8 | compute_static_thread_mgmt_se5 |
| 55 | 0x0dc | compute_static_thread_mgmt_se6 |
| 56 | 0x0e0 | compute_static_thread_mgmt_se7 |
| 57 | 0x0e4 | compute_static_thread_mgmt_se8 |
| 58..64 | 0x0e8..0x103 | reserved |
| 65 | 0x104 | compute_user_data_0 |
| 66 | 0x108 | compute_user_data_1 |
| 67 | 0x10c | compute_user_data_2 |
| 68 | 0x110 | compute_user_data_3 |
| 69 | 0x114 | compute_user_data_4 |
| 70 | 0x118 | compute_user_data_5 |
| 71 | 0x11c | compute_user_data_6 |
| 72 | 0x120 | compute_user_data_7 |
| 73 | 0x124 | compute_user_data_8 |
| 74 | 0x128 | compute_user_data_9 |
| 75 | 0x12c | compute_user_data_10 |
| 76 | 0x130 | compute_user_data_11 |
| 77 | 0x134 | compute_user_data_12 |
| 78 | 0x138 | compute_user_data_13 |
| 79 | 0x13c | compute_user_data_14 |
| 80 | 0x140 | compute_user_data_15 |
| 81 | 0x144 | compute_user_data_16 |
| 82 | 0x148 | compute_user_data_17 |
| 83 | 0x14c | compute_user_data_18 |
| 84 | 0x150 | compute_user_data_19 |
| 85 | 0x154 | compute_user_data_20 |
| 86 | 0x158 | compute_user_data_21 |
| 87 | 0x15c | compute_user_data_22 |
| 88 | 0x160 | compute_user_data_23 |
| 89 | 0x164 | compute_user_data_24 |
| 90 | 0x168 | compute_user_data_25 |
| 91 | 0x16c | compute_user_data_26 |
| 92 | 0x170 | compute_user_data_27 |
| 93 | 0x174 | compute_user_data_28 |
| 94 | 0x178 | compute_user_data_29 |
| 95 | 0x17c | compute_user_data_30 |
| 96 | 0x180 | compute_user_data_31 |
| 97..109 | 0x184..0x1b7 | reserved |
| 110 | 0x1b8 | compute_relaunch |
| 111 | 0x1bc | compute_wave_restore_addr_lo |
| 112 | 0x1c0 | compute_wave_restore_addr_hi |
| 113 | 0x1c4 | compute_relaunch2 |
| 114 | 0x1c8 | cp_pq_exe_status_lo |
| 115 | 0x1cc | cp_pq_exe_status_hi |
| 116 | 0x1d0 | cp_packet_id_lo |
| 117 | 0x1d4 | cp_packet_id_hi |
| 118 | 0x1d8 | cp_packet_exe_status_lo |
| 119 | 0x1dc | cp_packet_exe_status_hi |
| 120..123 | 0x1e0..0x1ef | reserved |
| 124 | 0x1f0 | ctx_save_base_addr_lo |
| 125 | 0x1f4 | ctx_save_base_addr_hi |
| 126..127 | 0x1f8..0x1ff | reserved |
| 128 | 0x200 | cp_mqd_base_addr_lo |
| 129 | 0x204 | cp_mqd_base_addr_hi |
| 130 | 0x208 | cp_hqd_active |
| 131 | 0x20c | cp_hqd_vmid |
| 132 | 0x210 | cp_hqd_persistent_state |
| 133 | 0x214 | cp_hqd_pipe_priority |
| 134 | 0x218 | cp_hqd_queue_priority |
| 135 | 0x21c | cp_hqd_quantum |
| 136 | 0x220 | cp_hqd_pq_base_lo |
| 137 | 0x224 | cp_hqd_pq_base_hi |
| 138 | 0x228 | cp_hqd_pq_rptr |
| 139 | 0x22c | cp_hqd_pq_rptr_report_addr_lo |
| 140 | 0x230 | cp_hqd_pq_rptr_report_addr_hi |
| 141 | 0x234 | cp_hqd_pq_wptr_poll_addr_lo |
| 142 | 0x238 | cp_hqd_pq_wptr_poll_addr_hi |
| 143 | 0x23c | cp_hqd_pq_doorbell_control |
| 144 | 0x240 | reserved_144 |
| 145 | 0x244 | cp_hqd_pq_control |
| 146 | 0x248 | cp_hqd_ib_base_addr_lo |
| 147 | 0x24c | cp_hqd_ib_base_addr_hi |
| 148 | 0x250 | cp_hqd_ib_rptr |
| 149 | 0x254 | cp_hqd_ib_control |
| 150 | 0x258 | cp_hqd_iq_timer |
| 151 | 0x25c | cp_hqd_iq_rptr |
| 152 | 0x260 | cp_hqd_dequeue_request |
| 153 | 0x264 | cp_hqd_dma_offload |
| 154 | 0x268 | cp_hqd_sema_cmd |
| 155 | 0x26c | cp_hqd_msg_type |
| 156 | 0x270 | cp_hqd_atomic0_preop_lo |
| 157 | 0x274 | cp_hqd_atomic0_preop_hi |
| 158 | 0x278 | cp_hqd_atomic1_preop_lo |
| 159 | 0x27c | cp_hqd_atomic1_preop_hi |
| 160 | 0x280 | cp_hqd_hq_status0 |
| 161 | 0x284 | cp_hqd_hq_control0 |
| 162 | 0x288 | cp_mqd_control |
| 163 | 0x28c | cp_hqd_hq_status1 |
| 164 | 0x290 | cp_hqd_hq_control1 |
| 165 | 0x294 | cp_hqd_eop_base_addr_lo |
| 166 | 0x298 | cp_hqd_eop_base_addr_hi |
| 167 | 0x29c | cp_hqd_eop_control |
| 168 | 0x2a0 | cp_hqd_eop_rptr |
| 169 | 0x2a4 | cp_hqd_eop_wptr |
| 170 | 0x2a8 | cp_hqd_eop_done_events |
| 171 | 0x2ac | cp_hqd_ctx_save_base_addr_lo |
| 172 | 0x2b0 | cp_hqd_ctx_save_base_addr_hi |
| 173 | 0x2b4 | cp_hqd_ctx_save_control |
| 174 | 0x2b8 | cp_hqd_cntl_stack_offset |
| 175 | 0x2bc | cp_hqd_cntl_stack_size |
| 176 | 0x2c0 | cp_hqd_wg_state_offset |
| 177 | 0x2c4 | cp_hqd_ctx_save_size |
| 178 | 0x2c8 | reserved_178 |
| 179 | 0x2cc | cp_hqd_error |
| 180 | 0x2d0 | cp_hqd_eop_wptr_mem |
| 181 | 0x2d4 | cp_hqd_aql_control |
| 182 | 0x2d8 | cp_hqd_pq_wptr_lo |
| 183 | 0x2dc | cp_hqd_pq_wptr_hi |
| 184 | 0x2e0 | cp_hqd_gfx_control |
| 185 | 0x2e4 | cp_hqd_suspend_cntl_stack_dw_cnt |
| 186 | 0x2e8 | cp_hqd_suspend_wg_state_offset |
| 187 | 0x2ec | cp_hqd_ddid_rptr |
| 188 | 0x2f0 | cp_hqd_ddid_wptr |
| 189 | 0x2f4 | cp_hqd_ddid_inflight_count |
| 190 | 0x2f8 | cp_hqd_ddid_delta_rpt_count |
| 191 | 0x2fc | cp_hqd_dequeue_status |
| 192 | 0x300 | cp_hqd_aql_control_1 |
| 193 | 0x304 | cp_hqd_aql_dispatch_id |
| 194 | 0x308 | cp_hqd_aql_dispatch_id_hi |
| 195 | 0x30c | cp_hqd_kd_base |
| 196 | 0x310 | cp_hqd_kd_base_hi |
| 197 | 0x314 | cp_hqd_kd_cntl |
| 198..224 | 0x318..0x383 | reserved |
| 225 | 0x384 | pm4_target_xcc_in_xcp |
| 226 | 0x388 | cp_mqd_stride_size |
| 227 | 0x38c | xcc_sync_counter |
| 228 | 0x390 | set_resources_header |
| 229 | 0x394 | set_resources_dw1 |
| 230 | 0x398 | set_resources_dw2 |
| 231 | 0x39c | set_resources_dw3 |
| 232 | 0x3a0 | set_resources_dw4 |
| 233 | 0x3a4 | set_resources_dw5 |
| 234 | 0x3a8 | set_resources_dw6 |
| 235 | 0x3ac | set_resources_dw7 |
| 236..255 | 0x3b0..0x3ff | reserved |
| 256 | 0x400 | control_buf_addr_lo |
| 257 | 0x404 | control_buf_addr_hi |
| 258 | 0x408 | control_buf_wptr_lo |
| 259 | 0x40c | control_buf_wptr_hi |
| 260 | 0x410 | control_buf_dptr_lo |
| 261 | 0x414 | control_buf_dptr_hi |
| 262 | 0x418 | draw_ring_addr_lo |
| 263 | 0x41c | draw_ring_addr_hi |
| 264 | 0x420 | control_buf_num_entries |
| 265..271 | 0x424..0x43f | reserved |
| 272 | 0x440 | dfwx_flags |
| 273 | 0x444 | dfwx_slot |
| 274 | 0x448 | dfwx_client_data_addr_lo |
| 275 | 0x44c | dfwx_client_data_addr_hi |
| 276 | 0x450 | dfwx_queue_connect_addr_lo |
| 277 | 0x454 | dfwx_queue_connect_addr_hi |
| 278..287 | 0x458..0x47f | reserved |
| 288 | 0x480 | cp_mqd_query_time_lo |
| 289 | 0x484 | cp_mqd_query_time_hi |
| 290 | 0x488 | cp_mqd_connect_start_time_lo |
| 291 | 0x48c | cp_mqd_connect_start_time_hi |
| 292 | 0x490 | cp_mqd_connect_end_time_lo |
| 293 | 0x494 | cp_mqd_connect_end_time_hi |
| 294 | 0x498 | cp_mqd_connect_end_wf_count |
| 295 | 0x49c | cp_mqd_connect_end_pq_rptr |
| 296 | 0x4a0 | cp_mqd_connect_end_pq_wptr |
| 297 | 0x4a4 | cp_mqd_connect_end_ib_rptr |
| 298 | 0x4a8 | cp_mqd_readindex_lo |
| 299 | 0x4ac | cp_mqd_readindex_hi |
| 300 | 0x4b0 | cp_mqd_save_start_time_lo |
| 301 | 0x4b4 | cp_mqd_save_start_time_hi |
| 302 | 0x4b8 | cp_mqd_save_end_time_lo |
| 303 | 0x4bc | cp_mqd_save_end_time_hi |
| 304 | 0x4c0 | cp_mqd_restore_start_time_lo |
| 305 | 0x4c4 | cp_mqd_restore_start_time_hi |
| 306 | 0x4c8 | cp_mqd_restore_end_time_lo |
| 307 | 0x4cc | cp_mqd_restore_end_time_hi |
| 308 | 0x4d0 | disable_queue |
| 309..317 | 0x4d4..0x4f7 | reserved |
| 318 | 0x4f8 | tg_counter_id |
| 319 | 0x4fc | cp_compute_csinvoc_count_lo |
| 320 | 0x500 | cp_compute_csinvoc_count_hi |
| 321..383 | 0x504..0x5ff | reserved |
| 384 | 0x600 | iqtimer_pkt_header |
| 385 | 0x604 | iqtimer_pkt_dw0 |
| 386 | 0x608 | iqtimer_pkt_dw1 |
| 387 | 0x60c | iqtimer_pkt_dw2 |
| 388 | 0x610 | iqtimer_pkt_dw3 |
| 389 | 0x614 | iqtimer_pkt_dw4 |
| 390 | 0x618 | iqtimer_pkt_dw5 |
| 391 | 0x61c | iqtimer_pkt_dw6 |
| 392 | 0x620 | iqtimer_pkt_dw7 |
| 393 | 0x624 | iqtimer_pkt_dw8 |
| 394 | 0x628 | iqtimer_pkt_dw9 |
| 395 | 0x62c | iqtimer_pkt_dw10 |
| 396 | 0x630 | iqtimer_pkt_dw11 |
| 397 | 0x634 | iqtimer_pkt_dw12 |
| 398 | 0x638 | iqtimer_pkt_dw13 |
| 399 | 0x63c | iqtimer_pkt_dw14 |
| 400 | 0x640 | iqtimer_pkt_dw15 |
| 401 | 0x644 | iqtimer_pkt_dw16 |
| 402 | 0x648 | iqtimer_pkt_dw17 |
| 403 | 0x64c | iqtimer_pkt_dw18 |
| 404 | 0x650 | iqtimer_pkt_dw19 |
| 405 | 0x654 | iqtimer_pkt_dw20 |
| 406 | 0x658 | iqtimer_pkt_dw21 |
| 407 | 0x65c | iqtimer_pkt_dw22 |
| 408 | 0x660 | iqtimer_pkt_dw23 |
| 409 | 0x664 | iqtimer_pkt_dw24 |
| 410 | 0x668 | iqtimer_pkt_dw25 |
| 411 | 0x66c | iqtimer_pkt_dw26 |
| 412 | 0x670 | iqtimer_pkt_dw27 |
| 413 | 0x674 | iqtimer_pkt_dw28 |
| 414 | 0x678 | iqtimer_pkt_dw29 |
| 415 | 0x67c | iqtimer_pkt_dw30 |
| 416 | 0x680 | iqtimer_pkt_dw31 |
| 417..1023 | 0x684..0xfff | reserved |

## 2. MES scheduler firmware API (version 12)

### Constants and enumerations

| Enumeration | Values |
|---|---|
| (anonymous) | API_FRAME_SIZE_IN_DWORDS = 64 |
| (anonymous) | API_NUMBER_OF_COMMAND_MAX = 32 |
| MES_API_TYPE | MES_API_TYPE_SCHEDULER = 1; MES_API_TYPE_MAX = 2 |
| MES_SCH_API_OPCODE | MES_SCH_API_SET_HW_RSRC = 0; MES_SCH_API_SET_SCHEDULING_CONFIG = 1; MES_SCH_API_ADD_QUEUE = 2; MES_SCH_API_REMOVE_QUEUE = 3; MES_SCH_API_PERFORM_YIELD = 4; MES_SCH_API_SET_GANG_PRIORITY_LEVEL = 5; MES_SCH_API_SUSPEND = 6; MES_SCH_API_RESUME = 7; MES_SCH_API_RESET = 8; MES_SCH_API_SET_LOG_BUFFER = 9; MES_SCH_API_CHANGE_GANG_PRORITY = 10; MES_SCH_API_QUERY_SCHEDULER_STATUS = 11; MES_SCH_API_SET_DEBUG_VMID = 13; MES_SCH_API_MISC = 14; MES_SCH_API_UPDATE_ROOT_PAGE_TABLE = 15; MES_SCH_API_AMD_LOG = 16; MES_SCH_API_SET_SE_MODE = 17; MES_SCH_API_SET_GANG_SUBMIT = 18; MES_SCH_API_SET_HW_RSRC_1 = 19; MES_SCH_API_INV_TLBS = 20; MES_SCH_API_MAX = 0xFF |
| MES_RRMT_MODE | MES_RRMT_MODE_LOCAL_XCD = 0; MES_RRMT_MODE_LOCAL_REMOTE_AID = 1; MES_RRMT_MODE_REMOTE_XCD = 2; MES_RRMT_MODE_REMOTE_MID = 3 |
| MES_AMD_PRIORITY_LEVEL | AMD_PRIORITY_LEVEL_LOW = 0; AMD_PRIORITY_LEVEL_NORMAL = 1; AMD_PRIORITY_LEVEL_MEDIUM = 2; AMD_PRIORITY_LEVEL_HIGH = 3; AMD_PRIORITY_LEVEL_REALTIME = 4; AMD_PRIORITY_NUM_LEVELS = 5 |
| MES_QUEUE_TYPE | MES_QUEUE_TYPE_GFX = 0; MES_QUEUE_TYPE_COMPUTE = 1; MES_QUEUE_TYPE_SDMA = 2; MES_QUEUE_TYPE_MAX = 3; MES_QUEUE_TYPE_SCHQ = MES_QUEUE_TYPE_MAX |
| (anonymous) | MES_SCH_ERROR_CODE_HEADER_SHIFT_12 = 8 |
| (anonymous) | MES_SCH_ERROR_CODE_MISC_OP_SHIFT_12 = 16 |
| (anonymous) | MES_ERROR_CATEGORY_SHIFT_12 = 24 |
| (anonymous) | MES_API_STATUS_ERROR_SHIFT_12 = 31 |
| MES_ERROR_CATEGORY_CODE_12 | MES_ERROR_API = 1; MES_ERROR_SCHEDULING = 2; MES_ERROR_UNKNOWN = 3 |
| (anonymous) | MAX_COMPUTE_PIPES = 8 |
| (anonymous) | MAX_GFX_PIPES = 2 |
| (anonymous) | MAX_SDMA_PIPES = 2 |
| (anonymous) | MAX_COMPUTE_HQD_PER_PIPE = 8 |
| (anonymous) | MAX_GFX_HQD_PER_PIPE = 8 |
| (anonymous) | MAX_SDMA_HQD_PER_PIPE = 10 |
| (anonymous) | MAX_SDMA_HQD_PER_PIPE_11_0 = 8 |
| (anonymous) | MAX_QUEUES_IN_A_GANG = 8 |
| VM_HUB_TYPE | VM_HUB_TYPE_GC = 0; VM_HUB_TYPE_MM = 1; VM_HUB_TYPE_MAX = 2 |
| (anonymous) | VMID_INVALID = 0xffff |
| (anonymous) | MAX_VMID_GCHUB = 16 |
| (anonymous) | MAX_VMID_MMHUB = 16 |
| SET_DEBUG_VMID_OPERATIONS | DEBUG_VMID_OP_PROGRAM = 0; DEBUG_VMID_OP_ALLOCATE = 1; DEBUG_VMID_OP_RELEASE = 2; DEBUG_VMID_OP_VM_SETUP = 3 |
| MES_MS_LOG_CONTEXT_STATE | MES_LOG_CONTEXT_STATE_IDLE = 0; MES_LOG_CONTEXT_STATE_RUNNING = 1; MES_LOG_CONTEXT_STATE_READY = 2; MES_LOG_CONTEXT_STATE_READY_STANDBY = 3; MES_LOG_CONTEXT_STATE_INVALID = 0xF |
| MES_MS_LOG_OPERATION | MES_LOG_OPERATION_CONTEXT_STATE_CHANGE = 0; MES_LOG_OPERATION_QUEUE_NEW_WORK = 1; MES_LOG_OPERATION_QUEUE_UNWAIT_SYNC_OBJECT = 2; MES_LOG_OPERATION_QUEUE_NO_MORE_WORK = 3; MES_LOG_OPERATION_QUEUE_WAIT_SYNC_OBJECT = 4; MES_LOG_OPERATION_QUEUE_INVALID = 0xF |
| MES_SWIP_TO_HWIP_DEF | MES_MAX_HWIP_SEGMENT = 8 |
| MES_API_QUERY_MES_OPCODE | MES_API_QUERY_MES__GET_CTX_ARRAY_SIZE = 0; MES_API_QUERY_MES__CHECK_HEALTHY = 1; MES_API_QUERY_MES__MAX = 2 |
| (anonymous) | QUERY_MES_MAX_SIZE_IN_DWORDS = 20 |
| MESAPI_MISC_OPCODE | MESAPI_MISC__WRITE_REG = 0; MESAPI_MISC__INV_GART = 1; MESAPI_MISC__QUERY_STATUS = 2; MESAPI_MISC__READ_REG = 3; MESAPI_MISC__WAIT_REG_MEM = 4; MESAPI_MISC__SET_SHADER_DEBUGGER = 5; MESAPI_MISC__NOTIFY_WORK_ON_UNMAPPED_QUEUE = 6; MESAPI_MISC__NOTIFY_TO_UNMAP_PROCESSES = 7; MESAPI_MISC__QUERY_HUNG_ENGINE_ID = 8; MESAPI_MISC__CHANGE_CONFIG = 9; MESAPI_MISC__LAUNCH_CLEANER_SHADER = 10; MESAPI_MISC__SETUP_MES_DBGEXT = 11; MESAPI_MISC__MAX = 12 |
| (anonymous) | MISC_DATA_MAX_SIZE_IN_DWORDS = 20 |
| WRM_OPERATION | WRM_OPERATION__WAIT_REG_MEM = 0; WRM_OPERATION__WR_WAIT_WR_REG = 1; WRM_OPERATION__MAX = 2 |
| MESAPI_MISC__CHANGE_CONFIG_OPTION | MESAPI_MISC__CHANGE_CONFIG_OPTION_LIMIT_SINGLE_PROCESS = 0; MESAPI_MISC__CHANGE_CONFIG_OPTION_ENABLE_HWS_LOGGING_BUFFER = 1; MESAPI_MISC__CHANGE_CONFIG_OPTION_CHANGE_TDR_CONFIG = 2; MESAPI_MISC__CHANGE_CONFIG_OPTION_MAX = 0x1F |
| MES_SE_MODE | MES_SE_MODE_INVALID = 0; MES_SE_MODE_SINGLE_SE = 1; MES_SE_MODE_DUAL_SE = 2; MES_SE_MODE_LOWER_POWER = 3 |

### Message layouts

Members are listed in declaration order with C layout rules (natural alignment, 64-bit members aligned to 8 bytes, bit fields
allocated from bit 0 upwards inside their 32-bit or 64-bit unit). The depth column shows nesting; a `union` row means that the
rows nested below it overlap. Every command union is padded to 64 dwords by its last member.

#### union `MES_API_HEADER`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | uint32_t | type | 4 bits |
| 1 | uint32_t | opcode | 8 bits |
| 1 | uint32_t | dwsize | 8 bits |
| 1 | uint32_t | reserved | 12 bits |
| 0 | uint32_t | u32All |  |

#### struct `MES_API_STATUS`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | api_completion_fence_addr |  |
| 0 | uint64_t | api_completion_fence_value |  |

#### struct `MES_LOG_CONTEXT_STATE_CHANGE`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | h_context |  |
| 0 | enum MES_MS_LOG_CONTEXT_STATE | new_context_state |  |

#### struct `MES_LOG_QUEUE_NEW_WORK`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | h_queue |  |
| 0 | uint64_t | reserved |  |

#### struct `MES_LOG_QUEUE_UNWAIT_SYNC_OBJECT`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | h_queue |  |
| 0 | uint64_t | h_sync_object |  |

#### struct `MES_LOG_QUEUE_NO_MORE_WORK`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | h_queue |  |
| 0 | uint64_t | reserved |  |

#### struct `MES_LOG_QUEUE_WAIT_SYNC_OBJECT`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | h_queue |  |
| 0 | uint64_t | h_sync_object |  |

#### struct `MES_LOG_ENTRY_HEADER`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint32_t | first_free_entry_index |  |
| 0 | uint32_t | wraparound_count |  |
| 0 | uint64_t | number_of_entries |  |
| 0 | uint64_t | reserved | array of 2 |

#### struct `MES_LOG_ENTRY_DATA`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | gpu_time_stamp |  |
| 0 | uint32_t | operation_type |  |
| 0 | uint32_t | reserved_operation_type_bits |  |
| 0 | union | (anonymous) | |
| 1 | struct MES_LOG_CONTEXT_STATE_CHANGE | context_state_change |  |
| 1 | struct MES_LOG_QUEUE_NEW_WORK | queue_new_work |  |
| 1 | struct MES_LOG_QUEUE_UNWAIT_SYNC_OBJECT | queue_unwait_sync_object |  |
| 1 | struct MES_LOG_QUEUE_NO_MORE_WORK | queue_no_more_work |  |
| 1 | struct MES_LOG_QUEUE_WAIT_SYNC_OBJECT | queue_wait_sync_object |  |
| 1 | uint64_t | all | array of 2 |

#### struct `MES_LOG_BUFFER`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct MES_LOG_ENTRY_HEADER | header |  |
| 0 | struct MES_LOG_ENTRY_DATA | entries | array of variable length |

#### union `MESAPI_SET_HW_RESOURCES`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | uint32_t | vmid_mask_mmhub |  |
| 1 | uint32_t | vmid_mask_gfxhub |  |
| 1 | uint32_t | gds_size |  |
| 1 | uint32_t | paging_vmid |  |
| 1 | uint32_t | compute_hqd_mask | array of MAX_COMPUTE_PIPES |
| 1 | uint32_t | gfx_hqd_mask | array of MAX_GFX_PIPES |
| 1 | uint32_t | sdma_hqd_mask | array of MAX_SDMA_PIPES |
| 1 | uint32_t | aggregated_doorbells | array of AMD_PRIORITY_NUM_LEVELS |
| 1 | uint64_t | g_sch_ctx_gpu_mc_ptr |  |
| 1 | uint64_t | query_status_fence_gpu_mc_ptr |  |
| 1 | uint32_t | gc_base | array of MES_MAX_HWIP_SEGMENT |
| 1 | uint32_t | mmhub_base | array of MES_MAX_HWIP_SEGMENT |
| 1 | uint32_t | osssys_base | array of MES_MAX_HWIP_SEGMENT |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | union | (anonymous) | |
| 2 | struct | (anonymous) | |
| 3 | uint32_t | disable_reset | 1 bits |
| 3 | uint32_t | use_different_vmid_compute | 1 bits |
| 3 | uint32_t | disable_mes_log | 1 bits |
| 3 | uint32_t | apply_mmhub_pgvm_invalidate_ack_loss_wa | 1 bits |
| 3 | uint32_t | apply_grbm_remote_register_dummy_read_wa | 1 bits |
| 3 | uint32_t | second_gfx_pipe_enabled | 1 bits |
| 3 | uint32_t | enable_level_process_quantum_check | 1 bits |
| 3 | uint32_t | legacy_sch_mode | 1 bits |
| 3 | uint32_t | disable_add_queue_wptr_mc_addr | 1 bits |
| 3 | uint32_t | enable_mes_event_int_logging | 1 bits |
| 3 | uint32_t | enable_reg_active_poll | 1 bits |
| 3 | uint32_t | use_disable_queue_in_legacy_uq_preemption | 1 bits |
| 3 | uint32_t | send_write_data | 1 bits |
| 3 | uint32_t | os_tdr_timeout_override | 1 bits |
| 3 | uint32_t | use_rs64mem_for_proc_gang_ctx | 1 bits |
| 3 | uint32_t | halt_on_misaligned_access | 1 bits |
| 3 | uint32_t | use_add_queue_unmap_flag_addr | 1 bits |
| 3 | uint32_t | enable_mes_sch_stb_log | 1 bits |
| 3 | uint32_t | limit_single_process | 1 bits |
| 3 | uint32_t | unmapped_doorbell_handling | 2 bits |
| 3 | uint32_t | enable_mes_fence_int | 1 bits |
| 3 | uint32_t | enable_lr_compute_wa | 2 bits |
| 3 | uint32_t | enable_compute_pipe_reset | 1 bits |
| 3 | uint32_t | reserved | 7 bits |
| 2 | uint32_t | uint32_all |  |
| 1 | uint32_t | oversubscription_timer |  |
| 1 | uint64_t | doorbell_info |  |
| 1 | uint64_t | event_intr_history_gpu_mc_ptr |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | os_tdr_timeout_in_sec |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI_SET_HW_RESOURCES_1`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint64_t | timestamp |  |
| 1 | union | (anonymous) | |
| 2 | struct | (anonymous) | |
| 3 | uint32_t | enable_mes_debug_ctx | 1 bits |
| 3 | uint32_t | mes_coop_mode | 1 bits |
| 3 | uint32_t | reserved | 30 bits |
| 2 | uint32_t | uint32_all |  |
| 1 | uint64_t | mes_debug_ctx_mc_addr |  |
| 1 | uint32_t | mes_debug_ctx_size |  |
| 1 | uint32_t | mes_kiq_unmap_timeout |  |
| 1 | uint64_t | coop_sch_shared_mc_addr |  |
| 1 | uint64_t | cleaner_shader_fence_mc_addr |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__ADD_QUEUE`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | uint32_t | process_id |  |
| 1 | uint64_t | page_table_base_addr |  |
| 1 | uint64_t | process_va_start |  |
| 1 | uint64_t | process_va_end |  |
| 1 | uint64_t | process_quantum |  |
| 1 | uint64_t | process_context_addr |  |
| 1 | uint64_t | gang_quantum |  |
| 1 | uint64_t | gang_context_addr |  |
| 1 | uint32_t | inprocess_gang_priority |  |
| 1 | enum MES_AMD_PRIORITY_LEVEL | gang_global_priority_level |  |
| 1 | uint32_t | doorbell_offset |  |
| 1 | uint64_t | mqd_addr |  |
| 1 | uint64_t | wptr_addr |  |
| 1 | uint64_t | h_context |  |
| 1 | uint64_t | h_queue |  |
| 1 | enum MES_QUEUE_TYPE | queue_type |  |
| 1 | uint32_t | gds_base |  |
| 1 | union | (anonymous) | |
| 2 | uint32_t | gds_size |  |
| 2 | uint32_t | kfd_queue_size |  |
| 1 | uint32_t | gws_base |  |
| 1 | uint32_t | gws_size |  |
| 1 | uint32_t | oa_mask |  |
| 1 | uint64_t | trap_handler_addr |  |
| 1 | uint32_t | vm_context_cntl |  |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | paging | 1 bits |
| 2 | uint32_t | debug_vmid | 4 bits |
| 2 | uint32_t | program_gds | 1 bits |
| 2 | uint32_t | is_gang_suspended | 1 bits |
| 2 | uint32_t | is_tmz_queue | 1 bits |
| 2 | uint32_t | map_kiq_utility_queue | 1 bits |
| 2 | uint32_t | is_kfd_process | 1 bits |
| 2 | uint32_t | trap_en | 1 bits |
| 2 | uint32_t | is_aql_queue | 1 bits |
| 2 | uint32_t | skip_process_ctx_clear | 1 bits |
| 2 | uint32_t | map_legacy_kq | 1 bits |
| 2 | uint32_t | exclusively_scheduled | 1 bits |
| 2 | uint32_t | is_long_running | 1 bits |
| 2 | uint32_t | is_dwm_queue | 1 bits |
| 2 | uint32_t | reserved | 15 bits |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint64_t | tma_addr |  |
| 1 | uint32_t | sch_id |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | process_context_array_index |  |
| 1 | uint32_t | gang_context_array_index |  |
| 1 | uint32_t | pipe_id |  |
| 1 | uint32_t | queue_id |  |
| 1 | uint32_t | alignment_mode_setting |  |
| 1 | uint32_t | full_sh_mem_config_data |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__REMOVE_QUEUE`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | uint32_t | doorbell_offset |  |
| 1 | uint64_t | gang_context_addr |  |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | reserved01 | 1 bits |
| 2 | uint32_t | unmap_kiq_utility_queue | 1 bits |
| 2 | uint32_t | preempt_legacy_gfx_queue | 1 bits |
| 2 | uint32_t | unmap_legacy_queue | 1 bits |
| 2 | uint32_t | remove_queue_after_reset | 1 bits |
| 2 | uint32_t | reserved | 27 bits |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint32_t | pipe_id |  |
| 1 | uint32_t | queue_id |  |
| 1 | uint64_t | tf_addr |  |
| 1 | uint32_t | tf_data |  |
| 1 | enum MES_QUEUE_TYPE | queue_type |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | gang_context_array_index |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__SET_SCHEDULING_CONFIG`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | uint64_t | grace_period_other_levels | array of AMD_PRIORITY_NUM_LEVELS |
| 1 | uint64_t | process_quantum_for_level | array of AMD_PRIORITY_NUM_LEVELS |
| 1 | uint64_t | process_grace_period_same_level | array of AMD_PRIORITY_NUM_LEVELS |
| 1 | uint32_t | normal_yield_percent |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint64_t | timestamp |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__PERFORM_YIELD`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | uint32_t | dummy |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint64_t | timestamp |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__CHANGE_GANG_PRIORITY_LEVEL`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | uint32_t | inprocess_gang_priority |  |
| 1 | enum MES_AMD_PRIORITY_LEVEL | gang_global_priority_level |  |
| 1 | uint64_t | gang_quantum |  |
| 1 | uint64_t | gang_context_addr |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint32_t | doorbell_offset |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | gang_context_array_index |  |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | queue_quantum_scale | 2 bits |
| 2 | uint32_t | queue_quantum_duration | 8 bits |
| 2 | uint32_t | apply_quantum_all_processes | 1 bits |
| 2 | uint32_t | reserved | 21 bits |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__SUSPEND`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | suspend_all_gangs | 1 bits |
| 2 | uint32_t | query_status | 1 bits |
| 2 | uint32_t | suspend_all_sdma_gangs | 1 bits |
| 2 | uint32_t | reserved | 29 bits |
| 1 | uint64_t | gang_context_addr |  |
| 1 | uint64_t | suspend_fence_addr |  |
| 1 | uint32_t | suspend_fence_value |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | union | (anonymous) | |
| 2 | uint32_t | return_value |  |
| 2 | uint32_t | sch_id |  |
| 1 | uint32_t | doorbell_offset |  |
| 1 | uint64_t | timestamp |  |
| 1 | enum MES_QUEUE_TYPE | legacy_uq_type |  |
| 1 | enum MES_AMD_PRIORITY_LEVEL | legacy_uq_priority_level |  |
| 1 | uint32_t | gang_context_array_index |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__RESUME`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | resume_all_gangs | 1 bits |
| 2 | uint32_t | reserved | 31 bits |
| 1 | uint64_t | gang_context_addr |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint32_t | doorbell_offset |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | gang_context_array_index |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__RESET`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | reset_queue_only | 1 bits |
| 2 | uint32_t | hang_detect_then_reset | 1 bits |
| 2 | uint32_t | hang_detect_only | 1 bits |
| 2 | uint32_t | reset_legacy_gfx | 1 bits |
| 2 | uint32_t | use_connected_queue_index | 1 bits |
| 2 | uint32_t | use_connected_queue_index_p1 | 1 bits |
| 2 | uint32_t | reserved | 26 bits |
| 1 | uint64_t | gang_context_addr |  |
| 1 | uint32_t | doorbell_offset |  |
| 1 | uint64_t | doorbell_offset_addr |  |
| 1 | enum MES_QUEUE_TYPE | queue_type |  |
| 1 | uint32_t | pipe_id_lp |  |
| 1 | uint32_t | queue_id_lp |  |
| 1 | uint32_t | vmid_id_lp |  |
| 1 | uint64_t | mqd_mc_addr_lp |  |
| 1 | uint32_t | doorbell_offset_lp |  |
| 1 | uint64_t | wptr_addr_lp |  |
| 1 | uint32_t | pipe_id_hp |  |
| 1 | uint32_t | queue_id_hp |  |
| 1 | uint32_t | vmid_id_hp |  |
| 1 | uint64_t | mqd_mc_addr_hp |  |
| 1 | uint32_t | doorbell_offset_hp |  |
| 1 | uint64_t | wptr_addr_hp |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint32_t | active_vmids |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | gang_context_array_index |  |
| 1 | uint32_t | connected_queue_index |  |
| 1 | uint32_t | connected_queue_index_p1 |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__SET_LOGGING_BUFFER`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | enum MES_QUEUE_TYPE | log_type |  |
| 1 | uint64_t | logging_buffer_addr |  |
| 1 | uint32_t | number_of_entries |  |
| 1 | uint32_t | interrupt_entry |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | vmid |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### struct `MES_API_QUERY_MES__CTX_ARRAY_SIZE`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | proc_ctx_array_size_addr |  |
| 0 | uint64_t | gang_ctx_array_size_addr |  |

#### struct `MES_API_QUERY_MES__HEALTHY_CHECK`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | healthy_addr |  |

#### union `MESAPI__QUERY_MES_STATUS`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | enum MES_API_QUERY_MES_OPCODE | subopcode |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint64_t | timestamp |  |
| 1 | union | (anonymous) | |
| 2 | struct MES_API_QUERY_MES__CTX_ARRAY_SIZE | ctx_array_size |  |
| 2 | struct MES_API_QUERY_MES__HEALTHY_CHECK | healthy_check |  |
| 2 | uint32_t | data | array of QUERY_MES_MAX_SIZE_IN_DWORDS |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__SET_DEBUG_VMID`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | union | (anonymous) | |
| 2 | struct | (anonymous) | |
| 3 | uint32_t | use_gds | 1 bits |
| 3 | uint32_t | operation | 2 bits |
| 3 | uint32_t | reserved | 29 bits |
| 2 | | flags | |
| 2 | uint32_t | u32All |  |
| 1 | uint32_t | reserved |  |
| 1 | uint32_t | debug_vmid |  |
| 1 | uint64_t | process_context_addr |  |
| 1 | uint64_t | page_table_base_addr |  |
| 1 | uint64_t | process_va_start |  |
| 1 | uint64_t | process_va_end |  |
| 1 | uint32_t | gds_base |  |
| 1 | uint32_t | gds_size |  |
| 1 | uint32_t | gws_base |  |
| 1 | uint32_t | gws_size |  |
| 1 | uint32_t | oa_mask |  |
| 1 | uint64_t | output_addr |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | process_vm_cntl |  |
| 1 | enum MES_QUEUE_TYPE | queue_type |  |
| 1 | uint32_t | process_context_array_index |  |
| 1 | uint32_t | alignment_mode_setting |  |
| 1 | uint32_t | full_sh_mem_config_data |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### struct `RRMT_OPTION`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | union | (anonymous) | |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | mode | 4 bits |
| 2 | uint32_t | mid_die_id | 4 bits |
| 2 | uint32_t | xcd_die_id | 4 bits |
| 1 | uint32_t | all |  |

#### struct `WRITE_REG`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint32_t | reg_offset |  |
| 0 | uint32_t | reg_value |  |
| 0 | struct RRMT_OPTION | rrmt_opt |  |

#### struct `READ_REG`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint32_t | reg_offset |  |
| 0 | uint64_t | buffer_addr |  |
| 0 | union | (anonymous) | |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | read64Bits | 1 bits |
| 2 | uint32_t | reserved | 31 bits |
| 1 | | bits | |
| 1 | uint32_t | all |  |
| 0 | | option | |
| 0 | struct RRMT_OPTION | rrmt_opt |  |

#### struct `INV_GART`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | inv_range_va_start |  |
| 0 | uint64_t | inv_range_size |  |

#### struct `QUERY_STATUS`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint32_t | context_id |  |

#### struct `WAIT_REG_MEM`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | enum WRM_OPERATION | op |  |
| 0 | uint32_t | reference |  |
| 0 | uint32_t | mask |  |
| 0 | uint32_t | reg_offset1 |  |
| 0 | uint32_t | reg_offset2 |  |
| 0 | struct RRMT_OPTION | rrmt_opt1 |  |
| 0 | struct RRMT_OPTION | rrmt_opt2 |  |

#### struct `SET_SHADER_DEBUGGER`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | process_context_addr |  |
| 0 | union | (anonymous) | |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | single_memop | 1 bits |
| 2 | uint32_t | single_alu_op | 1 bits |
| 2 | uint32_t | lds_oor_reporting | 1 bits |
| 2 | uint32_t | reserved | 29 bits |
| 1 | uint32_t | u32all |  |
| 0 | | flags | |
| 0 | uint32_t | spi_gdbg_per_vmid_cntl |  |
| 0 | uint32_t | tcp_watch_cntl | array of 4 |
| 0 | uint32_t | trap_en |  |

#### struct `SET_GANG_SUBMIT`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | gang_context_addr |  |
| 0 | uint64_t | slave_gang_context_addr |  |
| 0 | uint32_t | gang_context_array_index |  |
| 0 | uint32_t | slave_gang_context_array_index |  |

#### struct `CHANGE_CONFIG`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | enum MESAPI_MISC__CHANGE_CONFIG_OPTION | opcode |  |
| 0 | union | (anonymous) | |
| 1 | struct | (anonymous) | |
| 2 | uint32_t | limit_single_process | 1 bits |
| 2 | uint32_t | enable_hws_logging_buffer | 1 bits |
| 2 | uint32_t | reserved | 30 bits |
| 1 | | bits | |
| 1 | uint32_t | all |  |
| 0 | | option | |
| 0 | struct | (anonymous) | |
| 1 | uint32_t | tdr_level |  |
| 1 | uint32_t | tdr_delay |  |
| 0 | | tdr_config | |

#### struct `MES_DBGEXT_INIT_DATA`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint64_t | dbg_ext_mc_addr |  |
| 0 | union | (anonymous) | |
| 1 | struct | (anonymous) | |
| 2 | uint64_t | trigger_interrupt_per_new_msg | 1 bits |
| 2 | uint64_t | reserved | 63 bits |
| 1 | uint64_t | u64_all |  |

#### union `MESAPI__MISC`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | enum MESAPI_MISC_OPCODE | opcode |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | union | (anonymous) | |
| 2 | struct WRITE_REG | write_reg |  |
| 2 | struct INV_GART | inv_gart |  |
| 2 | struct QUERY_STATUS | query_status |  |
| 2 | struct READ_REG | read_reg |  |
| 2 | struct WAIT_REG_MEM | wait_reg_mem |  |
| 2 | struct SET_SHADER_DEBUGGER | set_shader_debugger |  |
| 2 | enum MES_AMD_PRIORITY_LEVEL | queue_sch_level |  |
| 2 | struct CHANGE_CONFIG | change_config |  |
| 2 | struct MES_DBGEXT_INIT_DATA | dbgext_init_data |  |
| 2 | uint32_t | data | array of MISC_DATA_MAX_SIZE_IN_DWORDS |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | doorbell_offset |  |
| 1 | uint32_t | os_fence |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__UPDATE_ROOT_PAGE_TABLE`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | uint64_t | page_table_base_addr |  |
| 1 | uint64_t | process_context_addr |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint64_t | timestamp |  |
| 1 | uint32_t | process_context_array_index |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI_AMD_LOG`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | uint64_t | p_buffer_memory |  |
| 1 | uint64_t | p_buffer_size_used |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | uint64_t | timestamp |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__SET_SE_MODE`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | enum MES_SE_MODE | new_se_mode |  |
| 1 | uint64_t | cpg_ctxt_sync_fence_addr |  |
| 1 | uint32_t | cpg_ctxt_sync_fence_value |  |
| 1 | union | (anonymous) | |
| 2 | struct | (anonymous) | |
| 3 | uint32_t | log_seq_time | 1 bits |
| 3 | uint32_t | reserved | 31 bits |
| 2 | uint32_t | uint32_all |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### union `MESAPI__SET_GANG_SUBMIT`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | struct SET_GANG_SUBMIT | set_gang_submit |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

#### struct `INV_TLBS`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | uint8_t | inv_sel |  |
| 0 | uint8_t | flush_type |  |
| 0 | uint16_t | inv_sel_id |  |
| 0 | uint32_t | hub_id |  |
| 0 | uint64_t | inv_range_va_start |  |
| 0 | uint64_t | inv_range_size |  |
| 0 | uint64_t | reserved |  |

#### union `MESAPI__INV_TLBS`

| Depth | Type | Member | Bits / count |
|---|---|---|---|
| 0 | struct | (anonymous) | |
| 1 | union MES_API_HEADER | header |  |
| 1 | struct MES_API_STATUS | api_status |  |
| 1 | struct INV_TLBS | invalidate_tlbs |  |
| 0 | uint32_t | max_dwords_in_api | array of API_FRAME_SIZE_IN_DWORDS |

## 3. SDMA packets

### Opcodes and sub-opcodes

| Name | Value |
|---|---|
| SDMA_OP_NOP | 0 |
| SDMA_OP_COPY | 1 |
| SDMA_OP_WRITE | 2 |
| SDMA_OP_INDIRECT | 4 |
| SDMA_OP_FENCE | 5 |
| SDMA_OP_TRAP | 6 |
| SDMA_OP_SEM | 7 |
| SDMA_OP_POLL_REGMEM | 8 |
| SDMA_OP_COND_EXE | 9 |
| SDMA_OP_ATOMIC | 10 |
| SDMA_OP_CONST_FILL | 11 |
| SDMA_OP_PTEPDE | 12 |
| SDMA_OP_TIMESTAMP | 13 |
| SDMA_OP_SRBM_WRITE | 14 |
| SDMA_OP_PRE_EXE | 15 |
| SDMA_OP_GPUVM_INV | 16 |
| SDMA_OP_GCR_REQ | 17 |
| SDMA_OP_DUMMY_TRAP | 32 |
| SDMA_SUBOP_TIMESTAMP_SET | 0 |
| SDMA_SUBOP_TIMESTAMP_GET | 1 |
| SDMA_SUBOP_TIMESTAMP_GET_GLOBAL | 2 |
| SDMA_SUBOP_COPY_LINEAR | 0 |
| SDMA_SUBOP_COPY_LINEAR_SUB_WIND | 4 |
| SDMA_SUBOP_COPY_TILED | 1 |
| SDMA_SUBOP_COPY_TILED_SUB_WIND | 5 |
| SDMA_SUBOP_COPY_T2T_SUB_WIND | 6 |
| SDMA_SUBOP_COPY_SOA | 3 |
| SDMA_SUBOP_COPY_DIRTY_PAGE | 7 |
| SDMA_SUBOP_COPY_LINEAR_PHY | 8 |
| SDMA_SUBOP_COPY_LINEAR_SUB_WIND_LARGE | 36 |
| SDMA_SUBOP_COPY_LINEAR_BC | 16 |
| SDMA_SUBOP_COPY_TILED_BC | 17 |
| SDMA_SUBOP_COPY_LINEAR_SUB_WIND_BC | 20 |
| SDMA_SUBOP_COPY_TILED_SUB_WIND_BC | 21 |
| SDMA_SUBOP_COPY_T2T_SUB_WIND_BC | 22 |
| SDMA_SUBOP_WRITE_LINEAR | 0 |
| SDMA_SUBOP_WRITE_TILED | 1 |
| SDMA_SUBOP_WRITE_TILED_BC | 17 |
| SDMA_SUBOP_PTEPDE_GEN | 0 |
| SDMA_SUBOP_PTEPDE_COPY | 1 |
| SDMA_SUBOP_PTEPDE_RMW | 2 |
| SDMA_SUBOP_PTEPDE_COPY_BACKWARDS | 3 |
| SDMA_SUBOP_MEM_INCR | 1 |
| SDMA_SUBOP_DATA_FILL_MULTI | 1 |
| SDMA_SUBOP_POLL_REG_WRITE_MEM | 1 |
| SDMA_SUBOP_POLL_DBIT_WRITE_MEM | 2 |
| SDMA_SUBOP_POLL_MEM_VERIFY | 3 |
| SDMA_SUBOP_VM_INVALIDATION | 4 |
| SDMA_OP_AQL_COPY | 0 |
| SDMA_OP_AQL_BARRIER_OR | 0 |

### Packet fields

Dword 0 is the header. A field occupies `mask << shift` of the given dword. Dwords without a field in the table carry a full
32-bit value named by the row (address halves, data, counts). Packets are grouped by the first word of their name; the
Word column gives the packet variant and the word inside it (for example `LINEAR_HEADER` under `COPY` is the header of the
linear copy). Groups whose title starts with `AQL` are the HSA AQL-format packets (`SDMA_AQL_PKT_*`), which an AQL-mode queue
reads in 64-byte slots; they are kept apart from the SDMA packets of the same name. Checked by script against every
`_offset`/`_mask`/`_shift` triple of `sdma_v6_0_0_pkt_open.h`.

#### COPY

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | LINEAR_HEADER | op |
| 0 | 15:8 | LINEAR_HEADER | sub_op |
| 0 | 16 | LINEAR_HEADER | encrypt |
| 0 | 18 | LINEAR_HEADER | tmz |
| 0 | 19 | LINEAR_HEADER | cpv |
| 0 | 25 | LINEAR_HEADER | backwards |
| 0 | 27 | LINEAR_HEADER | broadcast |
| 1 | 29:0 | LINEAR_COUNT | count |
| 2 | 17:16 | LINEAR_PARAMETER | dst_sw |
| 2 | 20:18 | LINEAR_PARAMETER | dst_cache_policy |
| 2 | 25:24 | LINEAR_PARAMETER | src_sw |
| 2 | 28:26 | LINEAR_PARAMETER | src_cache_policy |
| 3 | 31:0 | LINEAR_SRC_ADDR_LO | src_addr_31_0 |
| 4 | 31:0 | LINEAR_SRC_ADDR_HI | src_addr_63_32 |
| 5 | 31:0 | LINEAR_DST_ADDR_LO | dst_addr_31_0 |
| 6 | 31:0 | LINEAR_DST_ADDR_HI | dst_addr_63_32 |
| 0 | 7:0 | LINEAR_BC_HEADER | op |
| 0 | 15:8 | LINEAR_BC_HEADER | sub_op |
| 1 | 21:0 | LINEAR_BC_COUNT | count |
| 2 | 17:16 | LINEAR_BC_PARAMETER | dst_sw |
| 2 | 19 | LINEAR_BC_PARAMETER | dst_ha |
| 2 | 25:24 | LINEAR_BC_PARAMETER | src_sw |
| 2 | 27 | LINEAR_BC_PARAMETER | src_ha |
| 3 | 31:0 | LINEAR_BC_SRC_ADDR_LO | src_addr_31_0 |
| 4 | 31:0 | LINEAR_BC_SRC_ADDR_HI | src_addr_63_32 |
| 5 | 31:0 | LINEAR_BC_DST_ADDR_LO | dst_addr_31_0 |
| 6 | 31:0 | LINEAR_BC_DST_ADDR_HI | dst_addr_63_32 |
| 0 | 7:0 | DIRTY_PAGE_HEADER | op |
| 0 | 15:8 | DIRTY_PAGE_HEADER | sub_op |
| 0 | 18 | DIRTY_PAGE_HEADER | tmz |
| 0 | 19 | DIRTY_PAGE_HEADER | cpv |
| 0 | 31 | DIRTY_PAGE_HEADER | all |
| 1 | 21:0 | DIRTY_PAGE_COUNT | count |
| 2 | 5:3 | DIRTY_PAGE_PARAMETER | dst_mtype |
| 2 | 7:6 | DIRTY_PAGE_PARAMETER | dst_l2_policy |
| 2 | 8 | DIRTY_PAGE_PARAMETER | dst_llc |
| 2 | 13:11 | DIRTY_PAGE_PARAMETER | src_mtype |
| 2 | 15:14 | DIRTY_PAGE_PARAMETER | src_l2_policy |
| 2 | 16 | DIRTY_PAGE_PARAMETER | src_llc |
| 2 | 18:17 | DIRTY_PAGE_PARAMETER | dst_sw |
| 2 | 19 | DIRTY_PAGE_PARAMETER | dst_gcc |
| 2 | 20 | DIRTY_PAGE_PARAMETER | dst_sys |
| 2 | 22 | DIRTY_PAGE_PARAMETER | dst_snoop |
| 2 | 23 | DIRTY_PAGE_PARAMETER | dst_gpa |
| 2 | 25:24 | DIRTY_PAGE_PARAMETER | src_sw |
| 2 | 28 | DIRTY_PAGE_PARAMETER | src_sys |
| 2 | 30 | DIRTY_PAGE_PARAMETER | src_snoop |
| 2 | 31 | DIRTY_PAGE_PARAMETER | src_gpa |
| 3 | 31:0 | DIRTY_PAGE_SRC_ADDR_LO | src_addr_31_0 |
| 4 | 31:0 | DIRTY_PAGE_SRC_ADDR_HI | src_addr_63_32 |
| 5 | 31:0 | DIRTY_PAGE_DST_ADDR_LO | dst_addr_31_0 |
| 6 | 31:0 | DIRTY_PAGE_DST_ADDR_HI | dst_addr_63_32 |
| 0 | 7:0 | PHYSICAL_LINEAR_HEADER | op |
| 0 | 15:8 | PHYSICAL_LINEAR_HEADER | sub_op |
| 0 | 18 | PHYSICAL_LINEAR_HEADER | tmz |
| 0 | 19 | PHYSICAL_LINEAR_HEADER | cpv |
| 1 | 21:0 | PHYSICAL_LINEAR_COUNT | count |
| 1 | 31:24 | PHYSICAL_LINEAR_COUNT | addr_pair_num |
| 2 | 5:3 | PHYSICAL_LINEAR_PARAMETER | dst_mtype |
| 2 | 7:6 | PHYSICAL_LINEAR_PARAMETER | dst_l2_policy |
| 2 | 8 | PHYSICAL_LINEAR_PARAMETER | dst_llc |
| 2 | 13:11 | PHYSICAL_LINEAR_PARAMETER | src_mtype |
| 2 | 15:14 | PHYSICAL_LINEAR_PARAMETER | src_l2_policy |
| 2 | 16 | PHYSICAL_LINEAR_PARAMETER | src_llc |
| 2 | 18:17 | PHYSICAL_LINEAR_PARAMETER | dst_sw |
| 2 | 19 | PHYSICAL_LINEAR_PARAMETER | dst_gcc |
| 2 | 20 | PHYSICAL_LINEAR_PARAMETER | dst_sys |
| 2 | 21 | PHYSICAL_LINEAR_PARAMETER | dst_log |
| 2 | 22 | PHYSICAL_LINEAR_PARAMETER | dst_snoop |
| 2 | 23 | PHYSICAL_LINEAR_PARAMETER | dst_gpa |
| 2 | 25:24 | PHYSICAL_LINEAR_PARAMETER | src_sw |
| 2 | 27 | PHYSICAL_LINEAR_PARAMETER | src_gcc |
| 2 | 28 | PHYSICAL_LINEAR_PARAMETER | src_sys |
| 2 | 30 | PHYSICAL_LINEAR_PARAMETER | src_snoop |
| 2 | 31 | PHYSICAL_LINEAR_PARAMETER | src_gpa |
| 3 | 31:0 | PHYSICAL_LINEAR_SRC_ADDR_LO | src_addr_31_0 |
| 4 | 31:0 | PHYSICAL_LINEAR_SRC_ADDR_HI | src_addr_63_32 |
| 5 | 31:0 | PHYSICAL_LINEAR_DST_ADDR_LO | dst_addr_31_0 |
| 6 | 31:0 | PHYSICAL_LINEAR_DST_ADDR_HI | dst_addr_63_32 |
| 0 | 7:0 | BROADCAST_LINEAR_HEADER | op |
| 0 | 15:8 | BROADCAST_LINEAR_HEADER | sub_op |
| 0 | 16 | BROADCAST_LINEAR_HEADER | encrypt |
| 0 | 18 | BROADCAST_LINEAR_HEADER | tmz |
| 0 | 19 | BROADCAST_LINEAR_HEADER | cpv |
| 0 | 27 | BROADCAST_LINEAR_HEADER | broadcast |
| 1 | 29:0 | BROADCAST_LINEAR_COUNT | count |
| 2 | 9:8 | BROADCAST_LINEAR_PARAMETER | dst2_sw |
| 2 | 12:10 | BROADCAST_LINEAR_PARAMETER | dst2_cache_policy |
| 2 | 17:16 | BROADCAST_LINEAR_PARAMETER | dst1_sw |
| 2 | 20:18 | BROADCAST_LINEAR_PARAMETER | dst1_cache_policy |
| 2 | 25:24 | BROADCAST_LINEAR_PARAMETER | src_sw |
| 2 | 28:26 | BROADCAST_LINEAR_PARAMETER | src_cache_policy |
| 3 | 31:0 | BROADCAST_LINEAR_SRC_ADDR_LO | src_addr_31_0 |
| 4 | 31:0 | BROADCAST_LINEAR_SRC_ADDR_HI | src_addr_63_32 |
| 5 | 31:0 | BROADCAST_LINEAR_DST1_ADDR_LO | dst1_addr_31_0 |
| 6 | 31:0 | BROADCAST_LINEAR_DST1_ADDR_HI | dst1_addr_63_32 |
| 7 | 31:0 | BROADCAST_LINEAR_DST2_ADDR_LO | dst2_addr_31_0 |
| 8 | 31:0 | BROADCAST_LINEAR_DST2_ADDR_HI | dst2_addr_63_32 |
| 0 | 7:0 | LINEAR_SUBWIN_HEADER | op |
| 0 | 15:8 | LINEAR_SUBWIN_HEADER | sub_op |
| 0 | 18 | LINEAR_SUBWIN_HEADER | tmz |
| 0 | 19 | LINEAR_SUBWIN_HEADER | cpv |
| 0 | 31:29 | LINEAR_SUBWIN_HEADER | elementsize |
| 1 | 31:0 | LINEAR_SUBWIN_SRC_ADDR_LO | src_addr_31_0 |
| 2 | 31:0 | LINEAR_SUBWIN_SRC_ADDR_HI | src_addr_63_32 |
| 3 | 13:0 | LINEAR_SUBWIN_DW_3 | src_x |
| 3 | 29:16 | LINEAR_SUBWIN_DW_3 | src_y |
| 4 | 12:0 | LINEAR_SUBWIN_DW_4 | src_z |
| 4 | 31:13 | LINEAR_SUBWIN_DW_4 | src_pitch |
| 5 | 27:0 | LINEAR_SUBWIN_DW_5 | src_slice_pitch |
| 6 | 31:0 | LINEAR_SUBWIN_DST_ADDR_LO | dst_addr_31_0 |
| 7 | 31:0 | LINEAR_SUBWIN_DST_ADDR_HI | dst_addr_63_32 |
| 8 | 13:0 | LINEAR_SUBWIN_DW_8 | dst_x |
| 8 | 29:16 | LINEAR_SUBWIN_DW_8 | dst_y |
| 9 | 12:0 | LINEAR_SUBWIN_DW_9 | dst_z |
| 9 | 31:13 | LINEAR_SUBWIN_DW_9 | dst_pitch |
| 10 | 27:0 | LINEAR_SUBWIN_DW_10 | dst_slice_pitch |
| 11 | 13:0 | LINEAR_SUBWIN_DW_11 | rect_x |
| 11 | 29:16 | LINEAR_SUBWIN_DW_11 | rect_y |
| 12 | 12:0 | LINEAR_SUBWIN_DW_12 | rect_z |
| 12 | 17:16 | LINEAR_SUBWIN_DW_12 | dst_sw |
| 12 | 20:18 | LINEAR_SUBWIN_DW_12 | dst_cache_policy |
| 12 | 25:24 | LINEAR_SUBWIN_DW_12 | src_sw |
| 12 | 28:26 | LINEAR_SUBWIN_DW_12 | src_cache_policy |
| 0 | 7:0 | LINEAR_SUBWIN_LARGE_HEADER | op |
| 0 | 15:8 | LINEAR_SUBWIN_LARGE_HEADER | sub_op |
| 0 | 18 | LINEAR_SUBWIN_LARGE_HEADER | tmz |
| 0 | 19 | LINEAR_SUBWIN_LARGE_HEADER | cpv |
| 1 | 31:0 | LINEAR_SUBWIN_LARGE_SRC_ADDR_LO | src_addr_31_0 |
| 2 | 31:0 | LINEAR_SUBWIN_LARGE_SRC_ADDR_HI | src_addr_63_32 |
| 3 | 31:0 | LINEAR_SUBWIN_LARGE_DW_3 | src_x |
| 4 | 31:0 | LINEAR_SUBWIN_LARGE_DW_4 | src_y |
| 5 | 31:0 | LINEAR_SUBWIN_LARGE_DW_5 | src_z |
| 6 | 31:0 | LINEAR_SUBWIN_LARGE_DW_6 | src_pitch |
| 7 | 31:0 | LINEAR_SUBWIN_LARGE_DW_7 | src_slice_pitch_31_0 |
| 8 | 15:0 | LINEAR_SUBWIN_LARGE_DW_8 | src_slice_pitch_47_32 |
| 9 | 31:0 | LINEAR_SUBWIN_LARGE_DST_ADDR_LO | dst_addr_31_0 |
| 10 | 31:0 | LINEAR_SUBWIN_LARGE_DST_ADDR_HI | dst_addr_63_32 |
| 11 | 31:0 | LINEAR_SUBWIN_LARGE_DW_11 | dst_x |
| 12 | 31:0 | LINEAR_SUBWIN_LARGE_DW_12 | dst_y |
| 13 | 31:0 | LINEAR_SUBWIN_LARGE_DW_13 | dst_z |
| 14 | 31:0 | LINEAR_SUBWIN_LARGE_DW_14 | dst_pitch |
| 15 | 31:0 | LINEAR_SUBWIN_LARGE_DW_15 | dst_slice_pitch_31_0 |
| 16 | 15:0 | LINEAR_SUBWIN_LARGE_DW_16 | dst_slice_pitch_47_32 |
| 16 | 17:16 | LINEAR_SUBWIN_LARGE_DW_16 | dst_sw |
| 16 | 20:18 | LINEAR_SUBWIN_LARGE_DW_16 | dst_policy |
| 16 | 25:24 | LINEAR_SUBWIN_LARGE_DW_16 | src_sw |
| 16 | 28:26 | LINEAR_SUBWIN_LARGE_DW_16 | src_policy |
| 17 | 31:0 | LINEAR_SUBWIN_LARGE_DW_17 | rect_x |
| 18 | 31:0 | LINEAR_SUBWIN_LARGE_DW_18 | rect_y |
| 19 | 31:0 | LINEAR_SUBWIN_LARGE_DW_19 | rect_z |
| 0 | 7:0 | LINEAR_SUBWIN_BC_HEADER | op |
| 0 | 15:8 | LINEAR_SUBWIN_BC_HEADER | sub_op |
| 0 | 31:29 | LINEAR_SUBWIN_BC_HEADER | elementsize |
| 1 | 31:0 | LINEAR_SUBWIN_BC_SRC_ADDR_LO | src_addr_31_0 |
| 2 | 31:0 | LINEAR_SUBWIN_BC_SRC_ADDR_HI | src_addr_63_32 |
| 3 | 13:0 | LINEAR_SUBWIN_BC_DW_3 | src_x |
| 3 | 29:16 | LINEAR_SUBWIN_BC_DW_3 | src_y |
| 4 | 10:0 | LINEAR_SUBWIN_BC_DW_4 | src_z |
| 4 | 26:13 | LINEAR_SUBWIN_BC_DW_4 | src_pitch |
| 5 | 27:0 | LINEAR_SUBWIN_BC_DW_5 | src_slice_pitch |
| 6 | 31:0 | LINEAR_SUBWIN_BC_DST_ADDR_LO | dst_addr_31_0 |
| 7 | 31:0 | LINEAR_SUBWIN_BC_DST_ADDR_HI | dst_addr_63_32 |
| 8 | 13:0 | LINEAR_SUBWIN_BC_DW_8 | dst_x |
| 8 | 29:16 | LINEAR_SUBWIN_BC_DW_8 | dst_y |
| 9 | 10:0 | LINEAR_SUBWIN_BC_DW_9 | dst_z |
| 9 | 26:13 | LINEAR_SUBWIN_BC_DW_9 | dst_pitch |
| 10 | 27:0 | LINEAR_SUBWIN_BC_DW_10 | dst_slice_pitch |
| 11 | 13:0 | LINEAR_SUBWIN_BC_DW_11 | rect_x |
| 11 | 29:16 | LINEAR_SUBWIN_BC_DW_11 | rect_y |
| 12 | 10:0 | LINEAR_SUBWIN_BC_DW_12 | rect_z |
| 12 | 17:16 | LINEAR_SUBWIN_BC_DW_12 | dst_sw |
| 12 | 19 | LINEAR_SUBWIN_BC_DW_12 | dst_ha |
| 12 | 25:24 | LINEAR_SUBWIN_BC_DW_12 | src_sw |
| 12 | 27 | LINEAR_SUBWIN_BC_DW_12 | src_ha |
| 0 | 7:0 | TILED_HEADER | op |
| 0 | 15:8 | TILED_HEADER | sub_op |
| 0 | 16 | TILED_HEADER | encrypt |
| 0 | 18 | TILED_HEADER | tmz |
| 0 | 19 | TILED_HEADER | cpv |
| 0 | 31 | TILED_HEADER | detile |
| 1 | 31:0 | TILED_TILED_ADDR_LO | tiled_addr_31_0 |
| 2 | 31:0 | TILED_TILED_ADDR_HI | tiled_addr_63_32 |
| 3 | 13:0 | TILED_DW_3 | width |
| 4 | 13:0 | TILED_DW_4 | height |
| 4 | 28:16 | TILED_DW_4 | depth |
| 5 | 2:0 | TILED_DW_5 | element_size |
| 5 | 7:3 | TILED_DW_5 | swizzle_mode |
| 5 | 10:9 | TILED_DW_5 | dimension |
| 5 | 19:16 | TILED_DW_5 | mip_max |
| 6 | 13:0 | TILED_DW_6 | x |
| 6 | 29:16 | TILED_DW_6 | y |
| 7 | 12:0 | TILED_DW_7 | z |
| 7 | 17:16 | TILED_DW_7 | linear_sw |
| 7 | 20:18 | TILED_DW_7 | linear_cache_policy |
| 7 | 25:24 | TILED_DW_7 | tile_sw |
| 7 | 28:26 | TILED_DW_7 | tile_cache_policy |
| 8 | 31:0 | TILED_LINEAR_ADDR_LO | linear_addr_31_0 |
| 9 | 31:0 | TILED_LINEAR_ADDR_HI | linear_addr_63_32 |
| 10 | 18:0 | TILED_LINEAR_PITCH | linear_pitch |
| 11 | 31:0 | TILED_LINEAR_SLICE_PITCH | linear_slice_pitch |
| 12 | 29:0 | TILED_COUNT | count |
| 0 | 7:0 | TILED_BC_HEADER | op |
| 0 | 15:8 | TILED_BC_HEADER | sub_op |
| 0 | 31 | TILED_BC_HEADER | detile |
| 1 | 31:0 | TILED_BC_TILED_ADDR_LO | tiled_addr_31_0 |
| 2 | 31:0 | TILED_BC_TILED_ADDR_HI | tiled_addr_63_32 |
| 3 | 13:0 | TILED_BC_DW_3 | width |
| 4 | 13:0 | TILED_BC_DW_4 | height |
| 4 | 26:16 | TILED_BC_DW_4 | depth |
| 5 | 2:0 | TILED_BC_DW_5 | element_size |
| 5 | 6:3 | TILED_BC_DW_5 | array_mode |
| 5 | 10:8 | TILED_BC_DW_5 | mit_mode |
| 5 | 13:11 | TILED_BC_DW_5 | tilesplit_size |
| 5 | 16:15 | TILED_BC_DW_5 | bank_w |
| 5 | 19:18 | TILED_BC_DW_5 | bank_h |
| 5 | 22:21 | TILED_BC_DW_5 | num_bank |
| 5 | 25:24 | TILED_BC_DW_5 | mat_aspt |
| 5 | 30:26 | TILED_BC_DW_5 | pipe_config |
| 6 | 13:0 | TILED_BC_DW_6 | x |
| 6 | 29:16 | TILED_BC_DW_6 | y |
| 7 | 10:0 | TILED_BC_DW_7 | z |
| 7 | 17:16 | TILED_BC_DW_7 | linear_sw |
| 7 | 25:24 | TILED_BC_DW_7 | tile_sw |
| 8 | 31:0 | TILED_BC_LINEAR_ADDR_LO | linear_addr_31_0 |
| 9 | 31:0 | TILED_BC_LINEAR_ADDR_HI | linear_addr_63_32 |
| 10 | 18:0 | TILED_BC_LINEAR_PITCH | linear_pitch |
| 11 | 31:0 | TILED_BC_LINEAR_SLICE_PITCH | linear_slice_pitch |
| 12 | 21:2 | TILED_BC_COUNT | count |
| 0 | 7:0 | L2T_BROADCAST_HEADER | op |
| 0 | 15:8 | L2T_BROADCAST_HEADER | sub_op |
| 0 | 16 | L2T_BROADCAST_HEADER | encrypt |
| 0 | 18 | L2T_BROADCAST_HEADER | tmz |
| 0 | 19 | L2T_BROADCAST_HEADER | cpv |
| 0 | 26 | L2T_BROADCAST_HEADER | videocopy |
| 0 | 27 | L2T_BROADCAST_HEADER | broadcast |
| 1 | 31:0 | L2T_BROADCAST_TILED_ADDR_LO | 0_tiled_addr0_31_0 |
| 2 | 31:0 | L2T_BROADCAST_TILED_ADDR_HI | 0_tiled_addr0_63_32 |
| 3 | 31:0 | L2T_BROADCAST_TILED_ADDR_LO | 1_tiled_addr1_31_0 |
| 4 | 31:0 | L2T_BROADCAST_TILED_ADDR_HI | 1_tiled_addr1_63_32 |
| 5 | 13:0 | L2T_BROADCAST_DW_5 | width |
| 6 | 13:0 | L2T_BROADCAST_DW_6 | height |
| 6 | 28:16 | L2T_BROADCAST_DW_6 | depth |
| 7 | 2:0 | L2T_BROADCAST_DW_7 | element_size |
| 7 | 7:3 | L2T_BROADCAST_DW_7 | swizzle_mode |
| 7 | 10:9 | L2T_BROADCAST_DW_7 | dimension |
| 7 | 19:16 | L2T_BROADCAST_DW_7 | mip_max |
| 8 | 13:0 | L2T_BROADCAST_DW_8 | x |
| 8 | 29:16 | L2T_BROADCAST_DW_8 | y |
| 9 | 12:0 | L2T_BROADCAST_DW_9 | z |
| 10 | 9:8 | L2T_BROADCAST_DW_10 | dst2_sw |
| 10 | 12:10 | L2T_BROADCAST_DW_10 | dst2_cache_policy |
| 10 | 17:16 | L2T_BROADCAST_DW_10 | linear_sw |
| 10 | 20:18 | L2T_BROADCAST_DW_10 | linear_cache_policy |
| 10 | 25:24 | L2T_BROADCAST_DW_10 | tile_sw |
| 10 | 28:26 | L2T_BROADCAST_DW_10 | tile_cache_policy |
| 11 | 31:0 | L2T_BROADCAST_LINEAR_ADDR_LO | linear_addr_31_0 |
| 12 | 31:0 | L2T_BROADCAST_LINEAR_ADDR_HI | linear_addr_63_32 |
| 13 | 18:0 | L2T_BROADCAST_LINEAR_PITCH | linear_pitch |
| 14 | 31:0 | L2T_BROADCAST_LINEAR_SLICE_PITCH | linear_slice_pitch |
| 15 | 29:0 | L2T_BROADCAST_COUNT | count |
| 0 | 7:0 | T2T_HEADER | op |
| 0 | 15:8 | T2T_HEADER | sub_op |
| 0 | 18 | T2T_HEADER | tmz |
| 0 | 19 | T2T_HEADER | dcc |
| 0 | 28 | T2T_HEADER | cpv |
| 0 | 31 | T2T_HEADER | dcc_dir |
| 1 | 31:0 | T2T_SRC_ADDR_LO | src_addr_31_0 |
| 2 | 31:0 | T2T_SRC_ADDR_HI | src_addr_63_32 |
| 3 | 13:0 | T2T_DW_3 | src_x |
| 3 | 29:16 | T2T_DW_3 | src_y |
| 4 | 12:0 | T2T_DW_4 | src_z |
| 4 | 29:16 | T2T_DW_4 | src_width |
| 5 | 13:0 | T2T_DW_5 | src_height |
| 5 | 28:16 | T2T_DW_5 | src_depth |
| 6 | 2:0 | T2T_DW_6 | src_element_size |
| 6 | 7:3 | T2T_DW_6 | src_swizzle_mode |
| 6 | 10:9 | T2T_DW_6 | src_dimension |
| 6 | 19:16 | T2T_DW_6 | src_mip_max |
| 6 | 23:20 | T2T_DW_6 | src_mip_id |
| 7 | 31:0 | T2T_DST_ADDR_LO | dst_addr_31_0 |
| 8 | 31:0 | T2T_DST_ADDR_HI | dst_addr_63_32 |
| 9 | 13:0 | T2T_DW_9 | dst_x |
| 9 | 29:16 | T2T_DW_9 | dst_y |
| 10 | 12:0 | T2T_DW_10 | dst_z |
| 10 | 29:16 | T2T_DW_10 | dst_width |
| 11 | 13:0 | T2T_DW_11 | dst_height |
| 11 | 28:16 | T2T_DW_11 | dst_depth |
| 12 | 2:0 | T2T_DW_12 | dst_element_size |
| 12 | 7:3 | T2T_DW_12 | dst_swizzle_mode |
| 12 | 10:9 | T2T_DW_12 | dst_dimension |
| 12 | 19:16 | T2T_DW_12 | dst_mip_max |
| 12 | 23:20 | T2T_DW_12 | dst_mip_id |
| 13 | 13:0 | T2T_DW_13 | rect_x |
| 13 | 29:16 | T2T_DW_13 | rect_y |
| 14 | 12:0 | T2T_DW_14 | rect_z |
| 14 | 17:16 | T2T_DW_14 | dst_sw |
| 14 | 20:18 | T2T_DW_14 | dst_cache_policy |
| 14 | 25:24 | T2T_DW_14 | src_sw |
| 14 | 28:26 | T2T_DW_14 | src_cache_policy |
| 15 | 31:0 | T2T_META_ADDR_LO | meta_addr_31_0 |
| 16 | 31:0 | T2T_META_ADDR_HI | meta_addr_63_32 |
| 17 | 6:0 | T2T_META_CONFIG | data_format |
| 17 | 7 | T2T_META_CONFIG | color_transform_disable |
| 17 | 8 | T2T_META_CONFIG | alpha_is_on_msb |
| 17 | 11:9 | T2T_META_CONFIG | number_type |
| 17 | 13:12 | T2T_META_CONFIG | surface_type |
| 17 | 14 | T2T_META_CONFIG | meta_llc |
| 17 | 25:24 | T2T_META_CONFIG | max_comp_block_size |
| 17 | 27:26 | T2T_META_CONFIG | max_uncomp_block_size |
| 17 | 28 | T2T_META_CONFIG | write_compress_enable |
| 17 | 29 | T2T_META_CONFIG | meta_tmz |
| 17 | 31 | T2T_META_CONFIG | pipe_aligned |
| 0 | 7:0 | T2T_BC_HEADER | op |
| 0 | 15:8 | T2T_BC_HEADER | sub_op |
| 1 | 31:0 | T2T_BC_SRC_ADDR_LO | src_addr_31_0 |
| 2 | 31:0 | T2T_BC_SRC_ADDR_HI | src_addr_63_32 |
| 3 | 13:0 | T2T_BC_DW_3 | src_x |
| 3 | 29:16 | T2T_BC_DW_3 | src_y |
| 4 | 10:0 | T2T_BC_DW_4 | src_z |
| 4 | 29:16 | T2T_BC_DW_4 | src_width |
| 5 | 13:0 | T2T_BC_DW_5 | src_height |
| 5 | 26:16 | T2T_BC_DW_5 | src_depth |
| 6 | 2:0 | T2T_BC_DW_6 | src_element_size |
| 6 | 6:3 | T2T_BC_DW_6 | src_array_mode |
| 6 | 10:8 | T2T_BC_DW_6 | src_mit_mode |
| 6 | 13:11 | T2T_BC_DW_6 | src_tilesplit_size |
| 6 | 16:15 | T2T_BC_DW_6 | src_bank_w |
| 6 | 19:18 | T2T_BC_DW_6 | src_bank_h |
| 6 | 22:21 | T2T_BC_DW_6 | src_num_bank |
| 6 | 25:24 | T2T_BC_DW_6 | src_mat_aspt |
| 6 | 30:26 | T2T_BC_DW_6 | src_pipe_config |
| 7 | 31:0 | T2T_BC_DST_ADDR_LO | dst_addr_31_0 |
| 8 | 31:0 | T2T_BC_DST_ADDR_HI | dst_addr_63_32 |
| 9 | 13:0 | T2T_BC_DW_9 | dst_x |
| 9 | 29:16 | T2T_BC_DW_9 | dst_y |
| 10 | 10:0 | T2T_BC_DW_10 | dst_z |
| 10 | 29:16 | T2T_BC_DW_10 | dst_width |
| 11 | 13:0 | T2T_BC_DW_11 | dst_height |
| 11 | 27:16 | T2T_BC_DW_11 | dst_depth |
| 12 | 2:0 | T2T_BC_DW_12 | dst_element_size |
| 12 | 6:3 | T2T_BC_DW_12 | dst_array_mode |
| 12 | 10:8 | T2T_BC_DW_12 | dst_mit_mode |
| 12 | 13:11 | T2T_BC_DW_12 | dst_tilesplit_size |
| 12 | 16:15 | T2T_BC_DW_12 | dst_bank_w |
| 12 | 19:18 | T2T_BC_DW_12 | dst_bank_h |
| 12 | 22:21 | T2T_BC_DW_12 | dst_num_bank |
| 12 | 25:24 | T2T_BC_DW_12 | dst_mat_aspt |
| 12 | 30:26 | T2T_BC_DW_12 | dst_pipe_config |
| 13 | 13:0 | T2T_BC_DW_13 | rect_x |
| 13 | 29:16 | T2T_BC_DW_13 | rect_y |
| 14 | 10:0 | T2T_BC_DW_14 | rect_z |
| 14 | 17:16 | T2T_BC_DW_14 | dst_sw |
| 14 | 25:24 | T2T_BC_DW_14 | src_sw |
| 0 | 7:0 | TILED_SUBWIN_HEADER | op |
| 0 | 15:8 | TILED_SUBWIN_HEADER | sub_op |
| 0 | 18 | TILED_SUBWIN_HEADER | tmz |
| 0 | 19 | TILED_SUBWIN_HEADER | dcc |
| 0 | 28 | TILED_SUBWIN_HEADER | cpv |
| 0 | 31 | TILED_SUBWIN_HEADER | detile |
| 1 | 31:0 | TILED_SUBWIN_TILED_ADDR_LO | tiled_addr_31_0 |
| 2 | 31:0 | TILED_SUBWIN_TILED_ADDR_HI | tiled_addr_63_32 |
| 3 | 13:0 | TILED_SUBWIN_DW_3 | tiled_x |
| 3 | 29:16 | TILED_SUBWIN_DW_3 | tiled_y |
| 4 | 12:0 | TILED_SUBWIN_DW_4 | tiled_z |
| 4 | 29:16 | TILED_SUBWIN_DW_4 | width |
| 5 | 13:0 | TILED_SUBWIN_DW_5 | height |
| 5 | 28:16 | TILED_SUBWIN_DW_5 | depth |
| 6 | 2:0 | TILED_SUBWIN_DW_6 | element_size |
| 6 | 7:3 | TILED_SUBWIN_DW_6 | swizzle_mode |
| 6 | 10:9 | TILED_SUBWIN_DW_6 | dimension |
| 6 | 19:16 | TILED_SUBWIN_DW_6 | mip_max |
| 6 | 23:20 | TILED_SUBWIN_DW_6 | mip_id |
| 7 | 31:0 | TILED_SUBWIN_LINEAR_ADDR_LO | linear_addr_31_0 |
| 8 | 31:0 | TILED_SUBWIN_LINEAR_ADDR_HI | linear_addr_63_32 |
| 9 | 13:0 | TILED_SUBWIN_DW_9 | linear_x |
| 9 | 29:16 | TILED_SUBWIN_DW_9 | linear_y |
| 10 | 12:0 | TILED_SUBWIN_DW_10 | linear_z |
| 10 | 29:16 | TILED_SUBWIN_DW_10 | linear_pitch |
| 11 | 27:0 | TILED_SUBWIN_DW_11 | linear_slice_pitch |
| 12 | 13:0 | TILED_SUBWIN_DW_12 | rect_x |
| 12 | 29:16 | TILED_SUBWIN_DW_12 | rect_y |
| 13 | 12:0 | TILED_SUBWIN_DW_13 | rect_z |
| 13 | 17:16 | TILED_SUBWIN_DW_13 | linear_sw |
| 13 | 20:18 | TILED_SUBWIN_DW_13 | linear_cache_policy |
| 13 | 25:24 | TILED_SUBWIN_DW_13 | tile_sw |
| 13 | 28:26 | TILED_SUBWIN_DW_13 | tile_cache_policy |
| 14 | 31:0 | TILED_SUBWIN_META_ADDR_LO | meta_addr_31_0 |
| 15 | 31:0 | TILED_SUBWIN_META_ADDR_HI | meta_addr_63_32 |
| 16 | 6:0 | TILED_SUBWIN_META_CONFIG | data_format |
| 16 | 7 | TILED_SUBWIN_META_CONFIG | color_transform_disable |
| 16 | 8 | TILED_SUBWIN_META_CONFIG | alpha_is_on_msb |
| 16 | 11:9 | TILED_SUBWIN_META_CONFIG | number_type |
| 16 | 13:12 | TILED_SUBWIN_META_CONFIG | surface_type |
| 16 | 14 | TILED_SUBWIN_META_CONFIG | meta_llc |
| 16 | 25:24 | TILED_SUBWIN_META_CONFIG | max_comp_block_size |
| 16 | 27:26 | TILED_SUBWIN_META_CONFIG | max_uncomp_block_size |
| 16 | 28 | TILED_SUBWIN_META_CONFIG | write_compress_enable |
| 16 | 29 | TILED_SUBWIN_META_CONFIG | meta_tmz |
| 16 | 31 | TILED_SUBWIN_META_CONFIG | pipe_aligned |
| 0 | 7:0 | TILED_SUBWIN_BC_HEADER | op |
| 0 | 15:8 | TILED_SUBWIN_BC_HEADER | sub_op |
| 0 | 31 | TILED_SUBWIN_BC_HEADER | detile |
| 1 | 31:0 | TILED_SUBWIN_BC_TILED_ADDR_LO | tiled_addr_31_0 |
| 2 | 31:0 | TILED_SUBWIN_BC_TILED_ADDR_HI | tiled_addr_63_32 |
| 3 | 13:0 | TILED_SUBWIN_BC_DW_3 | tiled_x |
| 3 | 29:16 | TILED_SUBWIN_BC_DW_3 | tiled_y |
| 4 | 10:0 | TILED_SUBWIN_BC_DW_4 | tiled_z |
| 4 | 29:16 | TILED_SUBWIN_BC_DW_4 | width |
| 5 | 13:0 | TILED_SUBWIN_BC_DW_5 | height |
| 5 | 26:16 | TILED_SUBWIN_BC_DW_5 | depth |
| 6 | 2:0 | TILED_SUBWIN_BC_DW_6 | element_size |
| 6 | 6:3 | TILED_SUBWIN_BC_DW_6 | array_mode |
| 6 | 10:8 | TILED_SUBWIN_BC_DW_6 | mit_mode |
| 6 | 13:11 | TILED_SUBWIN_BC_DW_6 | tilesplit_size |
| 6 | 16:15 | TILED_SUBWIN_BC_DW_6 | bank_w |
| 6 | 19:18 | TILED_SUBWIN_BC_DW_6 | bank_h |
| 6 | 22:21 | TILED_SUBWIN_BC_DW_6 | num_bank |
| 6 | 25:24 | TILED_SUBWIN_BC_DW_6 | mat_aspt |
| 6 | 30:26 | TILED_SUBWIN_BC_DW_6 | pipe_config |
| 7 | 31:0 | TILED_SUBWIN_BC_LINEAR_ADDR_LO | linear_addr_31_0 |
| 8 | 31:0 | TILED_SUBWIN_BC_LINEAR_ADDR_HI | linear_addr_63_32 |
| 9 | 13:0 | TILED_SUBWIN_BC_DW_9 | linear_x |
| 9 | 29:16 | TILED_SUBWIN_BC_DW_9 | linear_y |
| 10 | 10:0 | TILED_SUBWIN_BC_DW_10 | linear_z |
| 10 | 29:16 | TILED_SUBWIN_BC_DW_10 | linear_pitch |
| 11 | 27:0 | TILED_SUBWIN_BC_DW_11 | linear_slice_pitch |
| 12 | 13:0 | TILED_SUBWIN_BC_DW_12 | rect_x |
| 12 | 29:16 | TILED_SUBWIN_BC_DW_12 | rect_y |
| 13 | 10:0 | TILED_SUBWIN_BC_DW_13 | rect_z |
| 13 | 17:16 | TILED_SUBWIN_BC_DW_13 | linear_sw |
| 13 | 25:24 | TILED_SUBWIN_BC_DW_13 | tile_sw |
| 0 | 7:0 | STRUCT_HEADER | op |
| 0 | 15:8 | STRUCT_HEADER | sub_op |
| 0 | 18 | STRUCT_HEADER | tmz |
| 0 | 28 | STRUCT_HEADER | cpv |
| 0 | 31 | STRUCT_HEADER | detile |
| 1 | 31:0 | STRUCT_SB_ADDR_LO | sb_addr_31_0 |
| 2 | 31:0 | STRUCT_SB_ADDR_HI | sb_addr_63_32 |
| 3 | 31:0 | STRUCT_START_INDEX | start_index |
| 4 | 31:0 | STRUCT_COUNT | count |
| 5 | 10:0 | STRUCT_DW_5 | stride |
| 5 | 17:16 | STRUCT_DW_5 | linear_sw |
| 5 | 20:18 | STRUCT_DW_5 | linear_cache_policy |
| 5 | 25:24 | STRUCT_DW_5 | struct_sw |
| 5 | 28:26 | STRUCT_DW_5 | struct_cache_policy |
| 6 | 31:0 | STRUCT_LINEAR_ADDR_LO | linear_addr_31_0 |
| 7 | 31:0 | STRUCT_LINEAR_ADDR_HI | linear_addr_63_32 |

#### WRITE

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | UNTILED_HEADER | op |
| 0 | 15:8 | UNTILED_HEADER | sub_op |
| 0 | 16 | UNTILED_HEADER | encrypt |
| 0 | 18 | UNTILED_HEADER | tmz |
| 0 | 28 | UNTILED_HEADER | cpv |
| 1 | 31:0 | UNTILED_DST_ADDR_LO | dst_addr_31_0 |
| 2 | 31:0 | UNTILED_DST_ADDR_HI | dst_addr_63_32 |
| 3 | 19:0 | UNTILED_DW_3 | count |
| 3 | 25:24 | UNTILED_DW_3 | sw |
| 3 | 28:26 | UNTILED_DW_3 | cache_policy |
| 4 | 31:0 | UNTILED_DATA0 | data0 |
| 0 | 7:0 | TILED_HEADER | op |
| 0 | 15:8 | TILED_HEADER | sub_op |
| 0 | 16 | TILED_HEADER | encrypt |
| 0 | 18 | TILED_HEADER | tmz |
| 0 | 28 | TILED_HEADER | cpv |
| 1 | 31:0 | TILED_DST_ADDR_LO | dst_addr_31_0 |
| 2 | 31:0 | TILED_DST_ADDR_HI | dst_addr_63_32 |
| 3 | 13:0 | TILED_DW_3 | width |
| 4 | 13:0 | TILED_DW_4 | height |
| 4 | 28:16 | TILED_DW_4 | depth |
| 5 | 2:0 | TILED_DW_5 | element_size |
| 5 | 7:3 | TILED_DW_5 | swizzle_mode |
| 5 | 10:9 | TILED_DW_5 | dimension |
| 5 | 19:16 | TILED_DW_5 | mip_max |
| 6 | 13:0 | TILED_DW_6 | x |
| 6 | 29:16 | TILED_DW_6 | y |
| 7 | 12:0 | TILED_DW_7 | z |
| 7 | 25:24 | TILED_DW_7 | sw |
| 7 | 28:26 | TILED_DW_7 | cache_policy |
| 8 | 19:0 | TILED_COUNT | count |
| 9 | 31:0 | TILED_DATA0 | data0 |
| 0 | 7:0 | TILED_BC_HEADER | op |
| 0 | 15:8 | TILED_BC_HEADER | sub_op |
| 1 | 31:0 | TILED_BC_DST_ADDR_LO | dst_addr_31_0 |
| 2 | 31:0 | TILED_BC_DST_ADDR_HI | dst_addr_63_32 |
| 3 | 13:0 | TILED_BC_DW_3 | width |
| 4 | 13:0 | TILED_BC_DW_4 | height |
| 4 | 26:16 | TILED_BC_DW_4 | depth |
| 5 | 2:0 | TILED_BC_DW_5 | element_size |
| 5 | 6:3 | TILED_BC_DW_5 | array_mode |
| 5 | 10:8 | TILED_BC_DW_5 | mit_mode |
| 5 | 13:11 | TILED_BC_DW_5 | tilesplit_size |
| 5 | 16:15 | TILED_BC_DW_5 | bank_w |
| 5 | 19:18 | TILED_BC_DW_5 | bank_h |
| 5 | 22:21 | TILED_BC_DW_5 | num_bank |
| 5 | 25:24 | TILED_BC_DW_5 | mat_aspt |
| 5 | 30:26 | TILED_BC_DW_5 | pipe_config |
| 6 | 13:0 | TILED_BC_DW_6 | x |
| 6 | 29:16 | TILED_BC_DW_6 | y |
| 7 | 10:0 | TILED_BC_DW_7 | z |
| 7 | 25:24 | TILED_BC_DW_7 | sw |
| 8 | 21:2 | TILED_BC_COUNT | count |
| 9 | 31:0 | TILED_BC_DATA0 | data0 |
| 0 | 7:0 | INCR_HEADER | op |
| 0 | 15:8 | INCR_HEADER | sub_op |
| 0 | 26:24 | INCR_HEADER | cache_policy |
| 0 | 28 | INCR_HEADER | cpv |
| 1 | 31:0 | INCR_DST_ADDR_LO | dst_addr_31_0 |
| 2 | 31:0 | INCR_DST_ADDR_HI | dst_addr_63_32 |
| 3 | 31:0 | INCR_MASK_DW0 | mask_dw0 |
| 4 | 31:0 | INCR_MASK_DW1 | mask_dw1 |
| 5 | 31:0 | INCR_INIT_DW0 | init_dw0 |
| 6 | 31:0 | INCR_INIT_DW1 | init_dw1 |
| 7 | 31:0 | INCR_INCR_DW0 | incr_dw0 |
| 8 | 31:0 | INCR_INCR_DW1 | incr_dw1 |
| 9 | 18:0 | INCR_COUNT | count |

#### PTEPDE

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | COPY_HEADER | op |
| 0 | 15:8 | COPY_HEADER | sub_op |
| 0 | 18 | COPY_HEADER | tmz |
| 0 | 28 | COPY_HEADER | cpv |
| 0 | 31 | COPY_HEADER | ptepde_op |
| 1 | 31:0 | COPY_SRC_ADDR_LO | src_addr_31_0 |
| 2 | 31:0 | COPY_SRC_ADDR_HI | src_addr_63_32 |
| 3 | 31:0 | COPY_DST_ADDR_LO | dst_addr_31_0 |
| 4 | 31:0 | COPY_DST_ADDR_HI | dst_addr_63_32 |
| 5 | 31:0 | COPY_MASK_DW0 | mask_dw0 |
| 6 | 31:0 | COPY_MASK_DW1 | mask_dw1 |
| 7 | 18:0 | COPY_COUNT | count |
| 7 | 24:22 | COPY_COUNT | dst_cache_policy |
| 7 | 31:29 | COPY_COUNT | src_cache_policy |
| 0 | 7:0 | COPY_BACKWARDS_HEADER | op |
| 0 | 15:8 | COPY_BACKWARDS_HEADER | sub_op |
| 0 | 29:28 | COPY_BACKWARDS_HEADER | pte_size |
| 0 | 30 | COPY_BACKWARDS_HEADER | direction |
| 0 | 31 | COPY_BACKWARDS_HEADER | ptepde_op |
| 1 | 31:0 | COPY_BACKWARDS_SRC_ADDR_LO | src_addr_31_0 |
| 2 | 31:0 | COPY_BACKWARDS_SRC_ADDR_HI | src_addr_63_32 |
| 3 | 31:0 | COPY_BACKWARDS_DST_ADDR_LO | dst_addr_31_0 |
| 4 | 31:0 | COPY_BACKWARDS_DST_ADDR_HI | dst_addr_63_32 |
| 5 | 7:0 | COPY_BACKWARDS_MASK_BIT_FOR_DW | mask_first_xfer |
| 5 | 15:8 | COPY_BACKWARDS_MASK_BIT_FOR_DW | mask_last_xfer |
| 6 | 16:0 | COPY_BACKWARDS_COUNT_IN_32B_XFER | count |
| 0 | 7:0 | RMW_HEADER | op |
| 0 | 15:8 | RMW_HEADER | sub_op |
| 0 | 18:16 | RMW_HEADER | mtype |
| 0 | 19 | RMW_HEADER | gcc |
| 0 | 20 | RMW_HEADER | sys |
| 0 | 22 | RMW_HEADER | snp |
| 0 | 23 | RMW_HEADER | gpa |
| 0 | 25:24 | RMW_HEADER | l2_policy |
| 0 | 26 | RMW_HEADER | llc_policy |
| 0 | 28 | RMW_HEADER | cpv |
| 1 | 31:0 | RMW_ADDR_LO | addr_31_0 |
| 2 | 31:0 | RMW_ADDR_HI | addr_63_32 |
| 3 | 31:0 | RMW_MASK_LO | mask_31_0 |
| 4 | 31:0 | RMW_MASK_HI | mask_63_32 |
| 5 | 31:0 | RMW_VALUE_LO | value_31_0 |
| 6 | 31:0 | RMW_VALUE_HI | value_63_32 |
| 7 | 31:0 | RMW_COUNT | num_of_pte |

#### REGISTER

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | RMW_HEADER | op |
| 0 | 15:8 | RMW_HEADER | sub_op |
| 1 | 19:0 | RMW_ADDR | addr |
| 1 | 31:20 | RMW_ADDR | aperture_id |
| 2 | 31:0 | RMW_MASK | mask |
| 3 | 31:0 | RMW_VALUE | value |
| 4 | 19:0 | RMW_MISC | stride |
| 4 | 31:20 | RMW_MISC | num_of_reg |

#### INDIRECT

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | HEADER | op |
| 0 | 15:8 | HEADER | sub_op |
| 0 | 19:16 | HEADER | vmid |
| 0 | 31 | HEADER | priv |
| 1 | 31:0 | BASE_LO | ib_base_31_0 |
| 2 | 31:0 | BASE_HI | ib_base_63_32 |
| 3 | 19:0 | IB_SIZE | ib_size |
| 4 | 31:0 | CSA_ADDR_LO | csa_addr_31_0 |
| 5 | 31:0 | CSA_ADDR_HI | csa_addr_63_32 |

#### SEMAPHORE

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | HEADER | op |
| 0 | 15:8 | HEADER | sub_op |
| 0 | 29 | HEADER | write_one |
| 0 | 30 | HEADER | signal |
| 0 | 31 | HEADER | mailbox |
| 1 | 31:0 | ADDR_LO | addr_31_0 |
| 2 | 31:0 | ADDR_HI | addr_63_32 |

#### MEM

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | INCR_HEADER | op |
| 0 | 15:8 | INCR_HEADER | sub_op |
| 0 | 25:24 | INCR_HEADER | l2_policy |
| 0 | 26 | INCR_HEADER | llc_policy |
| 0 | 28 | INCR_HEADER | cpv |
| 1 | 31:0 | INCR_ADDR_LO | addr_31_0 |
| 2 | 31:0 | INCR_ADDR_HI | addr_63_32 |

#### VM

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | INVALIDATION_HEADER | op |
| 0 | 15:8 | INVALIDATION_HEADER | sub_op |
| 0 | 20:16 | INVALIDATION_HEADER | gfx_eng_id |
| 0 | 28:24 | INVALIDATION_HEADER | mm_eng_id |
| 1 | 31:0 | INVALIDATION_INVALIDATEREQ | invalidatereq |
| 2 | 31:0 | INVALIDATION_ADDRESSRANGELO | addressrangelo |
| 3 | 15:0 | INVALIDATION_ADDRESSRANGEHI | invalidateack |
| 3 | 20:16 | INVALIDATION_ADDRESSRANGEHI | addressrangehi |
| 3 | 31:23 | INVALIDATION_ADDRESSRANGEHI | reserved |

#### FENCE

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | HEADER | op |
| 0 | 15:8 | HEADER | sub_op |
| 0 | 18:16 | HEADER | mtype |
| 0 | 19 | HEADER | gcc |
| 0 | 20 | HEADER | sys |
| 0 | 22 | HEADER | snp |
| 0 | 23 | HEADER | gpa |
| 0 | 25:24 | HEADER | l2_policy |
| 0 | 26 | HEADER | llc_policy |
| 0 | 28 | HEADER | cpv |
| 1 | 31:0 | ADDR_LO | addr_31_0 |
| 2 | 31:0 | ADDR_HI | addr_63_32 |
| 3 | 31:0 | DATA | data |

#### SRBM

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | WRITE_HEADER | op |
| 0 | 15:8 | WRITE_HEADER | sub_op |
| 0 | 31:28 | WRITE_HEADER | byte_en |
| 1 | 17:0 | WRITE_ADDR | addr |
| 1 | 31:20 | WRITE_ADDR | apertureid |
| 2 | 31:0 | WRITE_DATA | data |

#### PRE

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | EXE_HEADER | op |
| 0 | 15:8 | EXE_HEADER | sub_op |
| 0 | 23:16 | EXE_HEADER | dev_sel |
| 1 | 13:0 | EXE_EXEC_COUNT | exec_count |

#### COND

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | EXE_HEADER | op |
| 0 | 15:8 | EXE_HEADER | sub_op |
| 0 | 26:24 | EXE_HEADER | cache_policy |
| 0 | 28 | EXE_HEADER | cpv |
| 1 | 31:0 | EXE_ADDR_LO | addr_31_0 |
| 2 | 31:0 | EXE_ADDR_HI | addr_63_32 |
| 3 | 31:0 | EXE_REFERENCE | reference |
| 4 | 13:0 | EXE_EXEC_COUNT | exec_count |

#### CONSTANT

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | FILL_HEADER | op |
| 0 | 15:8 | FILL_HEADER | sub_op |
| 0 | 17:16 | FILL_HEADER | sw |
| 0 | 26:24 | FILL_HEADER | cache_policy |
| 0 | 28 | FILL_HEADER | cpv |
| 0 | 31:30 | FILL_HEADER | fillsize |
| 1 | 31:0 | FILL_DST_ADDR_LO | dst_addr_31_0 |
| 2 | 31:0 | FILL_DST_ADDR_HI | dst_addr_63_32 |
| 3 | 31:0 | FILL_DATA | src_data_31_0 |
| 4 | 29:0 | FILL_COUNT | count |

#### DATA

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | FILL_MULTI_HEADER | op |
| 0 | 15:8 | FILL_MULTI_HEADER | sub_op |
| 0 | 26:24 | FILL_MULTI_HEADER | cache_policy |
| 0 | 28 | FILL_MULTI_HEADER | cpv |
| 0 | 31 | FILL_MULTI_HEADER | memlog_clr |
| 1 | 31:0 | FILL_MULTI_BYTE_STRIDE | byte_stride |
| 2 | 31:0 | FILL_MULTI_DMA_COUNT | dma_count |
| 3 | 31:0 | FILL_MULTI_DST_ADDR_LO | dst_addr_31_0 |
| 4 | 31:0 | FILL_MULTI_DST_ADDR_HI | dst_addr_63_32 |
| 5 | 25:0 | FILL_MULTI_BYTE_COUNT | count |

#### POLL

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | REGMEM_HEADER | op |
| 0 | 15:8 | REGMEM_HEADER | sub_op |
| 0 | 22:20 | REGMEM_HEADER | cache_policy |
| 0 | 24 | REGMEM_HEADER | cpv |
| 0 | 26 | REGMEM_HEADER | hdp_flush |
| 0 | 30:28 | REGMEM_HEADER | func |
| 0 | 31 | REGMEM_HEADER | mem_poll |
| 1 | 31:0 | REGMEM_ADDR_LO | addr_31_0 |
| 2 | 31:0 | REGMEM_ADDR_HI | addr_63_32 |
| 3 | 31:0 | REGMEM_VALUE | value |
| 4 | 31:0 | REGMEM_MASK | mask |
| 5 | 15:0 | REGMEM_DW5 | interval |
| 5 | 27:16 | REGMEM_DW5 | retry_count |
| 0 | 7:0 | REG_WRITE_MEM_HEADER | op |
| 0 | 15:8 | REG_WRITE_MEM_HEADER | sub_op |
| 0 | 26:24 | REG_WRITE_MEM_HEADER | cache_policy |
| 0 | 28 | REG_WRITE_MEM_HEADER | cpv |
| 1 | 31:2 | REG_WRITE_MEM_SRC_ADDR | addr_31_2 |
| 2 | 31:0 | REG_WRITE_MEM_DST_ADDR_LO | addr_31_0 |
| 3 | 31:0 | REG_WRITE_MEM_DST_ADDR_HI | addr_63_32 |
| 0 | 7:0 | DBIT_WRITE_MEM_HEADER | op |
| 0 | 15:8 | DBIT_WRITE_MEM_HEADER | sub_op |
| 0 | 17:16 | DBIT_WRITE_MEM_HEADER | ea |
| 0 | 26:24 | DBIT_WRITE_MEM_HEADER | cache_policy |
| 0 | 28 | DBIT_WRITE_MEM_HEADER | cpv |
| 1 | 31:0 | DBIT_WRITE_MEM_DST_ADDR_LO | addr_31_0 |
| 2 | 31:0 | DBIT_WRITE_MEM_DST_ADDR_HI | addr_63_32 |
| 3 | 31:4 | DBIT_WRITE_MEM_START_PAGE | addr_31_4 |
| 4 | 31:0 | DBIT_WRITE_MEM_PAGE_NUM | page_num_31_0 |
| 0 | 7:0 | MEM_VERIFY_HEADER | op |
| 0 | 15:8 | MEM_VERIFY_HEADER | sub_op |
| 0 | 26:24 | MEM_VERIFY_HEADER | cache_policy |
| 0 | 28 | MEM_VERIFY_HEADER | cpv |
| 0 | 31 | MEM_VERIFY_HEADER | mode |
| 1 | 31:0 | MEM_VERIFY_PATTERN | pattern |
| 2 | 31:0 | MEM_VERIFY_CMP0_ADDR_START_LO | cmp0_start_31_0 |
| 3 | 31:0 | MEM_VERIFY_CMP0_ADDR_START_HI | cmp0_start_63_32 |
| 4 | 31:0 | MEM_VERIFY_CMP0_ADDR_END_LO | cmp0_end_31_0 |
| 5 | 31:0 | MEM_VERIFY_CMP0_ADDR_END_HI | cmp0_end_63_32 |
| 6 | 31:0 | MEM_VERIFY_CMP1_ADDR_START_LO | cmp1_start_31_0 |
| 7 | 31:0 | MEM_VERIFY_CMP1_ADDR_START_HI | cmp1_start_63_32 |
| 8 | 31:0 | MEM_VERIFY_CMP1_ADDR_END_LO | cmp1_end_31_0 |
| 9 | 31:0 | MEM_VERIFY_CMP1_ADDR_END_HI | cmp1_end_63_32 |
| 10 | 31:0 | MEM_VERIFY_REC_ADDR_LO | rec_31_0 |
| 11 | 31:0 | MEM_VERIFY_REC_ADDR_HI | rec_63_32 |
| 12 | 31:0 | MEM_VERIFY_RESERVED | reserved |

#### ATOMIC

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | HEADER | op |
| 0 | 16 | HEADER | loop |
| 0 | 18 | HEADER | tmz |
| 0 | 22:20 | HEADER | cache_policy |
| 0 | 24 | HEADER | cpv |
| 0 | 31:25 | HEADER | atomic_op |
| 1 | 31:0 | ADDR_LO | addr_31_0 |
| 2 | 31:0 | ADDR_HI | addr_63_32 |
| 3 | 31:0 | SRC_DATA_LO | src_data_31_0 |
| 4 | 31:0 | SRC_DATA_HI | src_data_63_32 |
| 5 | 31:0 | CMP_DATA_LO | cmp_data_31_0 |
| 6 | 31:0 | CMP_DATA_HI | cmp_data_63_32 |
| 7 | 12:0 | LOOP_INTERVAL | loop_interval |

#### TIMESTAMP

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | SET_HEADER | op |
| 0 | 15:8 | SET_HEADER | sub_op |
| 1 | 31:0 | SET_INIT_DATA_LO | init_data_31_0 |
| 2 | 31:0 | SET_INIT_DATA_HI | init_data_63_32 |
| 0 | 7:0 | GET_HEADER | op |
| 0 | 15:8 | GET_HEADER | sub_op |
| 0 | 25:24 | GET_HEADER | l2_policy |
| 0 | 26 | GET_HEADER | llc_policy |
| 0 | 28 | GET_HEADER | cpv |
| 1 | 31:3 | GET_WRITE_ADDR_LO | write_addr_31_3 |
| 2 | 31:0 | GET_WRITE_ADDR_HI | write_addr_63_32 |
| 0 | 7:0 | GET_GLOBAL_HEADER | op |
| 0 | 15:8 | GET_GLOBAL_HEADER | sub_op |
| 0 | 25:24 | GET_GLOBAL_HEADER | l2_policy |
| 0 | 26 | GET_GLOBAL_HEADER | llc_policy |
| 0 | 28 | GET_GLOBAL_HEADER | cpv |
| 1 | 31:3 | GET_GLOBAL_WRITE_ADDR_LO | write_addr_31_3 |
| 2 | 31:0 | GET_GLOBAL_WRITE_ADDR_HI | write_addr_63_32 |

#### TRAP

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | HEADER | op |
| 0 | 15:8 | HEADER | sub_op |
| 1 | 27:0 | INT_CONTEXT | int_context |

#### DUMMY

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | TRAP_HEADER | op |
| 0 | 15:8 | TRAP_HEADER | sub_op |
| 1 | 27:0 | TRAP_INT_CONTEXT | int_context |

#### GPUVM

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | INV_HEADER | op |
| 0 | 15:8 | INV_HEADER | sub_op |
| 1 | 15:0 | INV_PAYLOAD1 | per_vmid_inv_req |
| 1 | 18:16 | INV_PAYLOAD1 | flush_type |
| 1 | 19 | INV_PAYLOAD1 | l2_ptes |
| 1 | 20 | INV_PAYLOAD1 | l2_pde0 |
| 1 | 21 | INV_PAYLOAD1 | l2_pde1 |
| 1 | 22 | INV_PAYLOAD1 | l2_pde2 |
| 1 | 23 | INV_PAYLOAD1 | l1_ptes |
| 1 | 24 | INV_PAYLOAD1 | clr_protection_fault_status_addr |
| 1 | 25 | INV_PAYLOAD1 | log_request |
| 1 | 26 | INV_PAYLOAD1 | four_kilobytes |
| 2 | 0 | INV_PAYLOAD2 | s |
| 2 | 31:1 | INV_PAYLOAD2 | page_va_42_12 |
| 3 | 5:0 | INV_PAYLOAD3 | page_va_47_43 |

#### GCR

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | REQ_HEADER | op |
| 0 | 15:8 | REQ_HEADER | sub_op |
| 1 | 31:7 | REQ_PAYLOAD1 | base_va_31_7 |
| 2 | 15:0 | REQ_PAYLOAD2 | base_va_47_32 |
| 2 | 31:16 | REQ_PAYLOAD2 | gcr_control_15_0 |
| 3 | 2:0 | REQ_PAYLOAD3 | gcr_control_18_16 |
| 3 | 31:7 | REQ_PAYLOAD3 | limit_va_31_7 |
| 4 | 15:0 | REQ_PAYLOAD4 | limit_va_47_32 |
| 4 | 27:24 | REQ_PAYLOAD4 | vmid |

#### NOP

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | HEADER | op |
| 0 | 15:8 | HEADER | sub_op |
| 0 | 29:16 | HEADER | count |
| 1 | 31:0 | DATA0 | data0 |

#### AQL HEADER

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | HEADER | format |
| 0 | 8 | HEADER | barrier |
| 0 | 10:9 | HEADER | acquire_fence_scope |
| 0 | 12:11 | HEADER | release_fence_scope |
| 0 | 15:13 | HEADER | reserved |
| 0 | 19:16 | HEADER | op |
| 0 | 22:20 | HEADER | subop |
| 0 | 28 | HEADER | cpv |

#### AQL COPY

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | LINEAR_HEADER | format |
| 0 | 8 | LINEAR_HEADER | barrier |
| 0 | 10:9 | LINEAR_HEADER | acquire_fence_scope |
| 0 | 12:11 | LINEAR_HEADER | release_fence_scope |
| 0 | 15:13 | LINEAR_HEADER | reserved |
| 0 | 19:16 | LINEAR_HEADER | op |
| 0 | 22:20 | LINEAR_HEADER | subop |
| 0 | 28 | LINEAR_HEADER | cpv |
| 1 | 31:0 | LINEAR_RESERVED_DW1 | reserved_dw1 |
| 2 | 31:0 | LINEAR_RETURN_ADDR_LO | return_addr_31_0 |
| 3 | 31:0 | LINEAR_RETURN_ADDR_HI | return_addr_63_32 |
| 4 | 21:0 | LINEAR_COUNT | count |
| 5 | 17:16 | LINEAR_PARAMETER | dst_sw |
| 5 | 20:18 | LINEAR_PARAMETER | dst_cache_policy |
| 5 | 25:24 | LINEAR_PARAMETER | src_sw |
| 5 | 28:26 | LINEAR_PARAMETER | src_cache_policy |
| 6 | 31:0 | LINEAR_SRC_ADDR_LO | src_addr_31_0 |
| 7 | 31:0 | LINEAR_SRC_ADDR_HI | src_addr_63_32 |
| 8 | 31:0 | LINEAR_DST_ADDR_LO | dst_addr_31_0 |
| 9 | 31:0 | LINEAR_DST_ADDR_HI | dst_addr_63_32 |
| 10 | 31:0 | LINEAR_RESERVED_DW10 | reserved_dw10 |
| 11 | 31:0 | LINEAR_RESERVED_DW11 | reserved_dw11 |
| 12 | 31:0 | LINEAR_RESERVED_DW12 | reserved_dw12 |
| 13 | 31:0 | LINEAR_RESERVED_DW13 | reserved_dw13 |
| 14 | 31:0 | LINEAR_COMPLETION_SIGNAL_LO | completion_signal_31_0 |
| 15 | 31:0 | LINEAR_COMPLETION_SIGNAL_HI | completion_signal_63_32 |

#### AQL BARRIER

| Dword | Bits | Word | Field |
|---|---|---|---|
| 0 | 7:0 | OR_HEADER | format |
| 0 | 8 | OR_HEADER | barrier |
| 0 | 10:9 | OR_HEADER | acquire_fence_scope |
| 0 | 12:11 | OR_HEADER | release_fence_scope |
| 0 | 15:13 | OR_HEADER | reserved |
| 0 | 19:16 | OR_HEADER | op |
| 0 | 22:20 | OR_HEADER | subop |
| 0 | 28 | OR_HEADER | cpv |
| 1 | 31:0 | OR_RESERVED_DW1 | reserved_dw1 |
| 2 | 31:0 | OR_DEPENDENT_ADDR_0_LO | dependent_addr_0_31_0 |
| 3 | 31:0 | OR_DEPENDENT_ADDR_0_HI | dependent_addr_0_63_32 |
| 4 | 31:0 | OR_DEPENDENT_ADDR_1_LO | dependent_addr_1_31_0 |
| 5 | 31:0 | OR_DEPENDENT_ADDR_1_HI | dependent_addr_1_63_32 |
| 6 | 31:0 | OR_DEPENDENT_ADDR_2_LO | dependent_addr_2_31_0 |
| 7 | 31:0 | OR_DEPENDENT_ADDR_2_HI | dependent_addr_2_63_32 |
| 8 | 31:0 | OR_DEPENDENT_ADDR_3_LO | dependent_addr_3_31_0 |
| 9 | 31:0 | OR_DEPENDENT_ADDR_3_HI | dependent_addr_3_63_32 |
| 10 | 31:0 | OR_DEPENDENT_ADDR_4_LO | dependent_addr_4_31_0 |
| 11 | 31:0 | OR_DEPENDENT_ADDR_4_HI | dependent_addr_4_63_32 |
| 12 | 2:0 | OR_CACHE_POLICY | cache_policy0 |
| 12 | 7:5 | OR_CACHE_POLICY | cache_policy1 |
| 12 | 12:10 | OR_CACHE_POLICY | cache_policy2 |
| 12 | 17:15 | OR_CACHE_POLICY | cache_policy3 |
| 12 | 22:20 | OR_CACHE_POLICY | cache_policy4 |
| 13 | 31:0 | OR_RESERVED_DW13 | reserved_dw13 |
| 14 | 31:0 | OR_COMPLETION_SIGNAL_LO | completion_signal_31_0 |
| 15 | 31:0 | OR_COMPLETION_SIGNAL_HI | completion_signal_63_32 |

## 4. PM4 packet definitions used by the kernel

A type-3 header is `(3 << 30) | (opcode << 8) | ((count_of_body_dwords - 1) << 16)`; bit 1 marks a compute-shader packet and
bit 0 enables predication. The table lists the opcodes and, after each opcode, the fields and constants of its body
dwords.

| Name | Kind | Value |
|---|---|---|
| PACKET3_NOP | opcode | 0x10 |
| PACKET3_SET_BASE | opcode | 0x11 |
| PACKET3_BASE_INDEX | field | starts at bit 0 |
| CE_PARTITION_BASE | constant | 3 |
| PACKET3_CLEAR_STATE | opcode | 0x12 |
| PACKET3_INDEX_BUFFER_SIZE | opcode | 0x13 |
| PACKET3_DISPATCH_DIRECT | opcode | 0x15 |
| PACKET3_DISPATCH_INDIRECT | opcode | 0x16 |
| PACKET3_INDIRECT_BUFFER_END | opcode | 0x17 |
| PACKET3_INDIRECT_BUFFER_CNST_END | opcode | 0x19 |
| PACKET3_ATOMIC_GDS | opcode | 0x1D |
| PACKET3_ATOMIC_MEM | opcode | 0x1E |
| PACKET3_ATOMIC_MEM__ATOMIC | field | bits 6:0 |
| PACKET3_ATOMIC_MEM__COMMAND | field | bits 11:8 |
| PACKET3_ATOMIC_MEM__CACHE_POLICY | field | bits 26:25 |
| PACKET3_ATOMIC_MEM__ADDR_LO | field | whole dword |
| PACKET3_ATOMIC_MEM__ADDR_HI | field | whole dword |
| PACKET3_ATOMIC_MEM__SRC_DATA_LO | field | whole dword |
| PACKET3_ATOMIC_MEM__SRC_DATA_HI | field | whole dword |
| PACKET3_ATOMIC_MEM__CMP_DATA_LO | field | whole dword |
| PACKET3_ATOMIC_MEM__CMP_DATA_HI | field | whole dword |
| PACKET3_ATOMIC_MEM__LOOP_INTERVAL | field | bits 12:0 |
| PACKET3_ATOMIC_MEM__COMMAND__SINGLE_PASS_ATOMIC | constant | 0 |
| PACKET3_ATOMIC_MEM__COMMAND__LOOP_UNTIL_COMPARE_SATISFIED | constant | 1 |
| PACKET3_ATOMIC_MEM__COMMAND__WAIT_FOR_WRITE_CONFIRMATION | constant | 2 |
| PACKET3_ATOMIC_MEM__COMMAND__SEND_AND_CONTINUE | constant | 3 |
| PACKET3_ATOMIC_MEM__CACHE_POLICY__LRU | constant | 0 |
| PACKET3_ATOMIC_MEM__CACHE_POLICY__STREAM | constant | 1 |
| PACKET3_ATOMIC_MEM__CACHE_POLICY__NOA | constant | 2 |
| PACKET3_ATOMIC_MEM__CACHE_POLICY__BYPASS | constant | 3 |
| PACKET3_OCCLUSION_QUERY | opcode | 0x1F |
| PACKET3_SET_PREDICATION | opcode | 0x20 |
| PACKET3_REG_RMW | opcode | 0x21 |
| PACKET3_COND_EXEC | opcode | 0x22 |
| PACKET3_PRED_EXEC | opcode | 0x23 |
| PACKET3_DRAW_INDIRECT | opcode | 0x24 |
| PACKET3_DRAW_INDEX_INDIRECT | opcode | 0x25 |
| PACKET3_INDEX_BASE | opcode | 0x26 |
| PACKET3_DRAW_INDEX_2 | opcode | 0x27 |
| PACKET3_CONTEXT_CONTROL | opcode | 0x28 |
| PACKET3_INDEX_TYPE | opcode | 0x2A |
| PACKET3_DRAW_INDIRECT_MULTI | opcode | 0x2C |
| PACKET3_DRAW_INDEX_AUTO | opcode | 0x2D |
| PACKET3_NUM_INSTANCES | opcode | 0x2F |
| PACKET3_DRAW_INDEX_MULTI_AUTO | opcode | 0x30 |
| PACKET3_INDIRECT_BUFFER_PRIV | opcode | 0x32 |
| PACKET3_INDIRECT_BUFFER_CNST | opcode | 0x33 |
| PACKET3_COND_INDIRECT_BUFFER_CNST | opcode | 0x33 |
| PACKET3_STRMOUT_BUFFER_UPDATE | opcode | 0x34 |
| PACKET3_DRAW_INDEX_OFFSET_2 | opcode | 0x35 |
| PACKET3_DRAW_PREAMBLE | opcode | 0x36 |
| PACKET3_WRITE_DATA | opcode | 0x37 |
| WRITE_DATA_DST_SEL | field | starts at bit 8 |
| WR_ONE_ADDR | flag | value 1 at bit 16 |
| WR_CONFIRM | flag | value 1 at bit 20 |
| WRITE_DATA_CACHE_POLICY | field | starts at bit 25 |
| WRITE_DATA_ENGINE_SEL | field | starts at bit 30 |
| PACKET3_WRITE_DATA__DST_SEL | field | bits 11:8 |
| PACKET3_WRITE_DATA__ADDR_INCR | field | bits 16:16 |
| PACKET3_WRITE_DATA__WR_CONFIRM | field | bits 20:20 |
| PACKET3_WRITE_DATA__CACHE_POLICY | field | bits 26:25 |
| PACKET3_WRITE_DATA__DST_MMREG_ADDR | field | bits 17:0 |
| PACKET3_WRITE_DATA__DST_GDS_ADDR | field | bits 15:0 |
| PACKET3_WRITE_DATA__DST_MEM_ADDR_LO | field | bits 31:2 |
| PACKET3_WRITE_DATA__DST_MEM_ADDR_HI | field | whole dword |
| PACKET3_WRITE_DATA__MODE | field | bits 21:21 |
| PACKET3_WRITE_DATA__AID_ID | field | bits 23:22 |
| PACKET3_WRITE_DATA__TEMPORAL | field | bits 25:24 |
| PACKET3_WRITE_DATA__DST_MMREG_ADDR_LO | field | whole dword |
| PACKET3_WRITE_DATA__DST_MMREG_ADDR_HI | field | bits 7:0 |
| PACKET3_WRITE_DATA__DST_SEL__MEM_MAPPED_REGISTER | constant | 0 |
| PACKET3_WRITE_DATA__DST_SEL__TC_L2 | constant | 2 |
| PACKET3_WRITE_DATA__DST_SEL__GDS | constant | 3 |
| PACKET3_WRITE_DATA__DST_SEL__MEMORY | constant | 5 |
| PACKET3_WRITE_DATA__DST_SEL__MEMORY_MAPPED_ADC_PERSISTENT_STATE | constant | 6 |
| PACKET3_WRITE_DATA__ADDR_INCR__INCREMENT_ADDRESS | constant | 0 |
| PACKET3_WRITE_DATA__ADDR_INCR__DO_NOT_INCREMENT_ADDRESS | constant | 1 |
| PACKET3_WRITE_DATA__WR_CONFIRM__DO_NOT_WAIT_FOR_WRITE_CONFIRMATION | constant | 0 |
| PACKET3_WRITE_DATA__WR_CONFIRM__WAIT_FOR_WRITE_CONFIRMATION | constant | 1 |
| PACKET3_WRITE_DATA__MODE__PF_VF_DISABLED | constant | 0 |
| PACKET3_WRITE_DATA__MODE__PF_VF_ENABLED | constant | 1 |
| PACKET3_WRITE_DATA__TEMPORAL__RT | constant | 0 |
| PACKET3_WRITE_DATA__TEMPORAL__NT | constant | 1 |
| PACKET3_WRITE_DATA__TEMPORAL__HT | constant | 2 |
| PACKET3_WRITE_DATA__TEMPORAL__LU | constant | 3 |
| PACKET3_WRITE_DATA__CACHE_POLICY__LRU | constant | 0 |
| PACKET3_WRITE_DATA__CACHE_POLICY__STREAM | constant | 1 |
| PACKET3_WRITE_DATA__CACHE_POLICY__NOA | constant | 2 |
| PACKET3_WRITE_DATA__CACHE_POLICY__BYPASS | constant | 3 |
| PACKET3_DRAW_INDEX_INDIRECT_MULTI | opcode | 0x38 |
| PACKET3_MEM_SEMAPHORE | opcode | 0x39 |
| PACKET3_SEM_USE_MAILBOX | flag | value 0x1 at bit 16 |
| PACKET3_SEM_SEL_SIGNAL_TYPE | flag | value 0x1 at bit 20 (0 = increment, 1 = write 1) |
| PACKET3_SEM_SEL_SIGNAL | flag | value 0x6 at bit 29 |
| PACKET3_SEM_SEL_WAIT | flag | value 0x7 at bit 29 |
| PACKET3_DRAW_INDEX_MULTI_INST | opcode | 0x3A |
| PACKET3_COPY_DW | opcode | 0x3B |
| PACKET3_WAIT_REG_MEM | opcode | 0x3C |
| WAIT_REG_MEM_FUNCTION | field | starts at bit 0 |
| WAIT_REG_MEM_MEM_SPACE | field | starts at bit 4 |
| WAIT_REG_MEM_OPERATION | field | starts at bit 6 |
| WAIT_REG_MEM_ENGINE | field | starts at bit 8 |
| PACKET3_WAIT_REG_MEM__FUNCTION | field | bits 2:0 |
| PACKET3_WAIT_REG_MEM__MEM_SPACE | field | bits 5:4 |
| PACKET3_WAIT_REG_MEM__OPERATION | field | bits 7:6 |
| PACKET3_WAIT_REG_MEM__MES_INTR_PIPE | field | bits 23:22 |
| PACKET3_WAIT_REG_MEM__MES_ACTION | field | bits 24:24 |
| PACKET3_WAIT_REG_MEM__CACHE_POLICY | field | bits 26:25 |
| PACKET3_WAIT_REG_MEM__TEMPORAL | field | bits 26:25 |
| PACKET3_WAIT_REG_MEM__MEM_POLL_ADDR_LO | field | bits 31:2 |
| PACKET3_WAIT_REG_MEM__REG_POLL_ADDR | field | starts at bit 0 |
| PACKET3_WAIT_REG_MEM__REG_WRITE_ADDR1 | field | starts at bit 0 |
| PACKET3_WAIT_REG_MEM__MEM_POLL_ADDR_HI | field | whole dword |
| PACKET3_WAIT_REG_MEM__REG_WRITE_ADDR2 | field | bits 17:0 |
| PACKET3_WAIT_REG_MEM__REFERENCE | field | whole dword |
| PACKET3_WAIT_REG_MEM__MASK | field | whole dword |
| PACKET3_WAIT_REG_MEM__POLL_INTERVAL | field | bits 15:0 |
| PACKET3_WAIT_REG_MEM__OPTIMIZE_ACE_OFFLOAD_MODE | field | bits 31:31 |
| PACKET3_WAIT_REG_MEM__FUNCTION__ALWAYS_PASS | constant | 0 |
| PACKET3_WAIT_REG_MEM__FUNCTION__LESS_THAN_REF_VALUE | constant | 1 |
| PACKET3_WAIT_REG_MEM__FUNCTION__LESS_THAN_EQUAL_TO_THE_REF_VALUE | constant | 2 |
| PACKET3_WAIT_REG_MEM__FUNCTION__EQUAL_TO_THE_REFERENCE_VALUE | constant | 3 |
| PACKET3_WAIT_REG_MEM__FUNCTION__NOT_EQUAL_REFERENCE_VALUE | constant | 4 |
| PACKET3_WAIT_REG_MEM__FUNCTION__GREATER_THAN_OR_EQUAL_REFERENCE_VALUE | constant | 5 |
| PACKET3_WAIT_REG_MEM__FUNCTION__GREATER_THAN_REFERENCE_VALUE | constant | 6 |
| PACKET3_WAIT_REG_MEM__MEM_SPACE__REGISTER_SPACE | constant | 0 |
| PACKET3_WAIT_REG_MEM__MEM_SPACE__MEMORY_SPACE | constant | 1 |
| PACKET3_WAIT_REG_MEM__OPERATION__WAIT_REG_MEM | constant | 0 |
| PACKET3_WAIT_REG_MEM__OPERATION__WR_WAIT_WR_REG | constant | 1 |
| PACKET3_WAIT_REG_MEM__OPERATION__WAIT_MEM_PREEMPTABLE | constant | 3 |
| PACKET3_WAIT_REG_MEM__CACHE_POLICY__LRU | constant | 0 |
| PACKET3_WAIT_REG_MEM__CACHE_POLICY__STREAM | constant | 1 |
| PACKET3_WAIT_REG_MEM__CACHE_POLICY__NOA | constant | 2 |
| PACKET3_WAIT_REG_MEM__CACHE_POLICY__BYPASS | constant | 3 |
| PACKET3_WAIT_REG_MEM__TEMPORAL__RT | constant | 0 |
| PACKET3_WAIT_REG_MEM__TEMPORAL__NT | constant | 1 |
| PACKET3_WAIT_REG_MEM__TEMPORAL__HT | constant | 2 |
| PACKET3_WAIT_REG_MEM__TEMPORAL__LU | constant | 3 |
| PACKET3_INDIRECT_BUFFER | opcode | 0x3F |
| INDIRECT_BUFFER_VALID | flag | value 1 at bit 23 |
| INDIRECT_BUFFER_CACHE_POLICY | field | starts at bit 28 |
| INDIRECT_BUFFER_PRE_ENB | field | starts at bit 21 |
| INDIRECT_BUFFER_PRE_RESUME | field | starts at bit 30 |
| PACKET3_INDIRECT_BUFFER__IB_BASE_LO | field | bits 31:2 |
| PACKET3_INDIRECT_BUFFER__IB_BASE_HI | field | whole dword |
| PACKET3_INDIRECT_BUFFER__IB_SIZE | field | bits 19:0 |
| PACKET3_INDIRECT_BUFFER__CHAIN | field | bits 20:20 |
| PACKET3_INDIRECT_BUFFER__OFFLOAD_POLLING | field | bits 21:21 |
| PACKET3_INDIRECT_BUFFER__VALID | field | bits 23:23 |
| PACKET3_INDIRECT_BUFFER__VMID | field | bits 27:24 |
| PACKET3_INDIRECT_BUFFER__CACHE_POLICY | field | bits 29:28 |
| PACKET3_INDIRECT_BUFFER__TEMPORAL | field | bits 29:28 |
| PACKET3_INDIRECT_BUFFER__PRIV | field | bits 31:31 |
| PACKET3_INDIRECT_BUFFER__TEMPORAL__RT | constant | 0 |
| PACKET3_INDIRECT_BUFFER__TEMPORAL__NT | constant | 1 |
| PACKET3_INDIRECT_BUFFER__TEMPORAL__HT | constant | 2 |
| PACKET3_INDIRECT_BUFFER__TEMPORAL__LU | constant | 3 |
| PACKET3_INDIRECT_BUFFER__CACHE_POLICY__LRU | constant | 0 |
| PACKET3_INDIRECT_BUFFER__CACHE_POLICY__STREAM | constant | 1 |
| PACKET3_INDIRECT_BUFFER__CACHE_POLICY__NOA | constant | 2 |
| PACKET3_INDIRECT_BUFFER__CACHE_POLICY__BYPASS | constant | 3 |
| PACKET3_COND_INDIRECT_BUFFER | opcode | 0x3F |
| PACKET3_COPY_DATA | opcode | 0x40 |
| PACKET3_COPY_DATA__SRC_SEL | field | bits 3:0 |
| PACKET3_COPY_DATA__DST_SEL | field | bits 11:8 |
| PACKET3_COPY_DATA__SRC_CACHE_POLICY | field | bits 14:13 |
| PACKET3_COPY_DATA__SRC_TEMPORAL | field | bits 14:13 |
| PACKET3_COPY_DATA__COUNT_SEL | field | bits 16:16 |
| PACKET3_COPY_DATA__WR_CONFIRM | field | bits 20:20 |
| PACKET3_COPY_DATA__DST_CACHE_POLICY | field | bits 26:25 |
| PACKET3_COPY_DATA__PQ_EXE_STATUS | field | bits 29:29 |
| PACKET3_COPY_DATA__SRC_REG_OFFSET | field | bits 17:0 |
| PACKET3_COPY_DATA__SRC_32B_ADDR_LO | field | bits 31:2 |
| PACKET3_COPY_DATA__SRC_64B_ADDR_LO | field | bits 31:3 |
| PACKET3_COPY_DATA__SRC_GDS_ADDR_LO | field | bits 15:0 |
| PACKET3_COPY_DATA__IMM_DATA | field | whole dword |
| PACKET3_COPY_DATA__SRC_MEMTC_ADDR_HI | field | whole dword |
| PACKET3_COPY_DATA__SRC_IMM_DATA | field | whole dword |
| PACKET3_COPY_DATA__DST_REG_OFFSET | field | bits 17:0 |
| PACKET3_COPY_DATA__DST_32B_ADDR_LO | field | bits 31:2 |
| PACKET3_COPY_DATA__DST_64B_ADDR_LO | field | bits 31:3 |
| PACKET3_COPY_DATA__DST_GDS_ADDR_LO | field | bits 15:0 |
| PACKET3_COPY_DATA__DST_ADDR_HI | field | whole dword |
| PACKET3_COPY_DATA__MODE | field | bits 21:21 |
| PACKET3_COPY_DATA__AID_ID | field | bits 24:23 |
| PACKET3_COPY_DATA__DST_TEMPORAL | field | bits 26:25 |
| PACKET3_COPY_DATA__SRC_REG_OFFSET_LO | field | whole dword |
| PACKET3_COPY_DATA__SRC_REG_OFFSET_HI | field | bits 7:0 |
| PACKET3_COPY_DATA__DST_REG_OFFSET_LO | field | whole dword |
| PACKET3_COPY_DATA__DST_REG_OFFSET_HI | field | bits 7:0 |
| PACKET3_COPY_DATA__SRC_SEL__MEM_MAPPED_REGISTER | constant | 0 |
| PACKET3_COPY_DATA__SRC_SEL__TC_L2_OBSOLETE | constant | 1 |
| PACKET3_COPY_DATA__SRC_SEL__TC_L2 | constant | 2 |
| PACKET3_COPY_DATA__SRC_SEL__GDS | constant | 3 |
| PACKET3_COPY_DATA__SRC_SEL__PERFCOUNTERS | constant | 4 |
| PACKET3_COPY_DATA__SRC_SEL__IMMEDIATE_DATA | constant | 5 |
| PACKET3_COPY_DATA__SRC_SEL__ATOMIC_RETURN_DATA | constant | 6 |
| PACKET3_COPY_DATA__SRC_SEL__GDS_ATOMIC_RETURN_DATA0 | constant | 7 |
| PACKET3_COPY_DATA__SRC_SEL__GDS_ATOMIC_RETURN_DATA1 | constant | 8 |
| PACKET3_COPY_DATA__SRC_SEL__GPU_CLOCK_COUNT | constant | 9 |
| PACKET3_COPY_DATA__SRC_SEL__SYSTEM_CLOCK_COUNT | constant | 10 |
| PACKET3_COPY_DATA__DST_SEL__MEM_MAPPED_REGISTER | constant | 0 |
| PACKET3_COPY_DATA__DST_SEL__TC_L2 | constant | 2 |
| PACKET3_COPY_DATA__DST_SEL__GDS | constant | 3 |
| PACKET3_COPY_DATA__DST_SEL__PERFCOUNTERS | constant | 4 |
| PACKET3_COPY_DATA__DST_SEL__TC_L2_OBSOLETE | constant | 5 |
| PACKET3_COPY_DATA__DST_SEL__MEM_MAPPED_REG_DC | constant | 6 |
| PACKET3_COPY_DATA__SRC_TEMPORAL__RT | constant | 0 |
| PACKET3_COPY_DATA__SRC_TEMPORAL__NT | constant | 1 |
| PACKET3_COPY_DATA__SRC_TEMPORAL__HT | constant | 2 |
| PACKET3_COPY_DATA__SRC_TEMPORAL__LU | constant | 3 |
| PACKET3_COPY_DATA__SRC_CACHE_POLICY__LRU | constant | 0 |
| PACKET3_COPY_DATA__SRC_CACHE_POLICY__STREAM | constant | 1 |
| PACKET3_COPY_DATA__SRC_CACHE_POLICY__NOA | constant | 2 |
| PACKET3_COPY_DATA__SRC_CACHE_POLICY__BYPASS | constant | 3 |
| PACKET3_COPY_DATA__COUNT_SEL__32_BITS_OF_DATA | constant | 0 |
| PACKET3_COPY_DATA__COUNT_SEL__64_BITS_OF_DATA | constant | 1 |
| PACKET3_COPY_DATA__WR_CONFIRM__DO_NOT_WAIT_FOR_CONFIRMATION | constant | 0 |
| PACKET3_COPY_DATA__WR_CONFIRM__WAIT_FOR_CONFIRMATION | constant | 1 |
| PACKET3_COPY_DATA__MODE__PF_VF_DISABLED | constant | 0 |
| PACKET3_COPY_DATA__MODE__PF_VF_ENABLED | constant | 1 |
| PACKET3_COPY_DATA__DST_TEMPORAL__RT | constant | 0 |
| PACKET3_COPY_DATA__DST_TEMPORAL__NT | constant | 1 |
| PACKET3_COPY_DATA__DST_TEMPORAL__HT | constant | 2 |
| PACKET3_COPY_DATA__DST_TEMPORAL__LU | constant | 3 |
| PACKET3_COPY_DATA__DST_CACHE_POLICY__LRU | constant | 0 |
| PACKET3_COPY_DATA__DST_CACHE_POLICY__STREAM | constant | 1 |
| PACKET3_COPY_DATA__DST_CACHE_POLICY__NOA | constant | 2 |
| PACKET3_COPY_DATA__DST_CACHE_POLICY__BYPASS | constant | 3 |
| PACKET3_COPY_DATA__PQ_EXE_STATUS__DEFAULT | constant | 0 |
| PACKET3_COPY_DATA__PQ_EXE_STATUS__PHASE_UPDATE | constant | 1 |
| PACKET3_CP_DMA | opcode | 0x41 |
| PACKET3_PFP_SYNC_ME | opcode | 0x42 |
| PACKET3_SURFACE_SYNC | opcode | 0x43 |
| PACKET3_ME_INITIALIZE | opcode | 0x44 |
| PACKET3_COND_WRITE | opcode | 0x45 |
| PACKET3_EVENT_WRITE | opcode | 0x46 |
| EVENT_TYPE | field | starts at bit 0 |
| EVENT_INDEX | field | starts at bit 8 |
| PACKET3_EVENT_WRITE__EVENT_TYPE | field | bits 5:0 |
| PACKET3_EVENT_WRITE__EVENT_INDEX | field | bits 11:8 |
| PACKET3_EVENT_WRITE__SAMP_PLST_CNTR_MODE | field | bits 30:29 |
| PACKET3_EVENT_WRITE__OFFLOAD_ENABLE | field | bits 0:0 |
| PACKET3_EVENT_WRITE__ADDRESS_LO | field | bits 31:3 |
| PACKET3_EVENT_WRITE__ADDRESS_HI | field | whole dword |
| PACKET3_EVENT_WRITE__EVENT_INDEX__OTHER | constant | 0 |
| PACKET3_EVENT_WRITE__EVENT_INDEX__SAMPLE_PIPELINESTAT | constant | 2 |
| PACKET3_EVENT_WRITE__EVENT_INDEX__CS_PARTIAL_FLUSH | constant | 4 |
| PACKET3_EVENT_WRITE__EVENT_INDEX__SAMPLE_STREAMOUTSTATS | constant | 8 |
| PACKET3_EVENT_WRITE__EVENT_INDEX__SAMPLE_STREAMOUTSTATS1 | constant | 9 |
| PACKET3_EVENT_WRITE__EVENT_INDEX__SAMPLE_STREAMOUTSTATS2 | constant | 10 |
| PACKET3_EVENT_WRITE__EVENT_INDEX__SAMPLE_STREAMOUTSTATS3 | constant | 11 |
| PACKET3_EVENT_WRITE__SAMP_PLST_CNTR_MODE__LEGACY_MODE | constant | 0 |
| PACKET3_EVENT_WRITE__SAMP_PLST_CNTR_MODE__MIXED_MODE1 | constant | 1 |
| PACKET3_EVENT_WRITE__SAMP_PLST_CNTR_MODE__NEW_MODE | constant | 2 |
| PACKET3_EVENT_WRITE__SAMP_PLST_CNTR_MODE__MIXED_MODE3 | constant | 3 |
| PACKET3_EVENT_WRITE_EOP | opcode | 0x47 |
| PACKET3_EVENT_WRITE_EOS | opcode | 0x48 |
| PACKET3_RELEASE_MEM | opcode | 0x49 |
| PACKET3_RELEASE_MEM_EVENT_TYPE | field | starts at bit 0 |
| PACKET3_RELEASE_MEM_EVENT_INDEX | field | starts at bit 8 |
| PACKET3_RELEASE_MEM_GCR_GLM_WB | flag | value 1 at bit 12 |
| PACKET3_RELEASE_MEM_GCR_GLM_INV | flag | value 1 at bit 13 |
| PACKET3_RELEASE_MEM_GCR_GLV_INV | flag | value 1 at bit 14 |
| PACKET3_RELEASE_MEM_GCR_GL1_INV | flag | value 1 at bit 15 |
| PACKET3_RELEASE_MEM_GCR_GL2_US | flag | value 1 at bit 16 |
| PACKET3_RELEASE_MEM_GCR_GL2_RANGE | flag | value 1 at bit 17 |
| PACKET3_RELEASE_MEM_GCR_GL2_DISCARD | flag | value 1 at bit 19 |
| PACKET3_RELEASE_MEM_GCR_GL2_INV | flag | value 1 at bit 20 |
| PACKET3_RELEASE_MEM_GCR_GL2_WB | flag | value 1 at bit 21 |
| PACKET3_RELEASE_MEM_GCR_SEQ | flag | value 1 at bit 22 |
| PACKET3_RELEASE_MEM_CACHE_POLICY | field | starts at bit 25 |
| PACKET3_RELEASE_MEM_EXECUTE | flag | value 1 at bit 28 |
| PACKET3_RELEASE_MEM_DATA_SEL | field | starts at bit 29 |
| PACKET3_RELEASE_MEM_INT_SEL | field | starts at bit 24 |
| PACKET3_RELEASE_MEM_DST_SEL | field | starts at bit 16 |
| PACKET3_PREAMBLE_CNTL | opcode | 0x4A |
| PACKET3_PREAMBLE_BEGIN_CLEAR_STATE | flag | value 2 at bit 28 |
| PACKET3_PREAMBLE_END_CLEAR_STATE | flag | value 3 at bit 28 |
| PACKET3_DMA_DATA | opcode | 0x50 |
| PACKET3_DMA_DATA_ENGINE | field | starts at bit 0 |
| PACKET3_DMA_DATA_SRC_CACHE_POLICY | field | starts at bit 13 |
| PACKET3_DMA_DATA_DST_SEL | field | starts at bit 20 |
| PACKET3_DMA_DATA_DST_CACHE_POLICY | field | starts at bit 25 |
| PACKET3_DMA_DATA_SRC_SEL | field | starts at bit 29 |
| PACKET3_DMA_DATA_CP_SYNC | flag | value 1 at bit 31 |
| PACKET3_DMA_DATA_CMD_SAS | flag | value 1 at bit 26 |
| PACKET3_DMA_DATA_CMD_DAS | flag | value 1 at bit 27 |
| PACKET3_DMA_DATA_CMD_SAIC | flag | value 1 at bit 28 |
| PACKET3_DMA_DATA_CMD_DAIC | flag | value 1 at bit 29 |
| PACKET3_DMA_DATA_CMD_RAW_WAIT | flag | value 1 at bit 30 |
| PACKET3_CONTEXT_REG_RMW | opcode | 0x51 |
| PACKET3_GFX_CNTX_UPDATE | opcode | 0x52 |
| PACKET3_BLK_CNTX_UPDATE | opcode | 0x53 |
| PACKET3_INCR_UPDT_STATE | opcode | 0x55 |
| PACKET3_ACQUIRE_MEM | opcode | 0x58 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GLI_INV | field | starts at bit 0 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GL1_RANGE | field | starts at bit 2 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GLM_WB | field | starts at bit 4 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GLM_INV | field | starts at bit 5 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GLK_WB | field | starts at bit 6 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GLK_INV | field | starts at bit 7 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GLV_INV | field | starts at bit 8 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GL1_INV | field | starts at bit 9 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GL2_US | field | starts at bit 10 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GL2_RANGE | field | starts at bit 11 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GL2_DISCARD | field | starts at bit 13 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GL2_INV | field | starts at bit 14 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_GL2_WB | field | starts at bit 15 |
| PACKET3_ACQUIRE_MEM_GCR_CNTL_SEQ | field | starts at bit 16 |
| PACKET3_ACQUIRE_MEM_GCR_RANGE_IS_PA | flag | value 1 at bit 18 |
| PACKET3_ACQUIRE_MEM__COHER_SIZE | field | whole dword |
| PACKET3_ACQUIRE_MEM__COHER_SIZE_HI | field | bits 7:0 |
| PACKET3_ACQUIRE_MEM__COHER_BASE_LO | field | whole dword |
| PACKET3_ACQUIRE_MEM__COHER_BASE_HI | field | bits 23:0 |
| PACKET3_ACQUIRE_MEM__POLL_INTERVAL | field | bits 15:0 |
| PACKET3_ACQUIRE_MEM__GCR_CNTL | field | bits 18:0 |
| PACKET3_REWIND | opcode | 0x59 |
| PACKET3_INTERRUPT | opcode | 0x5A |
| PACKET3_GEN_PDEPTE | opcode | 0x5B |
| PACKET3_INDIRECT_BUFFER_PASID | opcode | 0x5C |
| PACKET3_PRIME_UTCL2 | opcode | 0x5D |
| PACKET3_LOAD_UCONFIG_REG | opcode | 0x5E |
| PACKET3_LOAD_SH_REG | opcode | 0x5F |
| PACKET3_LOAD_CONFIG_REG | opcode | 0x60 |
| PACKET3_LOAD_CONTEXT_REG | opcode | 0x61 |
| PACKET3_LOAD_COMPUTE_STATE | opcode | 0x62 |
| PACKET3_LOAD_SH_REG_INDEX | opcode | 0x63 |
| PACKET3_SET_CONFIG_REG | opcode | 0x68 |
| PACKET3_SET_CONFIG_REG_START | opcode | 0x00002000 |
| PACKET3_SET_CONFIG_REG_END | opcode | 0x00002c00 |
| PACKET3_SET_CONTEXT_REG | opcode | 0x69 |
| PACKET3_SET_CONTEXT_REG_START | opcode | 0x0000a000 |
| PACKET3_SET_CONTEXT_REG_END | opcode | 0x0000a400 |
| PACKET3_SET_CONTEXT_REG_INDEX | opcode | 0x6A |
| PACKET3_SET_VGPR_REG_DI_MULTI | opcode | 0x71 |
| PACKET3_SET_SH_REG_DI | opcode | 0x72 |
| PACKET3_SET_CONTEXT_REG_INDIRECT | opcode | 0x73 |
| PACKET3_SET_SH_REG_DI_MULTI | opcode | 0x74 |
| PACKET3_GFX_PIPE_LOCK | opcode | 0x75 |
| PACKET3_SET_SH_REG | opcode | 0x76 |
| PACKET3_SET_SH_REG_START | opcode | 0x00002c00 |
| PACKET3_SET_SH_REG_END | opcode | 0x00003000 |
| PACKET3_SET_SH_REG__REG_OFFSET | field | bits 15:0 |
| PACKET3_SET_SH_REG__VMID_SHIFT | field | bits 27:23 |
| PACKET3_SET_SH_REG__INDEX | field | bits 31:28 |
| PACKET3_SET_SH_REG__INDEX__DEFAULT | constant | 0 |
| PACKET3_SET_SH_REG__INDEX__INSERT_VMID | constant | 1 |
| PACKET3_SET_SH_REG_OFFSET | opcode | 0x77 |
| PACKET3_SET_QUEUE_REG | opcode | 0x78 |
| PACKET3_SET_UCONFIG_REG | opcode | 0x79 |
| PACKET3_SET_UCONFIG_REG_START | opcode | 0x0000c000 |
| PACKET3_SET_UCONFIG_REG_END | opcode | 0x0000c400 |
| PACKET3_SET_UCONFIG_REG__REG_OFFSET | field | bits 15:0 |
| PACKET3_SET_UCONFIG_REG_INDEX | opcode | 0x7A |
| PACKET3_FORWARD_HEADER | opcode | 0x7C |
| PACKET3_SCRATCH_RAM_WRITE | opcode | 0x7D |
| PACKET3_SCRATCH_RAM_READ | opcode | 0x7E |
| PACKET3_LOAD_CONST_RAM | opcode | 0x80 |
| PACKET3_WRITE_CONST_RAM | opcode | 0x81 |
| PACKET3_DUMP_CONST_RAM | opcode | 0x83 |
| PACKET3_INCREMENT_CE_COUNTER | opcode | 0x84 |
| PACKET3_INCREMENT_DE_COUNTER | opcode | 0x85 |
| PACKET3_WAIT_ON_CE_COUNTER | opcode | 0x86 |
| PACKET3_WAIT_ON_DE_COUNTER_DIFF | opcode | 0x88 |
| PACKET3_SWITCH_BUFFER | opcode | 0x8B |
| PACKET3_DISPATCH_DRAW_PREAMBLE | opcode | 0x8C |
| PACKET3_DISPATCH_DRAW_PREAMBLE_ACE | opcode | 0x8C |
| PACKET3_DISPATCH_DRAW | opcode | 0x8D |
| PACKET3_DISPATCH_DRAW_ACE | opcode | 0x8D |
| PACKET3_GET_LOD_STATS | opcode | 0x8E |
| PACKET3_DRAW_MULTI_PREAMBLE | opcode | 0x8F |
| PACKET3_FRAME_CONTROL | opcode | 0x90 |
| FRAME_TMZ | flag | value 1 at bit 0 |
| FRAME_CMD | field | starts at bit 28 |
| PACKET3_INDEX_ATTRIBUTES_INDIRECT | opcode | 0x91 |
| PACKET3_WAIT_REG_MEM64 | opcode | 0x93 |
| PACKET3_COND_PREEMPT | opcode | 0x94 |
| PACKET3_HDP_FLUSH | opcode | 0x95 |
| PACKET3_COPY_DATA_RB | opcode | 0x96 |
| PACKET3_INVALIDATE_TLBS | opcode | 0x98 |
| PACKET3_INVALIDATE_TLBS_DST_SEL | field | starts at bit 0 |
| PACKET3_INVALIDATE_TLBS_ALL_HUB | field | starts at bit 4 |
| PACKET3_INVALIDATE_TLBS_PASID | field | starts at bit 5 |
| PACKET3_INVALIDATE_TLBS_FLUSH_TYPE | field | starts at bit 29 |
| PACKET3_AQL_PACKET | opcode | 0x99 |
| PACKET3_DMA_DATA_FILL_MULTI | opcode | 0x9A |
| PACKET3_SET_SH_REG_INDEX | opcode | 0x9B |
| PACKET3_DRAW_INDIRECT_COUNT_MULTI | opcode | 0x9C |
| PACKET3_DRAW_INDEX_INDIRECT_COUNT_MULTI | opcode | 0x9D |
| PACKET3_DUMP_CONST_RAM_OFFSET | opcode | 0x9E |
| PACKET3_LOAD_CONTEXT_REG_INDEX | opcode | 0x9F |
| PACKET3_SET_RESOURCES | opcode | 0xA0 |
| PACKET3_SET_RESOURCES_VMID_MASK | field | starts at bit 0 |
| PACKET3_SET_RESOURCES_UNMAP_LATENTY | field | starts at bit 16 |
| PACKET3_SET_RESOURCES_QUEUE_TYPE | field | starts at bit 29 |
| PACKET3_MAP_PROCESS | opcode | 0xA1 |
| PACKET3_MAP_QUEUES | opcode | 0xA2 |
| PACKET3_MAP_QUEUES_QUEUE_SEL | field | starts at bit 4 |
| PACKET3_MAP_QUEUES_VMID | field | starts at bit 8 |
| PACKET3_MAP_QUEUES_QUEUE | field | starts at bit 13 |
| PACKET3_MAP_QUEUES_PIPE | field | starts at bit 16 |
| PACKET3_MAP_QUEUES_ME | field | starts at bit 18 |
| PACKET3_MAP_QUEUES_QUEUE_TYPE | field | starts at bit 21 |
| PACKET3_MAP_QUEUES_ALLOC_FORMAT | field | starts at bit 24 |
| PACKET3_MAP_QUEUES_ENGINE_SEL | field | starts at bit 26 |
| PACKET3_MAP_QUEUES_NUM_QUEUES | field | starts at bit 29 |
| PACKET3_MAP_QUEUES_CHECK_DISABLE | field | starts at bit 1 |
| PACKET3_MAP_QUEUES_DOORBELL_OFFSET | field | starts at bit 2 |
| PACKET3_UNMAP_QUEUES | opcode | 0xA3 |
| PACKET3_UNMAP_QUEUES_ACTION | field | starts at bit 0 |
| PACKET3_UNMAP_QUEUES_QUEUE_SEL | field | starts at bit 4 |
| PACKET3_UNMAP_QUEUES_ENGINE_SEL | field | starts at bit 26 |
| PACKET3_UNMAP_QUEUES_NUM_QUEUES | field | starts at bit 29 |
| PACKET3_UNMAP_QUEUES_PASID | field | starts at bit 0 |
| PACKET3_UNMAP_QUEUES_DOORBELL_OFFSET0 | field | starts at bit 2 |
| PACKET3_UNMAP_QUEUES_DOORBELL_OFFSET1 | field | starts at bit 2 |
| PACKET3_UNMAP_QUEUES_RB_WPTR | field | starts at bit 0 |
| PACKET3_UNMAP_QUEUES_DOORBELL_OFFSET2 | field | starts at bit 2 |
| PACKET3_UNMAP_QUEUES_DOORBELL_OFFSET3 | field | starts at bit 2 |
| PACKET3_QUERY_STATUS | opcode | 0xA4 |
| PACKET3_QUERY_STATUS_CONTEXT_ID | field | starts at bit 0 |
| PACKET3_QUERY_STATUS_INTERRUPT_SEL | field | starts at bit 28 |
| PACKET3_QUERY_STATUS_COMMAND | field | starts at bit 30 |
| PACKET3_QUERY_STATUS_PASID | field | starts at bit 0 |
| PACKET3_QUERY_STATUS_DOORBELL_OFFSET | field | starts at bit 2 |
| PACKET3_QUERY_STATUS_ENG_SEL | field | starts at bit 25 |
| PACKET3_RUN_LIST | opcode | 0xA5 |
| PACKET3_MAP_PROCESS_VM | opcode | 0xA6 |
| PACKET3_RUN_CLEANER_SHADER | opcode | 0xD2 |
| PACKET3_SET_Q_PREEMPTION_MODE | opcode | 0xF0 |
| PACKET3_SET_Q_PREEMPTION_MODE_IB_VMID | field | starts at bit 0 |
| PACKET3_SET_Q_PREEMPTION_MODE_INIT_SHADOW_MEM | flag | value 1 at bit 0 |

## 5. Clear-state register values (GFX12)

The clear-state buffer handed to the RLC is built from these extents (see section 7 of the main document).

Extent `gfx12_SECT_CONTEXT_def_1`: first register index 0xa03e (context register byte offset 0x280f8), 34 registers.

| Register index | Byte offset | Value | Register |
|---|---|---|---|
| 0xa03e | 0x280f8 | 0x00000000 | SC_MEM_TEMPORAL |
| 0xa03f | 0x280fc | 0x00000000 | SC_MEM_SPEC_READ |
| 0xa040 | 0x28100 | 0x00000000 | PA_SC_VPORT_0_TL |
| 0xa041 | 0x28104 | 0x00000000 | PA_SC_VPORT_0_BR |
| 0xa042 | 0x28108 | 0x00000000 | PA_SC_VPORT_1_TL |
| 0xa043 | 0x2810c | 0x00000000 | PA_SC_VPORT_1_BR |
| 0xa044 | 0x28110 | 0x00000000 | PA_SC_VPORT_2_TL |
| 0xa045 | 0x28114 | 0x00000000 | PA_SC_VPORT_2_BR |
| 0xa046 | 0x28118 | 0x00000000 | PA_SC_VPORT_3_TL |
| 0xa047 | 0x2811c | 0x00000000 | PA_SC_VPORT_3_BR |
| 0xa048 | 0x28120 | 0x00000000 | PA_SC_VPORT_4_TL |
| 0xa049 | 0x28124 | 0x00000000 | PA_SC_VPORT_4_BR |
| 0xa04a | 0x28128 | 0x00000000 | PA_SC_VPORT_5_TL |
| 0xa04b | 0x2812c | 0x00000000 | PA_SC_VPORT_5_BR |
| 0xa04c | 0x28130 | 0x00000000 | PA_SC_VPORT_6_TL |
| 0xa04d | 0x28134 | 0x00000000 | PA_SC_VPORT_6_BR |
| 0xa04e | 0x28138 | 0x00000000 | PA_SC_VPORT_7_TL |
| 0xa04f | 0x2813c | 0x00000000 | PA_SC_VPORT_7_BR |
| 0xa050 | 0x28140 | 0x00000000 | PA_SC_VPORT_8_TL |
| 0xa051 | 0x28144 | 0x00000000 | PA_SC_VPORT_8_BR |
| 0xa052 | 0x28148 | 0x00000000 | PA_SC_VPORT_9_TL |
| 0xa053 | 0x2814c | 0x00000000 | PA_SC_VPORT_9_BR |
| 0xa054 | 0x28150 | 0x00000000 | PA_SC_VPORT_10_TL |
| 0xa055 | 0x28154 | 0x00000000 | PA_SC_VPORT_10_BR |
| 0xa056 | 0x28158 | 0x00000000 | PA_SC_VPORT_11_TL |
| 0xa057 | 0x2815c | 0x00000000 | PA_SC_VPORT_11_BR |
| 0xa058 | 0x28160 | 0x00000000 | PA_SC_VPORT_12_TL |
| 0xa059 | 0x28164 | 0x00000000 | PA_SC_VPORT_12_BR |
| 0xa05a | 0x28168 | 0x00000000 | PA_SC_VPORT_13_TL |
| 0xa05b | 0x2816c | 0x00000000 | PA_SC_VPORT_13_BR |
| 0xa05c | 0x28170 | 0x00000000 | PA_SC_VPORT_14_TL |
| 0xa05d | 0x28174 | 0x00000000 | PA_SC_VPORT_14_BR |
| 0xa05e | 0x28178 | 0x00000000 | PA_SC_VPORT_15_TL |
| 0xa05f | 0x2817c | 0x00000000 | PA_SC_VPORT_15_BR |

Extent `gfx12_SECT_CONTEXT_def_2`: first register index 0xa0cc (context register byte offset 0x28330), 2 registers.

| Register index | Byte offset | Value | Register |
|---|---|---|---|
| 0xa0cc | 0x28330 | 0x00000000 | PA_CL_PROG_NEAR_CLIP_Z |
| 0xa0cd | 0x28334 | 0x00000000 | PA_RATE_CNTL |

Extent `gfx12_SECT_CONTEXT_def_3`: first register index 0xa0d8 (context register byte offset 0x28360), 1 registers.

| Register index | Byte offset | Value | Register |
|---|---|---|---|
| 0xa0d8 | 0x28360 | 0x00000000 | CP_PERFMON_CNTX_CNTL |

Extent `gfx12_SECT_CONTEXT_def_4`: first register index 0xa0db (context register byte offset 0x2836c), 6 registers.

| Register index | Byte offset | Value | Register |
|---|---|---|---|
| 0xa0db | 0x2836c | 0x00000000 | CONTEXT_RESERVED_REG0 |
| 0xa0dc | 0x28370 | 0x00000000 | CONTEXT_RESERVED_REG1 |
| 0xa0dd | 0x28374 | 0x00000000 | PA_SC_CLIPRECT_0_EXT |
| 0xa0de | 0x28378 | 0x00000000 | PA_SC_CLIPRECT_1_EXT |
| 0xa0df | 0x2837c | 0x00000000 | PA_SC_CLIPRECT_2_EXT |
| 0xa0e0 | 0x28380 | 0x00000000 | PA_SC_CLIPRECT_3_EXT |

Extent `gfx12_SECT_CONTEXT_def_5`: first register index 0xa2e5 (context register byte offset 0x28b94), 11 registers.

| Register index | Byte offset | Value | Register |
|---|---|---|---|
| 0xa2e5 | 0x28b94 | 0x00000000 | PA_SC_HIZ_INFO |
| 0xa2e6 | 0x28b98 | 0x00000000 | PA_SC_HIS_INFO |
| 0xa2e7 | 0x28b9c | 0x00000000 | PA_SC_HIZ_BASE |
| 0xa2e8 | 0x28ba0 | 0x00000000 | PA_SC_HIZ_BASE_EXT |
| 0xa2e9 | 0x28ba4 | 0x00000000 | PA_SC_HIZ_SIZE_XY |
| 0xa2ea | 0x28ba8 | 0x00000000 | PA_SC_HIS_BASE |
| 0xa2eb | 0x28bac | 0x00000000 | PA_SC_HIS_BASE_EXT |
| 0xa2ec | 0x28bb0 | 0x00000000 | PA_SC_HIS_SIZE_XY |
| 0xa2ed | 0x28bb4 | 0x00000000 | PA_SC_BINNER_OUTPUT_TIMEOUT_CNTL |
| 0xa2ee | 0x28bb8 | 0x00000000 | PA_SC_BINNER_DYNAMIC_BATCH_LIMIT |
| 0xa2ef | 0x28bbc | 0x00000000 | PA_SC_HISZ_CONTROL |

Extent `gfx12_SECT_CONTEXT_def_6`: first register index 0xa3c0 (context register byte offset 0x28f00), 8 registers.

| Register index | Byte offset | Value | Register |
|---|---|---|---|
| 0xa3c0 | 0x28f00 | 0x00000000 | CB_MEM0_INFO |
| 0xa3c1 | 0x28f04 | 0x00000000 | CB_MEM1_INFO |
| 0xa3c2 | 0x28f08 | 0x00000000 | CB_MEM2_INFO |
| 0xa3c3 | 0x28f0c | 0x00000000 | CB_MEM3_INFO |
| 0xa3c4 | 0x28f10 | 0x00000000 | CB_MEM4_INFO |
| 0xa3c5 | 0x28f14 | 0x00000000 | CB_MEM5_INFO |
| 0xa3c6 | 0x28f18 | 0x00000000 | CB_MEM6_INFO |
| 0xa3c7 | 0x28f1c | 0x00000000 | CB_MEM7_INFO |

## 6. Firmware ids in the RLC table of contents

| Id | Name |
|---|---|
| 0 | INVALID |
| 1 | RLC_G_UCODE |
| 2 | RLC_TOC |
| 3 | RLCG_SCRATCH |
| 4 | RLC_SRM_ARAM |
| 5 | RLC_P_UCODE |
| 6 | RLC_V_UCODE |
| 7 | RLX6_UCODE |
| 8 | RLX6_UCODE_CORE1 |
| 9 | RLX6_DRAM_BOOT |
| 10 | RLX6_DRAM_BOOT_CORE1 |
| 11 | SDMA_UCODE_TH0 |
| 12 | SDMA_UCODE_TH1 |
| 13 | CP_PFP |
| 14 | CP_ME |
| 15 | CP_MEC |
| 16 | RS64_MES_P0 |
| 17 | RS64_MES_P1 |
| 18 | RS64_PFP |
| 19 | RS64_ME |
| 20 | RS64_MEC |
| 21 | RS64_MES_P0_STACK |
| 22 | RS64_MES_P1_STACK |
| 23 | RS64_PFP_P0_STACK |
| 24 | RS64_PFP_P1_STACK |
| 25 | RS64_ME_P0_STACK |
| 26 | RS64_ME_P1_STACK |
| 27 | RS64_MEC_P0_STACK |
| 28 | RS64_MEC_P1_STACK |
| 29 | RS64_MEC_P2_STACK |
| 30 | RS64_MEC_P3_STACK |
| 31 | RLC_SRM_DRAM_SR |
| 32 | RLCG_SCRATCH_SR |
| 33 | RLCP_SCRATCH_SR |
| 34 | RLCV_SCRATCH_SR |
| 35 | RLX6_DRAM_SR |
| 36 | RLX6_DRAM_SR_CORE1 |
| 37 | RLCDEBUGLOG |
| 38 | SRIOV_DEBUG |
| 39 | SRIOV_CSA_RLC |
| 40 | SRIOV_CSA_SDMA |
| 41 | SRIOV_CSA_CP |
| 42 | UMF_ZONE_PAD |
| 43 | SE_F32_IRAM |
| 44 | SE_XT_IRAM |
| 45 | SE_XT_DRAM |
| 46 | RS64_MEC_P4_STACK |
| 47 | RS64_MEC_P5_STACK |
| 48 | RS64_MEC_P6_STACK |
| 49 | RS64_MEC_P7_STACK |
| 50 | CP_F32_PFP_G0_A |
| 51 | CP_F32_PFP_G1_A |
| 52 | CP_F32_PFP_G2 |
| 53 | CP_F32_ME_G0_A |
| 54 | CP_F32_ME_G1_A |
| 55 | CP_F32_ME_G2 |
| 56 | CP_F32_CE_G0_A |
| 57 | CP_F32_CE_G1_A |
| 58 | CP_F32_CE_G2 |
| 59 | CP_F32_MEC2_G0 |
| 60 | CP_F32_MEC2_G1 |
| 61 | CP_F32_MEC2_G2 |
| 62 | GFXOFF_CSA_SDMA0 |
| 63 | GFXOFF_CSA_SDMA1 |
| 64 | GFXOFF_CSA_SDMA2 |
| 65 | GFXOFF_CSA_SDMA3 |
| 66 | RLX6_SCRATCH_SR |
| 67 | RLX6_SCRATCH_SR_CORE1 |
| 68 | CP_F32_PFP_G0_B |
| 69 | CP_F32_PFP_G1_B |
| 70 | CP_F32_ME_G0_B |
| 71 | CP_F32_ME_G1_B |
| 72 | CP_F32_CE_G0_B |
| 73 | CP_F32_CE_G1_B |
| 74 | CP_F32_MEC2_JT_G0 |
| 75 | CP_F32_MEC2_JT_G1 |
| 76 | CP_F32_MEC2_JT_G2 |

## 7. PM4 packet control words as described by Mesa

From `src/amd/registers/pkt3.json`, restricted to the entries valid for gfx12 or gfx13. The word id is Mesa's internal
label for the packet dword, not a hardware offset.

#### GCR_CNTL (packet word id 0x587; chips: gfx10, gfx103, gfx11, gfx12)

| Bits | Field | Values |
|---|---|---|
| 1:0 | GLI_INV | GLI_NOP = 0; GLI_ALL = 1; GLI_RANGE = 2; GLI_FIRST_LAST = 3 |
| 3:2 | GL1_RANGE | GL1_ALL = 0; GL1_RANGE = 2; GL1_FIRST_LAST = 3 |
| 4 | GLM_WB |  |
| 5 | GLM_INV |  |
| 6 | GLK_WB |  |
| 7 | GLK_INV |  |
| 8 | GLV_INV |  |
| 9 | GL1_INV |  |
| 10 | GL2_US |  |
| 12:11 | GL2_RANGE | GL2_ALL = 0; GL2_VOL = 1; GL2_RANGE = 2; GL2_FIRST_LAST = 3 |
| 13 | GL2_DISCARD |  |
| 14 | GL2_INV |  |
| 15 | GL2_WB |  |
| 17:16 | SEQ | SEQ_PARALLEL = 0; SEQ_FORWARD = 1; SEQ_REVERSE = 2 |
| 18 | RANGE_IS_PA |  |

#### IB_BASE_HI (packet word id 0x3f2; chips: gfx6, gfx7, gfx8, gfx81, gfx9, gfx940, gfx10, gfx103, gfx11, gfx12)

| Bits | Field | Values |
|---|---|---|

#### IB_BASE_LO (packet word id 0x3f1; chips: gfx6, gfx7, gfx8, gfx81, gfx9, gfx940, gfx10, gfx103, gfx11, gfx12)

| Bits | Field | Values |
|---|---|---|

#### IB_CONTROL (packet word id 0x3f3; chips: gfx6, gfx7, gfx8, gfx81, gfx9, gfx940, gfx10, gfx103, gfx11, gfx12)

| Bits | Field | Values |
|---|---|---|
| 19:0 | IB_SIZE |  |
| 20 | CHAIN |  |
| 21 | PRE_ENA |  |
| 23 | VALID |  |

#### RELEASE_MEM_OP (packet word id 0x491; chips: gfx11, gfx12)

| Bits | Field | Values |
|---|---|---|
| 12 | GLM_WB |  |
| 13 | GLM_INV |  |
| 14 | GLV_INV |  |
| 15 | GL1_INV |  |
| 16 | GL2_US |  |
| 18:17 | GL2_RANGE | GL2_ALL = 0; GL2_VOL = 1; GL2_RANGE = 2; GL2_FIRST_LAST = 3 |
| 19 | GL2_DISCARD |  |
| 20 | GL2_INV |  |
| 21 | GL2_WB |  |
| 23:22 | SEQ | SEQ_PARALLEL = 0; SEQ_FORWARD = 1; SEQ_REVERSE = 2 |
| 24 | GLK_WB |  |

