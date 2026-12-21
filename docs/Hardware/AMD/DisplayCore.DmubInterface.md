# AMD Display Core: DMUB command interface layouts

Companion of [DisplayCore.md](DisplayCore.md). Generated from `display/dmub/inc/dmub_cmd.h` of Linux 7.4-rc7 (commit
21eda3ea): every constant, enumeration, structure and union of the interface between the driver and the DMCUB
firmware. Offsets and sizes were computed by the C compiler for a little-endian target with the header's own packing
(the ring-buffer command structures, the boot and feature structures and most of the rest are declared inside
`#pragma pack(push, 1)` regions, so they have no padding; the offsets below already include any padding of the few
structures outside those regions). Bit-field rows
give bit positions inside the containing unsigned integer, counting from bit 0 of the first bit-field of the run.

Every ring-buffer command is 64 bytes (`DMUB_RB_CMD_SIZE`) and starts with the 4-byte `struct dmub_cmd_header`; a
command's payload begins at byte 4 and `header.payload_bytes` gives its length. `struct dmub_rb_cmd_common` is the
header followed by a 60-byte `cmd_buffer`. Section 10 of the main document describes the ring protocol; the type and
sub-type numbers are in the enum tables below (`dmub_cmd_type`, `dmub_cmd_vbios_type`, `dmub_out_cmd_type`, the
per-command `dmub_cmd_*_type` enums and `dmub_gpint_command`).

## `dmub_cmd.h`

### Constants

| Name | Value |
|---|---|
| `SET_ABM_PIPE_GRADUALLY_DISABLE` | 0 |
| `SET_ABM_PIPE_IMMEDIATELY_DISABLE` | 255 (`0xFF`) |
| `SET_ABM_PIPE_IMMEDIATE_KEEP_GAIN_DISABLE` | 254 (`0xFE`) |
| `SET_ABM_PIPE_NORMAL` | 1 |
| `NUM_AMBI_LEVEL` | 5 |
| `NUM_AGGR_LEVEL` | 4 |
| `NUM_POWER_FN_SEGS` | 8 |
| `NUM_BL_CURVE_SEGS` | 16 (`0x10`) |
| `ABM_MAX_NUM_OF_ACE_SEGMENTS` | 64 (`0x40`) |
| `ABM_MAX_NUM_OF_HG_BINS` | 64 (`0x40`) |
| `SET_CACP_PIPE_GRADUALLY_DISABLE` | 0 |
| `SET_CACP_PIPE_IMMEDIATELY_DISABLE` | 255 (`0xFF`) |
| `SET_CACP_PIPE_IMMEDIATE_KEEP_GAIN_DISABLE` | 254 (`0xFE`) |
| `SET_CACP_PIPE_IMMEDIATE_ON_NEXT_DISABLE` | 253 (`0xFD`) |
| `SET_CACP_PIPE_NORMAL` | 1 |
| `DMUB_MAX_SUBVP_STREAMS` | 2 |
| `DMUB_MAX_FPO_STREAMS` | 4 |
| `DMUB_MAX_STREAMS` | 6 |
| `DMUB_MAX_PLANES` | 6 |
| `DMUB_MAX_PHANTOM_PLANES` | 3 |
| `TRACE_BUFFER_ENTRY_OFFSET` | 16 (`0x10`) |
| `DMUB_MAX_DIRTY_RECTS` | 3 |
| `DMUB_CMD_PSR_CONTROL_VERSION_UNKNOWN` | 0 |
| `DMUB_CMD_PSR_CONTROL_VERSION_1` | 1 |
| `DMUB_CMD_DIRTY_RECTS_VERSION_UNKNOWN` | 0 |
| `DMUB_CMD_DIRTY_RECTS_VERSION_1` | 1 |
| `DMUB_CMD_DIRTY_RECTS_VERSION_2` | 2 |
| `DMUB_CMD_CURSOR_UPDATE_VERSION_UNKNOWN` | 0 |
| `DMUB_CMD_CURSOR_UPDATE_VERSION_1` | 1 |
| `DMUB_CMD_CURSOR_UPDATE_VERSION_2` | 2 |
| `DMUB_CMD_ABM_CONTROL_VERSION_UNKNOWN` | 0 |
| `DMUB_CMD_ABM_CONTROL_VERSION_1` | 1 |
| `DMUB_CMD_CACP_CONTROL_VERSION_UNKNOWN` | 0 |
| `DMUB_CMD_CACP_CONTROL_VERSION_1` | 1 |
| `DMUB_CMD_CACP_CONTROL_MODE_0` | 0 |
| `DMUB_CMD_CACP_CONTROL_MODE_1` | 1 |
| `ABM_NUM_OF_ACE_SEGMENTS` | 5 |
| `DMUB_DEBUG_FW_STATE_OFFSET` | 768 (`0x300`) |
| `DMUB_FW_META_MAGIC` | 1145918786 (`0x444D5542`) |
| `DMUB_FW_META_OFFSET` | 36 (`0x24`) |
| `DMUB_IPS1_ALLOW_MASK` | 1 |
| `DMUB_IPS2_ALLOW_MASK` | 2 |
| `DMUB_IPS1_COMMIT_MASK` | 4 |
| `DMUB_IPS2_COMMIT_MASK` | 8 |
| `DMUB_SHARED_STATE__IPS_FW_VERSION` | 1 |
| `DMUB_SHARED_STATE__IPS_DRIVER_VERSION` | 1 |
| `DMUB_GPINT_DATA_PARAM_MASK` | 65535 (`0xFFFF`) |
| `DMUB_GPINT_DATA_PARAM_SHIFT` | 0 |
| `DMUB_GPINT_DATA_COMMAND_CODE_MASK` | 4095 (`0xFFF`) |
| `DMUB_GPINT_DATA_COMMAND_CODE_SHIFT` | 16 (`0x10`) |
| `DMUB_GPINT_DATA_STATUS_MASK` | 15 (`0xF`) |
| `DMUB_GPINT_DATA_STATUS_SHIFT` | 28 (`0x1C`) |
| `DMUB_GPINT__STOP_FW_RESPONSE` | 3735936685 (`0xDEADDEAD`) |
| `DMUB_RB_CMD_SIZE` | 64 (`0x40`) |
| `DMUB_RB_MAX_ENTRY` | 128 (`0x80`) |
| `DMUB_RB_SIZE` | 8192 (`0x2000`) |
| `DMUB_REG_INBOX0_RB_MAX_ENTRY` | 16 (`0x10`) |
| `REG_SET_MASK` | 65535 (`0xFFFF`) |
| `REPLAY_RESIDENCY_MODE_SHIFT` | 0 |
| `REPLAY_RESIDENCY_ENABLE_SHIFT` | 1 |
| `REPLAY_RESIDENCY_REVISION_SHIFT` | 2 |
| `REPLAY_RESIDENCY_MODE2_SHIFT` | 4 |
| `REPLAY_RESIDENCY_MODE_MASK` | 1 |
| `REPLAY_RESIDENCY_FIELD_MODE_PHY` | 0 |
| `REPLAY_RESIDENCY_FIELD_MODE_ALPM` | 1 |
| `REPLAY_RESIDENCY_ENABLE_MASK` | 2 |
| `REPLAY_RESIDENCY_DISABLE` | 0 |
| `REPLAY_RESIDENCY_ENABLE` | 2 |
| `REPLAY_RESIDENCY_REVISION_MASK` | 12 (`0xC`) |
| `REPLAY_RESIDENCY_REVISION_0` | 0 |
| `REPLAY_RESIDENCY_REVISION_1` | 4 |
| `MAX_ROI_NUM` | 2 |
| `NUM_IPS_HISTOGRAM_BUCKETS` | 16 (`0x10`) |

### enum `pr_ml_activity_option`

| Value | Name |
|---|---|
| 0 | `OPTION_DEFAULT` |
| 1 | `OPTION_1A` |
| 2 | `OPTION_1B` |
| 3 | `OPTION_1C` |

### enum `dmub_fw_boot_status_bit`

| Value | Name |
|---|---|
| 1 | `DMUB_FW_BOOT_STATUS_BIT_DAL_FIRMWARE` |
| 2 | `DMUB_FW_BOOT_STATUS_BIT_MAILBOX_READY` |
| 4 | `DMUB_FW_BOOT_STATUS_BIT_OPTIMIZED_INIT_DONE` |
| 8 | `DMUB_FW_BOOT_STATUS_BIT_RESTORE_REQUIRED` |
| 16 (`0x10`) | `DMUB_FW_BOOT_STATUS_BIT_DEFERRED_LOADED` |
| 32 (`0x20`) | `DMUB_FW_BOOT_STATUS_BIT_FAMS_ENABLED` |
| 64 (`0x40`) | `DMUB_FW_BOOT_STATUS_BIT_DETECTION_REQUIRED` |
| 128 (`0x80`) | `DMUB_FW_BOOT_STATUS_BIT_HW_POWER_INIT_DONE` |
| 256 (`0x100`) | `DMUB_FW_BOOT_STATUS_BIT_ONO_REGIONS_ENABLED` |

### enum `dmub_lvtma_status_bit`

| Value | Name |
|---|---|
| 1 | `DMUB_LVTMA_STATUS_BIT_PSP_OK` |
| 2 | `DMUB_LVTMA_STATUS_BIT_EDP_ON` |

### enum `dmub_ips_disable_type`

| Value | Name |
|---|---|
| 0 | `DMUB_IPS_ENABLE` |
| 1 | `DMUB_IPS_DISABLE_ALL` |
| 2 | `DMUB_IPS_DISABLE_IPS1` |
| 3 | `DMUB_IPS_DISABLE_IPS2` |
| 4 | `DMUB_IPS_DISABLE_IPS2_Z10` |
| 5 | `DMUB_IPS_DISABLE_DYNAMIC` |
| 6 | `DMUB_IPS_RCG_IN_ACTIVE_IPS2_IN_OFF` |
| 7 | `DMUB_IPS_DISABLE_Z8_RETENTION` |

### enum `dmub_ips_rcg_disable_type`

| Value | Name |
|---|---|
| 0 | `DMUB_IPS_RCG_ENABLE` |
| 1 | `DMUB_IPS0_RCG_DISABLE` |
| 2 | `DMUB_IPS1_RCG_DISABLE` |
| 3 | `DMUB_IPS_RCG_DISABLE` |

### enum `dmub_ips_in_vpb_disable_type`

| Value | Name |
|---|---|
| 0 | `DMUB_IPS_VPB_RCG_ONLY` |
| 1 | `DMUB_IPS_VPB_DISABLE_ALL` |
| 2 | `DMUB_IPS_VPB_ENABLE_IPS1_AND_RCG` |
| 3 | `DMUB_IPS_VPB_ENABLE_ALL` |

### enum `dmub_ips_comand_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__IPS_RESIDENCY_CNTL` |
| 1 | `DMUB_CMD__IPS_QUERY_RESIDENCY_INFO` |

### enum `dmub_dc_bls_command_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__DC_BLS_DCHVM_INIT` |

### enum `dmub_cursor_offload_comand_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__CURSOR_OFFLOAD_INIT` |
| 1 | `DMUB_CMD__CURSOR_OFFLOAD_STREAM_ENABLE` |
| 2 | `DMUB_CMD__CURSOR_OFFLOAD_STREAM_DISABLE` |
| 3 | `DMUB_CMD__CURSOR_OFFLOAD_STREAM_PROGRAM` |

### enum `dmub_fw_boot_options_bit`

| Value | Name |
|---|---|
| 1 | `DMUB_FW_BOOT_OPTION_BIT_PEMU_ENV` |
| 2 | `DMUB_FW_BOOT_OPTION_BIT_FPGA_ENV` |
| 4 | `DMUB_FW_BOOT_OPTION_BIT_OPTIMIZED_INIT_DONE` |

### enum `dmub_shared_state_feature_id`

| Value | Name |
|---|---|
| 0 | `DMUB_SHARED_SHARE_FEATURE__INVALID` |
| 1 | `DMUB_SHARED_SHARE_FEATURE__IPS_FW` |
| 2 | `DMUB_SHARED_SHARE_FEATURE__IPS_DRIVER` |
| 3 | `DMUB_SHARED_SHARE_FEATURE__DEBUG_SETUP` |
| 4 | `DMUB_SHARED_STATE_FEATURE__CURSOR_OFFLOAD_V1` |
| 5 | `DMUB_SHARED_STATE_FEATURE__LAST` |

### enum `dmub_cmd_vbios_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__VBIOS_DIGX_ENCODER_CONTROL` |
| 1 | `DMUB_CMD__VBIOS_DIG1_TRANSMITTER_CONTROL` |
| 2 | `DMUB_CMD__VBIOS_SET_PIXEL_CLOCK` |
| 3 | `DMUB_CMD__VBIOS_ENABLE_DISP_POWER_GATING` |
| 15 (`0xF`) | `DMUB_CMD__VBIOS_LVTMA_CONTROL` |
| 26 (`0x1A`) | `DMUB_CMD__VBIOS_TRANSMITTER_QUERY_DP_ALT` |
| 29 (`0x1D`) | `DMUB_CMD__VBIOS_TRANSMITTER_SET_PHY_FSM` |
| 28 (`0x1C`) | `DMUB_CMD__VBIOS_DOMAIN_CONTROL` |

### enum `dmub_gpint_command`

| Value | Name |
|---|---|
| 0 | `DMUB_GPINT__INVALID_COMMAND` |
| 1 | `DMUB_GPINT__GET_FW_VERSION` |
| 2 | `DMUB_GPINT__STOP_FW` |
| 7 | `DMUB_GPINT__GET_PSR_STATE` |
| 8 | `DMUB_GPINT__IDLE_OPT_NOTIFY_STREAM_MASK` |
| 9 | `DMUB_GPINT__PSR_RESIDENCY` |
| 12 (`0xC`) | `DMUB_GPINT__NOTIFY_DETECTION_DONE` |
| 13 (`0xD`) | `DMUB_GPINT__GET_REPLAY_STATE` |
| 14 (`0xE`) | `DMUB_GPINT__REPLAY_RESIDENCY` |
| 18 (`0x12`) | `DMUB_GPINT__TRIGGER_CACP` |
| 96 (`0x60`) | `DMUB_GPINT__BB_COPY` |
| 97 (`0x61`) | `DMUB_GPINT__SET_BB_ADDR_WORD3` |
| 98 (`0x62`) | `DMUB_GPINT__SET_BB_ADDR_WORD2` |
| 99 (`0x63`) | `DMUB_GPINT__SET_BB_ADDR_WORD1` |
| 100 (`0x64`) | `DMUB_GPINT__SET_BB_ADDR_WORD0` |
| 101 (`0x65`) | `DMUB_GPINT__UPDATE_TRACE_BUFFER_MASK` |
| 102 (`0x66`) | `DMUB_GPINT__SET_TRACE_BUFFER_MASK_WORD0` |
| 103 (`0x67`) | `DMUB_GPINT__SET_TRACE_BUFFER_MASK_WORD1` |
| 114 (`0x72`) | `DMUB_GPINT__SET_TRACE_BUFFER_MASK_WORD2` |
| 115 (`0x73`) | `DMUB_GPINT__SET_TRACE_BUFFER_MASK_WORD3` |
| 116 (`0x74`) | `DMUB_GPINT__GET_TRACE_BUFFER_MASK_WORD0` |
| 117 (`0x75`) | `DMUB_GPINT__GET_TRACE_BUFFER_MASK_WORD1` |
| 118 (`0x76`) | `DMUB_GPINT__GET_TRACE_BUFFER_MASK_WORD2` |
| 119 (`0x77`) | `DMUB_GPINT__GET_TRACE_BUFFER_MASK_WORD3` |
| 121 (`0x79`) | `DMUB_GPINT__IPS_RESIDENCY` |
| 123 (`0x7B`) | `DMUB_GPINT__TRACE_DMUB_WAKE_ACTIVITY` |
| 124 (`0x7C`) | `DMUB_GPINT__GET_IPS_RESIDENCY_DURATION_US_LO` |
| 125 (`0x7D`) | `DMUB_GPINT__GET_IPS1_HISTOGRAM_COUNTER` |
| 126 (`0x7E`) | `DMUB_GPINT__GET_IPS2_HISTOGRAM_COUNTER` |
| 127 (`0x7F`) | `DMUB_GPINT__GET_IPS_RESIDENCY_PERCENT` |
| 128 (`0x80`) | `DMUB_GPINT__GET_IPS0_RCG_HISTOGRAM_COUNTER` |
| 129 (`0x81`) | `DMUB_GPINT__GET_IPS1_ONO2_ON_HISTOGRAM_COUNTER` |
| 130 (`0x82`) | `DMUB_GPINT__GET_IPS_RESIDENCY_ENTRY_COUNTER` |
| 131 (`0x83`) | `DMUB_GPINT__GET_IPS_INACTIVE_RESIDENCY_DURATION_US_LO` |
| 132 (`0x84`) | `DMUB_GPINT__GET_IPS_INACTIVE_RESIDENCY_DURATION_US_HI` |
| 133 (`0x85`) | `DMUB_GPINT__GET_IPS_RESIDENCY_DURATION_US_HI` |
| 136 (`0x88`) | `DMUB_GPINT__SETUP_DEBUG_MODE` |
| 137 (`0x89`) | `DMUB_GPINT__IPS_DEBUG_WAKE` |
| 138 (`0x8A`) | `DMUB_GPINT__PANEL_POWER_OFF_SEQ` |
| 139 (`0x8B`) | `DMUB_GPINT__PANEL_POLARITY_GET_BIAS` |
| 140 (`0x8C`) | `DMUB_GPINT__PANEL_POLARITY_DEBUG_ENABLE` |
| 141 (`0x8D`) | `DMUB_GPINT__REPLAY_RESET_CUMULATIVE_RESIDENCY` |
| 142 (`0x8E`) | `DMUB_GPINT__REPLAY_GET_CUMULATIVE_RESIDENCY_US_LO` |
| 143 (`0x8F`) | `DMUB_GPINT__REPLAY_GET_CUMULATIVE_RESIDENCY_US_HI` |
| 144 (`0x90`) | `DMUB_GPINT__REPLAY_SNAPSHOT_CUMULATIVE_RESIDENCY` |

### enum `dmub_inbox0_command`

| Value | Name |
|---|---|
| 0 | `DMUB_INBOX0_CMD__INVALID_COMMAND` |
| 1 | `DMUB_INBOX0_CMD__HW_LOCK` |

### enum `dmub_cmd_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__NULL` |
| 5 | `DMUB_CMD__PLAT_54186_WA` |
| 6 | `DMUB_CMD__QUERY_FEATURE_CAPS` |
| 8 | `DMUB_CMD__GET_VISUAL_CONFIRM_COLOR` |
| 64 (`0x40`) | `DMUB_CMD__PSR` |
| 65 (`0x41`) | `DMUB_CMD__MALL` |
| 66 (`0x42`) | `DMUB_CMD__ABM` |
| 67 (`0x43`) | `DMUB_CMD__UPDATE_DIRTY_RECT` |
| 68 (`0x44`) | `DMUB_CMD__UPDATE_CURSOR_INFO` |
| 69 (`0x45`) | `DMUB_CMD__HW_LOCK` |
| 70 (`0x46`) | `DMUB_CMD__DP_AUX_ACCESS` |
| 71 (`0x47`) | `DMUB_CMD__OUTBOX1_ENABLE` |
| 72 (`0x48`) | `DMUB_CMD__IDLE_OPT` |
| 73 (`0x49`) | `DMUB_CMD__CLK_MGR` |
| 74 (`0x4A`) | `DMUB_CMD__PANEL_CNTL` |
| 75 (`0x4B`) | `DMUB_CMD__CAB_FOR_SS` |
| 76 (`0x4C`) | `DMUB_CMD__FW_ASSISTED_MCLK_SWITCH` |
| 77 (`0x4D`) | `DMUB_CMD__DPIA` |
| 81 (`0x51`) | `DMUB_CMD_GET_USBC_CABLE_ID` |
| 82 (`0x52`) | `DMUB_CMD__QUERY_HPD_STATE` |
| 83 (`0x53`) | `DMUB_CMD__REPLAY` |
| 85 (`0x55`) | `DMUB_CMD__SECURE_DISPLAY` |
| 86 (`0x56`) | `DMUB_CMD__DPIA_HPD_INT_ENABLE` |
| 87 (`0x57`) | `DMUB_CMD__CACP` |
| 88 (`0x58`) | `DMUB_CMD__PSP` |
| 89 (`0x59`) | `DMUB_CMD__FUSED_IO` |
| 90 (`0x5A`) | `DMUB_CMD__LSDMA` |
| 91 (`0x5B`) | `DMUB_CMD__IPS` |
| 92 (`0x5C`) | `DMUB_CMD__CURSOR_OFFLOAD` |
| 93 (`0x5D`) | `DMUB_CMD__SMART_POWER_OLED` |
| 94 (`0x5E`) | `DMUB_CMD__PR` |
| 95 (`0x5F`) | `DMUB_CMD__IHC` |
| 96 (`0x60`) | `DMUB_CMD__BOOT_TIME_CRC` |
| 97 (`0x61`) | `DMUB_CMD__PANEL_POLARITY` |
| 98 (`0x62`) | `DMUB_CMD__DC_BLS` |
| 99 (`0x63`) | `DMUB_CMD__NBIF_AZ_PME_RESTORE` |
| 128 (`0x80`) | `DMUB_CMD__VBIOS` |

### enum `dmub_out_cmd_type`

| Value | Name |
|---|---|
| 0 | `DMUB_OUT_CMD__NULL` |
| 1 | `DMUB_OUT_CMD__DP_AUX_REPLY` |
| 2 | `DMUB_OUT_CMD__DP_HPD_NOTIFY` |
| 3 | `DMUB_OUT_CMD__SET_CONFIG_REPLY` |
| 5 | `DMUB_OUT_CMD__DPIA_NOTIFICATION` |
| 6 | `DMUB_OUT_CMD__HPD_SENSE_NOTIFY` |
| 7 | `DMUB_OUT_CMD__FUSED_IO` |

### enum `dmub_cmd_dpia_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__DPIA_DIG1_DPIA_CONTROL` |
| 1 | `DMUB_CMD__DPIA_SET_CONFIG_ACCESS` |
| 2 | `DMUB_CMD__DPIA_MST_ALLOC_SLOTS` |
| 3 | `DMUB_CMD__DPIA_SET_TPS_NOTIFICATION` |
| 4 | `DMUB_CMD__DPIA_SET_CONFIG_REQUEST` |

### enum `dmub_cmd_dpia_notification_type`

| Value | Name |
|---|---|
| 0 | `DPIA_NOTIFY__BW_ALLOCATION` |

### enum `dmub_cmd_mall_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__MALL_ACTION_ALLOW` |
| 1 | `DMUB_CMD__MALL_ACTION_DISALLOW` |
| 2 | `DMUB_CMD__MALL_ACTION_COPY_CURSOR` |
| 3 | `DMUB_CMD__MALL_ACTION_NO_DF_REQ` |

### enum `dmub_cmd_cab_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__CAB_NO_IDLE_OPTIMIZATION` |
| 1 | `DMUB_CMD__CAB_NO_DCN_REQ` |
| 2 | `DMUB_CMD__CAB_DCN_SS_FIT_IN_CAB` |
| 3 | `DMUB_CMD__CAB_DCN_SS_NOT_FIT_IN_CAB` |

### enum `mclk_switch_mode`

| Value | Name |
|---|---|
| 0 | `NONE` |
| 1 | `FPO` |
| 2 | `SUBVP` |
| 3 | `VBLANK` |

### enum `fams2_stream_type`

| Value | Name |
|---|---|
| 0 | `FAMS2_STREAM_TYPE_NONE` |
| 1 | `FAMS2_STREAM_TYPE_VBLANK` |
| 2 | `FAMS2_STREAM_TYPE_VACTIVE` |
| 3 | `FAMS2_STREAM_TYPE_DRR` |
| 4 | `FAMS2_STREAM_TYPE_SUBVP` |
| 5 | `FAMS2_STREAM_TYPE_ALTERNATE` |

### enum `dmub_fams2_allow_delay_check_mode`

| Value | Name |
|---|---|
| 0 | `FAMS2_ALLOW_DELAY_CHECK_NONE` |
| 1 | `FAMS2_ALLOW_DELAY_CHECK_FROM_START` |
| 2 | `FAMS2_ALLOW_DELAY_CHECK_FROM_PREPARE` |

