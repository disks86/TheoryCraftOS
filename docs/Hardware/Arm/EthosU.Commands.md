# Arm Ethos-U65/U85: command stream opcodes

Companion to [EthosU.md](EthosU.md). Generated from the Mesa register database
`src/gallium/drivers/ethosu/registers.xml` (commit 3a97c266) and the opcode enumeration in the Linux header
`drivers/accel/ethosu/ethosu_device.h` (commit 21eda3ea). Field meanings are explained in EthosU.md, section 10.
The last section, "Arm's command definitions", is generated separately from Arm's own per-device command definitions
(ethos-u-core-driver) and lists every command and field of each device; where it and the Mesa table differ, Arm's is the
authoritative layout (EthosU.md section 10.2).

Encoding reminder: a CMD0 command is one 32-bit word, `code | (param16 << 16)`. A CMD1 command is two words: word 0 is
`code | (param16 << 16)` with bit 14 of `code` set (the codes below already include 0x4000), word 1 is a 32-bit payload. For
address-type CMD1 commands bits [23:16] of word 0 carry address bits [39:32].

Column "In" says where the opcode is defined: X = Mesa registers.xml, K = Linux ethosu_device.h, XK = both.
For CMD0 the bit ranges refer to the 16-bit parameter (word bits [31:16]); reserved fields are not listed. For CMD1 the database
lists `payload_size` [1:0] plus a `param`/reserved field [17:2] for most entries. That placement does not match the word layout
that both Linux and Mesa use (payload flag in word-0 bit 14, parameter in word-0 bits [31:16]); EthosU.md section 10 gives the
layout that is actually emitted. The scale commands (0x4024 to 0x4026) list their real parameter fields.

## CMD0 (single word)

