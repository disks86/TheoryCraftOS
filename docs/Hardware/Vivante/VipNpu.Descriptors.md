# Vivante VIP NPU: job descriptors

Companion to [VipNpu.md](VipNpu.md). Bit-exact layout of the two descriptors the NPU fetches: the NN (convolution)
descriptor whose address goes in `PS_NN_INST_ADDR` and the TP (tensor processor) descriptor whose address goes in
`PS_TP_INST_ADDR`. The word and bit positions were computed by script from the bit-field layout Mesa uses (C bit-fields
of `uint32_t`, filled from bit 0 upwards, a field never straddling a 32-bit word); all words are little-endian.
Field names are Mesa's. "Mesa value" is what Mesa writes; how it computes the computed values is in the main document.
Fields Mesa calls `unused*` or `further*` are listed with what Mesa writes into them: write the same values. Facts marked
"(galcore)" come from the VeriSilicon kernel driver `galcore` 6.4.11.p4 in the NXP kernel tree
(`drivers/mxc/gpu-viv/hal/kernel/arch/gc_hal_kernel_hardware_func_usc.h`, its NN descriptor generator, and
`gc_hal_kernel_hardware_func_flop_reset_config.h`, its stored i.MX 8M Plus jobs, decoded in
[VipNpu.VendorReference.md](VipNpu.VendorReference.md)).

## 1. NN descriptor (34 words, 136 bytes, as Mesa writes it)

Mesa allocates it in its own buffer object (zero-filled, write-combined), so the descriptor starts on a page boundary.
Mesa adds a small value (0, 1, 0x1F or an operation index + 1) to the address it writes to `PS_NN_INST_ADDR`, so the low
bits of that register are flags rather than address bits (see section 10.4 of the main document). The register holds address
bits 31:6 (galcore writes the address >> 6 into bits 31:6 and 0 into bits 4:0), so the descriptor must be 64-byte aligned.

The vendor driver builds 64-byte descriptors on NN v6, 128 bytes (words 0 to 31) on NN v7 and v8, and 192 bytes on cores with
the database feature `NN_TENSOR_ADD_FIELD_MOVE_TO_EXT_CMD` (galcore `NN_INSTRUCTION_LEN` and `NN_INSTRUCTION_LEN_EXT`, and its
generator); these are taken to be the sizes the hardware reads.
Mesa's words 32 and 33 therefore lie outside the 128-byte descriptor; they are zero and harmless. What bytes 128 to 191 of the
192-byte form hold is not described (main document, Open gaps).

The data types are 4-bit codes split over three places: bits 1:0 in word 1, bit 2 in word 15, bit 3 in word 18 bit 31
(kernel), word 19 bit 31 (input) and word 20 bit 26 (output) (galcore). Codes (galcore): 0 unsigned 8-bit, 1 FP16, 2 signed
8-bit, 3 unsigned 16-bit, 4 signed 16-bit, 5 unsigned 4-bit, 6 signed 4-bit, 7 BF16; main document 11.11.