### enum `dmub_cmd_idle_opt_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__IDLE_OPT_DCN_RESTORE` |
| 1 | `DMUB_CMD__IDLE_OPT_DCN_SAVE_INIT` |
| 2 | `DMUB_CMD__IDLE_OPT_DCN_NOTIFY_IDLE` |
| 3 | `DMUB_CMD__IDLE_OPT_SET_DC_POWER_STATE` |
| 4 | `DMUB_CMD__IDLE_OPT_RELEASE_HW` |

### enum `dmub_idle_opt_dc_power_state`

| Value | Name |
|---|---|
| 0 | `DMUB_IDLE_OPT_DC_POWER_STATE_UNKNOWN` |
| 1 | `DMUB_IDLE_OPT_DC_POWER_STATE_D0` |
| 2 | `DMUB_IDLE_OPT_DC_POWER_STATE_D1` |
| 4 | `DMUB_IDLE_OPT_DC_POWER_STATE_D2` |
| 8 | `DMUB_IDLE_OPT_DC_POWER_STATE_D3` |

### enum `dmub_cmd_clk_mgr_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__CLK_MGR_NOTIFY_CLOCKS` |

### enum `dp_aux_request_action`

| Value | Name |
|---|---|
| 0 | `DP_AUX_REQ_ACTION_I2C_WRITE` |
| 16 (`0x10`) | `DP_AUX_REQ_ACTION_I2C_READ` |
| 32 (`0x20`) | `DP_AUX_REQ_ACTION_I2C_STATUS_REQ` |
| 64 (`0x40`) | `DP_AUX_REQ_ACTION_I2C_WRITE_MOT` |
| 80 (`0x50`) | `DP_AUX_REQ_ACTION_I2C_READ_MOT` |
| 96 (`0x60`) | `DP_AUX_REQ_ACTION_I2C_STATUS_REQ_MOT` |
| 128 (`0x80`) | `DP_AUX_REQ_ACTION_DPCD_WRITE` |
| 144 (`0x90`) | `DP_AUX_REQ_ACTION_DPCD_READ` |

### enum `aux_return_code_type`

| Value | Name |
|---|---|
| 0 | `AUX_RET_SUCCESS` |
| 1 | `AUX_RET_ERROR_UNKNOWN` |
| 2 | `AUX_RET_ERROR_INVALID_REPLY` |
| 3 | `AUX_RET_ERROR_TIMEOUT` |
| 4 | `AUX_RET_ERROR_HPD_DISCON` |
| 5 | `AUX_RET_ERROR_ENGINE_ACQUIRE` |
| 6 | `AUX_RET_ERROR_INVALID_OPERATION` |
| 7 | `AUX_RET_ERROR_PROTOCOL_ERROR` |

### enum `aux_channel_type`

| Value | Name |
|---|---|
| 0 | `AUX_CHANNEL_LEGACY_DDC` |
| 1 | `AUX_CHANNEL_DPIA` |

### enum `dp_hpd_type`

| Value | Name |
|---|---|
| 0 | `DP_HPD` |
| 1 | `DP_IRQ` |
| 2 | `DP_NONE_HPD` |

### enum `dp_hpd_status`

| Value | Name |
|---|---|
| 0 | `DP_HPD_UNPLUG` |
| 1 | `DP_HPD_PLUG` |

### enum `set_config_status`

| Value | Name |
|---|---|
| 0 | `SET_CONFIG_PENDING` |
| 1 | `SET_CONFIG_ACK_RECEIVED` |
| 2 | `SET_CONFIG_RX_TIMEOUT` |
| 3 | `SET_CONFIG_UNKNOWN_ERROR` |

### enum `dmub_cmd_psr_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__PSR_SET_VERSION` |
| 1 | `DMUB_CMD__PSR_COPY_SETTINGS` |
| 2 | `DMUB_CMD__PSR_ENABLE` |
| 3 | `DMUB_CMD__PSR_DISABLE` |
| 4 | `DMUB_CMD__PSR_SET_LEVEL` |
| 5 | `DMUB_CMD__PSR_FORCE_STATIC` |
| 6 | `DMUB_CMD__SET_SINK_VTOTAL_IN_PSR_ACTIVE` |
| 7 | `DMUB_CMD__SET_PSR_POWER_OPT` |

### enum `psr_residency_mode`

| Value | Name |
|---|---|
| 0 | `PSR_RESIDENCY_MODE_PHY` |
| 1 | `PSR_RESIDENCY_MODE_ALPM` |
| 2 | `PSR_RESIDENCY_MODE_ENABLEMENT_PERIOD` |
| 3 | `PSR_RESIDENCY_MODE_LAST_ELEMENT` |

### enum `dmub_cmd_fams_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__FAMS_SETUP_FW_CTRL` |
| 1 | `DMUB_CMD__FAMS_DRR_UPDATE` |
| 2 | `DMUB_CMD__HANDLE_SUBVP_CMD` |
| 3 | `DMUB_CMD__FAMS_SET_MANUAL_TRIGGER` |
| 4 | `DMUB_CMD__FAMS2_CONFIG` |
| 5 | `DMUB_CMD__FAMS2_DRR_UPDATE` |
| 6 | `DMUB_CMD__FAMS2_FLIP` |
| 7 | `DMUB_CMD__FAMS2_IB_CONFIG` |
| 8 | `DMUB_CMD__FAMS2_IB_DEBUG_META` |

### enum `psr_version`

| Value | Name |
|---|---|
| 0 | `PSR_VERSION_1` |
| 1 | `PSR_VERSION_SU_1` |
| 255 (`0xFF`) | `PSR_VERSION_UNSUPPORTED` |

### enum `phy_link_rate`

| Value | Name |
|---|---|
| 0 | `PHY_RATE_UNKNOWN` |
| 1 | `PHY_RATE_162` |
| 2 | `PHY_RATE_216` |
| 3 | `PHY_RATE_243` |
| 4 | `PHY_RATE_270` |
| 5 | `PHY_RATE_324` |
| 6 | `PHY_RATE_432` |
| 7 | `PHY_RATE_540` |
| 8 | `PHY_RATE_810` |
| 9 | `PHY_RATE_1000` |
| 10 (`0xA`) | `PHY_RATE_1350` |
| 11 (`0xB`) | `PHY_RATE_2000` |
| 12 (`0xC`) | `PHY_RATE_675` |

### enum `dmub_phy_fsm_state`

| Value | Name |
|---|---|
| 0 | `DMUB_PHY_FSM_POWER_UP_DEFAULT` |
| 1 | `DMUB_PHY_FSM_RESET` |
| 2 | `DMUB_PHY_FSM_RESET_RELEASED` |
| 3 | `DMUB_PHY_FSM_SRAM_LOAD_DONE` |
| 4 | `DMUB_PHY_FSM_INITIALIZED` |
| 5 | `DMUB_PHY_FSM_CALIBRATED` |
| 6 | `DMUB_PHY_FSM_CALIBRATED_LP` |
| 7 | `DMUB_PHY_FSM_CALIBRATED_PG` |
| 8 | `DMUB_PHY_FSM_POWER_DOWN` |
| 9 | `DMUB_PHY_FSM_PLL_EN` |
| 10 (`0xA`) | `DMUB_PHY_FSM_TX_EN` |
| 11 (`0xB`) | `DMUB_PHY_FSM_TX_EN_TEST_MODE` |
| 12 (`0xC`) | `DMUB_PHY_FSM_FAST_LP` |
| 13 (`0xD`) | `DMUB_PHY_FSM_P2_PLL_OFF_CPM` |
| 14 (`0xE`) | `DMUB_PHY_FSM_P2_PLL_OFF_PG` |
| 15 (`0xF`) | `DMUB_PHY_FSM_P2_PLL_OFF` |
| 16 (`0x10`) | `DMUB_PHY_FSM_P2_PLL_ON` |

### enum `dmub_alpm_mode`

| Value | Name |
|---|---|
| 0 | `ALPM_AUXWAKE` |
| 1 | `ALPM_AUXLESS` |
| 2 | `ALPM_UNSUPPORTED` |

### enum `pr_residency_mode`

| Value | Name |
|---|---|
| 0 | `PR_RESIDENCY_MODE_PHY` |
| 1 | `PR_RESIDENCY_MODE_ALPM` |
| 2 | `PR_RESIDENCY_MODE_IPS2` |
| 3 | `PR_RESIDENCY_MODE_FRAME_CNT` |
| 4 | `PR_RESIDENCY_MODE_ENABLEMENT_PERIOD` |

### enum `replay_state`

| Value | Name |
|---|---|
| 0 | `REPLAY_STATE_0` |
| 16 (`0x10`) | `REPLAY_STATE_1` |
| 17 (`0x11`) | `REPLAY_STATE_1A` |
| 32 (`0x20`) | `REPLAY_STATE_2` |
| 33 (`0x21`) | `REPLAY_STATE_2A` |
| 48 (`0x30`) | `REPLAY_STATE_3` |
| 49 (`0x31`) | `REPLAY_STATE_3INIT` |
| 64 (`0x40`) | `REPLAY_STATE_4` |
| 65 (`0x41`) | `REPLAY_STATE_4A` |
| 66 (`0x42`) | `REPLAY_STATE_4B` |
| 67 (`0x43`) | `REPLAY_STATE_4C` |
| 68 (`0x44`) | `REPLAY_STATE_4D` |
| 69 (`0x45`) | `REPLAY_STATE_4E` |
| 74 (`0x4A`) | `REPLAY_STATE_4B_LOCKED` |
| 75 (`0x4B`) | `REPLAY_STATE_4C_UNLOCKED` |
| 80 (`0x50`) | `REPLAY_STATE_5` |
| 81 (`0x51`) | `REPLAY_STATE_5A` |
| 82 (`0x52`) | `REPLAY_STATE_5B` |
| 90 (`0x5A`) | `REPLAY_STATE_5A_LOCKED` |
| 91 (`0x5B`) | `REPLAY_STATE_5B_UNLOCKED` |
| 96 (`0x60`) | `REPLAY_STATE_6` |
| 97 (`0x61`) | `REPLAY_STATE_6A` |
| 98 (`0x62`) | `REPLAY_STATE_6B` |
| 255 (`0xFF`) | `REPLAY_STATE_INVALID` |

### enum `pr_state`

| Value | Name |
|---|---|
| 0 | `PR_STATE_0` |
| 1 | `PR_STATE_0_PENDING_SDP_AND_UNLOCK` |
| 16 (`0x10`) | `PR_STATE_1` |
| 32 (`0x20`) | `PR_STATE_2` |
| 48 (`0x30`) | `PR_STATE_2_PENDING_FRAME_TRANSMISSION` |
| 49 (`0x31`) | `PR_STATE_2_POWERED` |
| 50 (`0x32`) | `PR_STATE_2_PENDING_HUBP_BLANK` |
| 51 (`0x33`) | `PR_STATE_2_PENDING_POWER_UP` |
| 52 (`0x34`) | `PR_STATE_2_PENDING_LOCK` |
| 53 (`0x35`) | `PR_STATE_2_PENDING_SDP_AND_UNLOCK` |
| 54 (`0x36`) | `PR_STATE_2_PENDING_AS_SDP` |
| 255 (`0xFF`) | `PR_STATE_INVALID` |

### enum `dmub_cmd_replay_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__REPLAY_COPY_SETTINGS` |
| 1 | `DMUB_CMD__REPLAY_ENABLE` |
| 2 | `DMUB_CMD__SET_REPLAY_POWER_OPT` |
| 3 | `DMUB_CMD__REPLAY_SET_COASTING_VTOTAL` |
| 4 | `DMUB_CMD__REPLAY_SET_POWER_OPT_AND_COASTING_VTOTAL` |
| 5 | `DMUB_CMD__REPLAY_SET_TIMING_SYNC_SUPPORTED` |
| 6 | `DMUB_CMD__REPLAY_SET_RESIDENCY_FRAMEUPDATE_TIMER` |
| 7 | `DMUB_CMD__REPLAY_SET_PSEUDO_VTOTAL` |
| 8 | `DMUB_CMD__REPLAY_DISABLED_ADAPTIVE_SYNC_SDP` |
| 16 (`0x10`) | `DMUB_CMD__REPLAY_SET_GENERAL_CMD` |

### enum `dmub_cmd_panel_polarity_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__PANEL_POLARITY_ENABLE` |
| 1 | `DMUB_CMD__PANEL_POLARITY_GET_BIAS` |
| 2 | `DMUB_CMD__PANEL_POLARITY_RESET` |

### enum `dmub_cmd_panel_replay_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__PR_ENABLE` |
| 1 | `DMUB_CMD__PR_COPY_SETTINGS` |
| 2 | `DMUB_CMD__PR_UPDATE_STATE` |
| 3 | `DMUB_CMD__PR_GENERAL_CMD` |

### enum `dmub_cmd_panel_replay_state_update_subtype`

| Value | Name |
|---|---|
| 1 | `PR_STATE_UPDATE_COASTING_VTOTAL` |
| 2 | `PR_STATE_UPDATE_SYNC_MODE` |
| 3 | `PR_STATE_UPDATE_RUNTIME_FLAGS` |
| 4 | `PR_STATE_UPDATE_PSEUDO_VTOTAL` |

### enum `dmub_cmd_panel_replay_general_subtype`

| Value | Name |
|---|---|
| 1 | `PR_GENERAL_CMD_DEBUG_OPTION` |

### enum `dmub_cmd_replay_general_subtype`

| Value | Name |
|---|---|
| -1 | `REPLAY_GENERAL_CMD_NOT_SUPPORTED` |
| 0 | `REPLAY_GENERAL_CMD_DISABLED_ADAPTIVE_SYNC_SDP` |
| 1 | `REPLAY_GENERAL_CMD_DISABLED_DESYNC_ERROR_DETECTION` |
| 2 | `REPLAY_GENERAL_CMD_UPDATE_ERROR_STATUS` |
| 3 | `REPLAY_GENERAL_CMD_SET_LOW_RR_ACTIVATE` |
| 4 | `REPLAY_GENERAL_CMD_VIDEO_CONFERENCING` |
| 5 | `REPLAY_GENERAL_CMD_SET_CONTINUOUSLY_RESYNC` |
| 6 | `REPLAY_GENERAL_CMD_SET_COASTING_VTOTAL_WITHOUT_FRAME_UPDATE` |
| 7 | `REPLAY_GENERAL_CMD_LIVE_CAPTURE_WITH_CVT` |

### enum `replay_version`

| Value | Name |
|---|---|
| 0 | `REPLAY_VERSION_FREESYNC_REPLAY` |
| 1 | `REPLAY_VERSION_PANEL_REPLAY` |
| 255 (`0xFF`) | `REPLAY_VERSION_UNSUPPORTED` |

### enum `replay_enable`

| Value | Name |
|---|---|
| 0 | `REPLAY_DISABLE` |
| 1 | `REPLAY_ENABLE` |

### enum `dmub_cmd_ihc_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__IHC_SET_DIG_HDCP_INTERRUPT_DEST` |

### enum `dmub_cmd_smart_power_oled_type`

| Value | Name |
|---|---|
| 1 | `DMUB_CMD__SMART_POWER_OLED_ENABLE` |
| 2 | `DMUB_CMD__SMART_POWER_OLED_GETMAXCLL` |

### enum `hw_lock_client`

| Value | Name |
|---|---|
| 0 | `HW_LOCK_CLIENT_DRIVER` |
| 1 | `HW_LOCK_CLIENT_PSR_SU` |
| 3 | `HW_LOCK_CLIENT_SUBVP` |
| 4 | `HW_LOCK_CLIENT_REPLAY` |
| 5 | `HW_LOCK_CLIENT_FAMS2` |
| 6 | `HW_LOCK_CLIENT_CURSOR_OFFLOAD` |
| 4294967295 (`0xFFFFFFFF`) | `HW_LOCK_CLIENT_INVALID` |

### enum `dmub_cmd_abm_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__ABM_INIT_CONFIG` |
| 1 | `DMUB_CMD__ABM_SET_PIPE` |
| 2 | `DMUB_CMD__ABM_SET_BACKLIGHT` |
| 3 | `DMUB_CMD__ABM_SET_LEVEL` |
| 4 | `DMUB_CMD__ABM_SET_AMBIENT_LEVEL` |
| 5 | `DMUB_CMD__ABM_SET_PWM_FRAC` |
| 6 | `DMUB_CMD__ABM_PAUSE` |
| 7 | `DMUB_CMD__ABM_SAVE_RESTORE` |
| 8 | `DMUB_CMD__ABM_QUERY_CAPS` |
| 9 | `DMUB_CMD__ABM_SET_EVENT` |
| 10 (`0xA`) | `DMUB_CMD__ABM_GET_ACE_CURVE` |
| 11 (`0xB`) | `DMUB_CMD__ABM_GET_HISTOGRAM_DATA` |

### enum `dmub_cmd_lsdma_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__LSDMA_INIT_CONFIG` |
| 1 | `DMUB_CMD__LSDMA_LINEAR_COPY` |
| 2 | `DMUB_CMD__LSDMA_LINEAR_SUB_WINDOW_COPY` |
| 3 | `DMUB_CMD__LSDMA_TILED_TO_TILED_COPY` |
| 4 | `DMUB_CMD__LSDMA_POLL_REG_WRITE` |
| 5 | `DMUB_CMD__LSDMA_PIO_COPY` |
| 6 | `DMUB_CMD__LSDMA_PIO_CONSTFILL` |

### enum `dmub_backlight_control_type`

| Value | Name |
|---|---|
| 0 | `DMU_BACKLIGHT_CONTROL_PWM` |
| 1 | `DMU_BACKLIGHT_CONTROL_VESA_AUX` |
| 2 | `DMU_BACKLIGHT_CONTROL_AMD_AUX` |

### enum `dmub_abm_ace_curve_type`

| Value | Name |
|---|---|
| 0 | `ABM_ACE_CURVE_TYPE__SW` |
| 1 | `ABM_ACE_CURVE_TYPE__SW_IF` |

### enum `dmub_abm_histogram_type`

| Value | Name |
|---|---|
| 0 | `ABM_HISTOGRAM_TYPE__SW` |
| 1 | `ABM_HISTOGRAM_TYPE__SW_IF` |

### enum `dmub_cmd_cacp_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__CACP_INIT_CONFIG` |
| 1 | `DMUB_CMD__CACP_SET_PIPE` |
| 2 | `DMUB_CMD__CACP_SET_LEVEL` |
| 3 | `DMUB_CMD__CACP_SET_EVENT` |
| 4 | `DMUB_CMD__CACP_PAUSE` |
| 5 | `DMUB_CMD__CACP_SET_BACKLIGHT` |
| 6 | `DMUB_CMD__CACP_SET_PWM_FRAC` |
| 7 | `DMUB_CMD__CACP_GET_HISTOGRAM` |
| 8 | `DMUB_CMD__CACP_GET_ACE_CURVE_AREA` |

### enum `dmub_cmd_panel_cntl_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__PANEL_CNTL_HW_INIT` |
| 1 | `DMUB_CMD__PANEL_CNTL_QUERY_BACKLIGHT_INFO` |
| 2 | `DMUB_CMD__PANEL_DEBUG_PWM_FREQ` |

### enum `dmub_cmd_fused_io_sub_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__FUSED_IO_EXECUTE` |
| 1 | `DMUB_CMD__FUSED_IO_ABORT` |

### enum `dmub_cmd_fused_request_type`

| Value | Name |
|---|---|
| 0 | `FUSED_REQUEST_READ` |
| 1 | `FUSED_REQUEST_WRITE` |
| 2 | `FUSED_REQUEST_POLL` |

### enum `dmub_cmd_fused_request_status`

| Value | Name |
|---|---|
| 0 | `FUSED_REQUEST_STATUS_SUCCESS` |
| 1 | `FUSED_REQUEST_STATUS_BEGIN` |
| 2 | `FUSED_REQUEST_STATUS_SUBMIT` |
| 3 | `FUSED_REQUEST_STATUS_REPLY` |
| 4 | `FUSED_REQUEST_STATUS_POLL` |
| 5 | `FUSED_REQUEST_STATUS_ABORTED` |
| 128 (`0x80`) | `FUSED_REQUEST_STATUS_FAILED` |
| 129 (`0x81`) | `FUSED_REQUEST_STATUS_INVALID` |
| 130 (`0x82`) | `FUSED_REQUEST_STATUS_BUSY` |
| 131 (`0x83`) | `FUSED_REQUEST_STATUS_TIMEOUT` |
| 132 (`0x84`) | `FUSED_REQUEST_STATUS_POLL_TIMEOUT` |

### enum `dmub_cmd_secure_display_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__SECURE_DISPLAY_TEST_CMD` |
| 1 | `DMUB_CMD__SECURE_DISPLAY_CRC_STOP_UPDATE` |
| 2 | `DMUB_CMD__SECURE_DISPLAY_CRC_WIN_NOTIFY` |
| 3 | `DMUB_CMD__SECURE_DISPLAY_MULTIPLE_CRC_STOP_UPDATE` |
| 4 | `DMUB_CMD__SECURE_DISPLAY_MULTIPLE_CRC_WIN_NOTIFY` |

### enum `dmub_cmd_psp_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__PSP_ASSR_ENABLE` |

### enum `ips_residency_mode`

| Value | Name |
|---|---|
| 0 | `IPS_RESIDENCY__IPS1_MAX` |
| 1 | `IPS_RESIDENCY__IPS2` |
| 2 | `IPS_RESIDENCY__IPS1_RCG` |
| 3 | `IPS_RESIDENCY__IPS1_ONO2_ON` |
| 4 | `IPS_RESIDENCY__IPS1_Z8_RETENTION` |
| 5 | `IPS_RESIDENCY__PG_ONO_LAST_SEEN_IN_IPS` |
| 6 | `IPS_RESIDENCY__PG_ONO_CURRENT_STATE` |

### enum `dmub_cmd_boot_time_crc_type`

| Value | Name |
|---|---|
| 0 | `DMUB_CMD__BOOT_TIME_CRC_INIT_MEM` |

### union `abm_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `struct {...}` | `bitfields` |
| bit 0 |  | `unsigned int` | `bitfields.abm_enabled` |
| bit 1 |  | `unsigned int` | `bitfields.disable_abm_requested` |
| bit 2 |  | `unsigned int` | `bitfields.disable_abm_immediately` |
| bit 3 |  | `unsigned int` | `bitfields.disable_abm_immediate_keep_gain` |
| bit 4 |  | `unsigned int` | `bitfields.fractional_pwm` |
| bit 5 |  | `unsigned int` | `bitfields.abm_gradual_bl_change` |
| bit 6 |  | `unsigned int` | `bitfields.abm_new_frame` |
| bit 7 |  | `unsigned int` | `bitfields.vb_scaling_enabled` |
| 0x000 | 4 | `unsigned int` | `u32All` |

### struct `abm_save_restore` (80 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union abm_flags` | `flags` |
| 0x004 | 4 | `uint32_t` | `pause` |
| 0x008 | 20 | `uint32_t` | `next_ace_slope[5]` |
| 0x01C | 20 | `uint32_t` | `next_ace_thresh[5]` |
| 0x030 | 20 | `uint32_t` | `next_ace_offset[5]` |
| 0x044 | 4 | `uint32_t` | `knee_threshold` |
| 0x048 | 4 | `uint32_t` | `current_gain` |
| 0x04C | 2 | `uint16_t` | `curr_bl_level` |
| 0x04E | 2 | `uint16_t` | `curr_user_bl_level` |

### union `dmub_addr` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `struct {...}` | `u` |
| 0x000 | 4 | `uint32_t` | `u.low_part` |
| 0x004 | 4 | `uint32_t` | `u.high_part` |
| 0x000 | 8 | `uint64_t` | `quad_part` |

### struct `dmub_soc_bb_params` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `dram_clk_change_blackout_ns` |
| 0x004 | 4 | `uint32_t` | `dram_clk_change_read_only_ns` |
| 0x008 | 4 | `uint32_t` | `dram_clk_change_write_only_ns` |
| 0x00C | 4 | `uint32_t` | `fclk_change_blackout_ns` |
| 0x010 | 4 | `uint32_t` | `g7_ppt_blackout_ns` |
| 0x014 | 4 | `uint32_t` | `stutter_enter_plus_exit_latency_ns` |
| 0x018 | 4 | `uint32_t` | `stutter_exit_latency_ns` |
| 0x01C | 4 | `uint32_t` | `z8_stutter_enter_plus_exit_latency_ns` |
| 0x020 | 4 | `uint32_t` | `z8_stutter_exit_latency_ns` |
| 0x024 | 4 | `uint32_t` | `z8_min_idle_time_ns` |
| 0x028 | 4 | `uint32_t` | `type_b_dram_clk_change_blackout_ns` |
| 0x02C | 4 | `uint32_t` | `type_b_ppt_blackout_ns` |
| 0x030 | 4 | `uint32_t` | `vmin_limit_dispclk_khz` |
| 0x034 | 4 | `uint32_t` | `vmin_limit_dcfclk_khz` |
| 0x038 | 4 | `uint32_t` | `g7_temperature_read_blackout_ns` |

