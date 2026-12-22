# AMD video codecs: VCPU shared memory, firmware log and kernel-visible constants

Generated companion of [VideoCodecs.md](VideoCodecs.md). The "fw_shared" structure lives in the
non-cached window (NC0) of the VCN VCPU and is the mailbox between the driver and the VCN firmware: the
driver sets `present_flag_0` bits to say which members are valid and fills them before the VCPU boots;
the firmware reads them and updates the queue-mode words. The layout differs per generation:
`amdgpu_fw_shared` (VCN 1.0 to 3.x), `amdgpu_vcn4_fw_shared` (VCN 4.x), `amdgpu_vcn5_fw_shared`
(VCN 5.0.x). The firmware log header and buffer follow the shared structure in the same window.
Offsets use natural alignment; none of these structures is packed.

Source (Linux 21eda3ea): `linux/drivers/gpu/drm/amd/amdgpu/amdgpu_vcn.h`; `amdgpu_jpeg.h` for the JPEG
command-stream register limits.

## Constants from `linux/drivers/gpu/drm/amd/amdgpu/amdgpu_vcn.h`

| Name | Value |
|---|---|
| AMDGPU_VCN_STACK_SIZE | (128*1024) |
| AMDGPU_VCN_CONTEXT_SIZE | (512*1024) |
| AMDGPU_VCN_FIRMWARE_OFFSET | 256 |
| AMDGPU_VCN_MAX_ENC_RINGS | 3 |
| AMDGPU_MAX_VCN_INSTANCES | 4 |
| AMDGPU_MAX_VCN_ENC_RINGS | (AMDGPU_VCN_MAX_ENC_RINGS * AMDGPU_MAX_VCN_INSTANCES) |
| AMDGPU_VCN_HARVEST_VCN0 | (1 << 0) |
| AMDGPU_VCN_HARVEST_VCN1 | (1 << 1) |
| VCN_DEC_KMD_CMD | 0x80000000 |
| VCN_DEC_CMD_FENCE | 0x00000000 |
| VCN_DEC_CMD_TRAP | 0x00000001 |
| VCN_DEC_CMD_WRITE_REG | 0x00000004 |
| VCN_DEC_CMD_REG_READ_COND_WAIT | 0x00000006 |
| VCN_DEC_CMD_PACKET_START | 0x0000000a |
| VCN_DEC_CMD_PACKET_END | 0x0000000b |
| VCN_DEC_SW_CMD_NO_OP | 0x00000000 |
| VCN_DEC_SW_CMD_END | 0x00000001 |
| VCN_DEC_SW_CMD_IB | 0x00000002 |
| VCN_DEC_SW_CMD_FENCE | 0x00000003 |
| VCN_DEC_SW_CMD_TRAP | 0x00000004 |
| VCN_DEC_SW_CMD_IB_AUTO | 0x00000005 |
| VCN_DEC_SW_CMD_SEMAPHORE | 0x00000006 |
| VCN_DEC_SW_CMD_PREEMPT_FENCE | 0x00000009 |
| VCN_DEC_SW_CMD_REG_WRITE | 0x0000000b |
| VCN_DEC_SW_CMD_REG_WAIT | 0x0000000c |
| VCN_ENC_CMD_NO_OP | 0x00000000 |
| VCN_ENC_CMD_END | 0x00000001 |
| VCN_ENC_CMD_IB | 0x00000002 |
| VCN_ENC_CMD_FENCE | 0x00000003 |
| VCN_ENC_CMD_TRAP | 0x00000004 |
| VCN_ENC_CMD_REG_WRITE | 0x0000000b |
| VCN_ENC_CMD_REG_WAIT | 0x0000000c |
| VCN_AON_SOC_ADDRESS_2_0 | 0x1f800 |
| VCN_VID_IP_ADDRESS_2_0 | 0x0 |
| VCN_AON_IP_ADDRESS_2_0 | 0x30000 |
| mmUVD_RBC_XX_IB_REG_CHECK | 0x026b |
| mmUVD_RBC_XX_IB_REG_CHECK_BASE_IDX | 1 |
| mmUVD_REG_XX_MASK | 0x026c |
| mmUVD_REG_XX_MASK_BASE_IDX | 1 |
| VCN_IDLE_TIMEOUT | msecs_to_jiffies(1000) |
| AMDGPU_FW_SHARED_FLAG_0_UNIFIED_QUEUE | (1 << 2) |
| AMDGPU_FW_SHARED_FLAG_0_DRM_KEY_INJECT | (1 << 4) |
| AMDGPU_VCN_FW_SHARED_FLAG_0_RB | (1 << 6) |
| AMDGPU_VCN_MULTI_QUEUE_FLAG | (1 << 8) |
| AMDGPU_VCN_SW_RING_FLAG | (1 << 9) |
| AMDGPU_VCN_FW_LOGGING_FLAG | (1 << 10) |
| AMDGPU_VCN_SMU_VERSION_INFO_FLAG | (1 << 11) |
| AMDGPU_VCN_SMU_DPM_INTERFACE_FLAG | (1 << 11) |
| AMDGPU_VCN_VF_RB_SETUP_FLAG | (1 << 14) |
| AMDGPU_VCN_VF_RB_DECOUPLE_FLAG | (1 << 15) |
| MAX_NUM_VCN_RB_SETUP | 4 |
| AMDGPU_VCN_IB_FLAG_DECODE_BUFFER | 0x00000001 |
| AMDGPU_VCN_CMD_FLAG_MSG_BUFFER | 0x00000001 |
| VCN_CODEC_DISABLE_MASK_AV1 | (1 << 0) |
| VCN_CODEC_DISABLE_MASK_VP9 | (1 << 1) |
| VCN_CODEC_DISABLE_MASK_HEVC | (1 << 2) |
| VCN_CODEC_DISABLE_MASK_H264 | (1 << 3) |
| AMDGPU_VCN_SMU_DPM_INTERFACE_DGPU | (0) |
| AMDGPU_VCN_SMU_DPM_INTERFACE_APU | (1) |
| AMDGPU_DRM_KEY_INJECT_WORKAROUND_VCNFW_ASD_HANDSHAKING | 2 |
| VCN_BLOCK_ENCODE_DISABLE_MASK | 0x80 |
| VCN_BLOCK_DECODE_DISABLE_MASK | 0x40 |
| VCN_BLOCK_QUEUE_DISABLE_MASK | 0xC0 |