| Word | Byte | Bits | Field | Meaning | Mesa value |
|---|---|---|---|---|---|
| 0 | 0x00 | 0 | `layer_type` | Layer type. 0 = convolution, 1 = fully connected (inferred from the name). Mesa writes 0 for every layer, including fully-connected ones it lowers to a convolution. | 0 |
| 0 | 0x00 | 1 | `no_z_offset` | No Z offset. galcore's generator sets it on every v8 core and Mesa does the same; the database feature `NN_NO_Z_LOCATION_OFFSET` is set on exactly the v8 entries (the A311D, v7, has not), so the bit presumably reflects that feature, but neither driver tests the feature itself. The fields it changes are not described. | 1 on NN v8, 0 otherwise |
| 0 | 0x00 | 5:2 | `kernel_xy_size` | Kernel size along the first kernel axis (Mesa `weight_width`, the TFLite H axis of an OHWI weight tensor). | kernel size |
| 0 | 0x00 | 19:6 | `kernel_z_size` | Kernel depth (input channels), bits 13:0. | input channels (Mesa writes 1 for a v8 depthwise convolution with per-channel quantised weights; which is right is a hardware test, main doc 11.4 and 19) |
| 0 | 0x00 | 26:20 | `kernels_per_core` | Kernels (output channels) each NN core produces per superblock: ceil(ceil(OC / nn_core_count) / superblocks). | computed |
| 0 | 0x00 | 28:27 | `pooling` | Pooling after the convolution: 0 none, 1 max, 2 average, 3 first pixel (keep the top-left value of each 2x2 window). | 0 or 3 |
| 0 | 0x00 | 29 | `pooling_xy_size` | Pooling window size select. Mesa writes 1 with no pooling and 0 with first-pixel pooling (0 = 2x2, inferred). | 1 / 0 |
| 0 | 0x00 | 30 | `prelu` | PReLU enable. | 0 |
| 0 | 0x00 | 31 | `nn_layer_flush` | Flush at the end of this layer. | 1 |
| 1 | 0x04 | 1:0 | `kernel_data_type` | Kernel data type bits 1:0 (bit 2 in word 15, bit 3 in word 18 bit 31). 0 = unsigned 8-bit, 2 = signed 8-bit (galcore; Mesa's source comment has the two swapped, but Mesa writes 0 for the unsigned data it feeds, consistent with galcore). | 0 |
| 1 | 0x04 | 3:2 | `in_image_data_type` | Input image data type bits 1:0 (bit 2 in word 15), same encoding as `kernel_data_type`. | 0 |
| 1 | 0x04 | 5:4 | `out_image_data_type` | Output image data type bits 1:0 (bit 2 in word 15), same encoding. | 0 |
| 1 | 0x04 | 18:6 | `in_image_x_size` | Input image X size (elements along the contiguous axis of a plane). | see main doc |
| 1 | 0x04 | 31:19 | `in_image_y_size` | Input image Y size (rows per plane). | see main doc |
| 2 | 0x08 | 2:0 | `in_image_x_offset` | Input start offset in X, bits 2:0 of a two's-complement value (bit 3 in word 4, bit 4 on 5-bit cores in word 18 bit 29: galcore's generator writes bit 4 of an offset there with the same expression it uses for bit 3 in word 4). Negative = implicit padding. | 0, -1 or -2 |
| 2 | 0x08 | 5:3 | `in_image_y_offset` | Input start offset in Y, bits 2:0 (bit 3 in word 4, bit 4 in word 18 bit 30, galcore generator as for X). | 0, -1 or -2 |
| 2 | 0x08 | 6 | `unused0` | Unused / unknown. | 0 |
| 2 | 0x08 | 7 | `brick_mode` | Brick mode enable. | 0 |
| 2 | 0x08 | 23:8 | `brick_distance` | Brick distance. | 0 |
| 2 | 0x08 | 24 | `relu` | Apply ReLU (clamp below the output zero point) to the result. | fused ReLU |
| 2 | 0x08 | 25 | `unused1` | Unused / unknown. | 0 |
| 2 | 0x08 | 26 | `post_multiplier` | Requantisation multiplier, bit 0. Continued in word 15 (bits 6:1), word 17 (bits 14:7) and, on NN v8, word 22 (bits 22:15). | see main doc |
| 2 | 0x08 | 31:27 | `post_shift` | Requantisation right shift, bits 4:0 (bits 6:5 in word 15). | see main doc |
| 3 | 0x0C | 2:0 | `unused2` | Unused / unknown. | 0 |
| 3 | 0x0C | 3 | `no_flush` | Do not flush after this layer. galcore's stored v8 job writes 0. | 1 on NN v8, 0 otherwise |
| 3 | 0x0C | 5:4 | `unused3` | Unused / unknown. | 0 |
| 3 | 0x0C | 18:6 | `out_image_x_size` | Output X size before pooling (Mesa doubles X and Y when first-pixel pooling is on). | see main doc |
| 3 | 0x0C | 31:19 | `out_image_y_size` | Output Y size before pooling. | see main doc |
| 4 | 0x10 | 13:0 | `out_image_z_size` | Output channels (Z size). | OC |
| 4 | 0x10 | 15:14 | `rounding_mode` | Rounding mode of the requantisation. Mesa and galcore both write 1; other values are not described by any source. | 1 |
| 4 | 0x10 | 16 | `in_image_x_offset_bit_3` | Bit 3 of `in_image_x_offset`. |  |
| 4 | 0x10 | 17 | `in_image_y_offset_bit_3` | Bit 3 of `in_image_y_offset`. |  |
| 4 | 0x10 | 24:18 | `out_image_tile_x_size` | Output tile width in elements (from the tiling algorithm). | computed |
| 4 | 0x10 | 31:25 | `out_image_tile_y_size` | Output tile height in rows. | computed |
| 5 | 0x14 | 25:0 | `kernel_address` | Coefficient buffer GPU address bits 31:6 (buffer must be 64-byte aligned). | coef VA >> 6 |
| 5 | 0x14 | 31:26 | `kernel_z_size2` | Kernel depth bits 19:14. | 0 |
| 6 | 0x18 | 31:0 | `in_image_address` | Input image GPU virtual address (byte address, no alignment shift). | input VA |
| 7 | 0x1C | 31:0 | `out_image_address` | Output image GPU virtual address. | output VA |
| 8 | 0x20 | 1:0 | `image_caching_mode` | VIP SRAM caching of the input image: 0 none, 1 full, 2 partial. | computed |
| 8 | 0x20 | 3:2 | `kernel_caching_mode` | VIP SRAM caching of the coefficients: 0 none, 1 full, 2 partial. | computed |
| 8 | 0x20 | 5:4 | `partial_cache_data_unit` | Unit of the partial-cache pattern. | 0 |
| 8 | 0x20 | 11:6 | `kernel_pattern_msb` | Partial kernel cache pattern: index of the highest pattern bit used. | computed |
| 8 | 0x20 | 15:12 | `kernel_y_size` | Kernel size along the second kernel axis (Mesa `weight_height`). | kernel size |
| 8 | 0x20 | 31:16 | `out_image_y_stride` | Output Y stride (rows per plane; plane pitch = X stride x Y stride, inferred). | = out Y size |
| 9 | 0x24 | 31:0 | `kernel_pattern_low` | Partial kernel cache pattern bits 31:0. | computed |
| 10 | 0x28 | 31:0 | `kernel_pattern_high` | Partial kernel cache pattern bits 63:32. | computed |
| 11 | 0x2C | 31:0 | `kernel_cache_start_address` | Start of the coefficient cache in VIP SRAM (byte offset). | 0x800 |
| 12 | 0x30 | 31:0 | `kernel_cache_end_address` | End (exclusive) of the coefficient cache in VIP SRAM. | computed |
| 13 | 0x34 | 31:0 | `image_cache_start_address` | Start of the image cache in VIP SRAM. | computed |
| 14 | 0x38 | 31:0 | `image_cache_end_address` | End (exclusive) of the image cache in VIP SRAM. | computed |
| 15 | 0x3C | 1:0 | `in_image_border_mode` | Border mode for samples outside the input: 0 constant (inferred). | 0 |
| 15 | 0x3C | 17:2 | `in_image_border_const` | Constant used for out-of-image samples. | input zero point |
| 15 | 0x3C | 18 | `unused4` | Unused / unknown. | 0 |
| 15 | 0x3C | 19 | `kernel_data_type_bit_2` | Bit 2 of `kernel_data_type`. | 0 |
| 15 | 0x3C | 20 | `in_image_data_type_bit_2` | Bit 2 of `in_image_data_type`. | 0 |
| 15 | 0x3C | 21 | `out_image_data_type_bit_2` | Bit 2 of `out_image_data_type`. | 0 |
| 15 | 0x3C | 27:22 | `post_multiplier_1_to_6` | Requantisation multiplier bits 6:1. |  |
| 15 | 0x3C | 29:28 | `post_shift_bit_5_6` | Requantisation shift bits 6:5. |  |
| 15 | 0x3C | 31:30 | `unused5` | Unused / unknown. | 0 |
| 16 | 0x40 | 15:0 | `in_image_x_stride` | Input X stride (row pitch in elements). | = in X size |
| 16 | 0x40 | 31:16 | `in_image_y_stride` | Input Y stride (rows per plane). | = in Y size |
| 17 | 0x44 | 15:0 | `out_image_x_stride` | Output X stride (row pitch). | = out X size |
| 17 | 0x44 | 23:16 | `unused6` | Unused / unknown. | 0 |
| 17 | 0x44 | 31:24 | `post_multiplier_7_to_14` | Requantisation multiplier bits 14:7. |  |
| 18 | 0x48 | 25:0 | `out_image_circular_buf_size` | Output circular buffer size >> 6. 0 = no circular buffer. | 0 |
| 18 | 0x48 | 26 | `per_channel_post_mul` | Per-channel requantisation enable. | 0 |
| 18 | 0x48 | 27 | `unused7_0` | Unused / unknown. | 0 |
| 18 | 0x48 | 28 | `unused7_1` | Unknown. galcore's stored i.MX 8M Plus job writes 1; its generator does not touch it. | 0 |
| 18 | 0x48 | 29 | `unused7_2` | Bit 4 of `in_image_x_offset` (galcore). Mesa sets it on NN v8 whenever it sets the offset bit 3 fields, i.e. for offsets -1 and -2 on cores with 5-bit offsets. | 0/1 |
| 18 | 0x48 | 30 | `unused7_3` (low bit) | Bit 4 of `in_image_y_offset` (galcore). Mesa writes it together with `unused7_2`. | 0/1 |
| 18 | 0x48 | 31 | `unused7_3` (high bit) | Bit 3 of `kernel_data_type` (galcore). | 0 |
| 19 | 0x4C | 25:0 | `out_image_circular_buf_end_addr_plus_1` | Output circular buffer end address + 1, >> 6. | 0x3FFFFFF |
| 19 | 0x4C | 30:26 | `unused8` (low bits) | Unused / unknown. | 0 |
| 19 | 0x4C | 31 | `unused8` (high bit) | Bit 3 of `in_image_data_type` (galcore). | 0 |
| 20 | 0x50 | 25:0 | `in_image_circular_buf_size` | Input circular buffer size >> 6. | 0 |
| 20 | 0x50 | 26 | `unused9` (low bit) | Bit 3 of `out_image_data_type` (galcore). | 0 |
| 20 | 0x50 | 31:27 | `unused9` (high bits) | Unused / unknown. | 0 |
| 21 | 0x54 | 25:0 | `in_image_circular_buf_end_addr_plus_1` | Input circular buffer end address + 1, >> 6. | 0x3FFFFFF |
| 21 | 0x54 | 31:26 | `unused10` | Unused / unknown. | 0 |
| 22 | 0x58 | 7:0 | `coef_zero_point` | Coefficient (weight) zero point. | weight zero point |
| 22 | 0x58 | 15:8 | `out_zero_point` | Output zero point added after requantisation. | output zero point |
| 22 | 0x58 | 16 | `kernel_direct_stream_from_VIP_sram` | Stream the coefficients directly from VIP SRAM. | 0 |
| 22 | 0x58 | 17 | `depthwise` | Depthwise convolution (NN v8 only). | 1 for depthwise on v8 |
| 22 | 0x58 | 25:18 | `post_multiplier_15_to_22` | Requantisation multiplier bits 22:15 (NN v8). |  |
| 22 | 0x58 | 31:26 | `unused11` | Unused / unknown. | 0 |
| 23 | 0x5C | 31:0 | `unused12` | Unused / unknown. | 0 |
| 24 | 0x60 | 3:0 | `unused13` | Unknown. galcore's generator names a 4-bit field here and writes 0. | 0 |
| 24 | 0x60 | 31:4 | `unused14` | Unknown. galcore's generator writes an address-shaped value (value >> 4) here, 0 in all its jobs. | 0 |
| 25 | 0x64 | 3:0 | `unused15` | As word 24 bits 3:0 (galcore). | 0 |
| 25 | 0x64 | 31:4 | `unused16` | As word 24 bits 31:4 (galcore). | 0 |
| 26 | 0x68 | 31:0 | `further1` | Unknown. | 0 |
| 27 | 0x6C | 31:0 | `further2` | Unknown. | 0 |
| 28 | 0x70 | 31:0 | `further3` | Unknown; 26 one-bits. | 0x03FFFFFF |
| 29 | 0x74 | 31:0 | `further4` | Unknown; the value is IEEE-754 +infinity. galcore's stored v8 job writes 0 here and in words 28 and 30 and runs correctly on the i.MX 8M Plus, so these three words have no effect on 8-bit jobs; their role for float data is not described. | 0x7F800000 |
| 30 | 0x78 | 31:0 | `further5` | Unknown; the value is IEEE-754 -infinity (see word 29). | 0xFF800000 |
| 31 | 0x7C | 31:0 | `further6` | Unknown. | 0 |
| 32 | 0x80 | 31:0 | `further7` | Outside the 128-byte descriptor fetched on v7/v8 (galcore); on 192-byte cores, unknown. | 0 |
| 33 | 0x84 | 31:0 | `further8` | As word 32. | 0 |