### struct `dmub_rect` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `x` |
| 0x004 | 4 | `uint32_t` | `y` |
| 0x008 | 4 | `uint32_t` | `width` |
| 0x00C | 4 | `uint32_t` | `height` |

### union `dmub_psr_debug_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bitfields` |
| bit 0 |  | `uint32_t` | `bitfields.visual_confirm` |
| bit 1 |  | `uint32_t` | `bitfields.force_full_frame_update` |
| bit 2 |  | `uint32_t` | `bitfields.use_hw_lock_mgr` |
| bit 3 |  | `uint32_t` | `bitfields.force_wakeup_by_tps3` |
| bit 4 |  | `uint32_t` | `bitfields.back_to_back_flip` |
| bit 5 |  | `uint32_t` | `bitfields.enable_ips_visual_confirm` |
| 0x000 | 4 | `uint32_t` | `u32All` |

### union `replay_debug_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bitfields` |
| bit 0 |  | `uint32_t` | `bitfields.visual_confirm` |
| bit 1 |  | `uint32_t` | `bitfields.skip_crc` |
| bit 2 |  | `uint32_t` | `bitfields.force_link_power_on` |
| bit 3 |  | `uint32_t` | `bitfields.force_phy_power_on` |
| bit 4 |  | `uint32_t` | `bitfields.timing_resync_disabled` |
| bit 5 |  | `uint32_t` | `bitfields.skip_crtc_disabled` |
| bit 6 |  | `uint32_t` | `bitfields.force_defer_one_frame_update` |
| bit 7 |  | `uint32_t` | `bitfields.disable_delay_alpm_on` |
| bit 8 |  | `uint32_t` | `bitfields.disable_desync_error_check` |
| bit 9 |  | `uint32_t` | `bitfields.force_self_update_when_abm_non_steady` |
| bit 10 |  | `uint32_t` | `bitfields.enable_ips_visual_confirm` |
| bit 11 |  | `uint32_t` | `bitfields.enable_ips_residency_profiling` |
| bit 12 |  | `uint32_t` | `bitfields.enable_coasting_vtotal_check` |
| bit 13 |  | `uint32_t` | `bitfields.enable_visual_confirm_debug` |
| bit 14 |  | `uint32_t` | `bitfields.debug_log_enabled` |
| bit 15 |  | `uint32_t` | `bitfields.enable_sub_feature_visual_confirm` |
| bit 16 |  | `uint32_t` | `bitfields.enable_oem_visual_confirm` |
| bits 31:17 |  | `uint32_t` | `bitfields.reserved` |
| 0x000 | 4 | `uint32_t` | `u32All` |

### union `replay_visual_confirm_error_state_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bitfields` |
| bit 0 |  | `uint32_t` | `bitfields.desync_error` |
| bit 1 |  | `uint32_t` | `bitfields.state_transition_error` |
| bit 2 |  | `uint32_t` | `bitfields.crc_error` |
| bit 3 |  | `uint32_t` | `bitfields.reserved_3` |
| bit 4 |  | `uint32_t` | `bitfields.incorrect_vtotal_in_static_screen` |
| bit 5 |  | `uint32_t` | `bitfields.no_double_rr` |
| bits 7:6 |  | `uint32_t` | `bitfields.reserved_6_7` |
| bits 31:8 |  | `uint32_t` | `bitfields.reserved_9_31` |
| 0x000 | 4 | `uint32_t` | `u32All` |

### union `replay_hw_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bitfields` |
| bit 0 |  | `uint32_t` | `bitfields.allow_alpm_fw_standby_mode` |
| bit 1 |  | `uint32_t` | `bitfields.dsc_enable_status` |
| bit 2 |  | `uint32_t` | `bitfields.fec_enable_status` |
| bit 3 |  | `uint32_t` | `bitfields.smu_optimizations_en` |
| bit 4 |  | `uint32_t` | `bitfields.phy_power_state` |
| bit 5 |  | `uint32_t` | `bitfields.link_power_state` |
| bit 6 |  | `uint32_t` | `bitfields.force_wakeup_by_tps3` |
| bit 7 |  | `uint32_t` | `bitfields.is_alpm_initialized` |
| bits 9:8 |  | `uint32_t` | `bitfields.alpm_mode` |
| 0x000 | 4 | `uint32_t` | `u32All` |

### union `pr_debug_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bitfields` |
| bit 0 |  | `uint32_t` | `bitfields.visual_confirm` |
| bit 1 |  | `uint32_t` | `bitfields.skip_crc` |
| bit 2 |  | `uint32_t` | `bitfields.force_link_power_on` |
| bit 3 |  | `uint32_t` | `bitfields.force_phy_power_on` |
| bit 4 |  | `uint32_t` | `bitfields.visual_confirm_rate_control` |
| bit 5 |  | `uint32_t` | `bitfields.force_full_frame_update` |
| bit 6 |  | `uint32_t` | `bitfields.force_dpg_on` |
| bit 7 |  | `uint32_t` | `bitfields.force_hubp_on` |
| bit 8 |  | `uint32_t` | `bitfields.enable_oem_visual_confirm` |
| bits 31:9 |  | `uint32_t` | `bitfields.reserved` |
| 0x000 | 4 | `uint32_t` | `u32All` |

### union `pr_hw_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bitfields` |
| bit 0 |  | `uint32_t` | `bitfields.allow_alpm_fw_standby_mode` |
| bit 1 |  | `uint32_t` | `bitfields.dsc_enable_status` |
| bit 2 |  | `uint32_t` | `bitfields.fec_enable_status` |
| bit 3 |  | `uint32_t` | `bitfields.smu_optimizations_en` |
| bit 4 |  | `uint32_t` | `bitfields.link_power_state` |
| bit 5 |  | `uint32_t` | `bitfields.force_wakeup_by_tps3` |
| bit 6 |  | `uint32_t` | `bitfields.is_alpm_initialized` |
| bits 8:7 |  | `uint32_t` | `bitfields.alpm_mode` |
| bits 31:9 |  | `uint32_t` | `bitfields.reserved` |
| 0x000 | 4 | `uint32_t` | `u32All` |

### union `fw_assisted_mclk_switch_version` (1 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| bits 4:0 |  | `uint8_t` | `minor` |
| bits 7:5 |  | `uint8_t` | `major` |
| 0x000 | 1 | `uint8_t` | `ver` |

### struct `dmub_feature_caps` (14 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `psr` |
| 0x001 | 1 | `uint8_t` | `fw_assisted_mclk_switch_ver` |
| 0x002 | 4 | `uint8_t` | `reserved[4]` |
| 0x006 | 1 | `uint8_t` | `subvp_psr_support` |
| 0x007 | 1 | `uint8_t` | `gecc_enable` |
| 0x008 | 1 | `uint8_t` | `replay_supported` |
| 0x009 | 3 | `uint8_t` | `replay_reserved[3]` |
| 0x00C | 1 | `uint8_t` | `abm_aux_backlight_support` |
| 0x00D | 1 | `uint8_t` | `lsdma_support_in_dmu` |

### struct `dmub_visual_confirm_color` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `color_r_cr` |
| 0x002 | 2 | `uint16_t` | `color_g_y` |
| 0x004 | 2 | `uint16_t` | `color_b_cb` |
| 0x006 | 2 | `uint16_t` | `panel_inst` |

### struct `dmub_cursor_offload_pipe_data_dcn30_v1` (96 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `CURSOR0_0_CURSOR_SURFACE_ADDRESS` |
| 0x004 | 4 | `uint32_t` | `CURSOR0_0_CURSOR_SURFACE_ADDRESS_HIGH` |
| bits 15:0 |  | `uint32_t` | `CURSOR0_0_CURSOR_SIZE__CURSOR_WIDTH` |
| bits 31:16 |  | `uint32_t` | `CURSOR0_0_CURSOR_SIZE__CURSOR_HEIGHT` |
| bits 47:32 |  | `uint32_t` | `CURSOR0_0_CURSOR_POSITION__CURSOR_X_POSITION` |
| bits 63:48 |  | `uint32_t` | `CURSOR0_0_CURSOR_POSITION__CURSOR_Y_POSITION` |
| bits 79:64 |  | `uint32_t` | `CURSOR0_0_CURSOR_HOT_SPOT__CURSOR_HOT_SPOT_X` |
| bits 95:80 |  | `uint32_t` | `CURSOR0_0_CURSOR_HOT_SPOT__CURSOR_HOT_SPOT_Y` |
| bits 108:96 |  | `uint32_t` | `CURSOR0_0_CURSOR_DST_OFFSET__CURSOR_DST_X_OFFSET` |
| bit 109 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_ENABLE` |
| bits 112:110 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_MODE` |
| bit 113 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_2X_MAGNIFY` |
| bits 115:114 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_PITCH` |
| bits 120:116 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_LINES_PER_CHUNK` |
| 0x018 | 16 | `uint32_t` | `reserved0[4]` |
| bit 0 |  | `uint32_t` | `CNVC_CUR0_CURSOR0_CONTROL__CUR0_ENABLE` |
| bits 3:1 |  | `uint32_t` | `CNVC_CUR0_CURSOR0_CONTROL__CUR0_MODE` |
| bit 4 |  | `uint32_t` | `CNVC_CUR0_CURSOR0_CONTROL__CUR0_EXPANSION_MODE` |
| bit 5 |  | `uint32_t` | `CNVC_CUR0_CURSOR0_CONTROL__CUR0_ROM_EN` |
| bits 29:6 |  | `uint32_t` | `CNVC_CUR0_CURSOR0_COLOR0__CUR0_COLOR0` |
| bits 53:30 |  | `uint32_t` | `CNVC_CUR0_CURSOR0_COLOR1__CUR0_COLOR1` |
| bits 69:54 |  | `uint32_t` | `CNVC_CUR0_CURSOR0_FP_SCALE_BIAS__CUR0_FP_BIAS` |
| 0x034 | 4 | `uint32_t` | `CNVC_CUR0_CURSOR0_FP_SCALE_BIAS__CUR0_FP_SCALE` |
| bits 15:0 |  | `uint32_t` | `(reserved)` |
| 0x03C | 20 | `uint32_t` | `reserved1[5]` |
| bits 7:0 |  | `uint32_t` | `HUBPREQ0_CURSOR_SETTINGS__CURSOR0_DST_Y_OFFSET` |
| bits 15:8 |  | `uint32_t` | `HUBPREQ0_CURSOR_SETTINGS__CURSOR0_CHUNK_HDL_ADJUST` |
| 0x054 | 12 | `uint32_t` | `reserved2[3]` |

### struct `dmub_cursor_offload_pipe_data_dcn401_v1` (96 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `CURSOR0_0_CURSOR_SURFACE_ADDRESS` |
| 0x004 | 4 | `uint32_t` | `CURSOR0_0_CURSOR_SURFACE_ADDRESS_HIGH` |
| bits 15:0 |  | `uint32_t` | `CURSOR0_0_CURSOR_SIZE__CURSOR_WIDTH` |
| bits 31:16 |  | `uint32_t` | `CURSOR0_0_CURSOR_SIZE__CURSOR_HEIGHT` |
| bits 47:32 |  | `uint32_t` | `CURSOR0_0_CURSOR_POSITION__CURSOR_X_POSITION` |
| bits 63:48 |  | `uint32_t` | `CURSOR0_0_CURSOR_POSITION__CURSOR_Y_POSITION` |
| bits 79:64 |  | `uint32_t` | `CURSOR0_0_CURSOR_HOT_SPOT__CURSOR_HOT_SPOT_X` |
| bits 95:80 |  | `uint32_t` | `CURSOR0_0_CURSOR_HOT_SPOT__CURSOR_HOT_SPOT_Y` |
| bits 108:96 |  | `uint32_t` | `CURSOR0_0_CURSOR_DST_OFFSET__CURSOR_DST_X_OFFSET` |
| bit 109 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_ENABLE` |
| bits 112:110 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_MODE` |
| bit 113 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_2X_MAGNIFY` |
| bits 115:114 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_PITCH` |
| bits 120:116 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_LINES_PER_CHUNK` |
| 0x018 | 16 | `uint32_t` | `reserved0[4]` |
| bit 0 |  | `uint32_t` | `CM_CUR0_CURSOR0_CONTROL__CUR0_ENABLE` |
| bits 3:1 |  | `uint32_t` | `CM_CUR0_CURSOR0_CONTROL__CUR0_MODE` |
| bit 4 |  | `uint32_t` | `CM_CUR0_CURSOR0_CONTROL__CUR0_EXPANSION_MODE` |
| bit 5 |  | `uint32_t` | `CM_CUR0_CURSOR0_CONTROL__CUR0_ROM_EN` |
| bits 29:6 |  | `uint32_t` | `CM_CUR0_CURSOR0_COLOR0__CUR0_COLOR0` |
| bits 53:30 |  | `uint32_t` | `CM_CUR0_CURSOR0_COLOR1__CUR0_COLOR1` |
| bits 69:54 |  | `uint32_t` | `CM_CUR0_CURSOR0_FP_SCALE_BIAS_G_Y__CUR0_FP_BIAS_G_Y` |
| 0x034 | 4 | `uint32_t` | `CM_CUR0_CURSOR0_FP_SCALE_BIAS_G_Y__CUR0_FP_SCALE_G_Y` |
| bits 15:0 |  | `uint32_t` | `(reserved)` |
| bits 31:16 |  | `uint32_t` | `CM_CUR0_CURSOR0_FP_SCALE_BIAS_RB_CRCB__CUR0_FP_BIAS_RB_CRCB` |
| bits 47:32 |  | `uint32_t` | `CM_CUR0_CURSOR0_FP_SCALE_BIAS_RB_CRCB__CUR0_FP_SCALE_RB_CRCB` |
| 0x040 | 16 | `uint32_t` | `reserved1[4]` |
| bits 7:0 |  | `uint32_t` | `HUBPREQ0_CURSOR_SETTINGS__CURSOR0_DST_Y_OFFSET` |
| bits 15:8 |  | `uint32_t` | `HUBPREQ0_CURSOR_SETTINGS__CURSOR0_CHUNK_HDL_ADJUST` |
| bit 16 |  | `uint32_t` | `HUBP0_DCHUBP_MALL_CONFIG__USE_MALL_FOR_CURSOR` |
| 0x054 | 12 | `uint32_t` | `reserved2[3]` |

### struct `dmub_cursor_offload_pipe_data_dcn60_v1` (96 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `CURSOR0_0_CURSOR_SURFACE_ADDRESS` |
| 0x004 | 4 | `uint32_t` | `CURSOR0_0_CURSOR_SURFACE_ADDRESS_HIGH` |
| bits 15:0 |  | `uint32_t` | `CURSOR0_0_CURSOR_SIZE__CURSOR_WIDTH` |
| bits 31:16 |  | `uint32_t` | `CURSOR0_0_CURSOR_SIZE__CURSOR_HEIGHT` |
| bits 47:32 |  | `uint32_t` | `CURSOR0_0_CURSOR_POSITION__CURSOR_X_POSITION` |
| bits 63:48 |  | `uint32_t` | `CURSOR0_0_CURSOR_POSITION__CURSOR_Y_POSITION` |
| bits 79:64 |  | `uint32_t` | `CURSOR0_0_CURSOR_HOT_SPOT__CURSOR_HOT_SPOT_X` |
| bits 95:80 |  | `uint32_t` | `CURSOR0_0_CURSOR_HOT_SPOT__CURSOR_HOT_SPOT_Y` |
| bits 108:96 |  | `uint32_t` | `CURSOR0_0_CURSOR_DST_OFFSET__CURSOR_DST_X_OFFSET` |
| bit 109 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_ENABLE` |
| bits 112:110 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_MODE` |
| bit 113 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_2X_MAGNIFY` |
| bits 115:114 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_PITCH` |
| bits 120:116 |  | `uint32_t` | `CURSOR0_0_CURSOR_CONTROL__CURSOR_LINES_PER_CHUNK` |
| 0x018 | 16 | `uint32_t` | `reserved0[4]` |
| bit 0 |  | `uint32_t` | `CM_CUR0_CURSOR0_CONTROL__CUR0_ENABLE` |
| bits 3:1 |  | `uint32_t` | `CM_CUR0_CURSOR0_CONTROL__CUR0_MODE` |
| bit 4 |  | `uint32_t` | `CM_CUR0_CURSOR0_CONTROL__CUR0_EXPANSION_MODE` |
| bit 5 |  | `uint32_t` | `CM_CUR0_CURSOR0_CONTROL__CUR0_ROM_EN` |
| bits 29:6 |  | `uint32_t` | `CM_CUR0_CURSOR0_COLOR0__CUR0_COLOR0` |
| bits 53:30 |  | `uint32_t` | `CM_CUR0_CURSOR0_COLOR1__CUR0_COLOR1` |
| bits 69:54 |  | `uint32_t` | `CM_CUR0_CURSOR0_FP_SCALE_BIAS_G_Y__CUR0_FP_BIAS_G_Y` |
| 0x034 | 4 | `uint32_t` | `CM_CUR0_CURSOR0_FP_SCALE_BIAS_G_Y__CUR0_FP_SCALE_G_Y` |
| bits 15:0 |  | `uint32_t` | `(reserved)` |
| bits 31:16 |  | `uint32_t` | `CM_CUR0_CURSOR0_FP_SCALE_BIAS_RB_CRCB__CUR0_FP_BIAS_RB_CRCB` |
| bits 47:32 |  | `uint32_t` | `CM_CUR0_CURSOR0_FP_SCALE_BIAS_RB_CRCB__CUR0_FP_SCALE_RB_CRCB` |
| 0x040 | 16 | `uint32_t` | `reserved1[4]` |
| bits 7:0 |  | `uint32_t` | `HUBPREQ0_CURSOR_SETTINGS__CURSOR0_DST_Y_OFFSET` |
| bits 15:8 |  | `uint32_t` | `HUBPREQ0_CURSOR_SETTINGS__CURSOR0_CHUNK_HDL_ADJUST` |
| bit 16 |  | `uint32_t` | `HUBPREQ0_CURSOR_SETTINGS__FORCE_CURSOR_TO_DISP_PREF` |
| 0x054 | 12 | `uint32_t` | `reserved2[3]` |

### struct `dmub_cursor_offload_pipe_data_v1` (96 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 96 | `struct dmub_cursor_offload_pipe_data_dcn30_v1` | `dcn30` |
| 0x000 | 96 | `struct dmub_cursor_offload_pipe_data_dcn401_v1` | `dcn401` |
| 0x000 | 96 | `struct dmub_cursor_offload_pipe_data_dcn60_v1` | `dcn60` |
| 0x000 | 96 | `uint8_t` | `payload[96]` |

### struct `dmub_cursor_offload_payload_data_v1` (592 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `write_idx_start` |
| 0x004 | 4 | `uint32_t` | `write_idx_finish` |
| 0x008 | 4 | `uint32_t` | `pipe_mask` |
| 0x00C | 4 | `uint32_t` | `reserved` |
| 0x010 | 576 | `struct dmub_cursor_offload_pipe_data_v1` | `pipe_data[6]` |

### struct `dmub_cursor_offload_stream_v1` (2372 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2368 | `struct dmub_cursor_offload_payload_data_v1` | `payloads[4]` |
| 0x940 | 4 | `uint32_t` | `write_idx` |

### struct `dmub_cursor_offload_v1` (14232 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 14232 | `struct dmub_cursor_offload_stream_v1` | `offload_streams[6]` |

### union `dmub_fw_meta_feature_bits` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.shared_state_link_detection` |
| bit 1 |  | `uint32_t` | `bits.cursor_offload_v1_support` |
| bit 2 |  | `uint32_t` | `bits.inbox0_lock_support` |
| bit 3 |  | `uint32_t` | `bits.inbox0_lock_split` |
| bits 31:4 |  | `uint32_t` | `bits.reserved` |
| 0x000 | 4 | `uint32_t` | `all` |

### struct `dmub_fw_meta_info` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `magic_value` |
| 0x004 | 4 | `uint32_t` | `fw_region_size` |
| 0x008 | 4 | `uint32_t` | `trace_buffer_size` |
| 0x00C | 4 | `uint32_t` | `fw_version` |
| 0x010 | 1 | `uint8_t` | `dal_fw` |
| 0x011 | 3 | `uint8_t` | `reserved[3]` |
| 0x014 | 4 | `uint32_t` | `shared_state_size` |
| 0x018 | 2 | `uint16_t` | `shared_state_features` |
| 0x01A | 2 | `uint16_t` | `reserved2` |
| 0x01C | 4 | `union dmub_fw_meta_feature_bits` | `feature_bits` |

### union `dmub_fw_meta` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 32 | `struct dmub_fw_meta_info` | `info` |
| 0x000 | 64 | `uint8_t` | `reserved[64]` |

### struct `dmcub_trace_buf_entry` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `dmub_trace_code_t` | `trace_code` |
| 0x004 | 4 | `uint32_t` | `tick_count` |
| 0x008 | 4 | `uint32_t` | `param0` |
| 0x00C | 4 | `uint32_t` | `param1` |

### union `dmub_fw_boot_status` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.dal_fw` |
| bit 1 |  | `uint32_t` | `bits.mailbox_rdy` |
| bit 2 |  | `uint32_t` | `bits.optimized_init_done` |
| bit 3 |  | `uint32_t` | `bits.restore_required` |
| bit 4 |  | `uint32_t` | `bits.defer_load` |
| bit 5 |  | `uint32_t` | `bits.fams_enabled` |
| bit 6 |  | `uint32_t` | `bits.detection_required` |
| bit 7 |  | `uint32_t` | `bits.hw_power_init_done` |
| bit 8 |  | `uint32_t` | `bits.ono_regions_enabled` |
| 0x000 | 4 | `uint32_t` | `all` |

### union `dmub_lvtma_status` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.psp_ok` |
| bit 1 |  | `uint32_t` | `bits.edp_on` |
| bits 31:2 |  | `uint32_t` | `bits.reserved` |
| 0x000 | 4 | `uint32_t` | `all` |

### union `dmub_fw_boot_options` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.pemu_env` |
| bit 1 |  | `uint32_t` | `bits.fpga_env` |
| bit 2 |  | `uint32_t` | `bits.optimized_init` |
| bit 3 |  | `uint32_t` | `bits.skip_phy_access` |
| bit 4 |  | `uint32_t` | `bits.disable_clk_gate` |
| bit 5 |  | `uint32_t` | `bits.skip_phy_init_panel_sequence` |
| bit 6 |  | `uint32_t` | `bits.z10_disable` |
| bit 7 |  | `uint32_t` | `bits.enable_dpia` |
| bit 8 |  | `uint32_t` | `bits.invalid_vbios_data` |
| bit 9 |  | `uint32_t` | `bits.dpia_supported` |
| bit 10 |  | `uint32_t` | `bits.sel_mux_phy_c_d_phy_f_g` |
| bit 11 |  | `uint32_t` | `bits.power_optimization` |
| bit 12 |  | `uint32_t` | `bits.diag_env` |
| bit 13 |  | `uint32_t` | `bits.gpint_scratch8` |
| bit 14 |  | `uint32_t` | `bits.usb4_cm_version` |
| bit 15 |  | `uint32_t` | `bits.dpia_hpd_int_enable_supported` |
| bit 16 |  | `uint32_t` | `bits.enable_non_transparent_setconfig` |
| bit 17 |  | `uint32_t` | `bits.disable_clk_ds` |
| bit 18 |  | `uint32_t` | `bits.disable_timeout_recovery` |
| bit 19 |  | `uint32_t` | `bits.ips_pg_disable` |
| bits 22:20 |  | `uint32_t` | `bits.ips_disable` |
| bit 23 |  | `uint32_t` | `bits.ips_sequential_ono` |
| bit 24 |  | `uint32_t` | `bits.disable_sldo_opt` |
| bit 25 |  | `uint32_t` | `bits.lower_hbr3_phy_ssc` |
| bit 26 |  | `uint32_t` | `bits.override_hbr3_pll_vco` |
| bit 27 |  | `uint32_t` | `bits.disable_dpia_bw_allocation` |
| bit 28 |  | `uint32_t` | `bits.bootcrc_en_at_preos` |
| bit 29 |  | `uint32_t` | `bits.bootcrc_en_at_S0i3` |
| bit 30 |  | `uint32_t` | `bits.bootcrc_boot_mode` |
| bit 31 |  | `uint32_t` | `bits.reserved` |
| 0x000 | 4 | `uint32_t` | `all` |