## Constants from `linux/drivers/gpu/drm/amd/amdgpu/amdgpu_jpeg.h`

| Name | Value |
|---|---|
| AMDGPU_MAX_JPEG_INSTANCES | 4 |
| AMDGPU_MAX_JPEG_RINGS | 10 |
| AMDGPU_MAX_JPEG_RINGS_4_0_3 | 8 |
| JPEG_REG_RANGE_START | 0x4000 |
| JPEG_REG_RANGE_END | 0x41c2 |
| JPEG_ATOMIC_RANGE_START | 0x4120 |
| JPEG_ATOMIC_RANGE_END | 0x412A |
| AMDGPU_JPEG_HARVEST_JPEG0 | (1 << 0) |
| AMDGPU_JPEG_HARVEST_JPEG1 | (1 << 1) |

## Enumerations

#### enum `amdgpu_vcn_caps`

| Name | Value |
|---|---|
| AMDGPU_VCN_RRMT_ENABLED | 0 |

`AMDGPU_VCN_CAPS(x)` (`amdgpu_vcn.h`) is the bit `1 << AMDGPU_VCN_x` in the driver's capability mask; RRMT enabled is therefore
mask bit 0.

#### enum `amdgpu_jpeg_caps` (`amdgpu_jpeg.h`)

| Name | Value |
|---|---|
| AMDGPU_JPEG_RRMT_ENABLED | 0 |

`AMDGPU_JPEG_CAPS(x)` is the bit `1 << AMDGPU_JPEG_x` in the JPEG block's capability mask (bit 0: RRMT enabled, see section 4.1 of
[VideoCodecs.md](VideoCodecs.md) for what RRMT changes).

#### enum `fw_queue_mode`

| Name | Value |
|---|---|
| FW_QUEUE_RING_RESET | 1 |
| FW_QUEUE_DPG_HOLD_OFF | 2 |

#### enum `engine_status_constants`

| Name | Value |
|---|---|
| UVD_PGFSM_STATUS__UVDM_UVDU_PWR_ON | 0x2aaaa0 |
| UVD_PGFSM_STATUS__UVDM_UVDU_PWR_ON_2_0 | 0xaaaa0 |
| UVD_PGFSM_STATUS__UVDM_UVDU_UVDLM_PWR_ON_3_0 | 0x2a2a8aa0 |
| UVD_PGFSM_CONFIG__UVDM_UVDU_PWR_ON | 2 |
| UVD_STATUS__UVD_BUSY | 4 |
| GB_ADDR_CONFIG_DEFAULT | 0x26010011 |
| UVD_STATUS__IDLE | 2 |
| UVD_STATUS__BUSY | 5 |
| UVD_POWER_STATUS__UVD_POWER_STATUS_TILES_OFF | 1 |
| UVD_STATUS__RBC_BUSY | 1 |
| UVD_PGFSM_STATUS_UVDJ_PWR_ON | 0 |