## 2. TP descriptor (31 words, 124 bytes, as Mesa writes it)

One descriptor per TP job; an operation split across TP cores has one descriptor per core, each in its own buffer. The
hardware descriptor is 128 bytes (galcore `TP_INSTRUCTION_LEN`; word 31 is 0 in every galcore descriptor) and must be
64-byte aligned: `PS_TP_INST_ADDR` holds address bits 31:6 and uses bit 0 as the "more cores follow" flag (galcore places
the descriptors of one operation 128 bytes apart in one buffer). galcore's fully-connected TP job (main document 11.11)
uses `in_tile_sequence` = 3, `alu_horz_proc_count` = output units - 1, `out_loop_4_count` = output units,
`out_loop_4_inc` = 1 and `alu_load_pwl_lut_address` as the weight address with `alu_load_pwl_lut_global_mem` = 1.
Mesa's default values (written before the per-operation values) are given in the last column where they apply.

| Word | Byte | Bits | Field | Meaning | Mesa value |
|---|---|---|---|---|---|
| 0 | 0x00 | 15:0 | `in_image_x_size` | Input image X size. |  |
| 0 | 0x00 | 31:16 | `unused0` | Unused / unknown. | 0 |
| 1 | 0x04 | 15:0 | `in_image_y_size` | Input image Y size. |  |
| 1 | 0x04 | 31:16 | `in_image_z_size` | Input image Z size (planes). |  |
| 2 | 0x08 | 15:0 | `in_image_stride` | Input row pitch (elements). |  |
| 2 | 0x08 | 31:16 | `unused1` | Unused / unknown. | 0 |
| 3 | 0x0C | 31:0 | `in_image_slice` | Input plane pitch (elements). |  |
| 4 | 0x10 | 15:0 | `in_window_x_start` | First X read, signed 16-bit; negative = padding before. | 0 |
| 4 | 0x10 | 31:16 | `in_window_y_start` | First Y read, signed 16-bit. | 0 |
| 5 | 0x14 | 15:0 | `in_window_x_end` | Last X read (inclusive); beyond the image = padding after. |  |
| 5 | 0x14 | 31:16 | `in_window_y_end` | Last Y read (inclusive). |  |
| 6 | 0x18 | 1:0 | `in_tile_sequence` | Input tile walk order. | 0 |
| 6 | 0x18 | 2 | `in_tile_global_mem` | Input tile list is in memory (not SRAM). | 0 |
| 6 | 0x18 | 3 | `in_image_global_mem` | Input image is in memory (not SRAM). | 1 |
| 6 | 0x18 | 4 | `alu_i2f_enable` | Convert the integer input to the internal float format. | 1 |
| 6 | 0x18 | 5 | `alu_square_enable` | Square the value. | 0 |
| 6 | 0x18 | 8:6 | `alu_horz_processing` | Horizontal processing (pooling-style) mode. | 0 |
| 6 | 0x18 | 14:9 | `alu_horz_proc_count` | Horizontal processing count. | 0 |
| 6 | 0x18 | 15 | `alu_horz_proc_stride` | Horizontal processing stride. | 0 |
| 6 | 0x18 | 17:16 | `alu_vert_processing` | Vertical processing mode. | 0 |
| 6 | 0x18 | 18 | `unused2` | Unused / unknown. | 0 |
| 6 | 0x18 | 24:19 | `alu_vert_proc_count` | Vertical processing count. | 0 |
| 6 | 0x18 | 25 | `alu_vert_proc_stride` | Vertical processing stride. | 0 |
| 6 | 0x18 | 26 | `alu_nms_enable` | Non-maximum suppression. | 0 |
| 6 | 0x18 | 27 | `alu_pwl_enable` | Apply the piecewise-linear lookup table. | 0 / 1 for PWL ops |
| 6 | 0x18 | 28 | `alu_mult_enable` | Multiply stage enable. | 0 |
| 6 | 0x18 | 29 | `alu_f2i_enable` | Convert back to integer on output. | 1 |
| 6 | 0x18 | 30 | `alu_load_pwl_lut` | Load the PWL table before running. | 0 / 1 for PWL ops |
| 6 | 0x18 | 31 | `alu_load_pwl_lut_global_mem` | The PWL table is in memory. | 0 / 1 for PWL ops |
| 7 | 0x1C | 31:0 | `in_tile_list_address` | Address of an input tile list. | 0 |
| 8 | 0x20 | 15:0 | `in_tile_x_size` | Input tile width. | 1 default |
| 8 | 0x20 | 31:16 | `in_tile_y_size` | Input tile height. |  |
| 9 | 0x24 | 15:0 | `in_tile_x_inc` | Step between input tiles in X. | 1 default |
| 9 | 0x24 | 31:16 | `in_tile_y_inc` | Step between input tiles in Y. |  |
| 10 | 0x28 | 31:0 | `in_image_base_address` | Input GPU virtual address. | input VA |
| 11 | 0x2C | 31:0 | `alu_load_pwl_lut_address` | GPU virtual address of the PWL table. | LUT VA or 0 |
| 12 | 0x30 | 0 | `out_tile_skip_at_border` | Skip output tiles at the border. | 0 |
| 12 | 0x30 | 1 | `out_image_global_mem` | Output is in memory (not SRAM). | 1 |
| 12 | 0x30 | 2 | `out_loop_1_reset` | Reset output loop 1 position (from the name; no source describes it, and galcore writes 0). |  |
| 12 | 0x30 | 3 | `out_loop_2_reset` | Reset output loop 2 position. |  |
| 12 | 0x30 | 4 | `out_loop_3_reset` | Reset output loop 3 position. |  |
| 12 | 0x30 | 5 | `out_brick_mode` | Output brick mode. | 0 |
| 12 | 0x30 | 6 | `alu_z_filter_mode` | Z filter mode. | 0 |
| 12 | 0x30 | 7 | `unused3` | Unused / unknown. | 0 |
| 12 | 0x30 | 9:8 | `in_window_z_start_overfetch` | Planes of padding before the first input plane (multi-core pad split). | 0 |
| 12 | 0x30 | 10 | `unused4` | Unused / unknown. | 0 |
| 12 | 0x30 | 12:11 | `in_window_z_end_overfetch` | Planes of padding after the last input plane. | 0 |
| 12 | 0x30 | 13 | `unused5` | Unused / unknown. | 0 |
| 12 | 0x30 | 17:14 | `alu_square_preshift` | Shift before squaring. | 0 |
| 12 | 0x30 | 20:18 | `in_image_data_type` | Input data type (3 bits). Mesa writes 0 (8-bit). | 0 |
| 12 | 0x30 | 23:21 | `out_image_data_type` | Output data type (3 bits). | 0 |
| 12 | 0x30 | 27:24 | `unused6` | Unused / unknown. | 0 |
| 12 | 0x30 | 28 | `alu_pwl_sign_support` | The PWL table covers negative inputs (second half of the table). | 0 / 1 for PWL ops |
| 12 | 0x30 | 29 | `alu_relu_enable` | ReLU in the ALU. | 0 |
| 12 | 0x30 | 30 | `no_flush` | Do not flush after this job: set on every TP job of a split operation except the last. |  |
| 12 | 0x30 | 31 | `last` | Last descriptor (end marker). | 1 |
| 13 | 0x34 | 31:0 | `out_image_base_address` | Output GPU virtual address. | output VA |
| 14 | 0x38 | 31:0 | `out_loop_0_inc` | Output loop 0 address increment (elements). | 1 default |
| 15 | 0x3C | 31:0 | `out_loop_1_inc` | Output loop 1 increment. |  |
| 16 | 0x40 | 15:0 | `out_loop_0_count` | Output loop 0 iteration count. |  |
| 16 | 0x40 | 31:16 | `out_loop_1_count` | Output loop 1 count. |  |
| 17 | 0x44 | 31:0 | `out_loop_2_inc` | Output loop 2 increment. |  |
| 18 | 0x48 | 31:0 | `out_loop_3_inc` | Output loop 3 increment. | 0 default |
| 19 | 0x4C | 15:0 | `out_loop_2_count` | Output loop 2 count. |  |
| 19 | 0x4C | 31:16 | `out_loop_3_count` | Output loop 3 count. | 1 default |
| 20 | 0x50 | 31:0 | `out_loop_4_inc` | Output loop 4 increment. | 0 default |
| 21 | 0x54 | 31:0 | `out_loop_5_inc` | Output loop 5 increment. | 0 |
| 22 | 0x58 | 15:0 | `out_loop_4_count` | Output loop 4 count. | 1 default |
| 22 | 0x58 | 31:16 | `out_loop_5_count` | Output loop 5 count. | 1 |
| 23 | 0x5C | 31:0 | `out_loop_6_inc` | Output loop 6 increment (no count field). | 0 default |
| 24 | 0x60 | 0 | `alu_filter_pwl_swap` | Swap filter and PWL stages. | 0 |
| 24 | 0x60 | 2:1 | `flat_rounding_mode` | Rounding mode of float stages. | 1 |
| 24 | 0x60 | 4:3 | `integer_rounding_mode` | Rounding mode of the integer conversion. | 1 |
| 24 | 0x60 | 9:5 | `alu_input_preshift` | Shift applied to the input. | 0 |
| 24 | 0x60 | 14:10 | `alu_output_postshift` | Output post-shift bits 4:0 (bits 6:5 at bits 27:26). | see main doc |
| 24 | 0x60 | 18:15 | `alu_reorder_bits_used` | Reorder bits. | 0 |
| 24 | 0x60 | 19 | `alu_reorder_loop_2_mode` | Reorder loop 2 mode. | 0 |
| 24 | 0x60 | 23:20 | `unused7` | Unused / unknown. | 0 |
| 24 | 0x60 | 25:24 | `in_image_border_mode` | Border mode for padding samples. Mesa writes 0 (constant). | 0 |
| 24 | 0x60 | 27:26 | `alu_output_postshift_5_6` | Output post-shift bits 6:5. |  |
| 24 | 0x60 | 31:28 | `unused8` | Unused / unknown. | 0 |
| 25 | 0x64 | 31:0 | `in_image_circular_buf_size` | Input circular buffer size >> 6 (32-bit field). | 0 |
| 26 | 0x68 | 31:0 | `in_image_circular_buf_end_address_plus_1` | Input circular buffer end + 1, >> 6. | 0x03FFFFFF |
| 27 | 0x6C | 31:0 | `out_image_circular_buf_size` | Output circular buffer size >> 6. | 0 |
| 28 | 0x70 | 31:0 | `out_image_circular_buf_end_address_plus_1` | Output circular buffer end + 1, >> 6. | 0x03FFFFFF |
| 29 | 0x74 | 15:0 | `in_image_border_const` | Constant for padding samples. Mesa leaves 0 and relies on the zero points (see main doc). | 0 |
| 29 | 0x74 | 23:16 | `coef_zp` | Coefficient zero point. | 0 |
| 29 | 0x74 | 31:24 | `in_zp` | Input zero point. | input zero point |
| 30 | 0x78 | 7:0 | `out_zp` | Output zero point. | output zero point |
| 30 | 0x78 | 22:8 | `alu_output_post_multiplier` | Output multiplier, 15 bits (mantissa bits 22:8 of the float scale). | see main doc |
| 30 | 0x78 | 31:23 | `unused9` | Unused / unknown. | 0 |