### union `dmub_shared_state_ips_fw_signals` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.ips1_commit` |
| bit 1 |  | `uint32_t` | `bits.ips2_commit` |
| bit 2 |  | `uint32_t` | `bits.in_idle` |
| bit 3 |  | `uint32_t` | `bits.detection_required` |
| bit 4 |  | `uint32_t` | `bits.ips1z8_commit` |
| bits 31:5 |  | `uint32_t` | `bits.reserved_bits` |
| 0x000 | 4 | `uint32_t` | `all` |

### union `dmub_shared_state_ips_driver_signals` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.allow_pg` |
| bit 1 |  | `uint32_t` | `bits.allow_ips1` |
| bit 2 |  | `uint32_t` | `bits.allow_ips2` |
| bit 3 |  | `uint32_t` | `bits.allow_z10` |
| bit 4 |  | `uint32_t` | `bits.allow_idle` |
| bit 5 |  | `uint32_t` | `bits.allow_ips0_rcg` |
| bit 6 |  | `uint32_t` | `bits.allow_ips1_rcg` |
| bit 7 |  | `uint32_t` | `bits.allow_ips1z8` |
| bit 8 |  | `uint32_t` | `bits.allow_dynamic_ips1` |
| bit 9 |  | `uint32_t` | `bits.allow_dynamic_ips1_z8` |
| bits 31:10 |  | `uint32_t` | `bits.reserved_bits` |
| 0x000 | 4 | `uint32_t` | `all` |

### struct `dmub_shared_state_debug_setup` (248 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 248 | `struct {...}` | `profile_mode` |
| 0x000 | 248 | `uint32_t` | `profile_mode.exclude_points[62]` |

### struct `dmub_shared_state_ips_fw` (248 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union dmub_shared_state_ips_fw_signals` | `signals` |
| 0x004 | 4 | `uint32_t` | `rcg_entry_count` |
| 0x008 | 4 | `uint32_t` | `rcg_exit_count` |
| 0x00C | 4 | `uint32_t` | `ips1_entry_count` |
| 0x010 | 4 | `uint32_t` | `ips1_exit_count` |
| 0x014 | 4 | `uint32_t` | `ips2_entry_count` |
| 0x018 | 4 | `uint32_t` | `ips2_exit_count` |
| 0x01C | 4 | `uint32_t` | `ips1_z8ret_entry_count` |
| 0x020 | 4 | `uint32_t` | `ips1_z8ret_exit_count` |
| 0x024 | 212 | `uint32_t` | `reserved[53]` |

### struct `dmub_shared_state_ips_driver` (248 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union dmub_shared_state_ips_driver_signals` | `signals` |
| 0x004 | 244 | `uint32_t` | `reserved[61]` |

### struct `dmub_shared_state_cursor_offload_stream_v1` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `last_write_idx` |
| 0x004 | 28 | `uint8_t` | `reserved[28]` |

### struct `dmub_shared_state_cursor_offload_v1` (248 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 192 | `struct dmub_shared_state_cursor_offload_stream_v1` | `offload_streams[6]` |
| 0x0C0 | 56 | `uint8_t` | `reserved[56]` |

### struct `dmub_shared_state_feature_common` (248 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 248 | `uint32_t` | `padding[62]` |

### struct `dmub_shared_state_feature_header` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `id` |
| 0x002 | 2 | `uint16_t` | `version` |
| 0x004 | 4 | `uint32_t` | `reserved` |

### struct `dmub_shared_state_feature_block` (256 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `struct dmub_shared_state_feature_header` | `header` |
| 0x008 | 248 | `union {...}` | `data` |
| 0x008 | 248 | `struct dmub_shared_state_feature_common` | `data.common` |
| 0x008 | 248 | `struct dmub_shared_state_ips_fw` | `data.ips_fw` |
| 0x008 | 248 | `struct dmub_shared_state_ips_driver` | `data.ips_driver` |
| 0x008 | 248 | `struct dmub_shared_state_debug_setup` | `data.debug_setup` |
| 0x008 | 248 | `struct dmub_shared_state_cursor_offload_v1` | `data.cursor_offload_v1` |

### union `dmub_gpint_data_register` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bits 15:0 |  | `uint32_t` | `bits.param` |
| bits 27:16 |  | `uint32_t` | `bits.command_code` |
| bits 31:28 |  | `uint32_t` | `bits.status` |
| 0x000 | 4 | `uint32_t` | `all` |

### union `dmub_inbox0_cmd_common` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bits 7:0 |  | `uint32_t` | `bits.command_code` |
| bits 31:8 |  | `uint32_t` | `bits.param` |
| 0x000 | 4 | `uint32_t` | `all` |

### union `dmub_inbox0_cmd_lock_hw` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bits 7:0 |  | `uint32_t` | `bits.command_code` |
| bits 9:8 |  | `uint32_t` | `bits.hw_lock_client` |
| bits 12:10 |  | `uint32_t` | `bits.otg_inst` |
| bits 15:13 |  | `uint32_t` | `bits.opp_inst` |
| bits 18:16 |  | `uint32_t` | `bits.dig_inst` |
| bit 19 |  | `uint32_t` | `bits.lock_pipe` |
| bit 20 |  | `uint32_t` | `bits.lock_cursor` |
| bit 21 |  | `uint32_t` | `bits.lock_dig` |
| bit 22 |  | `uint32_t` | `bits.triple_buffer_lock` |
| bit 23 |  | `uint32_t` | `bits.lock` |
| bit 24 |  | `uint32_t` | `bits.should_release` |
| bits 31:25 |  | `uint32_t` | `bits.reserved` |
| 0x000 | 4 | `uint32_t` | `all` |

### union `dmub_inbox0_data_register` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union dmub_inbox0_cmd_common` | `inbox0_cmd_common` |
| 0x000 | 4 | `union dmub_inbox0_cmd_lock_hw` | `inbox0_cmd_lock_hw` |

### struct `dmub_cmd_header` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| bits 7:0 |  | `unsigned int` | `type` |
| bits 15:8 |  | `unsigned int` | `sub_type` |
| bit 16 |  | `unsigned int` | `ret_status` |
| bit 17 |  | `unsigned int` | `multi_cmd_pending` |
| bit 18 |  | `unsigned int` | `is_reg_based` |
| bits 23:19 |  | `unsigned int` | `reserved0` |
| bits 29:24 |  | `unsigned int` | `payload_bytes` |
| bits 31:30 |  | `unsigned int` | `reserved1` |

### struct `dmub_rb_cmd_common` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |

### struct `dmub_cmd_PLAT_54186_wa` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `DCSURF_SURFACE_CONTROL` |
| 0x004 | 4 | `uint32_t` | `DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH` |
| 0x008 | 4 | `uint32_t` | `DCSURF_PRIMARY_SURFACE_ADDRESS` |
| 0x00C | 4 | `uint32_t` | `DCSURF_PRIMARY_SURFACE_ADDRESS_HIGH_C` |
| 0x010 | 4 | `uint32_t` | `DCSURF_PRIMARY_SURFACE_ADDRESS_C` |
| 0x014 | 4 | `struct {...}` | `flip_params` |
| bits 3:0 |  | `uint32_t` | `flip_params.hubp_inst` |
| bit 4 |  | `uint32_t` | `flip_params.tmz_surface` |
| bit 5 |  | `uint32_t` | `flip_params.immediate` |
| bits 9:6 |  | `uint32_t` | `flip_params.vmid` |
| bit 10 |  | `uint32_t` | `flip_params.grph_stereo` |
| bits 31:11 |  | `uint32_t` | `flip_params.reserved` |
| 0x018 | 36 | `uint32_t` | `reserved[9]` |

### struct `dmub_rb_cmd_PLAT_54186_wa` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `struct dmub_cmd_PLAT_54186_wa` | `flip` |

### struct `dmub_rb_cmd_mall` (38 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `union dmub_addr` | `cursor_copy_src` |
| 0x00C | 8 | `union dmub_addr` | `cursor_copy_dst` |
| 0x014 | 4 | `uint32_t` | `tmr_delay` |
| 0x018 | 4 | `uint32_t` | `tmr_scale` |
| 0x01C | 2 | `uint16_t` | `cursor_width` |
| 0x01E | 2 | `uint16_t` | `cursor_pitch` |
| 0x020 | 2 | `uint16_t` | `cursor_height` |
| 0x022 | 1 | `uint8_t` | `cursor_bpp` |
| 0x023 | 1 | `uint8_t` | `debug_bits` |
| 0x024 | 1 | `uint8_t` | `reserved1` |
| 0x025 | 1 | `uint8_t` | `reserved2` |

### struct `dmub_rb_cmd_cab_for_ss` (6 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 1 | `uint8_t` | `cab_alloc_ways` |
| 0x005 | 1 | `uint8_t` | `debug_bits` |

### struct `dmub_cmd_fw_assisted_mclk_switch_pipe_data_v2` (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 27 | `union {...}` | `pipe_config` |
| 0x000 | 27 | `struct {...}` | `pipe_config.subvp_data` |
| 0x000 | 4 | `uint32_t` | `pipe_config.subvp_data.pix_clk_100hz` |
| 0x004 | 2 | `uint16_t` | `pipe_config.subvp_data.main_vblank_start` |
| 0x006 | 2 | `uint16_t` | `pipe_config.subvp_data.main_vblank_end` |
| 0x008 | 2 | `uint16_t` | `pipe_config.subvp_data.mall_region_lines` |
| 0x00A | 2 | `uint16_t` | `pipe_config.subvp_data.prefetch_lines` |
| 0x00C | 2 | `uint16_t` | `pipe_config.subvp_data.prefetch_to_mall_start_lines` |
| 0x00E | 2 | `uint16_t` | `pipe_config.subvp_data.processing_delay_lines` |
| 0x010 | 2 | `uint16_t` | `pipe_config.subvp_data.htotal` |
| 0x012 | 2 | `uint16_t` | `pipe_config.subvp_data.vtotal` |
| 0x014 | 1 | `uint8_t` | `pipe_config.subvp_data.main_pipe_index` |
| 0x015 | 1 | `uint8_t` | `pipe_config.subvp_data.phantom_pipe_index` |
| 0x016 | 1 | `uint8_t` | `pipe_config.subvp_data.scale_factor_numerator` |
| 0x017 | 1 | `uint8_t` | `pipe_config.subvp_data.scale_factor_denominator` |
| 0x018 | 1 | `uint8_t` | `pipe_config.subvp_data.is_drr` |
| 0x019 | 1 | `uint8_t` | `pipe_config.subvp_data.main_split_pipe_index` |
| 0x01A | 1 | `uint8_t` | `pipe_config.subvp_data.phantom_split_pipe_index` |
| 0x000 | 24 | `struct {...}` | `pipe_config.vblank_data` |
| 0x000 | 4 | `uint32_t` | `pipe_config.vblank_data.pix_clk_100hz` |
| 0x004 | 2 | `uint16_t` | `pipe_config.vblank_data.vblank_start` |
| 0x006 | 2 | `uint16_t` | `pipe_config.vblank_data.vblank_end` |
| 0x008 | 2 | `uint16_t` | `pipe_config.vblank_data.vstartup_start` |
| 0x00A | 2 | `uint16_t` | `pipe_config.vblank_data.vtotal` |
| 0x00C | 2 | `uint16_t` | `pipe_config.vblank_data.htotal` |
| 0x00E | 1 | `uint8_t` | `pipe_config.vblank_data.vblank_pipe_index` |
| 0x00F | 1 | `uint8_t` | `pipe_config.vblank_data.padding[1]` |
| 0x010 | 8 | `struct {...}` | `pipe_config.vblank_data.drr_info` |
| 0x010 | 1 | `uint8_t` | `pipe_config.vblank_data.drr_info.drr_in_use` |
| 0x011 | 1 | `uint8_t` | `pipe_config.vblank_data.drr_info.drr_window_size_ms` |
| 0x012 | 2 | `uint16_t` | `pipe_config.vblank_data.drr_info.min_vtotal_supported` |
| 0x014 | 2 | `uint16_t` | `pipe_config.vblank_data.drr_info.max_vtotal_supported` |
| 0x016 | 1 | `uint8_t` | `pipe_config.vblank_data.drr_info.use_ramping` |
| 0x017 | 1 | `uint8_t` | `pipe_config.vblank_data.drr_info.drr_vblank_start_margin` |
| 0x01B | 1 | `uint8_t` | `mode` |

### struct `dmub_cmd_fw_assisted_mclk_switch_config_v2` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `watermark_a_cache` |
| 0x002 | 1 | `uint8_t` | `vertical_int_margin_us` |
| 0x003 | 1 | `uint8_t` | `pstate_allow_width_us` |
| 0x004 | 56 | `struct dmub_cmd_fw_assisted_mclk_switch_pipe_data_v2` | `pipe_data[2]` |

### struct `dmub_rb_cmd_fw_assisted_mclk_switch_v2` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `struct dmub_cmd_fw_assisted_mclk_switch_config_v2` | `config_data` |

### struct `dmub_flip_addr_info` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `surf_addr_lo` |
| 0x004 | 4 | `uint32_t` | `surf_addr_c_lo` |
| 0x008 | 4 | `uint32_t` | `meta_addr_lo` |
| 0x00C | 4 | `uint32_t` | `meta_addr_c_lo` |
| 0x010 | 2 | `uint16_t` | `surf_addr_hi` |
| 0x012 | 2 | `uint16_t` | `surf_addr_c_hi` |
| 0x014 | 2 | `uint16_t` | `meta_addr_hi` |
| 0x016 | 2 | `uint16_t` | `meta_addr_c_hi` |

### struct `dmub_fams2_flip_info` (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `union {...}` | `config` |
| 0x000 | 1 | `struct {...}` | `config.bits` |
| bit 0 |  | `uint8_t` | `config.bits.is_immediate` |
| 0x000 | 1 | `uint8_t` | `config.all` |
| 0x001 | 1 | `uint8_t` | `otg_inst` |
| 0x002 | 1 | `uint8_t` | `pipe_mask` |
| 0x003 | 1 | `uint8_t` | `pad` |
| 0x004 | 24 | `struct dmub_flip_addr_info` | `addr_info` |

### struct `dmub_rb_cmd_fams2_flip` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 28 | `struct dmub_fams2_flip_info` | `flip_info` |

### struct `dmub_cmd_lsdma_data` (56 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 56 | `union {...}` | `u` |
| 0x000 | 12 | `struct {...}` | `u.init_data` |
| 0x000 | 8 | `union dmub_addr` | `u.init_data.gpu_addr_base` |
| 0x008 | 4 | `uint32_t` | `u.init_data.ring_size` |
| 0x000 | 48 | `struct {...}` | `u.tiled_copy_data` |
| 0x000 | 4 | `uint32_t` | `u.tiled_copy_data.src_addr_lo` |
| 0x004 | 4 | `uint32_t` | `u.tiled_copy_data.src_addr_hi` |
| 0x008 | 4 | `uint32_t` | `u.tiled_copy_data.dst_addr_lo` |
| 0x00C | 4 | `uint32_t` | `u.tiled_copy_data.dst_addr_hi` |
| bits 15:0 |  | `uint32_t` | `u.tiled_copy_data.src_x` |
| bits 31:16 |  | `uint32_t` | `u.tiled_copy_data.src_y` |
| bits 47:32 |  | `uint32_t` | `u.tiled_copy_data.dst_x` |
| bits 63:48 |  | `uint32_t` | `u.tiled_copy_data.dst_y` |
| bits 79:64 |  | `uint32_t` | `u.tiled_copy_data.src_width` |
| bits 95:80 |  | `uint32_t` | `u.tiled_copy_data.src_height` |
| bits 111:96 |  | `uint32_t` | `u.tiled_copy_data.dst_width` |
| bits 127:112 |  | `uint32_t` | `u.tiled_copy_data.dst_height` |
| bits 143:128 |  | `uint32_t` | `u.tiled_copy_data.rect_x` |
| bits 159:144 |  | `uint32_t` | `u.tiled_copy_data.rect_y` |
| bits 164:160 |  | `uint32_t` | `u.tiled_copy_data.src_swizzle_mode` |
| bits 169:165 |  | `uint32_t` | `u.tiled_copy_data.src_mip_max` |
| bits 174:170 |  | `uint32_t` | `u.tiled_copy_data.src_mip_id` |
| bits 179:175 |  | `uint32_t` | `u.tiled_copy_data.dst_mip_max` |
| bits 184:180 |  | `uint32_t` | `u.tiled_copy_data.dst_swizzle_mode` |
| bits 189:185 |  | `uint32_t` | `u.tiled_copy_data.dst_mip_id` |
| bit 190 |  | `uint32_t` | `u.tiled_copy_data.dcc` |
| bit 191 |  | `uint32_t` | `u.tiled_copy_data.padding1` |
| bits 197:192 |  | `uint32_t` | `u.tiled_copy_data.data_format` |
| bits 201:198 |  | `uint32_t` | `u.tiled_copy_data.tmz` |
| bits 204:202 |  | `uint32_t` | `u.tiled_copy_data.dst_element_size` |
| bits 207:205 |  | `uint32_t` | `u.tiled_copy_data.num_type` |
| bits 210:208 |  | `uint32_t` | `u.tiled_copy_data.src_element_size` |
| bits 212:211 |  | `uint32_t` | `u.tiled_copy_data.write_compress` |
| bits 215:213 |  | `uint32_t` | `u.tiled_copy_data.cache_policy_dst` |
| bits 218:216 |  | `uint32_t` | `u.tiled_copy_data.cache_policy_src` |
| bits 220:219 |  | `uint32_t` | `u.tiled_copy_data.read_compress` |
| bits 222:221 |  | `uint32_t` | `u.tiled_copy_data.max_com` |
| bit 223 |  | `uint32_t` | `u.tiled_copy_data.max_uncom` |
| bits 225:224 |  | `uint32_t` | `u.tiled_copy_data.dst_dim` |
| bits 227:226 |  | `uint32_t` | `u.tiled_copy_data.src_dim` |
| bits 255:228 |  | `uint32_t` | `u.tiled_copy_data.padding` |
| 0x000 | 24 | `struct {...}` | `u.linear_copy_data` |
| 0x000 | 4 | `uint32_t` | `u.linear_copy_data.src_lo` |
| 0x004 | 4 | `uint32_t` | `u.linear_copy_data.src_hi` |
| 0x008 | 4 | `uint32_t` | `u.linear_copy_data.dst_lo` |
| 0x00C | 4 | `uint32_t` | `u.linear_copy_data.dst_hi` |
| bits 29:0 |  | `uint32_t` | `u.linear_copy_data.count` |
| bits 31:30 |  | `uint32_t` | `u.linear_copy_data.pad0` |
| bits 35:32 |  | `uint32_t` | `u.linear_copy_data.tmz` |
| bits 38:36 |  | `uint32_t` | `u.linear_copy_data.cache_policy_src` |
| bits 41:39 |  | `uint32_t` | `u.linear_copy_data.cache_policy_dst` |
| bits 47:42 |  | `uint32_t` | `u.linear_copy_data.data_format` |
| bits 50:48 |  | `uint32_t` | `u.linear_copy_data.num_type` |
| bits 52:51 |  | `uint32_t` | `u.linear_copy_data.read_compress` |
| bits 54:53 |  | `uint32_t` | `u.linear_copy_data.write_compress` |
| bits 56:55 |  | `uint32_t` | `u.linear_copy_data.max_com` |
| bit 57 |  | `uint32_t` | `u.linear_copy_data.max_uncom` |
| bits 63:58 |  | `uint32_t` | `u.linear_copy_data.pad1` |
| 0x000 | 44 | `struct {...}` | `u.linear_sub_window_copy_data` |
| 0x000 | 4 | `uint32_t` | `u.linear_sub_window_copy_data.src_lo` |
| 0x004 | 4 | `uint32_t` | `u.linear_sub_window_copy_data.src_hi` |
| 0x008 | 4 | `uint32_t` | `u.linear_sub_window_copy_data.dst_lo` |
| 0x00C | 4 | `uint32_t` | `u.linear_sub_window_copy_data.dst_hi` |
| bits 15:0 |  | `uint32_t` | `u.linear_sub_window_copy_data.src_x` |
| bits 31:16 |  | `uint32_t` | `u.linear_sub_window_copy_data.src_y` |
| bits 47:32 |  | `uint32_t` | `u.linear_sub_window_copy_data.dst_x` |
| bits 63:48 |  | `uint32_t` | `u.linear_sub_window_copy_data.dst_y` |
| bits 79:64 |  | `uint32_t` | `u.linear_sub_window_copy_data.rect_x` |
| bits 95:80 |  | `uint32_t` | `u.linear_sub_window_copy_data.rect_y` |
| bits 111:96 |  | `uint32_t` | `u.linear_sub_window_copy_data.src_pitch` |
| bits 127:112 |  | `uint32_t` | `u.linear_sub_window_copy_data.dst_pitch` |
| 0x020 | 4 | `uint32_t` | `u.linear_sub_window_copy_data.src_slice_pitch` |
| 0x024 | 4 | `uint32_t` | `u.linear_sub_window_copy_data.dst_slice_pitch` |
| bits 3:0 |  | `uint32_t` | `u.linear_sub_window_copy_data.tmz` |
| bits 6:4 |  | `uint32_t` | `u.linear_sub_window_copy_data.element_size` |
| bits 9:7 |  | `uint32_t` | `u.linear_sub_window_copy_data.src_cache_policy` |
| bits 12:10 |  | `uint32_t` | `u.linear_sub_window_copy_data.dst_cache_policy` |
| bits 18:13 |  | `uint32_t` | `u.linear_sub_window_copy_data.data_format` |
| bits 21:19 |  | `uint32_t` | `u.linear_sub_window_copy_data.num_type` |
| bits 23:22 |  | `uint32_t` | `u.linear_sub_window_copy_data.read_compress` |
| bits 25:24 |  | `uint32_t` | `u.linear_sub_window_copy_data.write_compress` |
| bits 27:26 |  | `uint32_t` | `u.linear_sub_window_copy_data.max_com` |
| bit 28 |  | `uint32_t` | `u.linear_sub_window_copy_data.max_uncom` |
| bits 31:29 |  | `uint32_t` | `u.linear_sub_window_copy_data.reserved0` |
| 0x000 | 8 | `struct {...}` | `u.reg_write_data` |
| 0x000 | 4 | `uint32_t` | `u.reg_write_data.reg_addr` |
| 0x004 | 4 | `uint32_t` | `u.reg_write_data.reg_data` |
| 0x000 | 20 | `struct {...}` | `u.pio_copy_data` |
| 0x000 | 4 | `uint32_t` | `u.pio_copy_data.src_lo` |
| 0x004 | 4 | `uint32_t` | `u.pio_copy_data.src_hi` |
| 0x008 | 4 | `uint32_t` | `u.pio_copy_data.dst_lo` |
| 0x00C | 4 | `uint32_t` | `u.pio_copy_data.dst_hi` |
| 0x010 | 4 | `union {...}` | `u.pio_copy_data.packet` |
| 0x010 | 4 | `struct {...}` | `u.pio_copy_data.packet.fields` |
| bits 25:0 |  | `uint32_t` | `u.pio_copy_data.packet.fields.byte_count` |
| bit 26 |  | `uint32_t` | `u.pio_copy_data.packet.fields.src_loc` |
| bit 27 |  | `uint32_t` | `u.pio_copy_data.packet.fields.dst_loc` |
| bit 28 |  | `uint32_t` | `u.pio_copy_data.packet.fields.src_addr_inc` |
| bit 29 |  | `uint32_t` | `u.pio_copy_data.packet.fields.dst_addr_inc` |
| bit 30 |  | `uint32_t` | `u.pio_copy_data.packet.fields.overlap_disable` |
| bit 31 |  | `uint32_t` | `u.pio_copy_data.packet.fields.constant_fill` |
| 0x010 | 4 | `uint32_t` | `u.pio_copy_data.packet.raw` |
| 0x000 | 16 | `struct {...}` | `u.pio_constfill_data` |
| 0x000 | 4 | `uint32_t` | `u.pio_constfill_data.dst_lo` |
| 0x004 | 4 | `uint32_t` | `u.pio_constfill_data.dst_hi` |
| 0x008 | 4 | `union {...}` | `u.pio_constfill_data.packet` |
| 0x008 | 4 | `struct {...}` | `u.pio_constfill_data.packet.fields` |
| bits 25:0 |  | `uint32_t` | `u.pio_constfill_data.packet.fields.byte_count` |
| bit 26 |  | `uint32_t` | `u.pio_constfill_data.packet.fields.src_loc` |
| bit 27 |  | `uint32_t` | `u.pio_constfill_data.packet.fields.dst_loc` |
| bit 28 |  | `uint32_t` | `u.pio_constfill_data.packet.fields.src_addr_inc` |
| bit 29 |  | `uint32_t` | `u.pio_constfill_data.packet.fields.dst_addr_inc` |
| bit 30 |  | `uint32_t` | `u.pio_constfill_data.packet.fields.overlap_disable` |
| bit 31 |  | `uint32_t` | `u.pio_constfill_data.packet.fields.constant_fill` |
| 0x008 | 4 | `uint32_t` | `u.pio_constfill_data.packet.raw` |
| 0x00C | 4 | `uint32_t` | `u.pio_constfill_data.data` |
| 0x000 | 56 | `uint32_t` | `u.all[14]` |