#### enum `internal_dpg_state`

| Name | Value |
|---|---|
| VCN_DPG_STATE__UNPAUSE | 0 |
| VCN_DPG_STATE__PAUSE | 1 |

#### enum `vcn_ring_type`

| Name | Value |
|---|---|
| VCN_ENCODE_RING | 0 |
| VCN_DECODE_RING | 1 |
| VCN_UNIFIED_RING | 2 |

## Structures

#### `amdgpu_vcn_fw_shared`

struct, 24 bytes, alignment 8.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 8 | cpu_addr | void * |
| 0x008 | 8 | gpu_addr | uint64_t |
| 0x010 | 4 | mem_size | uint32_t |
| 0x014 | 4 | log_offset | uint32_t |

#### `amdgpu_fw_shared_rb_ptrs_struct`

struct, 8 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | rptr | uint32_t |
| 0x004 | 4 | wptr | uint32_t |

#### `amdgpu_fw_shared_multi_queue`

struct, 8 bytes, alignment 1.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | decode_queue_mode | uint8_t |
| 0x001 | 1 | encode_generalpurpose_queue_mode | uint8_t |
| 0x002 | 1 | encode_lowlatency_queue_mode | uint8_t |
| 0x003 | 1 | encode_realtime_queue_mode | uint8_t |
| 0x004 | 4 | padding | uint8_t[4] |

#### `amdgpu_fw_shared_sw_ring`

struct, 4 bytes, alignment 1.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | is_enabled | uint8_t |
| 0x001 | 3 | padding | uint8_t[3] |

#### `amdgpu_fw_shared_unified_queue_struct`

struct, 8 bytes, alignment 1.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | is_enabled | uint8_t |
| 0x001 | 1 | queue_mode | uint8_t |
| 0x002 | 1 | queue_status | uint8_t |
| 0x003 | 5 | padding | uint8_t[5] |

#### `amdgpu_fw_shared_fw_logging`

struct, 16 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | is_enabled | uint8_t |
| 0x004 | 4 | addr_lo | uint32_t |
| 0x008 | 4 | addr_hi | uint32_t |
| 0x00C | 4 | size | uint32_t |

#### `amdgpu_fw_shared_smu_interface_info`

struct, 4 bytes, alignment 1.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | smu_interface_type | uint8_t |
| 0x001 | 3 | padding | uint8_t[3] |

#### `amdgpu_fw_shared`

struct, 92 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | present_flag_0 | uint32_t |
| 0x004 | 44 | pad | uint8_t[44] |
| 0x030 | 8 | rb | amdgpu_fw_shared_rb_ptrs_struct |
| 0x038 | 1 | pad1 | uint8_t[1] |
| 0x039 | 8 | multi_queue | amdgpu_fw_shared_multi_queue |
| 0x041 | 4 | sw_ring | amdgpu_fw_shared_sw_ring |
| 0x048 | 16 | fw_log | amdgpu_fw_shared_fw_logging |
| 0x058 | 4 | smu_interface_info | amdgpu_fw_shared_smu_interface_info |

#### `amdgpu_vcn_rb_setup_info`

struct, 12 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | rb_addr_lo | uint32_t |
| 0x004 | 4 | rb_addr_hi | uint32_t |
| 0x008 | 4 | rb_size | uint32_t |

#### `amdgpu_fw_shared_rb_setup`

struct, 52 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | is_rb_enabled_flags | uint32_t |
| 0x004 | 48 | (anonymous) | union |
| 0x004 | 48 | (anonymous) | struct |
| 0x004 | 4 | rb_addr_lo | uint32_t |
| 0x008 | 4 | rb_addr_hi | uint32_t |
| 0x00C | 4 | rb_size | uint32_t |
| 0x010 | 4 | rb4_addr_lo | uint32_t |
| 0x014 | 4 | rb4_addr_hi | uint32_t |
| 0x018 | 4 | rb4_size | uint32_t |
| 0x01C | 24 | reserved | uint32_t[6] |
| 0x004 | 48 | (anonymous) | struct |
| 0x004 | 48 | rb_info | amdgpu_vcn_rb_setup_info[MAX_NUM_VCN_RB_SETUP = 4] |

#### `amdgpu_fw_shared_drm_key_wa`

struct, 4 bytes, alignment 1.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | method | uint8_t |
| 0x001 | 3 | reserved | uint8_t[3] |

#### `amdgpu_fw_shared_queue_decouple`

struct, 8 bytes, alignment 1.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 1 | is_enabled | uint8_t |
| 0x001 | 7 | reserved | uint8_t[7] |