| Code | Name | In | Parameter fields | Notes |
|------|------|----|------------------|-------|
| 0x0000 | `NPU_OP_STOP` | XK | `mask` [15:0] |  |
| 0x0001 | `NPU_OP_IRQ` | X | `mask` [15:0] |  |
| 0x0002 | `NPU_OP_CONV` | XK | `weights_ifm2` [0] |  |
| 0x0003 | `NPU_OP_DEPTHWISE` | XK | - |  |
| 0x0005 | `NPU_OP_POOL` | XK | `mode` [15:0] |  |
| 0x0006 | `NPU_OP_ELEMENTWISE` | XK | `mode` [15:0] |  |
| 0x0007 | `NPU_OP_RESIZE` | K | - | U85 only (Linux) |
| 0x0010 | `NPU_OP_DMA_START` | XK | `channel_mode` [15:0] |  |
| 0x0011 | `NPU_OP_DMA_WAIT` | X | - |  |
| 0x0012 | `NPU_OP_KERNEL_WAIT` | X | `param` [15:0] |  |
| 0x0013 | `NPU_OP_PMU_MASK` | X | `param` [15:0] |  |
| 0x0100 | `NPU_SET_IFM_PAD_TOP` | XK | `param` [15:0] |  |
| 0x0101 | `NPU_SET_IFM_PAD_LEFT` | XK | `param` [15:0] |  |
| 0x0102 | `NPU_SET_IFM_PAD_RIGHT` | XK | `param` [15:0] |  |
| 0x0103 | `NPU_SET_IFM_PAD_BOTTOM` | XK | `param` [15:0] |  |
| 0x0104 | `NPU_SET_IFM_DEPTH_M1` | XK | `param` [15:0] |  |
| 0x0105 | `NPU_SET_IFM_PRECISION` | XK | `activation` [0], `precision` [3:2], `format` [7:6], `scale_mode` [9:8], `round_mode` [15:14] |  |
| 0x0107 | `NPU_SET_IFM_UPSCALE` | X | `mode` [1:0] |  |
| 0x0108 | `NPU_SET_IFM_BROADCAST` | XK | `broadcast_height` [0], `broadcast_width` [1], `broadcast_depth` [2], `operand_order` [6], `broadcast_scalar` [7] |  |
| 0x0109 | `NPU_SET_IFM_ZERO_POINT` | X | `param` [15:0] |  |
| 0x010a | `NPU_SET_IFM_WIDTH0_M1` | XK | `param` [15:0] |  |
| 0x010b | `NPU_SET_IFM_HEIGHT0_M1` | XK | `param` [15:0] |  |
| 0x010c | `NPU_SET_IFM_HEIGHT1_M1` | XK | `param` [15:0] |  |
| 0x010d | `NPU_SET_IFM_IB_END` | X | `param` [15:0] |  |
| 0x010f | `NPU_SET_IFM_REGION` | XK | `param` [15:0] |  |
| 0x0111 | `NPU_SET_OFM_WIDTH_M1` | XK | `param` [15:0] |  |
| 0x0112 | `NPU_SET_OFM_HEIGHT_M1` | XK | `param` [15:0] |  |
| 0x0113 | `NPU_SET_OFM_DEPTH_M1` | XK | `param` [15:0] |  |
| 0x0114 | `NPU_SET_OFM_PRECISION` | XK | `activation` [0], `precision` [2:1], `format` [7:6], `scale_mode` [8], `transpose` [13:11], `round_mode` [15:14] |  |
| 0x0115 | `NPU_SET_OFM_BLK_WIDTH_M1` | X | `param` [15:0] |  |
| 0x0116 | `NPU_SET_OFM_BLK_HEIGHT_M1` | X | `param` [15:0] |  |
| 0x0117 | `NPU_SET_OFM_BLK_DEPTH_M1` | X | `param` [15:0] |  |
| 0x0118 | `NPU_SET_OFM_ZERO_POINT` | X | `param` [15:0] |  |
| 0x011a | `NPU_SET_OFM_WIDTH0_M1` | XK | `param` [15:0] |  |
| 0x011b | `NPU_SET_OFM_HEIGHT0_M1` | XK | `param` [15:0] |  |
| 0x011c | `NPU_SET_OFM_HEIGHT1_M1` | XK | `param` [15:0] |  |
| 0x011f | `NPU_SET_OFM_REGION` | XK | `param` [15:0] |  |
| 0x0120 | `NPU_SET_KERNEL_WIDTH_M1` | XK | `param` [15:0] |  |
| 0x0121 | `NPU_SET_KERNEL_HEIGHT_M1` | XK | `param` [15:0] |  |
| 0x0122 | `NPU_SET_KERNEL_STRIDE` | XK | `param` [15:0] |  |
| 0x0123 | `NPU_SET_PARALLEL_MODE` | X | `param` [15:0] |  |
| 0x0124 | `NPU_SET_ACC_FORMAT` | X | `acc_format` [1:0], `acc_input` [5:4], `acc_output` [6], `microblock` [10:8] |  |
| 0x0125 | `NPU_SET_ACTIVATION` | X | `type` [11:0], `act_clip_range` [15:12] |  |
| 0x0126 | `NPU_SET_ACTIVATION_MIN` | X | `param` [15:0] |  |
| 0x0127 | `NPU_SET_ACTIVATION_MAX` | X | `param` [15:0] |  |
| 0x0128 | `NPU_SET_WEIGHT_REGION` | XK | `param` [15:0] |  |
| 0x0129 | `NPU_SET_SCALE_REGION` | XK | `param` [15:0] |  |
| 0x012d | `NPU_SET_AB_START` | X | `param` [15:0] |  |
| 0x012e | `NPU_SET_WEIGHT_FORMAT` | X | `format` [0], `sparsity` [4] |  |
| 0x012f | `NPU_SET_BLOCKDEP` | X | `param` [15:0] |  |
| 0x0130 | `NPU_SET_DMA0_SRC_REGION` | XK | `region` [7:0], `internal` [8], `stride_mode` [10:9] |  |
| 0x0131 | `NPU_SET_DMA0_DST_REGION` | XK | `region` [7:0], `internal` [8], `stride_mode` [10:9] |  |
| 0x0132 | `NPU_SET_DMA0_SIZE0` | XK | `param` [15:0] |  |
| 0x0133 | `NPU_SET_DMA0_SIZE1` | XK | `param` [15:0] |  |
| 0x0180 | `NPU_SET_IFM2_BROADCAST` | XK | `broadcast_height` [0], `broadcast_width` [1], `broadcast_depth` [2], `operand_order` [6], `broadcast_scalar` [7] |  |
| 0x0181 | `NPU_SET_IFM2_SCALAR` | X | `param` [15:0] |  |
| 0x0185 | `NPU_SET_IFM2_PRECISION` | XK | `activation_type` [0], `activation_precision` [3:2], `activation_format` [7:6], `activation_storage` [15:14] |  |
| 0x0189 | `NPU_SET_IFM2_ZERO_POINT` | X | `param` [15:0] |  |
| 0x018a | `NPU_SET_IFM2_WIDTH0_M1` | XK | `param` [15:0] |  |
| 0x018b | `NPU_SET_IFM2_HEIGHT0_M1` | XK | `param` [15:0] |  |
| 0x018c | `NPU_SET_IFM2_HEIGHT1_M1` | XK | `param` [15:0] |  |
| 0x018d | `NPU_SET_IFM2_IB_START` | X | `param` [15:0] |  |
| 0x018f | `NPU_SET_IFM2_REGION` | XK | `param` [15:0] |  |

## CMD1 (two words)