### struct `dmub_rb_cmd_lsdma` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 56 | `struct dmub_cmd_lsdma_data` | `lsdma_data` |

### struct `dmub_optc_state_v2` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `v_total_min` |
| 0x004 | 4 | `uint32_t` | `v_total_max` |
| 0x008 | 4 | `uint32_t` | `v_total_mid` |
| 0x00C | 4 | `uint32_t` | `v_total_mid_frame_num` |
| 0x010 | 1 | `uint8_t` | `program_manual_trigger` |
| 0x011 | 1 | `uint8_t` | `tg_inst` |
| 0x012 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_optc_position` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `vpos` |
| 0x004 | 4 | `uint32_t` | `hpos` |
| 0x008 | 4 | `uint32_t` | `frame` |

### struct `dmub_rb_cmd_fams2_drr_update` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 20 | `struct dmub_optc_state_v2` | `dmub_optc_state_req` |

### struct `dmub_rect16` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `x` |
| 0x002 | 2 | `uint16_t` | `y` |
| 0x004 | 2 | `uint16_t` | `width` |
| 0x006 | 2 | `uint16_t` | `height` |

### struct `plane_pipe_rect` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `struct dmub_rect16` | `luma` |
| 0x008 | 8 | `struct dmub_rect16` | `chroma` |

### struct `lsdma_outputs` (104 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 16 | `uint16_t` | `src_x[2][4]` |
| 0x010 | 16 | `uint16_t` | `src_y[2][4]` |
| 0x020 | 16 | `uint16_t` | `dst_x[2][4]` |
| 0x030 | 16 | `uint16_t` | `dst_y[2][4]` |
| 0x040 | 16 | `uint16_t` | `width[2][4]` |
| 0x050 | 16 | `uint16_t` | `height[2][4]` |
| 0x060 | 8 | `uint16_t` | `dst_pitch[4]` |

### struct `dmub_fams2_alternate_stream_dynamic_state` (596 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `uint64_t` | `earliest_init_tick` |
| 0x008 | 12 | `uint32_t` | `otg_frame_pending_clear[3]` |
| 0x014 | 3 | `uint8_t` | `flip_pending_clear_order[3]` |
| 0x017 | 1 | `uint8_t` | `num_pending_flips` |
| 0x018 | 12 | `uint32_t` | `prefetch_start_line_x1000[3]` |
| 0x024 | 6 | `uint16_t` | `prefetch_end_line[3]` |
| 0x02A | 6 | `uint16_t` | `recout_y[3]` |
| 0x030 | 3 | `uint8_t` | `flip_pending[3]` |
| 0x033 | 3 | `uint8_t` | `copy_from_earliest[3]` |
| 0x036 | 2 | `uint16_t` | `lsdma_bandwidth_mbps` |
| 0x038 | 2 | `uint16_t` | `vstartup_line` |
| 0x03A | 2 | `uint16_t` | `vready_line` |
| 0x03C | 3 | `uint8_t` | `cursor_size[3]` |
| 0x03F | 1 | `uint8_t` | `pad` |
| 0x040 | 6 | `uint16_t` | `subvp_start_line_a[3]` |
| 0x046 | 6 | `uint16_t` | `subvp_height_a[3]` |
| 0x04C | 6 | `uint16_t` | `subvp_next_start_line_a[3]` |
| 0x052 | 6 | `uint16_t` | `subvp_next_height_a[3]` |
| 0x058 | 6 | `uint16_t` | `subvp_start_line_b[3]` |
| 0x05E | 6 | `uint16_t` | `subvp_height_b[3]` |
| 0x064 | 6 | `uint16_t` | `subvp_next_start_line_b[3]` |
| 0x06A | 6 | `uint16_t` | `subvp_next_height_b[3]` |
| 0x070 | 6 | `uint16_t` | `subvp_c_start_line_a[3]` |
| 0x076 | 6 | `uint16_t` | `subvp_c_height_a[3]` |
| 0x07C | 6 | `uint16_t` | `subvp_c_next_start_line_a[3]` |
| 0x082 | 6 | `uint16_t` | `subvp_c_next_height_a[3]` |
| 0x088 | 6 | `uint16_t` | `subvp_c_start_line_b[3]` |
| 0x08E | 6 | `uint16_t` | `subvp_c_height_b[3]` |
| 0x094 | 6 | `uint16_t` | `subvp_c_next_start_line_b[3]` |
| 0x09A | 6 | `uint16_t` | `subvp_c_next_height_b[3]` |
| 0x0A0 | 3 | `uint8_t` | `subvp_position[3]` |
| 0x0A3 | 1 | `uint8_t` | `pad1[1]` |
| 0x0A4 | 4 | `uint32_t` | `program_go_line` |
| 0x0A8 | 4 | `uint32_t` | `program_go_frame_count` |
| 0x0AC | 2 | `uint16_t` | `svp0_start_dst_line` |
| 0x0AE | 2 | `uint16_t` | `svp0_end_dst_line` |
| 0x0B0 | 2 | `uint16_t` | `svp1_start_dst_line` |
| 0x0B2 | 2 | `uint16_t` | `svp1_end_dst_line` |
| 0x0B4 | 208 | `struct lsdma_outputs` | `lsdma[2]` |
| 0x184 | 208 | `struct lsdma_outputs` | `lsdma_c[2]` |

### struct `dmub_fams2_cmd_alternate_stream_static_state` (472 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `total_bytes_to_copy` |
| 0x004 | 2 | `uint16_t` | `svp0_dst_lines` |
| 0x006 | 2 | `uint16_t` | `svp1_dst_lines` |
| 0x008 | 2 | `uint16_t` | `min_lead_dst_lines` |
| 0x00A | 2 | `uint16_t` | `svp_req_limit` |
| 0x00C | 2 | `uint16_t` | `fw_delays` |
| 0x00E | 2 | `uint16_t` | `vstartup_start` |
| 0x010 | 6 | `uint16_t` | `rec_height[3]` |
| 0x016 | 6 | `uint16_t` | `viewport_start[3]` |
| 0x01C | 6 | `uint16_t` | `viewport_size[3]` |
| 0x022 | 6 | `uint16_t` | `viewport_start_c[3]` |
| 0x028 | 6 | `uint16_t` | `viewport_size_c[3]` |
| 0x02E | 6 | `uint16_t` | `surface_pitch[3]` |
| 0x034 | 6 | `uint16_t` | `surface_pitch_c[3]` |
| 0x03A | 6 | `uint16_t` | `surface_height[3]` |
| 0x040 | 6 | `uint16_t` | `surface_height_c[3]` |
| 0x046 | 3 | `uint8_t` | `element_size[3]` |
| 0x049 | 3 | `uint8_t` | `element_size_c[3]` |
| 0x04C | 3 | `uint8_t` | `swizzle_mode[3]` |
| 0x04F | 1 | `uint8_t` | `vready_offset_lines` |
| 0x050 | 6 | `uint16_t` | `dst_y_prefetch_x1000[3]` |
| 0x056 | 6 | `uint16_t` | `total_swaths[3]` |
| 0x05C | 6 | `uint16_t` | `total_swaths_c[3]` |
| 0x062 | 3 | `uint8_t` | `prefetch_swaths[3]` |
| 0x065 | 3 | `uint8_t` | `prefetch_swaths_c[3]` |
| 0x068 | 3 | `uint8_t` | `swath_height[3]` |
| 0x06B | 3 | `uint8_t` | `swath_height_c[3]` |
| 0x06E | 6 | `uint16_t` | `block_256b_width[3]` |
| 0x074 | 6 | `uint16_t` | `block_256b_height[3]` |
| 0x07A | 6 | `uint16_t` | `block_256b_width_c[3]` |
| 0x080 | 6 | `uint16_t` | `block_256b_height_c[3]` |
| 0x086 | 6 | `uint16_t` | `macro_tile_width[3]` |
| 0x08C | 6 | `uint16_t` | `macro_tile_width_c[3]` |
| 0x092 | 3 | `union {...}` | `config[3]` |
| 0x092 | 1 | `struct {...}` | `config[0].bits` |
| bit 0 |  | `uint8_t` | `config[0].bits.is_multi_planar` |
| bit 1 |  | `uint8_t` | `config[0].bits.is_yuv420` |
| bit 2 |  | `uint8_t` | `config[0].bits.prefetch_relative_vblank` |
| bit 3 |  | `uint8_t` | `config[0].bits.vertical_access` |
| bit 4 |  | `uint8_t` | `config[0].bits.access_direction` |
| bit 5 |  | `uint8_t` | `config[0].bits.dcc` |
| bit 6 |  | `uint8_t` | `config[0].bits.tmz` |
| 0x092 | 1 | `uint8_t` | `config[0].all` |
| 0x095 | 1 | `uint8_t` | `max_cursor_size` |
| 0x096 | 6 | `uint16_t` | `pre_hdl_delta_x1000[3]` |
| 0x09C | 6 | `uint16_t` | `pre_hdl_delta_c_x1000[3]` |
| 0x0A2 | 6 | `uint16_t` | `rec_hdl_delta_x1000[3]` |
| 0x0A8 | 6 | `uint16_t` | `rec_hdl_delta_c_x1000[3]` |
| 0x0AE | 6 | `uint16_t` | `dst_y_per_vm_vblank_x1000[3]` |
| 0x0B4 | 6 | `uint16_t` | `dst_y_per_row_vblank_x1000[3]` |
| 0x0BA | 6 | `uint16_t` | `dst_y_after_scaler[3]` |
| 0x0C0 | 6 | `uint16_t` | `vinit_prefill[3]` |
| 0x0C6 | 6 | `uint16_t` | `vinit_prefill_c[3]` |
| 0x0CC | 6 | `uint16_t` | `vratio_x1000[3]` |
| 0x0D2 | 6 | `uint16_t` | `vratio_c_x1000[3]` |
| 0x0D8 | 64 | `struct plane_pipe_rect` | `pipe_viewports[4]` |
| 0x118 | 32 | `uint32_t` | `pipe_copy_offset[2][4]` |
| 0x138 | 32 | `uint32_t` | `pipe_copy_offset_c[2][4]` |
| 0x158 | 32 | `uint32_t` | `pipe_copy_addr_47_16[2][4]` |
| 0x178 | 32 | `uint32_t` | `pipe_copy_addr_47_16_c[2][4]` |
| 0x198 | 32 | `uint32_t` | `pipe_copy_max_size[2][4]` |
| 0x1B8 | 32 | `uint32_t` | `pipe_copy_max_size_c[2][4]` |

### struct `dmub_fams2_legacy_stream_static_state` (2 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `vactive_det_fill_delay_otg_vlines` |
| 0x001 | 1 | `uint8_t` | `programming_delay_otg_vlines` |

### struct `dmub_fams2_subvp_stream_static_state` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `vratio_numerator` |
| 0x002 | 2 | `uint16_t` | `vratio_denominator` |
| 0x004 | 2 | `uint16_t` | `phantom_vtotal` |
| 0x006 | 2 | `uint16_t` | `phantom_vactive` |
| 0x008 | 1 | `union {...}` | `config` |
| 0x008 | 1 | `struct {...}` | `config.bits` |
| bit 0 |  | `uint8_t` | `config.bits.is_multi_planar` |
| bit 1 |  | `uint8_t` | `config.bits.is_yuv420` |
| 0x008 | 1 | `uint8_t` | `config.all` |
| 0x009 | 1 | `uint8_t` | `programming_delay_otg_vlines` |
| 0x00A | 1 | `uint8_t` | `prefetch_to_mall_otg_vlines` |
| 0x00B | 1 | `uint8_t` | `phantom_otg_inst` |
| 0x00C | 1 | `uint8_t` | `phantom_pipe_mask` |

### struct `dmub_fams2_drr_stream_static_state` (6 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `nom_stretched_vtotal` |
| 0x002 | 1 | `uint8_t` | `programming_delay_otg_vlines` |
| 0x003 | 1 | `uint8_t` | `only_stretch_if_required` |
| 0x004 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_fams2_cmd_legacy_stream_static_state` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `vactive_det_fill_delay_otg_vlines` |
| 0x002 | 2 | `uint16_t` | `programming_delay_otg_vlines` |
| 0x004 | 4 | `uint32_t` | `disallow_time_us` |

### struct `dmub_fams2_cmd_subvp_stream_static_state` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `vratio_numerator` |
| 0x002 | 2 | `uint16_t` | `vratio_denominator` |
| 0x004 | 2 | `uint16_t` | `phantom_vtotal` |
| 0x006 | 2 | `uint16_t` | `phantom_vactive` |
| 0x008 | 2 | `uint16_t` | `programming_delay_otg_vlines` |
| 0x00A | 2 | `uint16_t` | `prefetch_to_mall_otg_vlines` |
| 0x00C | 1 | `union {...}` | `config` |
| 0x00C | 1 | `struct {...}` | `config.bits` |
| bit 0 |  | `uint8_t` | `config.bits.is_multi_planar` |
| bit 1 |  | `uint8_t` | `config.bits.is_yuv420` |
| 0x00C | 1 | `uint8_t` | `config.all` |
| 0x00D | 1 | `uint8_t` | `phantom_otg_inst` |
| 0x00E | 1 | `uint8_t` | `phantom_pipe_mask` |
| 0x00F | 1 | `uint8_t` | `pad0` |

### struct `dmub_fams2_cmd_drr_stream_static_state` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `nom_stretched_vtotal` |
| 0x002 | 2 | `uint16_t` | `programming_delay_otg_vlines` |
| 0x004 | 1 | `uint8_t` | `only_stretch_if_required` |
| 0x005 | 3 | `uint8_t` | `pad[3]` |

### union `dmub_fams2_stream_static_sub_state` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `struct dmub_fams2_legacy_stream_static_state` | `legacy` |
| 0x000 | 16 | `struct dmub_fams2_subvp_stream_static_state` | `subvp` |
| 0x000 | 6 | `struct dmub_fams2_drr_stream_static_state` | `drr` |

### union `dmub_fams2_cmd_stream_static_sub_state` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `struct dmub_fams2_cmd_legacy_stream_static_state` | `legacy` |
| 0x000 | 20 | `struct dmub_fams2_cmd_subvp_stream_static_state` | `subvp` |
| 0x000 | 8 | `struct dmub_fams2_cmd_drr_stream_static_state` | `drr` |

### union `dmub_fams2_stream_static_sub_state_v2` (472 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `struct dmub_fams2_cmd_legacy_stream_static_state` | `legacy` |
| 0x000 | 20 | `struct dmub_fams2_cmd_subvp_stream_static_state` | `subvp` |
| 0x000 | 8 | `struct dmub_fams2_cmd_drr_stream_static_state` | `drr` |
| 0x000 | 472 | `struct dmub_fams2_cmd_alternate_stream_static_state` | `alternate` |

### struct `dmub_fams2_stream_static_state` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `enum fams2_stream_type` | `type` |
| 0x004 | 4 | `uint32_t` | `otg_vline_time_ns` |
| 0x008 | 4 | `uint32_t` | `otg_vline_time_ticks` |
| 0x00C | 2 | `uint16_t` | `htotal` |
| 0x00E | 2 | `uint16_t` | `vtotal` |
| 0x010 | 2 | `uint16_t` | `vblank_start` |
| 0x012 | 2 | `uint16_t` | `vblank_end` |
| 0x014 | 2 | `uint16_t` | `max_vtotal` |
| 0x016 | 2 | `uint16_t` | `allow_start_otg_vline` |
| 0x018 | 2 | `uint16_t` | `allow_end_otg_vline` |
| 0x01A | 2 | `uint16_t` | `drr_keepout_otg_vline` |
| 0x01C | 1 | `uint8_t` | `scheduling_delay_otg_vlines` |
| 0x01D | 1 | `uint8_t` | `contention_delay_otg_vlines` |
| 0x01E | 1 | `uint8_t` | `vline_int_ack_delay_otg_vlines` |
| 0x01F | 1 | `uint8_t` | `allow_to_target_delay_otg_vlines` |
| 0x020 | 1 | `union {...}` | `config` |
| 0x020 | 1 | `struct {...}` | `config.bits` |
| bit 0 |  | `uint8_t` | `config.bits.is_drr` |
| bit 1 |  | `uint8_t` | `config.bits.clamp_vtotal_min` |
| bit 2 |  | `uint8_t` | `config.bits.min_ttu_vblank_usable` |
| bit 3 |  | `uint8_t` | `config.bits.imm_restore_drr` |
| 0x020 | 1 | `uint8_t` | `config.all` |
| 0x021 | 1 | `uint8_t` | `otg_inst` |
| 0x022 | 1 | `uint8_t` | `pipe_mask` |
| 0x023 | 1 | `uint8_t` | `num_planes` |
| 0x024 | 6 | `uint8_t` | `plane_pipe_masks[6]` |
| 0x02C | 16 | `union dmub_fams2_stream_static_sub_state` | `sub_state` |

### struct `dmub_fams2_cmd_stream_static_base_state` (48 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `enum fams2_stream_type` | `type` |
| 0x004 | 4 | `uint32_t` | `otg_vline_time_ns` |
| 0x008 | 4 | `uint32_t` | `otg_vline_time_ticks` |
| 0x00C | 2 | `uint16_t` | `htotal` |
| 0x00E | 2 | `uint16_t` | `vtotal` |
| 0x010 | 2 | `uint16_t` | `vblank_start` |
| 0x012 | 2 | `uint16_t` | `vblank_end` |
| 0x014 | 2 | `uint16_t` | `max_vtotal` |
| 0x016 | 2 | `uint16_t` | `allow_start_otg_vline` |
| 0x018 | 2 | `uint16_t` | `allow_end_otg_vline` |
| 0x01A | 2 | `uint16_t` | `drr_keepout_otg_vline` |
| 0x01C | 2 | `uint16_t` | `scheduling_delay_otg_vlines` |
| 0x01E | 2 | `uint16_t` | `contention_delay_otg_vlines` |
| 0x020 | 2 | `uint16_t` | `vline_int_ack_delay_otg_vlines` |
| 0x022 | 2 | `uint16_t` | `allow_to_target_delay_otg_vlines` |
| 0x024 | 1 | `union {...}` | `config` |
| 0x024 | 1 | `struct {...}` | `config.bits` |
| bit 0 |  | `uint8_t` | `config.bits.is_drr` |
| bit 1 |  | `uint8_t` | `config.bits.clamp_vtotal_min` |
| bit 2 |  | `uint8_t` | `config.bits.min_ttu_vblank_usable` |
| bit 3 |  | `uint8_t` | `config.bits.imm_restore_drr` |
| 0x024 | 1 | `uint8_t` | `config.all` |
| 0x025 | 1 | `uint8_t` | `otg_inst` |
| 0x026 | 1 | `uint8_t` | `pipe_mask` |
| 0x027 | 1 | `uint8_t` | `num_planes` |
| 0x028 | 6 | `uint8_t` | `plane_pipe_masks[6]` |

### struct `dmub_fams2_stream_static_state_v1` (520 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 48 | `struct dmub_fams2_cmd_stream_static_base_state` | `base` |
| 0x030 | 472 | `union dmub_fams2_stream_static_sub_state_v2` | `sub_state` |

### union `dmub_fams2_global_feature_config` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.enable` |
| bit 1 |  | `uint32_t` | `bits.enable_ppt_check` |
| bit 2 |  | `uint32_t` | `bits.enable_stall_recovery` |
| bit 3 |  | `uint32_t` | `bits.enable_debug` |
| bit 4 |  | `uint32_t` | `bits.enable_offload_flip` |
| bit 5 |  | `uint32_t` | `bits.enable_visual_confirm` |
| bits 7:6 |  | `uint32_t` | `bits.allow_delay_check_mode` |
| bit 8 |  | `uint32_t` | `bits.legacy_method_no_fams2` |
| bit 9 |  | `uint32_t` | `bits.alternate_channel_workaround` |
| bits 31:10 |  | `uint32_t` | `bits.reserved` |
| 0x000 | 4 | `uint32_t` | `all` |

### struct `dmub_cmd_fams2_global_config` (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `max_allow_delay_us` |
| 0x004 | 4 | `uint32_t` | `lock_wait_time_us` |
| 0x008 | 4 | `uint32_t` | `num_streams` |
| 0x00C | 4 | `union dmub_fams2_global_feature_config` | `features` |
| 0x010 | 4 | `uint32_t` | `recovery_timeout_us` |
| 0x014 | 4 | `uint32_t` | `hwfq_flip_programming_delay_us` |
| 0x018 | 4 | `uint32_t` | `max_allow_to_target_delta_us` |

### union `dmub_cmd_fams2_config` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 28 | `struct dmub_cmd_fams2_global_config` | `global` |
| 0x000 | 60 | `struct dmub_fams2_stream_static_state` | `stream` |
| 0x000 | 48 | `union {...}` | `stream_v1` |
| 0x000 | 48 | `struct dmub_fams2_cmd_stream_static_base_state` | `stream_v1.base` |
| 0x000 | 20 | `union dmub_fams2_cmd_stream_static_sub_state` | `stream_v1.sub_state` |

### struct `dmub_fams2_config_v2` (3148 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 28 | `struct dmub_cmd_fams2_global_config` | `global` |
| 0x01C | 3120 | `struct dmub_fams2_stream_static_state_v1` | `stream_v1[6]` |

### struct `dmub_rb_cmd_fams2` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `union dmub_cmd_fams2_config` | `config` |

### struct `dmub_ib_data` (10 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `union dmub_addr` | `src` |
| 0x008 | 2 | `uint16_t` | `size` |

### struct `dmub_rb_cmd_ib` (14 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 10 | `struct dmub_ib_data` | `ib_data` |

### struct `dmub_rb_cmd_idle_opt_dcn_restore` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |

### struct `dmub_dcn_notify_idle_cntl_data` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `driver_idle` |
| 0x001 | 1 | `uint8_t` | `skip_otg_disable` |
| 0x002 | 58 | `uint8_t` | `reserved[58]` |

### struct `dmub_rb_cmd_idle_opt_dcn_notify_idle` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `struct dmub_dcn_notify_idle_cntl_data` | `cntl_data` |

### struct `dmub_idle_opt_set_dc_power_state_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `power_state` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |

### struct `dmub_rb_cmd_idle_opt_set_dc_power_state` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_idle_opt_set_dc_power_state_data` | `data` |

### struct `dmub_clocks` (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `dispclk_khz` |
| 0x004 | 4 | `uint32_t` | `dppclk_khz` |
| 0x008 | 4 | `uint32_t` | `dcfclk_khz` |
| 0x00C | 4 | `uint32_t` | `dcfclk_deep_sleep_khz` |
| 0x010 | 4 | `uint32_t` | `dpm0_dispclk_khz` |
| 0x014 | 4 | `uint32_t` | `dpm0_dppclk_khz` |
| 0x018 | 4 | `uint32_t` | `max_bypass_clk_khz` |

### struct `dmub_rb_cmd_clk_mgr_notify_clocks` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 28 | `struct dmub_clocks` | `clocks` |

### struct `dmub_cmd_digx_encoder_control_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 12 | `union dig_encoder_control_parameters_v1_5` | `dig` |