## 3. NN v8 coefficient buffer header (64 bytes)

| Byte | Bits | Field | Meaning | Mesa value |
|---|---|---|---|---|
| 0x00 | 0 | `precode` | Pre-coding enable. | 0 |
| 0x00 | 1 | `bit16` | 16-bit coefficients. | 0 |
| 0x00 | 2 | `fp16` | FP16 coefficients. | 0 |
| 0x00 | 3 | `reserved1` | Reserved. | 0 |
| 0x00 | 7:4 | `version` | Format version. | 1 |
| 0x01 | 7:0 | `run_length_size` | Number of run-length table entries used (zero-run mode). | 0 |
| 0x02-0x13 | - | `run_length_table[18]` | Zero-run length table (18 bytes). | 0 |
| 0x14-0x17 | 31:0 | `symbol_map` | Eight 4-bit entries: bits 4i+3:4i give the bit length coded by symbol i (see main doc). | computed |
| 0x18-0x19 | 15:0 | `avg_bias` | Value subtracted from every coded byte before coding. | 0 |
| 0x1A-0x1B | 15:0 | `reserved2` | Reserved. | 0 |
| 0x1C + 4c | 31:0 | `stream_size[c]` | Length in bits of core c's coefficient stream, before its padding to 512 bits. | computed |

The header occupies 64 bytes; the streams start at byte 0x40. With `stream_size` at byte 0x1C, at most 9 cores fit in
the header; Mesa does not handle more, and its writes for a 10th or later core land in the first stream. Chips C16, C18 and
C20 of [VipNpu.Chips.md](VipNpu.Chips.md) have 12 NN cores (see Open gaps in [VipNpu.md](VipNpu.md)).

Vendor values (galcore): every vendor v8 buffer sets `run_length_size` = 4 and a non-zero run-length table, and its
symbol map holds a bit length of 8 for one symbol; for example the stored i.MX 8M Plus job has header word 0 = 0x01030410
(version 1, `run_length_size` 4, table 3, 1, 0, 1), `symbol_map` = 0x26540781 and `stream_size[0]` = 0x35. `bit16` is set
for 16-bit, FP16 and BF16 data and `fp16` for FP16 only. The full per-type tables are in
[VipNpu.VendorReference.md](VipNpu.VendorReference.md) section 7.2; how the decoder uses the run-length table is unknown.