| Code | Name | In | Parameter fields | Notes |
|------|------|----|------------------|-------|
| 0x4000 | `NPU_SET_IFM_BASE0` | XK | `payload_size` [1:0] |  |
| 0x4001 | `NPU_SET_IFM_BASE1` | XK | `payload_size` [1:0] |  |
| 0x4002 | `NPU_SET_IFM_BASE2` | XK | `payload_size` [1:0] |  |
| 0x4003 | `NPU_SET_IFM_BASE3` | XK | `payload_size` [1:0] |  |
| 0x4004 | `NPU_SET_IFM_STRIDE_X` | XK | `payload_size` [1:0] |  |
| 0x4005 | `NPU_SET_IFM_STRIDE_Y` | XK | `payload_size` [1:0] |  |
| 0x4006 | `NPU_SET_IFM_STRIDE_C` | XK | `payload_size` [1:0] |  |
| 0x4010 | `NPU_SET_OFM_BASE0` | XK | `payload_size` [1:0] |  |
| 0x4011 | `NPU_SET_OFM_BASE1` | XK | `payload_size` [1:0] |  |
| 0x4012 | `NPU_SET_OFM_BASE2` | XK | `payload_size` [1:0] |  |
| 0x4013 | `NPU_SET_OFM_BASE3` | XK | `payload_size` [1:0] |  |
| 0x4014 | `NPU_SET_OFM_STRIDE_X` | XK | `payload_size` [1:0] |  |
| 0x4015 | `NPU_SET_OFM_STRIDE_Y` | XK | `payload_size` [1:0] |  |
| 0x4016 | `NPU_SET_OFM_STRIDE_C` | XK | `payload_size` [1:0] |  |
| 0x4020 | `NPU_SET_WEIGHT_BASE` | XK | `payload_size` [1:0] |  |
| 0x4021 | `NPU_SET_WEIGHT_LENGTH` | XK | `payload_size` [1:0] |  |
| 0x4022 | `NPU_SET_SCALE_BASE` | XK | `payload_size` [1:0] |  |
| 0x4023 | `NPU_SET_SCALE_LENGTH` | XK | `payload_size` [1:0] |  |
| 0x4024 | `NPU_SET_OFM_SCALE` | X | `shift` [5:0], `dbl_rnd` [10:6], `round_mode` [15:13] |  |
| 0x4025 | `NPU_SET_OPA_SCALE` | X | `shift` [5:0], `dbl_rnd` [10:6], `round_mode` [13] |  |
| 0x4026 | `NPU_SET_OPB_SCALE` | X | `shift` [5:0], `dbl_rnd` [10:6], `round_mode` [13] |  |
| 0x4027 | `NPU_SET_OP_SCALAR` | X | `payload_size` [1:0], `param` [17:2] |  |
| 0x4030 | `NPU_SET_DMA0_SRC` | XK | `payload_size` [1:0] |  |
| 0x4031 | `NPU_SET_DMA0_DST` | XK | `payload_size` [1:0] |  |
| 0x4032 | `NPU_SET_DMA0_LEN` | XK | `payload_size` [1:0] |  |
| 0x4033 | `NPU_SET_DMA0_SKIP0` | XK | `payload_size` [1:0], `param` [17:2] | Linux name `NPU_SET_DMA0_SRC_STRIDE0` |
| 0x4034 | `NPU_SET_DMA0_SKIP1` | XK | `payload_size` [1:0], `param` [17:2] | Linux name `NPU_SET_DMA0_SRC_STRIDE1` |
| 0x4035 | `NPU_SET_DMA0_DST_STRIDE0` | K | - |  |
| 0x4036 | `NPU_SET_DMA0_DST_STRIDE1` | K | - |  |
| 0x4080 | `NPU_SET_IFM2_BASE0` | XK | `payload_size` [1:0] |  |
| 0x4081 | `NPU_SET_IFM2_BASE1` | XK | `payload_size` [1:0] |  |
| 0x4082 | `NPU_SET_IFM2_BASE2` | XK | `payload_size` [1:0] |  |
| 0x4083 | `NPU_SET_IFM2_BASE3` | XK | `payload_size` [1:0] |  |
| 0x4084 | `NPU_SET_IFM2_STRIDE_X` | XK | `payload_size` [1:0] |  |
| 0x4085 | `NPU_SET_IFM2_STRIDE_Y` | XK | `payload_size` [1:0] |  |
| 0x4086 | `NPU_SET_IFM2_STRIDE_C` | XK | `payload_size` [1:0] |  |
| 0x4090 | `NPU_SET_WEIGHT1_BASE` | XK | `payload_size` [1:0], `param` [17:2] |  |
| 0x4091 | `NPU_SET_WEIGHT1_LENGTH` | XK | `payload_size` [1:0] |  |
| 0x4092 | `NPU_SET_SCALE1_BASE` | XK | `payload_size` [1:0], `param` [17:2] | Linux name `NPU_SET_WEIGHT2_BASE` |
| 0x4093 | `NPU_SET_SCALE1_LENGTH` | XK | `payload_size` [1:0] | Linux name `NPU_SET_WEIGHT2_LENGTH` |
| 0x4094 | `NPU_SET_WEIGHT3_BASE` | K | - |  |
| 0x4095 | `NPU_SET_WEIGHT3_LENGTH` | K | - |  |