### struct `dmub_rb_cmd_digx_encoder_control` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_cmd_digx_encoder_control_data` | `encoder_control` |

### struct `dmub_cmd_set_pixel_clock_data` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 16 | `struct set_pixel_clock_parameter_v1_7` | `clk` |

### struct `dmub_rb_cmd_set_pixel_clock` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 16 | `struct dmub_cmd_set_pixel_clock_data` | `pixel_clock` |

### struct `dmub_cmd_enable_disp_power_gating_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct enable_disp_power_gating_parameters_v2_1` | `pwr` |

### struct `dmub_rb_cmd_enable_disp_power_gating` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_enable_disp_power_gating_data` | `power_gating` |

### struct `dmub_dig_transmitter_control_data_v1_7` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `phyid` |
| 0x001 | 1 | `uint8_t` | `action` |
| 0x002 | 1 | `union {...}` | `mode_laneset` |
| 0x002 | 1 | `uint8_t` | `mode_laneset.digmode` |
| 0x002 | 1 | `uint8_t` | `mode_laneset.dplaneset` |
| 0x002 | 1 | `uint8_t` | `mode_laneset.txffe` |
| 0x003 | 1 | `uint8_t` | `lanenum` |
| 0x004 | 4 | `union {...}` | `symclk_units` |
| 0x004 | 4 | `uint32_t` | `symclk_units.symclk_10khz` |
| 0x004 | 4 | `uint32_t` | `symclk_units.symclk_Hz` |
| 0x008 | 1 | `uint8_t` | `hpdsel` |
| 0x009 | 1 | `uint8_t` | `digfe_sel` |
| 0x00A | 1 | `uint8_t` | `connobj_id` |
| 0x00B | 1 | `uint8_t` | `HPO_instance` |
| 0x00C | 1 | `uint8_t` | `TxFFELaneSel` |
| 0x00D | 1 | `uint8_t` | `skip_phy_ssc_reduction` |
| 0x00E | 2 | `uint8_t` | `reserved2[2]` |
| 0x010 | 44 | `uint32_t` | `reserved3[11]` |

### union `dmub_cmd_dig1_transmitter_control_data` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 16 | `struct dig_transmitter_control_parameters_v1_6` | `dig` |
| 0x000 | 60 | `struct dmub_dig_transmitter_control_data_v1_7` | `dig_v1_7` |

### struct `dmub_rb_cmd_dig1_transmitter_control` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `union dmub_cmd_dig1_transmitter_control_data` | `transmitter_control` |

### struct `dmub_rb_cmd_domain_control_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| bits 5:0 |  | `uint8_t` | `inst` |
| bit 6 |  | `uint8_t` | `power_gate` |
| 0x001 | 3 | `uint8_t` | `reserved[3]` |

### struct `dmub_rb_cmd_domain_control` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_rb_cmd_domain_control_data` | `data` |

### struct `dmub_cmd_dig_dpia_control_data` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `enc_id` |
| 0x001 | 1 | `uint8_t` | `action` |
| 0x002 | 1 | `union {...}` | `mode_laneset` |
| 0x002 | 1 | `uint8_t` | `mode_laneset.digmode` |
| 0x002 | 1 | `uint8_t` | `mode_laneset.dplaneset` |
| 0x003 | 1 | `uint8_t` | `lanenum` |
| 0x004 | 4 | `uint32_t` | `symclk_10khz` |
| 0x008 | 1 | `uint8_t` | `hpdsel` |
| 0x009 | 1 | `uint8_t` | `digfe_sel` |
| 0x00A | 1 | `uint8_t` | `dpia_id` |
| bit 0 |  | `uint8_t` | `fec_rdy` |
| bits 7:1 |  | `uint8_t` | `reserved` |
| 0x00C | 4 | `uint32_t` | `reserved1` |

### struct `dmub_rb_cmd_dig1_dpia_control` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 16 | `struct dmub_cmd_dig_dpia_control_data` | `dpia_control` |

### struct `set_config_cmd_payload` (2 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `msg_type` |
| 0x001 | 1 | `uint8_t` | `msg_data` |

### struct `dmub_cmd_set_config_control_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `struct set_config_cmd_payload` | `cmd_pkt` |
| 0x002 | 1 | `uint8_t` | `instance` |
| 0x003 | 1 | `uint8_t` | `immed_status` |

### struct `set_config_request_cmd_payload` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `instance` |
| 0x001 | 1 | `uint8_t` | `immed_status` |
| 0x002 | 1 | `uint8_t` | `msg_type` |
| 0x003 | 1 | `uint8_t` | `reserved` |
| 0x004 | 4 | `uint32_t` | `msg_data` |

### struct `dmub_rb_cmd_set_config_access` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_set_config_control_data` | `set_config_control` |

### struct `dmub_rb_cmd_set_config_request` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct set_config_request_cmd_payload` | `payload` |

### struct `dmub_cmd_mst_alloc_slots_control_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `mst_alloc_slots` |
| 0x001 | 1 | `uint8_t` | `instance` |
| 0x002 | 1 | `uint8_t` | `immed_status` |
| 0x003 | 1 | `uint8_t` | `mst_slots_in_use` |

### struct `dmub_rb_cmd_set_mst_alloc_slots` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_mst_alloc_slots_control_data` | `mst_slots_control` |

### struct `dmub_cmd_tps_notification_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `instance` |
| 0x001 | 1 | `uint8_t` | `tps` |
| 0x002 | 1 | `uint8_t` | `reserved1` |
| 0x003 | 1 | `uint8_t` | `reserved2` |

### struct `dmub_rb_cmd_set_tps_notification` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_tps_notification_data` | `tps_notification` |

### struct `dmub_rb_cmd_dpia_hpd_int_enable` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `uint32_t` | `enable` |

### struct `dmub_rb_cmd_dpphy_init` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `uint8_t` | `reserved[60]` |

### struct `aux_transaction_parameters` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `is_i2c_over_aux` |
| 0x001 | 1 | `uint8_t` | `action` |
| 0x002 | 1 | `uint8_t` | `length` |
| 0x003 | 1 | `uint8_t` | `reserved` |
| 0x004 | 4 | `uint32_t` | `address` |
| 0x008 | 16 | `uint8_t` | `data[16]` |

### struct `dmub_cmd_dp_aux_control_data` (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `instance` |
| 0x001 | 1 | `uint8_t` | `manual_acq_rel_enable` |
| 0x002 | 1 | `uint8_t` | `sw_crc_enabled` |
| 0x003 | 1 | `uint8_t` | `reserved0` |
| 0x004 | 2 | `uint16_t` | `timeout` |
| 0x006 | 2 | `uint16_t` | `reserved1` |
| 0x008 | 4 | `enum aux_channel_type` | `type` |
| 0x00C | 24 | `struct aux_transaction_parameters` | `dpaux` |

### struct `dmub_rb_cmd_dp_aux_access` (40 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 36 | `struct dmub_cmd_dp_aux_control_data` | `aux_control` |

### struct `dmub_rb_cmd_outbox1_enable` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `uint32_t` | `enable` |

### struct `aux_reply_data` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `command` |
| 0x001 | 1 | `uint8_t` | `length` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |
| 0x004 | 16 | `uint8_t` | `data[16]` |

### struct `aux_reply_control_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `handle` |
| 0x004 | 1 | `uint8_t` | `instance` |
| 0x005 | 1 | `uint8_t` | `result` |
| 0x006 | 2 | `uint16_t` | `pad` |

### struct `dmub_rb_cmd_dp_aux_reply` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct aux_reply_control_data` | `control` |
| 0x00C | 20 | `struct aux_reply_data` | `reply_data` |

### struct `dp_hpd_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `instance` |
| 0x001 | 1 | `uint8_t` | `hpd_type` |
| 0x002 | 1 | `uint8_t` | `hpd_status` |
| 0x003 | 1 | `uint8_t` | `pad` |

### struct `dmub_rb_cmd_dp_hpd_notify` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dp_hpd_data` | `hpd_data` |

### struct `set_config_reply_control_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `instance` |
| 0x001 | 1 | `uint8_t` | `status` |
| 0x002 | 2 | `uint16_t` | `pad` |

### struct `dmub_rb_cmd_dp_set_config_reply` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct set_config_reply_control_data` | `set_config_reply_control` |

### struct `dpia_notification_header` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `instance` |
| 0x001 | 3 | `uint8_t` | `reserved[3]` |
| 0x004 | 4 | `enum dmub_cmd_dpia_notification_type` | `type` |

### struct `dpia_notification_common` (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|

### struct `dpia_bw_allocation_notify_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `struct {...}` | `bits` |
| bit 0 |  | `uint16_t` | `bits.cm_bw_alloc_support` |
| bit 1 |  | `uint16_t` | `bits.bw_request_failed` |
| bit 2 |  | `uint16_t` | `bits.bw_request_succeeded` |
| bit 3 |  | `uint16_t` | `bits.est_bw_changed` |
| bit 4 |  | `uint16_t` | `bits.bw_alloc_cap_changed` |
| bits 15:5 |  | `uint16_t` | `bits.reserved` |
| 0x000 | 2 | `uint16_t` | `flags` |
| 0x002 | 1 | `uint8_t` | `cm_id` |
| 0x003 | 1 | `uint8_t` | `group_id` |
| 0x004 | 1 | `uint8_t` | `granularity` |
| 0x005 | 1 | `uint8_t` | `estimated_bw` |
| 0x006 | 1 | `uint8_t` | `allocated_bw` |
| 0x007 | 1 | `uint8_t` | `reserved` |

### union `dpia_notification_data` (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 52 | `struct dpia_notification_common` | `common_data` |
| 0x000 | 8 | `struct dpia_bw_allocation_notify_data` | `dpia_bw_alloc` |

### struct `dpia_notification_payload` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `struct dpia_notification_header` | `header` |
| 0x008 | 52 | `union dpia_notification_data` | `data` |

### struct `dmub_rb_cmd_dpia_notification` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `struct dpia_notification_payload` | `payload` |

### struct `dmub_cmd_hpd_state_query_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `instance` |
| 0x001 | 1 | `uint8_t` | `result` |
| 0x002 | 2 | `uint16_t` | `pad` |
| 0x004 | 4 | `enum aux_channel_type` | `ch_type` |
| 0x008 | 4 | `enum aux_return_code_type` | `status` |

### struct `dmub_rb_cmd_query_hpd_state` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_cmd_hpd_state_query_data` | `data` |

### struct `dmub_cmd_nbif_az_pme_restore_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `az_inst` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |

### struct `dmub_rb_cmd_nbif_az_pme_restore` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_nbif_az_pme_restore_data` | `data` |

### struct `dmub_rb_cmd_hpd_sense_notify_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `old_hpd_sense_mask` |
| 0x004 | 4 | `uint32_t` | `new_hpd_sense_mask` |

### struct `dmub_rb_cmd_hpd_sense_notify` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_rb_cmd_hpd_sense_notify_data` | `data` |

### struct `dmub_cmd_psr_copy_settings_data` (41 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union dmub_psr_debug_flags` | `debug` |
| 0x004 | 2 | `uint16_t` | `psr_level` |
| 0x006 | 1 | `uint8_t` | `dpp_inst` |
| 0x007 | 1 | `uint8_t` | `mpcc_inst` |
| 0x008 | 1 | `uint8_t` | `opp_inst` |
| 0x009 | 1 | `uint8_t` | `otg_inst` |
| 0x00A | 1 | `uint8_t` | `digfe_inst` |
| 0x00B | 1 | `uint8_t` | `digbe_inst` |
| 0x00C | 1 | `uint8_t` | `dpphy_inst` |
| 0x00D | 1 | `uint8_t` | `aux_inst` |
| 0x00E | 1 | `uint8_t` | `smu_optimizations_en` |
| 0x00F | 1 | `uint8_t` | `frame_delay` |
| 0x010 | 1 | `uint8_t` | `frame_cap_ind` |
| 0x011 | 1 | `uint8_t` | `su_y_granularity` |
| 0x012 | 1 | `uint8_t` | `line_capture_indication` |
| 0x013 | 1 | `uint8_t` | `multi_disp_optimizations_en` |
| 0x014 | 2 | `uint16_t` | `init_sdp_deadline` |
| 0x016 | 1 | `uint8_t` | `rate_control_caps` |
| 0x017 | 1 | `uint8_t` | `force_ffu_mode` |
| 0x018 | 4 | `uint32_t` | `line_time_in_us` |
| 0x01C | 1 | `uint8_t` | `fec_enable_status` |
| 0x01D | 1 | `uint8_t` | `fec_enable_delay_in100us` |
| 0x01E | 1 | `uint8_t` | `cmd_version` |
| 0x01F | 1 | `uint8_t` | `panel_inst` |
| 0x020 | 1 | `uint8_t` | `dsc_enable_status` |
| 0x021 | 1 | `uint8_t` | `use_phy_fsm` |
| 0x022 | 1 | `uint8_t` | `relock_delay_frame_cnt` |
| 0x023 | 1 | `uint8_t` | `esd_recovery` |
| 0x024 | 2 | `uint16_t` | `dsc_slice_height` |
| 0x026 | 2 | `uint16_t` | `poweroff_before_vertical_line` |
| 0x028 | 1 | `uint8_t` | `power_down_phy_before_disable_stream` |

### struct `dmub_rb_cmd_psr_copy_settings` (45 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 41 | `struct dmub_cmd_psr_copy_settings_data` | `psr_copy_settings_data` |

### struct `dmub_cmd_psr_set_level_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `psr_level` |
| 0x002 | 1 | `uint8_t` | `cmd_version` |
| 0x003 | 1 | `uint8_t` | `panel_inst` |

### struct `dmub_rb_cmd_psr_set_level` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_psr_set_level_data` | `psr_set_level_data` |

### struct `dmub_rb_cmd_psr_enable_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `cmd_version` |
| 0x001 | 1 | `uint8_t` | `panel_inst` |
| 0x002 | 1 | `uint8_t` | `phy_fsm_state` |
| 0x003 | 1 | `uint8_t` | `phy_rate` |

### struct `dmub_rb_cmd_psr_enable` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_rb_cmd_psr_enable_data` | `data` |

### struct `dmub_cmd_psr_set_version_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `enum psr_version` | `version` |
| 0x004 | 1 | `uint8_t` | `cmd_version` |
| 0x005 | 1 | `uint8_t` | `panel_inst` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_psr_set_version` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_psr_set_version_data` | `psr_set_version_data` |

### struct `dmub_cmd_psr_force_static_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `cmd_version` |
| 0x001 | 1 | `uint8_t` | `panel_inst` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_psr_force_static` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_psr_force_static_data` | `psr_force_static_data` |

### union `dmub_psr_su_debug_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `struct {...}` | `bitfields` |
| bit 0 |  | `uint8_t` | `bitfields.update_dirty_rect_only` |
| bit 1 |  | `uint8_t` | `bitfields.reset_state` |
| 0x000 | 4 | `uint32_t` | `u32All` |

### struct `dmub_cmd_update_dirty_rect_data` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 48 | `struct dmub_rect` | `src_dirty_rects[3]` |
| 0x030 | 4 | `union dmub_psr_su_debug_flags` | `debug_flags` |
| 0x034 | 1 | `uint8_t` | `pipe_idx` |
| 0x035 | 1 | `uint8_t` | `dirty_rect_count` |
| 0x036 | 1 | `uint8_t` | `cmd_version` |
| 0x037 | 1 | `uint8_t` | `panel_inst` |
| 0x038 | 1 | `uint8_t` | `otg_inst` |
| 0x039 | 3 | `uint8_t` | `padding[3]` |

### struct `dmub_rb_cmd_update_dirty_rect` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `struct dmub_cmd_update_dirty_rect_data` | `update_dirty_rect_data` |

### union `dmub_reg_cursor_control_cfg` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.cur_enable` |
| bits 3:1 |  | `uint32_t` | `bits.reser0` |
| bit 4 |  | `uint32_t` | `bits.cur_2x_magnify` |
| bits 7:5 |  | `uint32_t` | `bits.reser1` |
| bits 10:8 |  | `uint32_t` | `bits.mode` |
| bits 15:11 |  | `uint32_t` | `bits.reser2` |
| bits 17:16 |  | `uint32_t` | `bits.pitch` |
| bits 23:18 |  | `uint32_t` | `bits.reser3` |
| bits 28:24 |  | `uint32_t` | `bits.line_per_chunk` |
| bits 31:29 |  | `uint32_t` | `bits.reser4` |
| 0x000 | 4 | `uint32_t` | `raw` |

### struct `dmub_cursor_position_cache_hubp` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union dmub_reg_cursor_control_cfg` | `cur_ctl` |
| 0x004 | 4 | `union {...}` | `position` |
| 0x004 | 4 | `struct {...}` | `position.bits` |
| bits 15:0 |  | `uint32_t` | `position.bits.cur_x_pos` |
| bits 31:16 |  | `uint32_t` | `position.bits.cur_y_pos` |
| 0x004 | 4 | `uint32_t` | `position.raw` |
| 0x008 | 4 | `union {...}` | `hot_spot` |
| 0x008 | 4 | `struct {...}` | `hot_spot.bits` |
| bits 15:0 |  | `uint32_t` | `hot_spot.bits.hot_x` |
| bits 31:16 |  | `uint32_t` | `hot_spot.bits.hot_y` |
| 0x008 | 4 | `uint32_t` | `hot_spot.raw` |
| 0x00C | 4 | `union {...}` | `dst_offset` |
| 0x00C | 4 | `struct {...}` | `dst_offset.bits` |
| bits 12:0 |  | `uint32_t` | `dst_offset.bits.dst_x_offset` |
| bits 31:13 |  | `uint32_t` | `dst_offset.bits.reserved` |
| 0x00C | 4 | `uint32_t` | `dst_offset.raw` |

### union `dmub_reg_cur0_control_cfg` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct {...}` | `bits` |
| bit 0 |  | `uint32_t` | `bits.cur0_enable` |
| bit 1 |  | `uint32_t` | `bits.expansion_mode` |
| bit 2 |  | `uint32_t` | `bits.reser0` |
| bit 3 |  | `uint32_t` | `bits.cur0_rom_en` |
| bits 6:4 |  | `uint32_t` | `bits.mode` |
| bits 31:7 |  | `uint32_t` | `bits.reserved` |
| 0x000 | 4 | `uint32_t` | `raw` |

### struct `dmub_cursor_position_cache_dpp` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union dmub_reg_cur0_control_cfg` | `cur0_ctl` |

### struct `dmub_cursor_position_cfg` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 16 | `struct dmub_cursor_position_cache_hubp` | `pHubp` |
| 0x010 | 4 | `struct dmub_cursor_position_cache_dpp` | `pDpp` |
| 0x014 | 1 | `uint8_t` | `pipe_idx` |
| 0x015 | 3 | `uint8_t` | `padding[3]` |

### struct `dmub_cursor_attribute_cache_hubp` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `SURFACE_ADDR_HIGH` |
| 0x004 | 4 | `uint32_t` | `SURFACE_ADDR` |
| 0x008 | 4 | `union dmub_reg_cursor_control_cfg` | `cur_ctl` |
| 0x00C | 4 | `union {...}` | `size` |
| 0x00C | 4 | `struct {...}` | `size.bits` |
| bits 15:0 |  | `uint32_t` | `size.bits.width` |
| bits 31:16 |  | `uint32_t` | `size.bits.height` |
| 0x00C | 4 | `uint32_t` | `size.raw` |
| 0x010 | 4 | `union {...}` | `settings` |
| 0x010 | 4 | `struct {...}` | `settings.bits` |
| bits 7:0 |  | `uint32_t` | `settings.bits.dst_y_offset` |
| bits 9:8 |  | `uint32_t` | `settings.bits.chunk_hdl_adjust` |
| bits 31:10 |  | `uint32_t` | `settings.bits.reserved` |
| 0x010 | 4 | `uint32_t` | `settings.raw` |

### struct `dmub_cursor_attribute_cache_dpp` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union dmub_reg_cur0_control_cfg` | `cur0_ctl` |

### struct `dmub_cursor_attributes_cfg` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 20 | `struct dmub_cursor_attribute_cache_hubp` | `aHubp` |
| 0x014 | 4 | `struct dmub_cursor_attribute_cache_dpp` | `aDpp` |

### struct `dmub_cmd_update_cursor_payload0` (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 16 | `struct dmub_rect` | `cursor_rect` |
| 0x010 | 4 | `union dmub_psr_su_debug_flags` | `debug_flags` |
| 0x014 | 1 | `uint8_t` | `enable` |
| 0x015 | 1 | `uint8_t` | `pipe_idx` |
| 0x016 | 1 | `uint8_t` | `cmd_version` |
| 0x017 | 1 | `uint8_t` | `panel_inst` |
| 0x018 | 24 | `struct dmub_cursor_position_cfg` | `position_cfg` |
| 0x030 | 1 | `uint8_t` | `otg_inst` |
| 0x031 | 3 | `uint8_t` | `padding[3]` |

### struct `dmub_cmd_update_cursor_payload1` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 24 | `struct dmub_cursor_attributes_cfg` | `attribute_cfg` |

### union `dmub_cmd_update_cursor_info_data` (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 52 | `struct dmub_cmd_update_cursor_payload0` | `payload0` |
| 0x000 | 24 | `struct dmub_cmd_update_cursor_payload1` | `payload1` |

### struct `dmub_rb_cmd_update_cursor_info` (56 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 52 | `union dmub_cmd_update_cursor_info_data` | `update_cursor_info_data` |

### struct `dmub_cmd_psr_set_vtotal_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `psr_vtotal_idle` |
| 0x002 | 1 | `uint8_t` | `cmd_version` |
| 0x003 | 1 | `uint8_t` | `panel_inst` |
| 0x004 | 2 | `uint16_t` | `psr_vtotal_su` |
| 0x006 | 2 | `uint8_t` | `pad2[2]` |

### struct `dmub_rb_cmd_psr_set_vtotal` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_psr_set_vtotal_data` | `psr_set_vtotal_data` |

### struct `dmub_cmd_psr_set_power_opt_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `cmd_version` |
| 0x001 | 1 | `uint8_t` | `panel_inst` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |
| 0x004 | 4 | `uint32_t` | `power_opt` |

### struct `dmub_rb_cmd_psr_set_power_opt` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_psr_set_power_opt_data` | `psr_set_power_opt_data` |

### struct `dmub_alpm_auxless_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `lfps_setup_ns` |
| 0x002 | 2 | `uint16_t` | `lfps_period_ns` |
| 0x004 | 2 | `uint16_t` | `lfps_silence_ns` |
| 0x006 | 2 | `uint16_t` | `lfps_t1_t2_override_us` |
| 0x008 | 2 | `short` | `lfps_t1_t2_offset_us` |
| 0x00A | 1 | `uint8_t` | `lttpr_count` |
| 0x00B | 1 | `uint8_t` | `pad[1]` |

### struct `dmub_cmd_replay_copy_settings_data` (40 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union replay_debug_flags` | `debug` |
| 0x004 | 4 | `union replay_hw_flags` | `flags` |
| 0x008 | 1 | `uint8_t` | `dpp_inst` |
| 0x009 | 1 | `uint8_t` | `otg_inst` |
| 0x00A | 1 | `uint8_t` | `digfe_inst` |
| 0x00B | 1 | `uint8_t` | `digbe_inst` |
| 0x00C | 1 | `uint8_t` | `aux_inst` |
| 0x00D | 1 | `uint8_t` | `panel_inst` |
| 0x00E | 1 | `uint8_t` | `pixel_deviation_per_line` |
| 0x00F | 1 | `uint8_t` | `max_deviation_line` |
| 0x010 | 4 | `uint32_t` | `line_time_in_ns` |
| 0x014 | 1 | `uint8_t` | `dpphy_inst` |
| 0x015 | 1 | `uint8_t` | `smu_optimizations_en` |
| 0x016 | 1 | `uint8_t` | `replay_timing_sync_supported` |
| 0x017 | 1 | `uint8_t` | `use_phy_fsm` |
| 0x018 | 12 | `struct dmub_alpm_auxless_data` | `auxless_alpm_data` |
| 0x024 | 1 | `uint8_t` | `hpo_stream_enc_inst` |
| 0x025 | 1 | `uint8_t` | `hpo_link_enc_inst` |
| 0x026 | 1 | `uint8_t` | `replay_support_fast_resync_in_ultra_sleep_mode` |
| 0x027 | 1 | `uint8_t` | `pad[1]` |