#### `amdgpu_vcn4_fw_shared`

struct, 148 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | present_flag_0 | uint32_t |
| 0x004 | 12 | pad | uint8_t[12] |
| 0x010 | 8 | sq | amdgpu_fw_shared_unified_queue_struct |
| 0x018 | 8 | pad1 | uint8_t[8] |
| 0x020 | 16 | fw_log | amdgpu_fw_shared_fw_logging |
| 0x030 | 20 | pad2 | uint8_t[20] |
| 0x044 | 52 | rb_setup | amdgpu_fw_shared_rb_setup |
| 0x078 | 4 | smu_dpm_interface | amdgpu_fw_shared_smu_interface_info |
| 0x07C | 4 | drm_key_wa | amdgpu_fw_shared_drm_key_wa |
| 0x080 | 9 | pad3 | uint8_t[9] |
| 0x089 | 8 | decouple | amdgpu_fw_shared_queue_decouple |

#### `amdgpu_vcn_fwlog`

struct, 20 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | rptr | uint32_t |
| 0x004 | 4 | wptr | uint32_t |
| 0x008 | 4 | buffer_size | uint32_t |
| 0x00C | 4 | header_size | uint32_t |
| 0x010 | 1 | wrapped | uint8_t |

#### `amdgpu_vcn_decode_buffer`

struct, 132 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | valid_buf_flag | uint32_t |
| 0x004 | 4 | msg_buffer_address_hi | uint32_t |
| 0x008 | 4 | msg_buffer_address_lo | uint32_t |
| 0x00C | 120 | pad | uint32_t[30] |

#### `amdgpu_vcn_rb_metadata`

struct, 36 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | size | uint32_t |
| 0x004 | 4 | present_flag_0 | uint32_t |
| 0x008 | 1 | version | uint8_t |
| 0x009 | 1 | ring_id | uint8_t |
| 0x00A | 26 | pad | uint8_t[26] |

#### `amdgpu_vcn5_fw_shared`

struct, 532 bytes, alignment 4.

| Offset | Size/bits | Field | Type |
|---|---|---|---|
| 0x000 | 4 | present_flag_0 | uint32_t |
| 0x004 | 12 | pad | uint8_t[12] |
| 0x010 | 8 | sq | amdgpu_fw_shared_unified_queue_struct |
| 0x018 | 8 | pad1 | uint8_t[8] |
| 0x020 | 16 | fw_log | amdgpu_fw_shared_fw_logging |
| 0x030 | 20 | pad2 | uint8_t[20] |
| 0x044 | 52 | rb_setup | amdgpu_fw_shared_rb_setup |
| 0x078 | 4 | smu_dpm_interface | amdgpu_fw_shared_smu_interface_info |
| 0x07C | 4 | drm_key_wa | amdgpu_fw_shared_drm_key_wa |
| 0x080 | 404 | pad3 | uint8_t[404] |

## Verification against the headers

Every row of this file was compared with `amdgpu_vcn.h` and `amdgpu_jpeg.h` (Linux 21eda3ea) by a compile-only check: a script
turned each constant, each structure size and alignment, and each member offset and size into a C11 `_Static_assert` and compiled
the result against a standalone copy of the headers' definitions (nothing from the kernel tree was run). 294 assertions, all holding.
One constant cannot be checked that way: `VCN_IDLE_TIMEOUT` is `msecs_to_jiffies(1000)`, a run-time conversion, and is listed as
written. Names in the headers that are not listed here, on purpose:

- The DPG register-access helpers (`RREG32_SOC15_DPG_MODE_1_0`, `WREG32_SOC15_DPG_MODE_1_0`, `SOC15_DPG_MODE_OFFSET`,
  `RREG32_SOC15_DPG_MODE`, `WREG32_SOC15_DPG_MODE`, `SOC24_DPG_MODE_OFFSET`, `WREG32_SOC24_DPG_MODE`, and the JPEG
  `*_JPEG_DPG_MODE` and `ADD_SOC24_JPEG_TO_DPG_SRAM` macros). They are driver code; the indirect-SRAM record format and the
  `UVD_DPG_LMA_*` access sequence they implement are described in section 7.7 of [VideoCodecs.md](VideoCodecs.md).
- The driver's bookkeeping structures (`dpg_pause_state`, `amdgpu_vcn_inst`, `amdgpu_vcn_ras`, `amdgpu_vcn`,
  `amdgpu_jpeg_inst`, `amdgpu_jpeg_ras`, `amdgpu_jpeg`), which the firmware never sees. (`amdgpu_vcn_fw_shared`, the driver's
  handle on the shared buffer, is listed above because it gives the buffer's placement.)