<!-- BEGIN GENERATED ARM ISA -->
## Arm's command definitions (both devices)

Generated from the command structures in ethos-u-core-driver commit fe89c4ae (`src/ethosu_interface_u65.h`, `src/ethosu_interface_u85.h`). These list every command each device accepts,
including those Mesa and Linux do not use. `p[hi:lo]` is a bit range of the 16-bit parameter (word 0 bits 31:16);
`d[hi:lo]` a bit range of the 32-bit payload word of a CMD1. Every command word has the opcode in bits 9:0, bits 13:10
zero and a 2-bit `control` field in bits 15:14: 0 for CMD0, 1 for CMD1 (the header's validity check accepts 1 or 2 for a
CMD1; Arm's tools always write 1). Enumeration types are listed in [EthosU.Registers.md](EthosU.Registers.md)
section 3.

### Ethos-U65

| Code | Command | Fields |
|------|---------|--------|
| 0x0000 | `NPU_OP_STOP` | `mask` p[15:0] |
| 0x0001 | `NPU_OP_IRQ` | `mask` p[15:0] |
| 0x0002 | `NPU_OP_CONV` | - |
| 0x0003 | `NPU_OP_DEPTHWISE` | - |
| 0x0005 | `NPU_OP_POOL` | `pooling_mode` p[2:0] (pooling_mode) |
| 0x0006 | `NPU_OP_ELEMENTWISE` | `elementwise_mode` p[5:0] (elementwise_mode) |
| 0x0010 | `NPU_OP_DMA_START` | - |
| 0x0011 | `NPU_OP_DMA_WAIT` | `k` p[3:0] |
| 0x0012 | `NPU_OP_KERNEL_WAIT` | `n` p[1:0] |
| 0x0013 | `NPU_OP_PMU_MASK` | `enable` p[0] |
| 0x0100 | `NPU_SET_IFM_PAD_TOP` | `pad` p[6:0] |
| 0x0101 | `NPU_SET_IFM_PAD_LEFT` | `pad` p[6:0] |
| 0x0102 | `NPU_SET_IFM_PAD_RIGHT` | `pad` p[7:0] |
| 0x0103 | `NPU_SET_IFM_PAD_BOTTOM` | `pad` p[7:0] |
| 0x0104 | `NPU_SET_IFM_DEPTH_M1` | `depth_m1` p[15:0] |
| 0x0105 | `NPU_SET_IFM_PRECISION` | `activation_type` p[0] (activation_type), `activation_precision` p[3:2] (activation_precision), `activation_format` p[7:6] (activation_format), `scale_mode` p[9:8] (ifm_scale_mode), `round_mode` p[15:14] (round_mode) |
| 0x0107 | `NPU_SET_IFM_UPSCALE` | `mode` p[1:0] (ifm_upscale_mode) |
| 0x0109 | `NPU_SET_IFM_ZERO_POINT` | `zero_point` p[15:0] |
| 0x010a | `NPU_SET_IFM_WIDTH0_M1` | `width_m1` p[15:0] |
| 0x010b | `NPU_SET_IFM_HEIGHT0_M1` | `height_m1` p[15:0] |
| 0x010c | `NPU_SET_IFM_HEIGHT1_M1` | `height_m1` p[15:0] |
| 0x010d | `NPU_SET_IFM_IB_END` | `ib_end` p[5:0] |
| 0x010f | `NPU_SET_IFM_REGION` | `region` p[2:0] |
| 0x0111 | `NPU_SET_OFM_WIDTH_M1` | `width_m1` p[15:0] |
| 0x0112 | `NPU_SET_OFM_HEIGHT_M1` | `height_m1` p[15:0] |
| 0x0113 | `NPU_SET_OFM_DEPTH_M1` | `depth_m1` p[15:0] |
| 0x0114 | `NPU_SET_OFM_PRECISION` | `activation_type` p[0] (activation_type), `activation_precision` p[2:1] (activation_precision), `activation_format` p[7:6] (activation_format), `scale_mode` p[8] (ofm_scale_mode), `round_mode` p[15:14] (round_mode) |
| 0x0115 | `NPU_SET_OFM_BLK_WIDTH_M1` | `width_m1` p[5:0] |
| 0x0116 | `NPU_SET_OFM_BLK_HEIGHT_M1` | `height_m1` p[4:0] |
| 0x0117 | `NPU_SET_OFM_BLK_DEPTH_M1` | `depth_m1` p[6:0] |
| 0x0118 | `NPU_SET_OFM_ZERO_POINT` | `zero_point` p[15:0] |
| 0x011a | `NPU_SET_OFM_WIDTH0_M1` | `width_m1` p[15:0] |
| 0x011b | `NPU_SET_OFM_HEIGHT0_M1` | `height_m1` p[15:0] |
| 0x011c | `NPU_SET_OFM_HEIGHT1_M1` | `height_m1` p[15:0] |
| 0x011f | `NPU_SET_OFM_REGION` | `region` p[2:0] |
| 0x0120 | `NPU_SET_KERNEL_WIDTH_M1` | `width_m1` p[15:0] |
| 0x0121 | `NPU_SET_KERNEL_HEIGHT_M1` | `height_m1` p[15:0] |
| 0x0122 | `NPU_SET_KERNEL_STRIDE` | `stride_x_lsb` p[0], `stride_y_lsb` p[1], `weight_order` p[2] (weight_order), `dilation_x` p[3] (kernel_dilation), `dilation_y` p[4] (kernel_dilation), `decomposition` p[5] (kernel_decomposition), `stride_x_msb` p[6], `stride_y_msb` p[9] |
| 0x0123 | `NPU_SET_PARALLEL_MODE` | `parallel_mode` p[0] (parallel_mode) |
| 0x0124 | `NPU_SET_ACC_FORMAT` | `acc_format` p[1:0] (acc_format) |
| 0x0125 | `NPU_SET_ACTIVATION` | `activation_function` p[4:0] (activation_function), `activation_clip_range` p[14:12] (activation_clip_range) |
| 0x0126 | `NPU_SET_ACTIVATION_MIN` | `clip_boundary` p[15:0] |
| 0x0127 | `NPU_SET_ACTIVATION_MAX` | `clip_boundary` p[15:0] |
| 0x0128 | `NPU_SET_WEIGHT_REGION` | `region` p[2:0] |
| 0x0129 | `NPU_SET_SCALE_REGION` | `region` p[2:0] |
| 0x012d | `NPU_SET_AB_START` | `ab_start` p[5:0] |
| 0x012f | `NPU_SET_BLOCKDEP` | `blockdep` p[1:0] |
| 0x0130 | `NPU_SET_DMA0_SRC_REGION` | `region` p[2:0], `region_mode` p[8] (dma_region_mode), `stride_mode` p[10:9] (dma_stride_mode) |
| 0x0131 | `NPU_SET_DMA0_DST_REGION` | `region` p[2:0], `region_mode` p[8] (dma_region_mode), `stride_mode` p[10:9] (dma_stride_mode) |
| 0x0132 | `NPU_SET_DMA0_SIZE0` | `size` p[15:0] |
| 0x0133 | `NPU_SET_DMA0_SIZE1` | `size` p[15:0] |
| 0x0180 | `NPU_SET_IFM2_BROADCAST` | `broadcast_h` p[0] (broadcast_mode), `broadcast_w` p[1] (broadcast_mode), `broadcast_c` p[2] (broadcast_mode), `operand_order` p[6] (ifm2_operand_order), `broadcast_constant` p[7] (broadcast_mode) |
| 0x0181 | `NPU_SET_IFM2_SCALAR` | `scalar` p[15:0] |
| 0x0185 | `NPU_SET_IFM2_PRECISION` | `activation_type` p[0] (activation_type), `activation_precision` p[3:2] (activation_precision), `activation_format` p[7:6] (activation_format) |
| 0x0189 | `NPU_SET_IFM2_ZERO_POINT` | `zero_point` p[15:0] |
| 0x018a | `NPU_SET_IFM2_WIDTH0_M1` | `width_m1` p[15:0] |
| 0x018b | `NPU_SET_IFM2_HEIGHT0_M1` | `height_m1` p[15:0] |
| 0x018c | `NPU_SET_IFM2_HEIGHT1_M1` | `height_m1` p[15:0] |
| 0x018d | `NPU_SET_IFM2_IB_START` | `ib_start` p[5:0] |
| 0x018f | `NPU_SET_IFM2_REGION` | `region` p[2:0] |
| 0x4000 | `NPU_SET_IFM_BASE0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4001 | `NPU_SET_IFM_BASE1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4002 | `NPU_SET_IFM_BASE2` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4003 | `NPU_SET_IFM_BASE3` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4004 | `NPU_SET_IFM_STRIDE_X` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4005 | `NPU_SET_IFM_STRIDE_Y` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4006 | `NPU_SET_IFM_STRIDE_C` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4010 | `NPU_SET_OFM_BASE0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4011 | `NPU_SET_OFM_BASE1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4012 | `NPU_SET_OFM_BASE2` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4013 | `NPU_SET_OFM_BASE3` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4014 | `NPU_SET_OFM_STRIDE_X` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4015 | `NPU_SET_OFM_STRIDE_Y` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4016 | `NPU_SET_OFM_STRIDE_C` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4020 | `NPU_SET_WEIGHT_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4021 | `NPU_SET_WEIGHT_LENGTH` | `length` d[31:0] |
| 0x4022 | `NPU_SET_SCALE_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4023 | `NPU_SET_SCALE_LENGTH` | `length` d[19:0] |
| 0x4024 | `NPU_SET_OFM_SCALE` | `shift` p[5:0], `scale` d[31:0] |
| 0x4025 | `NPU_SET_OPA_SCALE` | `shift` p[5:0], `scale` d[31:0] |
| 0x4026 | `NPU_SET_OPB_SCALE` | `scale` d[15:0] |
| 0x4030 | `NPU_SET_DMA0_SRC` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4031 | `NPU_SET_DMA0_DST` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4032 | `NPU_SET_DMA0_LEN` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4033 | `NPU_SET_DMA0_SKIP0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4034 | `NPU_SET_DMA0_SKIP1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4080 | `NPU_SET_IFM2_BASE0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4081 | `NPU_SET_IFM2_BASE1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4082 | `NPU_SET_IFM2_BASE2` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4083 | `NPU_SET_IFM2_BASE3` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4084 | `NPU_SET_IFM2_STRIDE_X` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4085 | `NPU_SET_IFM2_STRIDE_Y` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4086 | `NPU_SET_IFM2_STRIDE_C` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4090 | `NPU_SET_WEIGHT1_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4091 | `NPU_SET_WEIGHT1_LENGTH` | `length` d[31:0] |
| 0x4092 | `NPU_SET_SCALE1_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4093 | `NPU_SET_SCALE1_LENGTH` | `length` d[19:0] |

### Ethos-U85

| Code | Command | Fields |
|------|---------|--------|
| 0x0000 | `NPU_OP_STOP` | `mask` p[15:0] |
| 0x0001 | `NPU_OP_IRQ` | `mask` p[15:0] |
| 0x0002 | `NPU_OP_CONV` | `weights_ifm2` p[0] |
| 0x0003 | `NPU_OP_DEPTHWISE` | - |
| 0x0005 | `NPU_OP_POOL` | `pooling_mode` p[2:0] (pooling_mode) |
| 0x0006 | `NPU_OP_ELEMENTWISE` | `elementwise_mode` p[5:0] (elementwise_mode) |
| 0x0007 | `NPU_OP_RESIZE` | `resize_mode` p[1:0] (resize_mode) |
| 0x0010 | `NPU_OP_DMA_START` | - |
| 0x0011 | `NPU_OP_DMA_WAIT` | `k` p[1:0] |
| 0x0012 | `NPU_OP_KERNEL_WAIT` | `n` p[0] |
| 0x0013 | `NPU_OP_PMU_MASK` | `enable` p[0] |
| 0x0100 | `NPU_SET_IFM_PAD_TOP` | `pad` p[6:0] |
| 0x0101 | `NPU_SET_IFM_PAD_LEFT` | `pad` p[6:0] |
| 0x0102 | `NPU_SET_IFM_PAD_RIGHT` | `pad` p[7:0] |
| 0x0103 | `NPU_SET_IFM_PAD_BOTTOM` | `pad` p[7:0] |
| 0x0104 | `NPU_SET_IFM_DEPTH_M1` | `depth_m1` p[15:0] |
| 0x0105 | `NPU_SET_IFM_PRECISION` | `activation_type` p[0] (activation_type), `activation_precision` p[3:2] (activation_precision), `activation_format` p[7:6] (activation_format), `activation_storage` p[15:14] (activation_storage) |
| 0x0107 | `NPU_SET_IFM_UPSCALE` | `mode` p[1:0] (ifm_upscale_mode) |
| 0x0108 | `NPU_SET_IFM_BROADCAST` | `broadcast_mode` p[3:0] (broadcast_mode) |
| 0x0109 | `NPU_SET_IFM_ZERO_POINT` | `zero_point` p[15:0] |
| 0x010a | `NPU_SET_IFM_WIDTH0_M1` | `width_m1` p[15:0] |
| 0x010b | `NPU_SET_IFM_HEIGHT0_M1` | `height_m1` p[15:0] |
| 0x010c | `NPU_SET_IFM_HEIGHT1_M1` | `height_m1` p[15:0] |
| 0x010f | `NPU_SET_IFM_REGION` | `region` p[2:0] |
| 0x0111 | `NPU_SET_OFM_WIDTH_M1` | `width_m1` p[15:0] |
| 0x0112 | `NPU_SET_OFM_HEIGHT_M1` | `height_m1` p[15:0] |
| 0x0113 | `NPU_SET_OFM_DEPTH_M1` | `depth_m1` p[15:0] |
| 0x0114 | `NPU_SET_OFM_PRECISION` | `activation_type` p[0] (activation_type), `activation_precision` p[2:1] (activation_precision), `activation_format` p[7:6] (activation_format), `scale_mode` p[8] (ofm_scale_mode), `activation_reverse` p[10:9] (activation_reverse), `activation_transpose` p[13:11] (activation_transpose), `activation_storage` p[15:14] (activation_storage) |
| 0x0115 | `NPU_SET_OFM_BLK_WIDTH_M1` | `width_m1` p[6:0] |
| 0x0116 | `NPU_SET_OFM_BLK_HEIGHT_M1` | `height_m1` p[6:0] |
| 0x0117 | `NPU_SET_OFM_BLK_DEPTH_M1` | `depth_m1` p[9:0] |
| 0x0118 | `NPU_SET_OFM_ZERO_POINT` | `zero_point` p[15:0] |
| 0x011a | `NPU_SET_OFM_WIDTH0_M1` | `width_m1` p[15:0] |
| 0x011b | `NPU_SET_OFM_HEIGHT0_M1` | `height_m1` p[15:0] |
| 0x011c | `NPU_SET_OFM_HEIGHT1_M1` | `height_m1` p[15:0] |
| 0x011f | `NPU_SET_OFM_REGION` | `region` p[2:0] |
| 0x0120 | `NPU_SET_KERNEL_WIDTH_M1` | `width_m1` p[15:0] |
| 0x0121 | `NPU_SET_KERNEL_HEIGHT_M1` | `height_m1` p[15:0] |
| 0x0122 | `NPU_SET_KERNEL_STRIDE` | `stride_x_lsb` p[0], `stride_y_lsb` p[1], `weight_order` p[2] (weight_order), `dilation_x` p[3] (kernel_dilation), `dilation_y` p[4] (kernel_dilation), `decomposition` p[5] (kernel_decomposition), `stride_x_msb` p[6], `stride_y_msb` p[9] |
| 0x0124 | `NPU_SET_ACC_FORMAT` | `acc_format` p[1:0] (acc_format), `acc_input` p[5:4] (acc_input), `acc_output` p[6] (acc_output), `microblock` p[10:8] (microblock) |
| 0x0125 | `NPU_SET_ACTIVATION` | `activation_function` p[4:0] (activation_function), `table` p[7:5], `activation_clip_range` p[12] (activation_clip_range) |
| 0x0126 | `NPU_SET_ACTIVATION_MIN` | `clip_boundary` p[15:0] |
| 0x0127 | `NPU_SET_ACTIVATION_MAX` | `clip_boundary` p[15:0] |
| 0x0128 | `NPU_SET_WEIGHT_REGION` | `region` p[2:0] |
| 0x0129 | `NPU_SET_SCALE_REGION` | `region` p[2:0] |
| 0x012a | `NPU_SET_RESIZE_X_SCALE_N_M1` | `resize_x_scale_n_m1` p[10:0] |
| 0x012b | `NPU_SET_RESIZE_Y_SCALE_N_M1` | `resize_y_scale_n_m1` p[10:0] |
| 0x012c | `NPU_SET_RESIZE_X_OFFSET` | `resize_x_offset` p[11:0] |
| 0x012d | `NPU_SET_RESIZE_Y_OFFSET` | `resize_y_offset` p[11:0] |
| 0x012e | `NPU_SET_WEIGHT_FORMAT` | `weight_format` p[0] (weight_format), `weight_sparsity` p[4] (weight_sparsity) |
| 0x012f | `NPU_SET_BLOCKDEP` | `blockdep` p[2:0] |
| 0x0130 | `NPU_SET_DMA0_SRC_REGION` | `region` p[2:0], `region_mode` p[8] (dma_region_mode), `stride_mode` p[10:9] (dma_stride_mode), `idx_mode` p[11] (dma_idx_mode) |
| 0x0131 | `NPU_SET_DMA0_DST_REGION` | `region` p[2:0], `region_mode` p[8] (dma_region_mode), `idx_mode` p[11] (dma_idx_mode) |
| 0x0132 | `NPU_SET_DMA0_SIZE0` | `size` p[15:0] |
| 0x0133 | `NPU_SET_DMA0_SIZE1` | `size` p[15:0] |
| 0x0134 | `NPU_SET_DMA0_IDX_REGION` | `region` p[2:0] |
| 0x0180 | `NPU_SET_IFM2_BROADCAST` | `broadcast_mode` p[3:0] (broadcast_mode) |
| 0x0185 | `NPU_SET_IFM2_PRECISION` | `activation_type` p[0] (activation_type), `activation_precision` p[3:2] (activation_precision), `activation_format` p[7:6] (activation_format), `activation_storage` p[15:14] (activation_storage) |
| 0x0189 | `NPU_SET_IFM2_ZERO_POINT` | `zero_point` p[15:0] |
| 0x018a | `NPU_SET_IFM2_WIDTH0_M1` | `width_m1` p[15:0] |
| 0x018b | `NPU_SET_IFM2_HEIGHT0_M1` | `height_m1` p[15:0] |
| 0x018c | `NPU_SET_IFM2_HEIGHT1_M1` | `height_m1` p[15:0] |
| 0x018f | `NPU_SET_IFM2_REGION` | `region` p[2:0] |
| 0x4000 | `NPU_SET_IFM_BASE0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4001 | `NPU_SET_IFM_BASE1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4002 | `NPU_SET_IFM_BASE2` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4003 | `NPU_SET_IFM_BASE3` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4004 | `NPU_SET_IFM_STRIDE_X` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4005 | `NPU_SET_IFM_STRIDE_Y` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4006 | `NPU_SET_IFM_STRIDE_C` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4010 | `NPU_SET_OFM_BASE0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4011 | `NPU_SET_OFM_BASE1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4012 | `NPU_SET_OFM_BASE2` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4013 | `NPU_SET_OFM_BASE3` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4014 | `NPU_SET_OFM_STRIDE_X` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4015 | `NPU_SET_OFM_STRIDE_Y` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4016 | `NPU_SET_OFM_STRIDE_C` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4020 | `NPU_SET_WEIGHT_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4021 | `NPU_SET_WEIGHT_LENGTH` | `length` d[31:0] |
| 0x4022 | `NPU_SET_SCALE_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4023 | `NPU_SET_SCALE_LENGTH` | `length` d[19:0] |
| 0x4024 | `NPU_SET_OFM_SCALE` | `shift` p[5:0], `dbl_rnd` p[10:6], `round_mode` p[15:13] (round_mode_ofm), `scale` d[30:0] |
| 0x4025 | `NPU_SET_IFM_SCALE` | `shift` p[5:0], `dbl_rnd` p[10:6], `round_mode` p[13] (round_mode_ifm), `scale` d[30:0] |
| 0x4026 | `NPU_SET_IFM2_SCALE` | `shift` p[5:0], `dbl_rnd` p[10:6], `round_mode` p[13] (round_mode_ifm), `scale` d[30:0] |
| 0x4027 | `NPU_SET_OP_SCALAR` | `scalar` d[31:0] |
| 0x4030 | `NPU_SET_DMA0_SRC` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4031 | `NPU_SET_DMA0_DST` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4032 | `NPU_SET_DMA0_LEN` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4033 | `NPU_SET_DMA0_SRC_STRIDE0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4034 | `NPU_SET_DMA0_SRC_STRIDE1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4035 | `NPU_SET_DMA0_DST_STRIDE0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4036 | `NPU_SET_DMA0_DST_STRIDE1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4037 | `NPU_SET_DMA0_IDX` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4038 | `NPU_SET_DMA0_IDX_MAX` | `idx_max` d[30:0] |
| 0x4039 | `NPU_SET_DMA0_IDX_SKIP1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4080 | `NPU_SET_IFM2_BASE0` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4081 | `NPU_SET_IFM2_BASE1` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4082 | `NPU_SET_IFM2_BASE2` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4083 | `NPU_SET_IFM2_BASE3` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4084 | `NPU_SET_IFM2_STRIDE_X` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4085 | `NPU_SET_IFM2_STRIDE_Y` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4086 | `NPU_SET_IFM2_STRIDE_C` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4090 | `NPU_SET_WEIGHT1_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4091 | `NPU_SET_WEIGHT1_LENGTH` | `length` d[31:0] |
| 0x4092 | `NPU_SET_WEIGHT2_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4093 | `NPU_SET_WEIGHT2_LENGTH` | `length` d[31:0] |
| 0x4094 | `NPU_SET_WEIGHT3_BASE` | `addr_hi` p[7:0], `addr_lo` d[31:0] |
| 0x4095 | `NPU_SET_WEIGHT3_LENGTH` | `length` d[31:0] |
| 0x4096 | `NPU_SET_RESIZE_X` | `one_step_int` p[3:0], `blk_step_int` p[14:4], `one_step_mod` d[10:0], `blk_step_mod` d[26:16] |
| 0x4097 | `NPU_SET_RESIZE_Y` | `one_step_int` p[3:0], `blk_step_int` p[14:4], `one_step_mod` d[10:0], `blk_step_mod` d[26:16] |
| 0x4100 | `NPU_OP_BRANCH` | `branch_cond` p[0] (branch_cond), `branch_target` d[31:0] |

<!-- END GENERATED ARM ISA -->