### struct `dmub_rb_cmd_replay_copy_settings` (44 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 40 | `struct dmub_cmd_replay_copy_settings_data` | `replay_copy_settings_data` |

### struct `dmub_rb_cmd_smart_power_oled_enable_data` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `enable` |
| 0x001 | 1 | `uint8_t` | `panel_inst` |
| 0x002 | 2 | `uint16_t` | `peak_nits` |
| 0x004 | 1 | `uint8_t` | `otg_inst` |
| 0x005 | 1 | `uint8_t` | `digfe_inst` |
| 0x006 | 1 | `uint8_t` | `digbe_inst` |
| 0x007 | 1 | `uint8_t` | `debugcontrol` |
| 0x008 | 4 | `uint32_t` | `triggerline` |
| 0x00C | 2 | `uint16_t` | `fixed_max_cll` |
| 0x00E | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_replay_enable_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `enable` |
| 0x001 | 1 | `uint8_t` | `panel_inst` |
| 0x002 | 1 | `uint8_t` | `phy_fsm_state` |
| 0x003 | 1 | `uint8_t` | `phy_rate` |
| 0x004 | 1 | `uint8_t` | `hpo_stream_enc_inst` |
| 0x005 | 1 | `uint8_t` | `hpo_link_enc_inst` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_replay_enable` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_rb_cmd_replay_enable_data` | `data` |

### struct `dmub_cmd_replay_set_power_opt_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |
| 0x004 | 4 | `uint32_t` | `power_opt` |

### struct `dmub_cmd_replay_set_timing_sync_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 1 | `uint8_t` | `timing_sync_supported` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_cmd_replay_set_pseudo_vtotal` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 2 | `uint16_t` | `vtotal` |
| 0x003 | 1 | `uint8_t` | `pad` |

### struct `dmub_cmd_replay_disabled_adaptive_sync_sdp_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 1 | `uint8_t` | `force_disabled` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_cmd_replay_set_general_cmd_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 1 | `uint8_t` | `subtype` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |
| 0x004 | 4 | `uint32_t` | `param1` |
| 0x008 | 4 | `uint32_t` | `param2` |

### struct `dmub_rb_cmd_replay_set_power_opt` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_replay_set_power_opt_data` | `replay_set_power_opt_data` |

### struct `dmub_cmd_replay_set_coasting_vtotal_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `coasting_vtotal` |
| 0x002 | 1 | `uint8_t` | `cmd_version` |
| 0x003 | 1 | `uint8_t` | `panel_inst` |
| 0x004 | 2 | `uint16_t` | `coasting_vtotal_high` |
| 0x006 | 2 | `uint16_t` | `frame_skip_number` |

### struct `dmub_rb_cmd_replay_set_coasting_vtotal` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_replay_set_coasting_vtotal_data` | `replay_set_coasting_vtotal_data` |

### struct `dmub_rb_cmd_replay_set_power_opt_and_coasting_vtotal` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_replay_set_power_opt_data` | `replay_set_power_opt_data` |
| 0x00C | 8 | `struct dmub_cmd_replay_set_coasting_vtotal_data` | `replay_set_coasting_vtotal_data` |

### struct `dmub_rb_cmd_replay_set_timing_sync` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_replay_set_timing_sync_data` | `replay_set_timing_sync_data` |

### struct `dmub_rb_cmd_replay_set_pseudo_vtotal` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_replay_set_pseudo_vtotal` | `data` |

### struct `dmub_rb_cmd_replay_disabled_adaptive_sync_sdp` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_replay_disabled_adaptive_sync_sdp_data` | `data` |

### struct `dmub_rb_cmd_replay_set_general_cmd` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_cmd_replay_set_general_cmd_data` | `data` |

### struct `dmub_cmd_replay_frameupdate_timer_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 1 | `uint8_t` | `enable` |
| 0x002 | 2 | `uint16_t` | `frameupdate_count` |

### struct `dmub_rb_cmd_replay_set_frameupdate_timer` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_replay_frameupdate_timer_data` | `data` |

### union `dmub_replay_cmd_set` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x000 | 4 | `struct dmub_cmd_replay_set_timing_sync_data` | `sync_data` |
| 0x000 | 4 | `struct dmub_cmd_replay_frameupdate_timer_data` | `timer_data` |
| 0x000 | 4 | `struct dmub_cmd_replay_set_pseudo_vtotal` | `pseudo_vtotal_data` |
| 0x000 | 4 | `struct dmub_cmd_replay_disabled_adaptive_sync_sdp_data` | `disabled_adaptive_sync_sdp_data` |
| 0x000 | 12 | `struct dmub_cmd_replay_set_general_cmd_data` | `set_general_cmd_data` |

### struct `dmub_cmd_ihc_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `dig_id` |
| bit 0 |  | `uint8_t` | `to_dmu` |
| bits 7:1 |  | `uint8_t` | `reserved` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_ihc` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_ihc_data` | `data` |

### struct `dmub_rb_cmd_smart_power_oled_enable` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 16 | `struct dmub_rb_cmd_smart_power_oled_enable_data` | `data` |

### struct `dmub_cmd_smart_power_oled_getmaxcll_input` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |

### struct `dmub_cmd_smart_power_oled_getmaxcll_output` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `current_max_cll` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_smart_power_oled_getmaxcll` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `union {...}` | `data` |
| 0x004 | 4 | `struct dmub_cmd_smart_power_oled_getmaxcll_input` | `data.input` |
| 0x004 | 4 | `struct dmub_cmd_smart_power_oled_getmaxcll_output` | `data.output` |
| 0x004 | 4 | `uint32_t` | `data.output_raw` |

### union `dmub_hw_lock_flags` (1 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `struct {...}` | `bits` |
| bit 0 |  | `uint8_t` | `bits.lock_pipe` |
| bit 1 |  | `uint8_t` | `bits.lock_cursor` |
| bit 2 |  | `uint8_t` | `bits.lock_dig` |
| bit 3 |  | `uint8_t` | `bits.triple_buffer_lock` |
| 0x000 | 1 | `uint8_t` | `u8All` |

### struct `dmub_hw_lock_inst_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `otg_inst` |
| 0x001 | 1 | `uint8_t` | `opp_inst` |
| 0x002 | 1 | `uint8_t` | `dig_inst` |
| 0x003 | 1 | `uint8_t` | `pad` |

### struct `dmub_cmd_lock_hw_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `enum hw_lock_client` | `client` |
| 0x004 | 4 | `struct dmub_hw_lock_inst_flags` | `inst_flags` |
| 0x008 | 1 | `union dmub_hw_lock_flags` | `hw_locks` |
| 0x009 | 1 | `uint8_t` | `lock` |
| 0x00A | 1 | `uint8_t` | `should_release` |
| 0x00B | 1 | `uint8_t` | `pad` |

### struct `dmub_rb_cmd_lock_hw` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_cmd_lock_hw_data` | `lock_hw_data` |

### struct `abm_ace_curve` (768 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 256 | `uint32_t` | `offsets[64]` |
| 0x100 | 256 | `uint32_t` | `thresholds[64]` |
| 0x200 | 256 | `uint32_t` | `slopes[64]` |

### struct `fixed_pt_format` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `bool` | `sign_bit` |
| 0x001 | 1 | `uint8_t` | `num_int_bits` |
| 0x002 | 1 | `uint8_t` | `num_frac_bits` |
| 0x003 | 1 | `uint8_t` | `pad` |

### struct `abm_caps` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `num_hg_bins` |
| 0x001 | 1 | `uint8_t` | `num_ace_segments` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |
| 0x004 | 4 | `struct fixed_pt_format` | `ace_thresholds_format` |
| 0x008 | 4 | `struct fixed_pt_format` | `ace_offsets_format` |
| 0x00C | 4 | `struct fixed_pt_format` | `ace_slopes_format` |

### struct `abm_config_table` (248 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 16 | `uint16_t` | `crgb_thresh[8]` |
| 0x010 | 16 | `uint16_t` | `crgb_offset[8]` |
| 0x020 | 16 | `uint16_t` | `crgb_slope[8]` |
| 0x030 | 32 | `uint16_t` | `backlight_thresholds[16]` |
| 0x050 | 32 | `uint16_t` | `backlight_offsets[16]` |
| 0x070 | 10 | `uint16_t` | `ambient_thresholds_lux[5]` |
| 0x07A | 2 | `uint16_t` | `min_abm_backlight` |
| 0x07C | 20 | `uint8_t` | `min_reduction[5][4]` |
| 0x090 | 20 | `uint8_t` | `max_reduction[5][4]` |
| 0x0A4 | 20 | `uint8_t` | `bright_pos_gain[5][4]` |
| 0x0B8 | 20 | `uint8_t` | `dark_pos_gain[5][4]` |
| 0x0CC | 4 | `uint8_t` | `hybrid_factor[4]` |
| 0x0D0 | 4 | `uint8_t` | `contrast_factor[4]` |
| 0x0D4 | 4 | `uint8_t` | `deviation_gain[4]` |
| 0x0D8 | 4 | `uint8_t` | `min_knee[4]` |
| 0x0DC | 4 | `uint8_t` | `max_knee[4]` |
| 0x0E0 | 5 | `uint8_t` | `iir_curve[5]` |
| 0x0E5 | 3 | `uint8_t` | `pad3[3]` |
| 0x0E8 | 8 | `uint16_t` | `blRampReduction[4]` |
| 0x0F0 | 8 | `uint16_t` | `blRampStart[4]` |

### struct `dmub_cmd_abm_set_pipe_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `otg_inst` |
| 0x001 | 1 | `uint8_t` | `panel_inst` |
| 0x002 | 1 | `uint8_t` | `set_pipe_option` |
| 0x003 | 1 | `uint8_t` | `ramping_boundary` |
| 0x004 | 1 | `uint8_t` | `pwrseq_inst` |
| 0x005 | 3 | `uint8_t` | `pad[3]` |

### struct `dmub_rb_cmd_abm_set_pipe` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_abm_set_pipe_data` | `abm_set_pipe_data` |

### struct `dmub_cmd_abm_set_backlight_data` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `frame_ramp` |
| 0x004 | 4 | `uint32_t` | `backlight_user_level` |
| 0x008 | 1 | `uint8_t` | `version` |
| 0x009 | 1 | `uint8_t` | `panel_mask` |
| 0x00A | 1 | `uint8_t` | `aux_inst` |
| 0x00B | 1 | `uint8_t` | `pad[1]` |
| 0x00C | 4 | `enum dmub_backlight_control_type` | `backlight_control_type` |
| 0x010 | 4 | `uint32_t` | `min_luminance` |
| 0x014 | 4 | `uint32_t` | `max_luminance` |
| 0x018 | 4 | `uint32_t` | `min_backlight_pwm` |
| 0x01C | 4 | `uint32_t` | `max_backlight_pwm` |

### struct `dmub_rb_cmd_abm_set_backlight` (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 32 | `struct dmub_cmd_abm_set_backlight_data` | `abm_set_backlight_data` |

### struct `dmub_cmd_abm_set_level_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `level` |
| 0x004 | 1 | `uint8_t` | `version` |
| 0x005 | 1 | `uint8_t` | `panel_mask` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_abm_set_level` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_abm_set_level_data` | `abm_set_level_data` |

### struct `dmub_cmd_abm_set_ambient_level_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `ambient_lux` |
| 0x004 | 1 | `uint8_t` | `version` |
| 0x005 | 1 | `uint8_t` | `panel_mask` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_abm_set_ambient_level` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_abm_set_ambient_level_data` | `abm_set_ambient_level_data` |

### struct `dmub_cmd_abm_set_pwm_frac_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `fractional_pwm` |
| 0x004 | 1 | `uint8_t` | `version` |
| 0x005 | 1 | `uint8_t` | `panel_mask` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_abm_set_pwm_frac` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_abm_set_pwm_frac_data` | `abm_set_pwm_frac_data` |

### struct `dmub_cmd_abm_init_config_data` (14 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `union dmub_addr` | `src` |
| 0x008 | 2 | `uint16_t` | `bytes` |
| 0x00A | 1 | `uint8_t` | `version` |
| 0x00B | 1 | `uint8_t` | `panel_mask` |
| 0x00C | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_abm_init_config` (18 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 14 | `struct dmub_cmd_abm_init_config_data` | `abm_init_config_data` |

### struct `dmub_cmd_abm_pause_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_mask` |
| 0x001 | 1 | `uint8_t` | `otg_inst` |
| 0x002 | 1 | `uint8_t` | `enable` |
| 0x003 | 1 | `uint8_t` | `pad[1]` |

### struct `dmub_rb_cmd_abm_pause` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_abm_pause_data` | `abm_pause_data` |

### struct `dmub_cmd_abm_query_caps_in` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |

### struct `dmub_cmd_abm_query_caps_out` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 16 | `struct abm_caps` | `sw_caps` |
| 0x010 | 16 | `struct abm_caps` | `hw_caps` |

### struct `dmub_rb_cmd_abm_query_caps` (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 32 | `union {...}` | `data` |
| 0x004 | 4 | `struct dmub_cmd_abm_query_caps_in` | `data.abm_query_caps_in` |
| 0x004 | 32 | `struct dmub_cmd_abm_query_caps_out` | `data.abm_query_caps_out` |

### struct `dmub_rb_cmd_abm_get_ace_curve` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `union dmub_addr` | `dest` |
| 0x00C | 4 | `enum dmub_abm_ace_curve_type` | `ace_type` |
| 0x010 | 2 | `uint16_t` | `bytes` |
| 0x012 | 1 | `uint8_t` | `panel_inst` |
| 0x013 | 1 | `uint8_t` | `pad` |

### struct `dmub_rb_cmd_abm_get_histogram` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `union dmub_addr` | `dest` |
| 0x00C | 4 | `enum dmub_abm_histogram_type` | `histogram_type` |
| 0x010 | 2 | `uint16_t` | `bytes` |
| 0x012 | 1 | `uint8_t` | `panel_inst` |
| 0x013 | 1 | `uint8_t` | `pad` |

### struct `dmub_rb_cmd_abm_save_restore` (21 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 1 | `uint8_t` | `otg_inst` |
| 0x005 | 1 | `uint8_t` | `freeze` |
| 0x006 | 1 | `uint8_t` | `debug` |
| 0x007 | 14 | `struct dmub_cmd_abm_init_config_data` | `abm_init_config_data` |

### struct `dmub_cmd_abm_set_event_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `vb_scaling_strength_mapping` |
| 0x004 | 1 | `uint8_t` | `vb_scaling_enable` |
| 0x005 | 1 | `uint8_t` | `panel_mask` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_abm_set_event` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_abm_set_event_data` | `abm_set_event_data` |

### struct `dmub_cmd_cacp_set_pipe_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `otg_inst` |
| 0x001 | 1 | `uint8_t` | `panel_inst` |
| 0x002 | 1 | `uint8_t` | `set_pipe_option` |
| 0x003 | 1 | `uint8_t` | `pwrseq_inst` |

### struct `dmub_rb_cmd_cacp_set_pipe` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_cacp_set_pipe_data` | `cacp_set_pipe_data` |

### struct `dmub_cmd_cacp_set_level_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `level` |
| 0x004 | 1 | `uint8_t` | `version` |
| 0x005 | 1 | `uint8_t` | `panel_mask` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_cacp_set_level` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_cacp_set_level_data` | `cacp_set_level_data` |

### struct `dmub_cmd_cacp_set_event_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `full_screen_mode` |
| 0x001 | 1 | `uint8_t` | `vb_scaling_enable` |
| 0x002 | 1 | `uint8_t` | `hdr_mode` |
| 0x003 | 1 | `uint8_t` | `panel_mask` |
| 0x004 | 4 | `uint32_t` | `trans_info` |

### struct `dmub_rb_cmd_cacp_set_event` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_cacp_set_event_data` | `cacp_set_event_data` |

### struct `dmub_cmd_cacp_init_config_data` (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `union dmub_addr` | `src` |
| 0x008 | 2 | `uint16_t` | `bytes` |
| 0x00A | 1 | `uint8_t` | `mode` |
| 0x00B | 1 | `uint8_t` | `panel_mask` |
| 0x00C | 4 | `uint32_t` | `visual_confirm` |
| 0x010 | 1 | `uint8_t` | `strscl_valid` |
| 0x011 | 3 | `uint8_t` | `pad[3]` |
| 0x014 | 4 | `uint8_t` | `strscl_sdr[4]` |
| 0x018 | 4 | `uint8_t` | `strscl_hdr[4]` |

### struct `dmub_rb_cmd_cacp_init_config` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 28 | `struct dmub_cmd_cacp_init_config_data` | `cacp_init_config_data` |

### struct `dmub_cmd_cacp_pause_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_mask` |
| 0x001 | 1 | `uint8_t` | `otg_inst` |
| 0x002 | 1 | `uint8_t` | `enable` |
| 0x003 | 1 | `uint8_t` | `pad` |

### struct `dmub_rb_cmd_cacp_pause` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_cacp_pause_data` | `cacp_pause_data` |

### struct `dmub_cmd_cacp_set_backlight_data` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `frame_ramp` |
| 0x004 | 4 | `uint32_t` | `backlight_user_level` |
| 0x008 | 1 | `uint8_t` | `version` |
| 0x009 | 1 | `uint8_t` | `panel_mask` |
| 0x00A | 1 | `uint8_t` | `aux_inst` |
| 0x00B | 1 | `uint8_t` | `pad[1]` |
| 0x00C | 4 | `enum dmub_backlight_control_type` | `backlight_control_type` |
| 0x010 | 4 | `uint32_t` | `min_luminance` |
| 0x014 | 4 | `uint32_t` | `max_luminance` |
| 0x018 | 4 | `uint32_t` | `min_backlight_pwm` |
| 0x01C | 4 | `uint32_t` | `max_backlight_pwm` |

### struct `dmub_rb_cmd_cacp_set_backlight` (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 32 | `struct dmub_cmd_cacp_set_backlight_data` | `cacp_set_backlight_data` |

### struct `dmub_cmd_cacp_set_pwm_frac_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `fractional_pwm` |
| 0x004 | 1 | `uint8_t` | `version` |
| 0x005 | 1 | `uint8_t` | `panel_mask` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_cacp_set_pwm_frac` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_cacp_set_pwm_frac_data` | `cacp_set_pwm_frac_data` |

### struct `dmub_rb_cmd_cacp_get_histogram` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `union dmub_addr` | `dest` |
| 0x00C | 4 | `enum dmub_abm_histogram_type` | `histogram_type` |
| 0x010 | 2 | `uint16_t` | `bytes` |
| 0x012 | 1 | `uint8_t` | `panel_inst` |
| 0x013 | 1 | `uint8_t` | `pad` |

### struct `dmub_cmd_cacp_get_ace_curve_area_in` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |

### struct `dmub_cmd_cacp_get_ace_curve_area_out` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `area` |

### struct `dmub_rb_cmd_cacp_get_ace_curve_area` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `union {...}` | `data` |
| 0x004 | 4 | `struct dmub_cmd_cacp_get_ace_curve_area_in` | `data.in` |
| 0x004 | 4 | `struct dmub_cmd_cacp_get_ace_curve_area_out` | `data.out` |

### struct `dmub_cmd_query_feature_caps_data` (14 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 14 | `struct dmub_feature_caps` | `feature_caps` |

### struct `dmub_rb_cmd_query_feature_caps` (18 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 14 | `struct dmub_cmd_query_feature_caps_data` | `query_feature_caps_data` |

### struct `dmub_cmd_visual_confirm_color_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `struct dmub_visual_confirm_color` | `visual_confirm_color` |

### struct `dmub_rb_cmd_get_visual_confirm_color` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_visual_confirm_color_data` | `visual_confirm_color_data` |

### struct `dmub_cmd_panel_cntl_data` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `pwrseq_inst` |
| 0x004 | 4 | `uint32_t` | `current_backlight` |
| 0x008 | 4 | `uint32_t` | `bl_pwm_cntl` |
| 0x00C | 4 | `uint32_t` | `bl_pwm_period_cntl` |
| 0x010 | 4 | `uint32_t` | `bl_pwm_ref_div1` |
| bit 0 |  | `uint8_t` | `is_backlight_on` |
| bit 1 |  | `uint8_t` | `is_powered_on` |
| 0x015 | 3 | `uint8_t` | `padding[3]` |
| 0x018 | 4 | `uint32_t` | `bl_pwm_ref_div2` |
| 0x01C | 4 | `uint8_t` | `reserved[4]` |

### struct `dmub_rb_cmd_panel_cntl` (36 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 32 | `struct dmub_cmd_panel_cntl_data` | `data` |

### struct `dmub_optc_state` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `v_total_max` |
| 0x004 | 4 | `uint32_t` | `v_total_min` |
| 0x008 | 4 | `uint32_t` | `tg_inst` |

### struct `dmub_rb_cmd_drr_update` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_optc_state` | `dmub_optc_state_req` |

### struct `dmub_cmd_fw_assisted_mclk_switch_pipe_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `pix_clk_100hz` |
| 0x004 | 1 | `uint8_t` | `max_ramp_step` |
| 0x005 | 1 | `uint8_t` | `pipes` |
| 0x006 | 1 | `uint8_t` | `min_refresh_in_hz` |
| 0x007 | 1 | `uint8_t` | `pipe_count` |
| 0x008 | 4 | `uint8_t` | `pipe_index[4]` |

### struct `dmub_cmd_fw_assisted_mclk_switch_config` (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `fams_enabled` |
| 0x001 | 1 | `uint8_t` | `visual_confirm_enabled` |
| 0x002 | 2 | `uint16_t` | `vactive_stretch_margin_us` |
| 0x004 | 48 | `struct dmub_cmd_fw_assisted_mclk_switch_pipe_data` | `pipe_data[4]` |

### struct `dmub_rb_cmd_fw_assisted_mclk_switch` (56 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 52 | `struct dmub_cmd_fw_assisted_mclk_switch_config` | `config_data` |

### struct `dmub_cmd_lvtma_control_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `uc_pwr_action` |
| 0x001 | 1 | `uint8_t` | `bypass_panel_control_wait` |
| 0x002 | 2 | `uint8_t` | `reserved_0[2]` |
| 0x004 | 1 | `uint8_t` | `pwrseq_inst` |
| 0x005 | 3 | `uint8_t` | `reserved_1[3]` |

### struct `dmub_rb_cmd_lvtma_control` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_lvtma_control_data` | `data` |

### struct `dmub_rb_cmd_transmitter_query_dp_alt_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `phy_id` |
| 0x001 | 1 | `uint8_t` | `is_usb` |
| 0x002 | 1 | `uint8_t` | `is_dp_alt_disable` |
| 0x003 | 1 | `uint8_t` | `is_dp4` |

### struct `dmub_rb_cmd_transmitter_query_dp_alt` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_rb_cmd_transmitter_query_dp_alt_data` | `data` |

### struct `phy_test_mode` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `mode` |
| 0x001 | 1 | `uint8_t` | `pat0` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_rb_cmd_transmitter_set_phy_fsm_data` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `phy_id` |
| 0x001 | 1 | `uint8_t` | `mode` |
| 0x002 | 1 | `uint8_t` | `lane_num` |
| 0x003 | 4 | `uint32_t` | `symclk_100Hz` |
| 0x007 | 4 | `struct phy_test_mode` | `test_mode` |
| 0x00B | 4 | `enum dmub_phy_fsm_state` | `state` |
| 0x00F | 4 | `uint32_t` | `status` |
| 0x013 | 1 | `uint8_t` | `pad` |

### struct `dmub_rb_cmd_transmitter_set_phy_fsm` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 20 | `struct dmub_rb_cmd_transmitter_set_phy_fsm_data` | `data` |

### struct `dmub_cmd_cable_id_input` (1 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `phy_inst` |

### struct `dmub_cmd_cable_id_output` (1 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| bits 1:0 |  | `uint8_t` | `UHBR10_20_CAPABILITY` |
| bit 2 |  | `uint8_t` | `UHBR13_5_CAPABILITY` |
| bits 5:3 |  | `uint8_t` | `CABLE_TYPE` |
| bits 7:6 |  | `uint8_t` | `RESERVED` |

### struct `dmub_rb_cmd_get_usbc_cable_id` (5 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 1 | `union {...}` | `data` |
| 0x004 | 1 | `struct dmub_cmd_cable_id_input` | `data.input` |
| 0x004 | 1 | `struct dmub_cmd_cable_id_output` | `data.output` |
| 0x004 | 1 | `uint8_t` | `data.output_raw` |

### struct `dmub_cmd_fused_request` (60 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `status` |
| bits 1:0 |  | `uint8_t` | `type` |
| bits 4:2 |  | `uint8_t` | `_reserved0` |
| bits 7:5 |  | `uint8_t` | `poll_mask_msb` |
| 0x002 | 1 | `uint8_t` | `identifier` |
| 0x003 | 1 | `uint8_t` | `_reserved1` |
| 0x004 | 4 | `uint32_t` | `timeout_us` |
| 0x008 | 4 | `union {...}` | `u` |
| 0x008 | 4 | `struct {...}` | `u.i2c` |
| bit 0 |  | `uint8_t` | `u.i2c.is_aux` |
| bits 3:1 |  | `uint8_t` | `u.i2c.ddc_line` |
| bit 4 |  | `uint8_t` | `u.i2c.over_aux` |
| bits 7:5 |  | `uint8_t` | `u.i2c._reserved0` |
| 0x009 | 1 | `uint8_t` | `u.i2c.address` |
| 0x00A | 1 | `uint8_t` | `u.i2c.offset` |
| 0x00B | 1 | `uint8_t` | `u.i2c.length` |
| 0x008 | 4 | `struct {...}` | `u.aux` |
| bit 0 |  | `uint32_t` | `u.aux.is_aux` |
| bits 3:1 |  | `uint32_t` | `u.aux.ddc_line` |
| bits 23:4 |  | `uint32_t` | `u.aux.address` |
| bits 31:24 |  | `uint32_t` | `u.aux.length` |
| 0x00C | 48 | `uint8_t` | `buffer[0x30]` |

### struct `dmub_rb_cmd_fused_io` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 60 | `struct dmub_cmd_fused_request` | `request` |

### struct `dmub_cmd_roi_info` (10 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `x_start` |
| 0x002 | 2 | `uint16_t` | `x_end` |
| 0x004 | 2 | `uint16_t` | `y_start` |
| 0x006 | 2 | `uint16_t` | `y_end` |
| 0x008 | 1 | `uint8_t` | `otg_id` |
| 0x009 | 1 | `uint8_t` | `phy_id` |

### struct `dmub_cmd_roi_window_ctl` (9 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 2 | `uint16_t` | `x_start` |
| 0x002 | 2 | `uint16_t` | `x_end` |
| 0x004 | 2 | `uint16_t` | `y_start` |
| 0x006 | 2 | `uint16_t` | `y_end` |
| 0x008 | 1 | `bool` | `enable` |

### struct `dmub_cmd_roi_ctl_info` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `otg_id` |
| 0x001 | 1 | `uint8_t` | `phy_id` |
| 0x002 | 18 | `struct dmub_cmd_roi_window_ctl` | `roi_ctl[2]` |

### struct `dmub_rb_cmd_secure_display` (34 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 10 | `struct dmub_cmd_roi_info` | `roi_info` |
| 0x00E | 20 | `struct dmub_cmd_roi_ctl_info` | `mul_roi_ctl` |

### struct `dmub_cmd_assr_enable_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `enable` |
| 0x001 | 1 | `uint8_t` | `phy_port_type` |
| 0x002 | 1 | `uint8_t` | `phy_port_id` |
| 0x003 | 1 | `uint8_t` | `link_enc_index` |
| 0x004 | 1 | `uint8_t` | `hpo_mode` |
| 0x005 | 7 | `uint8_t` | `reserved[7]` |

### struct `dmub_rb_cmd_assr_enable` (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_cmd_assr_enable_data` | `assr_data` |
| 0x010 | 12 | `uint32_t` | `reserved[3]` |

### struct `dmub_ips_residency_info` (96 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `residency_millipercent` |
| 0x004 | 4 | `uint32_t` | `entry_counter` |
| 0x008 | 64 | `uint32_t` | `histogram[16]` |
| 0x048 | 8 | `uint64_t` | `total_time_us` |
| 0x050 | 8 | `uint64_t` | `total_inactive_time_us` |
| 0x058 | 4 | `uint32_t` | `ono_pg_state_at_collection` |
| 0x05C | 4 | `uint32_t` | `ono_pg_state_last_seen_in_ips` |

### struct `dmub_cmd_ips_residency_cntl_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 1 | `uint8_t` | `start_measurement` |
| 0x002 | 2 | `uint8_t` | `padding[2]` |

### struct `dmub_rb_cmd_ips_residency_cntl` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_ips_residency_cntl_data` | `cntl_data` |

### struct `dmub_cmd_dc_bls_dchvm_init_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `uint32_t` | `riommu_pctrl_val` |

### struct `dmub_rb_cmd_dc_bls_dchvm_init` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_dc_bls_dchvm_init_data` | `data` |

### struct `dmub_cmd_ips_query_residency_info_data` (20 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `union dmub_addr` | `dest` |
| 0x008 | 4 | `uint32_t` | `size` |
| 0x00C | 4 | `uint32_t` | `ips_mode` |
| 0x010 | 1 | `uint8_t` | `panel_inst` |
| 0x011 | 3 | `uint8_t` | `padding[3]` |

### struct `dmub_rb_cmd_ips_query_residency_info` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 20 | `struct dmub_cmd_ips_query_residency_info_data` | `info_data` |

### struct `dmub_cmd_cursor_offload_init_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `union dmub_addr` | `state_addr` |
| 0x008 | 4 | `uint32_t` | `state_size` |

### struct `dmub_rb_cmd_cursor_offload_init` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_cmd_cursor_offload_init_data` | `init_data` |

### struct `dmub_cmd_cursor_offload_stream_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| bits 3:0 |  | `uint32_t` | `otg_inst` |
| bits 31:4 |  | `uint32_t` | `reserved` |
| 0x004 | 4 | `uint32_t` | `line_time_in_ns` |
| 0x008 | 4 | `uint32_t` | `v_total_max` |

### struct `dmub_rb_cmd_cursor_offload_stream_cntl` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_cmd_cursor_offload_stream_data` | `data` |

### struct `dmub_cmd_pr_enable_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `enable` |
| 0x001 | 1 | `uint8_t` | `panel_inst` |
| 0x002 | 1 | `uint8_t` | `phy_fsm_state` |
| 0x003 | 1 | `uint8_t` | `phy_rate` |
| 0x004 | 1 | `uint8_t` | `hpo_stream_enc_inst` |
| 0x005 | 1 | `uint8_t` | `hpo_link_enc_inst` |
| 0x006 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_cmd_panel_polarity_enable_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `enable` |
| 0x001 | 1 | `uint8_t` | `otg_inst` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |

### struct `dmub_cmd_panel_polarity_reset_data` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `otg_inst` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |

### struct `dmub_cmd_panel_polarity_get_bias_input` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `otg_inst` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |

### struct `dmub_cmd_panel_polarity_get_bias_output` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `int32_t` | `accumulated_bias` |

### struct `dmub_rb_cmd_panel_polarity_enable` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_panel_polarity_enable_data` | `data` |

### struct `dmub_rb_cmd_panel_polarity_get_bias` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `union {...}` | `data` |
| 0x004 | 4 | `struct dmub_cmd_panel_polarity_get_bias_input` | `data.input` |
| 0x004 | 4 | `struct dmub_cmd_panel_polarity_get_bias_output` | `data.output` |
| 0x004 | 4 | `uint32_t` | `data.output_raw` |

### struct `dmub_rb_cmd_panel_polarity_reset` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 4 | `struct dmub_cmd_panel_polarity_reset_data` | `data` |

### struct `dmub_rb_cmd_pr_enable` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_pr_enable_data` | `data` |

### struct `dmub_cmd_pr_copy_settings_data` (52 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `union pr_debug_flags` | `debug` |
| 0x004 | 4 | `union pr_hw_flags` | `flags` |
| 0x008 | 1 | `uint8_t` | `dpp_inst` |
| 0x009 | 1 | `uint8_t` | `otg_inst` |
| 0x00A | 1 | `uint8_t` | `digfe_inst` |
| 0x00B | 1 | `uint8_t` | `digbe_inst` |
| 0x00C | 1 | `uint8_t` | `aux_inst` |
| 0x00D | 1 | `uint8_t` | `panel_inst` |
| 0x00E | 1 | `uint8_t` | `dpphy_inst` |
| 0x00F | 1 | `uint8_t` | `smu_optimizations_en` |
| 0x010 | 4 | `uint32_t` | `line_time_in_ns` |
| 0x014 | 4 | `uint32_t` | `pix_clk_100hz` |
| 0x018 | 4 | `uint32_t` | `sink_pix_clk_100hz` |
| 0x01C | 12 | `struct dmub_alpm_auxless_data` | `auxless_alpm_data` |
| 0x028 | 2 | `uint16_t` | `dsc_slice_height` |
| 0x02A | 1 | `uint8_t` | `use_phy_fsm` |
| 0x02B | 1 | `uint8_t` | `hpo_stream_enc_inst` |
| 0x02C | 1 | `uint8_t` | `hpo_link_enc_inst` |
| 0x02D | 1 | `uint8_t` | `su_granularity_needed` |
| 0x02E | 2 | `uint16_t` | `su_x_granularity` |
| 0x030 | 2 | `uint16_t` | `su_y_granularity_extended_caps` |
| 0x032 | 1 | `uint8_t` | `su_y_granularity` |
| 0x033 | 1 | `uint8_t` | `main_link_activity_option` |

### struct `dmub_rb_cmd_pr_copy_settings` (56 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 52 | `struct dmub_cmd_pr_copy_settings_data` | `data` |

### union `dmub_pr_runtime_flags` (4 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `struct {...}` | `bitfields` |
| bit 0 |  | `uint32_t` | `bitfields.disable_abm_optimization` |
| bit 1 |  | `uint32_t` | `bitfields.abm_periodic_ffu_allowed` |
| 0x000 | 4 | `uint32_t` | `u32All` |

### struct `dmub_cmd_pr_update_state_data` (24 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 3 | `uint8_t` | `pad[3]` |
| 0x004 | 4 | `uint32_t` | `update_flag` |
| 0x008 | 4 | `uint32_t` | `coasting_vtotal` |
| 0x00C | 4 | `uint32_t` | `sync_mode` |
| 0x010 | 4 | `uint32_t` | `pseudo_vtotal` |
| 0x014 | 4 | `union dmub_pr_runtime_flags` | `pr_runtime_flags` |

### struct `dmub_cmd_pr_general_cmd_data` (8 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 1 | `uint8_t` | `panel_inst` |
| 0x001 | 1 | `uint8_t` | `subtype` |
| 0x002 | 2 | `uint8_t` | `pad[2]` |
| 0x004 | 4 | `union {...}` | `data` |
| 0x004 | 4 | `uint32_t` | `data.u32All` |

### struct `dmub_rb_cmd_pr_update_state` (28 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 24 | `struct dmub_cmd_pr_update_state_data` | `data` |

### struct `dmub_rb_cmd_pr_general_cmd` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 8 | `struct dmub_cmd_pr_general_cmd_data` | `data` |

### struct `dmub_cmd_boot_time_crc_init_data` (12 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `union dmub_addr` | `buffer_addr` |
| 0x008 | 4 | `uint32_t` | `buffer_size` |

### struct `dmub_rb_cmd_boot_time_crc_init` (16 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 4 | `struct dmub_cmd_header` | `header` |
| 0x004 | 12 | `struct dmub_cmd_boot_time_crc_init_data` | `data` |

### union `dmub_rb_cmd` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 64 | `struct dmub_rb_cmd_common` | `cmd_common` |
| 0x000 | 16 | `struct dmub_rb_cmd_digx_encoder_control` | `digx_encoder_control` |
| 0x000 | 20 | `struct dmub_rb_cmd_set_pixel_clock` | `set_pixel_clock` |
| 0x000 | 8 | `struct dmub_rb_cmd_enable_disp_power_gating` | `enable_disp_power_gating` |
| 0x000 | 64 | `struct dmub_rb_cmd_dpphy_init` | `dpphy_init` |
| 0x000 | 64 | `struct dmub_rb_cmd_dig1_transmitter_control` | `dig1_transmitter_control` |
| 0x000 | 8 | `struct dmub_rb_cmd_domain_control` | `domain_control` |
| 0x000 | 12 | `struct dmub_rb_cmd_psr_set_version` | `psr_set_version` |
| 0x000 | 45 | `struct dmub_rb_cmd_psr_copy_settings` | `psr_copy_settings` |
| 0x000 | 8 | `struct dmub_rb_cmd_psr_enable` | `psr_enable` |
| 0x000 | 8 | `struct dmub_rb_cmd_psr_set_level` | `psr_set_level` |
| 0x000 | 8 | `struct dmub_rb_cmd_psr_force_static` | `psr_force_static` |
| 0x000 | 64 | `struct dmub_rb_cmd_update_dirty_rect` | `update_dirty_rect` |
| 0x000 | 56 | `struct dmub_rb_cmd_update_cursor_info` | `update_cursor_info` |
| 0x000 | 16 | `struct dmub_rb_cmd_lock_hw` | `lock_hw` |
| 0x000 | 12 | `struct dmub_rb_cmd_psr_set_vtotal` | `psr_set_vtotal` |
| 0x000 | 12 | `struct dmub_rb_cmd_psr_set_power_opt` | `psr_set_power_opt` |
| 0x000 | 64 | `struct dmub_rb_cmd_PLAT_54186_wa` | `PLAT_54186_wa` |
| 0x000 | 38 | `struct dmub_rb_cmd_mall` | `mall` |
| 0x000 | 6 | `struct dmub_rb_cmd_cab_for_ss` | `cab` |
| 0x000 | 64 | `struct dmub_rb_cmd_fw_assisted_mclk_switch_v2` | `fw_assisted_mclk_switch_v2` |
| 0x000 | 4 | `struct dmub_rb_cmd_idle_opt_dcn_restore` | `dcn_restore` |
| 0x000 | 32 | `struct dmub_rb_cmd_clk_mgr_notify_clocks` | `notify_clocks` |
| 0x000 | 36 | `struct dmub_rb_cmd_panel_cntl` | `panel_cntl` |
| 0x000 | 12 | `struct dmub_rb_cmd_abm_set_pipe` | `abm_set_pipe` |
| 0x000 | 36 | `struct dmub_rb_cmd_abm_set_backlight` | `abm_set_backlight` |
| 0x000 | 12 | `struct dmub_rb_cmd_abm_set_level` | `abm_set_level` |
| 0x000 | 12 | `struct dmub_rb_cmd_abm_set_ambient_level` | `abm_set_ambient_level` |
| 0x000 | 12 | `struct dmub_rb_cmd_abm_set_pwm_frac` | `abm_set_pwm_frac` |
| 0x000 | 18 | `struct dmub_rb_cmd_abm_init_config` | `abm_init_config` |
| 0x000 | 8 | `struct dmub_rb_cmd_abm_pause` | `abm_pause` |
| 0x000 | 21 | `struct dmub_rb_cmd_abm_save_restore` | `abm_save_restore` |
| 0x000 | 36 | `struct dmub_rb_cmd_abm_query_caps` | `abm_query_caps` |
| 0x000 | 20 | `struct dmub_rb_cmd_abm_get_ace_curve` | `abm_get_ace_curve` |
| 0x000 | 20 | `struct dmub_rb_cmd_abm_get_histogram` | `abm_get_histogram` |
| 0x000 | 12 | `struct dmub_rb_cmd_abm_set_event` | `abm_set_event` |
| 0x000 | 40 | `struct dmub_rb_cmd_dp_aux_access` | `dp_aux_access` |
| 0x000 | 8 | `struct dmub_rb_cmd_outbox1_enable` | `outbox1_enable` |
| 0x000 | 18 | `struct dmub_rb_cmd_query_feature_caps` | `query_feature_caps` |
| 0x000 | 12 | `struct dmub_rb_cmd_get_visual_confirm_color` | `visual_confirm_color` |
| 0x000 | 16 | `struct dmub_rb_cmd_drr_update` | `drr_update` |
| 0x000 | 56 | `struct dmub_rb_cmd_fw_assisted_mclk_switch` | `fw_assisted_mclk_switch` |
| 0x000 | 12 | `struct dmub_rb_cmd_lvtma_control` | `lvtma_control` |
| 0x000 | 8 | `struct dmub_rb_cmd_transmitter_query_dp_alt` | `query_dp_alt` |
| 0x000 | 24 | `struct dmub_rb_cmd_transmitter_set_phy_fsm` | `set_phy_fsm` |
| 0x000 | 20 | `struct dmub_rb_cmd_dig1_dpia_control` | `dig1_dpia_control` |
| 0x000 | 8 | `struct dmub_rb_cmd_set_config_access` | `set_config_access` |
| 0x000 | 12 | `struct dmub_rb_cmd_set_config_request` | `set_config_request` |
| 0x000 | 8 | `struct dmub_rb_cmd_set_mst_alloc_slots` | `set_mst_alloc_slots` |
| 0x000 | 8 | `struct dmub_rb_cmd_set_tps_notification` | `set_tps_notification` |
| 0x000 | 5 | `struct dmub_rb_cmd_get_usbc_cable_id` | `cable_id` |
| 0x000 | 16 | `struct dmub_rb_cmd_query_hpd_state` | `query_hpd` |
| 0x000 | 8 | `struct dmub_rb_cmd_nbif_az_pme_restore` | `nbif_az_pme_restore` |
| 0x000 | 34 | `struct dmub_rb_cmd_secure_display` | `secure_display` |
| 0x000 | 8 | `struct dmub_rb_cmd_dpia_hpd_int_enable` | `dpia_hpd_int_enable` |
| 0x000 | 8 | `struct dmub_rb_cmd_cacp_set_pipe` | `cacp_set_pipe` |
| 0x000 | 12 | `struct dmub_rb_cmd_cacp_set_level` | `cacp_set_level` |
| 0x000 | 12 | `struct dmub_rb_cmd_cacp_set_event` | `cacp_set_event` |
| 0x000 | 32 | `struct dmub_rb_cmd_cacp_init_config` | `cacp_init_config` |
| 0x000 | 8 | `struct dmub_rb_cmd_cacp_pause` | `cacp_pause` |
| 0x000 | 36 | `struct dmub_rb_cmd_cacp_set_backlight` | `cacp_set_backlight` |
| 0x000 | 12 | `struct dmub_rb_cmd_cacp_set_pwm_frac` | `cacp_set_pwm_frac` |
| 0x000 | 20 | `struct dmub_rb_cmd_cacp_get_histogram` | `cacp_get_histogram` |
| 0x000 | 8 | `struct dmub_rb_cmd_cacp_get_ace_curve_area` | `cacp_get_ace_curve_area` |
| 0x000 | 64 | `struct dmub_rb_cmd_idle_opt_dcn_notify_idle` | `idle_opt_notify_idle` |
| 0x000 | 8 | `struct dmub_rb_cmd_idle_opt_set_dc_power_state` | `idle_opt_set_dc_power_state` |
| 0x000 | 44 | `struct dmub_rb_cmd_replay_copy_settings` | `replay_copy_settings` |
| 0x000 | 12 | `struct dmub_rb_cmd_replay_enable` | `replay_enable` |
| 0x000 | 12 | `struct dmub_rb_cmd_replay_set_power_opt` | `replay_set_power_opt` |
| 0x000 | 12 | `struct dmub_rb_cmd_replay_set_coasting_vtotal` | `replay_set_coasting_vtotal` |
| 0x000 | 20 | `struct dmub_rb_cmd_replay_set_power_opt_and_coasting_vtotal` | `replay_set_power_opt_and_coasting_vtotal` |
| 0x000 | 8 | `struct dmub_rb_cmd_replay_set_timing_sync` | `replay_set_timing_sync` |
| 0x000 | 8 | `struct dmub_rb_cmd_replay_set_frameupdate_timer` | `replay_set_frameupdate_timer` |
| 0x000 | 8 | `struct dmub_rb_cmd_replay_set_pseudo_vtotal` | `replay_set_pseudo_vtotal` |
| 0x000 | 8 | `struct dmub_rb_cmd_replay_disabled_adaptive_sync_sdp` | `replay_disabled_adaptive_sync_sdp` |
| 0x000 | 16 | `struct dmub_rb_cmd_replay_set_general_cmd` | `replay_set_general_cmd` |
| 0x000 | 28 | `struct dmub_rb_cmd_assr_enable` | `assr_enable` |
| 0x000 | 64 | `struct dmub_rb_cmd_fams2` | `fams2_config` |
| 0x000 | 14 | `struct dmub_rb_cmd_ib` | `ib_fams2_config` |
| 0x000 | 14 | `struct dmub_rb_cmd_ib` | `ib_fams2_debug_meta` |
| 0x000 | 24 | `struct dmub_rb_cmd_fams2_drr_update` | `fams2_drr_update` |
| 0x000 | 32 | `struct dmub_rb_cmd_fams2_flip` | `fams2_flip` |
| 0x000 | 64 | `struct dmub_rb_cmd_fused_io` | `fused_io` |
| 0x000 | 60 | `struct dmub_rb_cmd_lsdma` | `lsdma` |
| 0x000 | 8 | `struct dmub_rb_cmd_ips_residency_cntl` | `ips_residency_cntl` |
| 0x000 | 24 | `struct dmub_rb_cmd_ips_query_residency_info` | `ips_query_residency_info` |
| 0x000 | 16 | `struct dmub_rb_cmd_cursor_offload_init` | `cursor_offload_init` |
| 0x000 | 16 | `struct dmub_rb_cmd_cursor_offload_stream_cntl` | `cursor_offload_stream_ctnl` |
| 0x000 | 20 | `struct dmub_rb_cmd_smart_power_oled_enable` | `smart_power_oled_enable` |
| 0x000 | 8 | `struct dmub_rb_cmd_smart_power_oled_getmaxcll` | `smart_power_oled_getmaxcll` |
| 0x000 | 56 | `struct dmub_rb_cmd_pr_copy_settings` | `pr_copy_settings` |
| 0x000 | 12 | `struct dmub_rb_cmd_pr_enable` | `pr_enable` |
| 0x000 | 28 | `struct dmub_rb_cmd_pr_update_state` | `pr_update_state` |
| 0x000 | 12 | `struct dmub_rb_cmd_pr_general_cmd` | `pr_general_cmd` |
| 0x000 | 8 | `struct dmub_rb_cmd_ihc` | `ihc` |
| 0x000 | 16 | `struct dmub_rb_cmd_boot_time_crc_init` | `boot_time_crc_init` |
| 0x000 | 8 | `struct dmub_rb_cmd_panel_polarity_enable` | `panel_polarity_enable` |
| 0x000 | 8 | `struct dmub_rb_cmd_panel_polarity_get_bias` | `panel_polarity_get_bias` |
| 0x000 | 8 | `struct dmub_rb_cmd_panel_polarity_reset` | `panel_polarity_reset` |
| 0x000 | 8 | `struct dmub_rb_cmd_dc_bls_dchvm_init` | `dc_bls_dchvm_init` |

### union `dmub_rb_out_cmd` (64 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 64 | `struct dmub_rb_cmd_common` | `cmd_common` |
| 0x000 | 32 | `struct dmub_rb_cmd_dp_aux_reply` | `dp_aux_reply` |
| 0x000 | 8 | `struct dmub_rb_cmd_dp_hpd_notify` | `dp_hpd_notify` |
| 0x000 | 8 | `struct dmub_rb_cmd_dp_set_config_reply` | `set_config_reply` |
| 0x000 | 64 | `struct dmub_rb_cmd_dpia_notification` | `dpia_notification` |
| 0x000 | 12 | `struct dmub_rb_cmd_hpd_sense_notify` | `hpd_sense_notify` |
| 0x000 | 64 | `struct dmub_rb_cmd_fused_io` | `fused_io` |

### struct `dmub_rb_init_params` (32 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `void*` | `ctx` |
| 0x008 | 8 | `void*` | `base_address` |
| 0x010 | 4 | `uint32_t` | `capacity` |
| 0x014 | 4 | `uint32_t` | `read_ptr` |
| 0x018 | 4 | `uint32_t` | `write_ptr` |

### struct `dmub_rb` (40 bytes)

| Offset | Size | Type | Field |
|---|---|---|---|
| 0x000 | 8 | `void*` | `base_address` |
| 0x008 | 4 | `uint32_t` | `rptr` |
| 0x00C | 4 | `uint32_t` | `wrpt` |
| 0x010 | 4 | `uint32_t` | `capacity` |
| 0x018 | 8 | `void*` | `ctx` |
| 0x020 | 8 | `void*` | `dmub` |

