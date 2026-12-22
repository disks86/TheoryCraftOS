# Mali Utgard shader instruction encodings

Generated from `mesa/src/gallium/drivers/lima/ir/gp/codegen.h` and `ir/pp/codegen.h` (Mesa 27.0.0-devel). Companion to
[MaliUtgard.md](MaliUtgard.md), section 11, which explains the execution model, timing rules and how the fields are used.

Bit numbering: fields are packed from bit 0 (least significant bit of the first little-endian 32-bit word) upward,
in the order listed, with no padding. A field that crosses a 32-bit boundary continues in the next word.
Names marked unknown are not understood; write the value the main document gives, otherwise 0.

## GP (vertex shader) instruction: 128 bits

#### `gpir_codegen_instr`

Total: 128 bits. One instruction = four 32-bit words; a program is an array of these.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-4 | 5 | mul0_src0 | src |  |
| 5-9 | 5 | mul0_src1 | src |  |
| 10-14 | 5 | mul1_src0 | src |  |
| 15-19 | 5 | mul1_src1 | src |  |
| 20 | 1 | mul0_neg | bool |  |
| 21 | 1 | mul1_neg | bool |  |
| 22-26 | 5 | acc0_src0 | src |  |
| 27-31 | 5 | acc0_src1 | src |  |
| 32-36 | 5 | acc1_src0 | src |  |
| 37-41 | 5 | acc1_src1 | src |  |
| 42 | 1 | acc0_src0_neg | bool |  |
| 43 | 1 | acc0_src1_neg | bool |  |
| 44 | 1 | acc1_src0_neg | bool |  |
| 45 | 1 | acc1_src1_neg | bool |  |
| 46-54 | 9 | load_addr | unsigned |  |
| 55-57 | 3 | load_offset | load_off |  |
| 58-61 | 4 | register0_addr | unsigned |  |
| 62 | 1 | register0_attribute | bool |  |
| 63-66 | 4 | register1_addr | unsigned |  |
| 67 | 1 | store0_temporary | bool |  |
| 68 | 1 | store1_temporary | bool |  |
| 69 | 1 | branch | bool |  |
| 70 | 1 | branch_target_lo | bool | inverted bit 8 of the 9-bit branch target (1 = target below 256) |
| 71-73 | 3 | store0_src_x | store_src |  |
| 74-76 | 3 | store0_src_y | store_src |  |
| 77-79 | 3 | store1_src_z | store_src |  |
| 80-82 | 3 | store1_src_w | store_src |  |
| 83-85 | 3 | acc_op | acc_op |  |
| 86-89 | 4 | complex_op | complex_op |  |
| 90-93 | 4 | store0_addr | unsigned |  |
| 94 | 1 | store0_varying | bool |  |
| 95-98 | 4 | store1_addr | unsigned |  |
| 99 | 1 | store1_varying | bool |  |
| 100-102 | 3 | mul_op | mul_op |  |
| 103-105 | 3 | pass_op | pass_op |  |
| 106-110 | 5 | complex_src | src |  |
| 111-115 | 5 | pass_src | src |  |
| 116-119 | 4 | unknown_1 | unsigned | Mesa writes 12 with a temporary store, 13 with a branch |
| 120-127 | 8 | branch_target | unsigned |  |

### GP enumerations

#### `src`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | src_attrib_x |  |
| 1 (0x01) | src_attrib_y |  |
| 2 (0x02) | src_attrib_z |  |
| 3 (0x03) | src_attrib_w |  |
| 4 (0x04) | src_register_x |  |
| 5 (0x05) | src_register_y |  |
| 6 (0x06) | src_register_z |  |
| 7 (0x07) | src_register_w |  |
| 8 (0x08) | src_unknown_0 |  |
| 9 (0x09) | src_unknown_1 |  |
| 10 (0x0a) | src_unknown_2 |  |
| 11 (0x0b) | src_unknown_3 |  |
| 12 (0x0c) | src_load_x |  |
| 13 (0x0d) | src_load_y |  |
| 14 (0x0e) | src_load_z |  |
| 15 (0x0f) | src_load_w |  |
| 16 (0x10) | src_p1_acc_0 |  |
| 17 (0x11) | src_p1_acc_1 |  |
| 18 (0x12) | src_p1_mul_0 |  |
| 19 (0x13) | src_p1_mul_1 |  |
| 20 (0x14) | src_p1_pass |  |
| 21 (0x15) | src_unused |  |
| 22 (0x16) | src_ident |  |
| 22 (0x16) | src_p1_complex |  |
| 23 (0x17) | src_p2_pass |  |
| 24 (0x18) | src_p2_acc_0 |  |
| 25 (0x19) | src_p2_acc_1 |  |
| 26 (0x1a) | src_p2_mul_0 |  |
| 27 (0x1b) | src_p2_mul_1 |  |
| 28 (0x1c) | src_p1_attrib_x |  |
| 29 (0x1d) | src_p1_attrib_y |  |
| 30 (0x1e) | src_p1_attrib_z |  |
| 31 (0x1f) | src_p1_attrib_w |  |

#### `load_off`

| Value | Name | Note |
|-------|------|------|
| 1 (0x01) | load_off_ld_addr_0 |  |
| 2 (0x02) | load_off_ld_addr_1 |  |
| 3 (0x03) | load_off_ld_addr_2 |  |
| 7 (0x07) | load_off_none |  |

#### `store_src`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | store_src_acc_0 |  |
| 1 (0x01) | store_src_acc_1 |  |
| 2 (0x02) | store_src_mul_0 |  |
| 3 (0x03) | store_src_mul_1 |  |
| 4 (0x04) | store_src_pass |  |
| 5 (0x05) | store_src_unknown |  |
| 6 (0x06) | store_src_complex |  |
| 7 (0x07) | store_src_none |  |

#### `acc_op`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | acc_op_add |  |
| 1 (0x01) | acc_op_floor |  |
| 2 (0x02) | acc_op_sign |  |
| 4 (0x04) | acc_op_ge |  |
| 5 (0x05) | acc_op_lt |  |
| 6 (0x06) | acc_op_min |  |
| 7 (0x07) | acc_op_max |  |

#### `complex_op`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | complex_op_nop |  |
| 2 (0x02) | complex_op_exp2 |  |
| 3 (0x03) | complex_op_log2 |  |
| 4 (0x04) | complex_op_rsqrt |  |
| 5 (0x05) | complex_op_rcp |  |
| 9 (0x09) | complex_op_pass |  |
| 12 (0x0c) | complex_op_temp_store_addr |  |
| 13 (0x0d) | complex_op_temp_load_addr_0 |  |
| 14 (0x0e) | complex_op_temp_load_addr_1 |  |
| 15 (0x0f) | complex_op_temp_load_addr_2 |  |

#### `mul_op`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | mul_op_mul |  |
| 1 (0x01) | mul_op_complex1 |  |
| 3 (0x03) | mul_op_complex2 |  |
| 4 (0x04) | mul_op_select |  |

#### `pass_op`

| Value | Name | Note |
|-------|------|------|
| 2 (0x02) | pass_op_pass |  |
| 4 (0x04) | pass_op_preexp2 |  |
| 5 (0x05) | pass_op_postlog2 |  |
| 6 (0x06) | pass_op_clamp |  |

## PP (fragment shader) instruction fields

A PP instruction is a 32-bit control word followed by the fields whose bit is set in `fields`, packed back to back
in field-number order, then up to two 64-bit vector constants; the total is rounded up to whole 32-bit words.

### Field order and encoded sizes

| Field bit in `fields` | Field | Encoded size (bits) |
|-----------------------|-------|---------------------|
| 0 | varying | 34 |
| 1 | sampler | 62 |
| 2 | uniform | 41 |
| 3 | vec4_mul | 43 |
| 4 | float_mul | 30 |
| 5 | vec4_acc | 44 |
| 6 | float_acc | 31 |
| 7 | combine | 30 |
| 8 | temp_write | 41 |
| 9 | branch | 73 |
| 10 | vec4_const_0 | 64 |
| 11 | vec4_const_1 | 64 |

### PP field layouts

#### `ppir_codegen_ctrl`

Total: 32 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-4 | 5 | count | unsigned |  |
| 5 | 1 | stop | bool |  |
| 6 | 1 | sync | bool |  |
| 7-18 | 12 | fields | unsigned |  |
| 19-24 | 6 | next_count | unsigned |  |
| 25 | 1 | prefetch | bool |  |
| 26-31 | 6 | unknown | unsigned |  |

#### `ppir_codegen_field_varying` (`imm` form)

Total: 34 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-1 | 2 | perspective | unsigned |  |
| 2-3 | 2 | source_type | unsigned |  |
| 4 | 1 | unknown_0 | unsigned | Mesa writes binary 0 |
| 5-6 | 2 | alignment | unsigned |  |
| 7-9 | 3 | unknown_1 | unsigned | Mesa writes binary 000 |
| 10-13 | 4 | offset_vector | unsigned |  |
| 14-15 | 2 | unknown_2 | unsigned | Mesa writes binary 00 |
| 16-17 | 2 | offset_scalar | unsigned |  |
| 18-23 | 6 | index | unsigned |  |
| 24-27 | 4 | dest | vec4_reg |  |
| 28-31 | 4 | mask | unsigned |  |
| 32-33 | 2 | unknown_3 | unsigned | Mesa writes binary 00 |

#### `ppir_codegen_field_varying` (`reg` form)

Total: 34 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-1 | 2 | perspective | unsigned |  |
| 2-3 | 2 | source_type | unsigned | Mesa writes binary 01 |
| 4-5 | 2 | unknown_0 | unsigned | Mesa writes binary 00 |
| 6 | 1 | normalize | bool |  |
| 7-9 | 3 | unknown_1 | unsigned |  |
| 10-13 | 4 | source | vec4_reg |  |
| 14 | 1 | negate | bool |  |
| 15 | 1 | absolute | bool |  |
| 16-23 | 8 | swizzle | unsigned |  |
| 24-27 | 4 | dest | vec4_reg |  |
| 28-31 | 4 | mask | unsigned |  |
| 32-33 | 2 | unknown_2 | unsigned | Mesa writes binary 00 |

#### `ppir_codegen_field_sampler`

Total: 62 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-5 | 6 | lod_bias | unsigned |  |
| 6-11 | 6 | index_offset | unsigned |  |
| 12-16 | 5 | unknown_0 | unsigned | Mesa writes binary 00000 |
| 17 | 1 | explicit_lod | bool |  |
| 18 | 1 | lod_bias_en | bool |  |
| 19-23 | 5 | unknown_1 | unsigned | Mesa writes binary 00000 |
| 24-28 | 5 | type | sampler_type |  |
| 29 | 1 | offset_en | bool |  |
| 30-41 | 12 | index | unsigned |  |
| 42-61 | 20 | unknown_2 | unsigned | Mesa writes binary 00111001000000000001; bit 42 = reset texture summation (must be 1), bit 43 = ignore texture unit output (must be 0), GX525 erratum 650468 |

#### `ppir_codegen_field_uniform`

Total: 41 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-1 | 2 | source | uniform_src |  |
| 2-9 | 8 | unknown_0 | unsigned | Mesa writes binary 00000000 |
| 10-11 | 2 | alignment | unsigned | 0 scalar, 1 vec2, 2 vec4 |
| 12-17 | 6 | unknown_1 | unsigned | Mesa writes binary 000000 |
| 18-23 | 6 | offset_reg | unsigned |  |
| 24 | 1 | offset_en | bool |  |
| 25-40 | 16 | index | unsigned |  |

#### `ppir_codegen_field_vec4_mul`

Total: 43 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-3 | 4 | arg0_source | vec4_reg |  |
| 4-11 | 8 | arg0_swizzle | unsigned |  |
| 12 | 1 | arg0_absolute | bool |  |
| 13 | 1 | arg0_negate | bool |  |
| 14-17 | 4 | arg1_source | vec4_reg |  |
| 18-25 | 8 | arg1_swizzle | unsigned |  |
| 26 | 1 | arg1_absolute | bool |  |
| 27 | 1 | arg1_negate | bool |  |
| 28-31 | 4 | dest | unsigned |  |
| 32-35 | 4 | mask | unsigned |  |
| 36-37 | 2 | dest_modifier | outmod |  |
| 38-42 | 5 | op | vec4_mul_op |  |

#### `ppir_codegen_field_vec4_acc`

Total: 44 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-3 | 4 | arg0_source | vec4_reg |  |
| 4-11 | 8 | arg0_swizzle | unsigned |  |
| 12 | 1 | arg0_absolute | bool |  |
| 13 | 1 | arg0_negate | bool |  |
| 14-17 | 4 | arg1_source | vec4_reg |  |
| 18-25 | 8 | arg1_swizzle | unsigned |  |
| 26 | 1 | arg1_absolute | bool |  |
| 27 | 1 | arg1_negate | bool |  |
| 28-31 | 4 | dest | unsigned |  |
| 32-35 | 4 | mask | unsigned |  |
| 36-37 | 2 | dest_modifier | outmod |  |
| 38-42 | 5 | op | vec4_acc_op |  |
| 43 | 1 | mul_in | bool | 1 = arg0 is the vec4 multiplier result of this instruction |

#### `ppir_codegen_field_float_mul`

Total: 30 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-5 | 6 | arg0_source | unsigned |  |
| 6 | 1 | arg0_absolute | bool |  |
| 7 | 1 | arg0_negate | bool |  |
| 8-13 | 6 | arg1_source | unsigned |  |
| 14 | 1 | arg1_absolute | bool |  |
| 15 | 1 | arg1_negate | bool |  |
| 16-21 | 6 | dest | unsigned |  |
| 22 | 1 | output_en | bool | 0 when the result only feeds the scalar adder of this instruction |
| 23-24 | 2 | dest_modifier | outmod |  |
| 25-29 | 5 | op | float_mul_op |  |

#### `ppir_codegen_field_float_acc`

Total: 31 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-5 | 6 | arg0_source | unsigned |  |
| 6 | 1 | arg0_absolute | bool |  |
| 7 | 1 | arg0_negate | bool |  |
| 8-13 | 6 | arg1_source | unsigned |  |
| 14 | 1 | arg1_absolute | bool |  |
| 15 | 1 | arg1_negate | bool |  |
| 16-21 | 6 | dest | unsigned |  |
| 22 | 1 | output_en | bool | Mesa always sets 1 |
| 23-24 | 2 | dest_modifier | outmod |  |
| 25-29 | 5 | op | float_acc_op |  |
| 30 | 1 | mul_in | bool | 1 = take an operand from the scalar multiplier result of this instruction |

#### `ppir_codegen_field_temp_write` (`temp_write` form)

Total: 41 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-1 | 2 | dest | unsigned | Mesa writes binary 11 |
| 2-3 | 2 | unknown_0 | unsigned | Mesa writes binary 00 |
| 4-9 | 6 | source | unsigned |  |
| 10-11 | 2 | alignment | unsigned | 0 scalar, 1 vec2, 2 vec4 |
| 12-17 | 6 | unknown_1 | unsigned | Mesa writes binary 000000 |
| 18-23 | 6 | offset_reg | unsigned |  |
| 24 | 1 | offset_en | bool |  |
| 25-40 | 16 | index | unsigned |  |

#### `ppir_codegen_field_temp_write` (`fb_read` form)

Total: 41 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0 | 1 | source | bool | 0 depth, 1 colour of the framebuffer |
| 1-5 | 5 | unknown_0 | unsigned | Mesa writes binary 00111 |
| 6-9 | 4 | dest | unsigned |  |
| 10-40 | 31 | unknown_1 | unsigned | Mesa writes a value ending in binary 10 (middle bits 0) |

#### `ppir_codegen_field_combine` (`scalar` form)

Total: 30 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0 | 1 | dest_vec | bool |  |
| 1 | 1 | src_vec | bool |  |
| 2-5 | 4 | op | combine_scalar_op |  |
| 6 | 1 | arg1_absolute | bool |  |
| 7 | 1 | arg1_negate | bool |  |
| 8-13 | 6 | arg1_src | unsigned |  |
| 14 | 1 | arg0_absolute | bool |  |
| 15 | 1 | arg0_negate | bool |  |
| 16-21 | 6 | arg0_src | unsigned |  |
| 22-23 | 2 | dest_modifier | outmod |  |
| 24-29 | 6 | dest | unsigned |  |

#### `ppir_codegen_field_combine` (`vector` form)

Total: 30 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0 | 1 | dest_vec | bool |  |
| 1 | 1 | src_vec | bool |  |
| 2-9 | 8 | arg1_swizzle | unsigned |  |
| 10-13 | 4 | arg1_source | unsigned |  |
| 14-21 | 8 | padding_0 | unsigned |  |
| 22-25 | 4 | mask | unsigned |  |
| 26-29 | 4 | dest | unsigned |  |

#### `ppir_codegen_field_branch` (`branch` form)

Total: 73 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-3 | 4 | unknown_0 | unsigned | Mesa writes binary 0000 |
| 4-9 | 6 | arg1_source | unsigned |  |
| 10-15 | 6 | arg0_source | unsigned |  |
| 16 | 1 | cond_gt | bool |  |
| 17 | 1 | cond_eq | bool |  |
| 18 | 1 | cond_lt | bool |  |
| 19-40 | 22 | unknown_1 | unsigned | Mesa writes binary 0000000000000000000000 |
| 41-67 | 27 | target | signed |  |
| 68-72 | 5 | next_count | unsigned |  |

#### `ppir_codegen_field_branch` (`discard` form)

Total: 73 bits.

| Bits | Width | Field | Type | Note |
|------|-------|-------|------|------|
| 0-31 | 32 | word0 | unsigned |  |
| 32-63 | 32 | word1 | unsigned |  |
| 64-72 | 9 | word2 | unsigned |  |

### PP enumerations

#### `field_shift`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | field_shift_varying |  |
| 1 (0x01) | field_shift_sampler |  |
| 2 (0x02) | field_shift_uniform |  |
| 3 (0x03) | field_shift_vec4_mul |  |
| 4 (0x04) | field_shift_float_mul |  |
| 5 (0x05) | field_shift_vec4_acc |  |
| 6 (0x06) | field_shift_float_acc |  |
| 7 (0x07) | field_shift_combine |  |
| 8 (0x08) | field_shift_temp_write |  |
| 9 (0x09) | field_shift_branch |  |
| 10 (0x0a) | field_shift_vec4_const_0 |  |
| 11 (0x0b) | field_shift_vec4_const_1 |  |
| 12 (0x0c) | field_shift_count |  |

#### `vec4_reg`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | vec4_reg_frag_color |  |
| 12 (0x0c) | vec4_reg_constant0 |  |
| 13 (0x0d) | vec4_reg_constant1 |  |
| 14 (0x0e) | vec4_reg_texture |  |
| 15 (0x0f) | vec4_reg_uniform |  |
| 15 (0x0f) | vec4_reg_discard |  |

#### `sampler_type`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | sampler_type_generic |  |
| 31 (0x1f) | sampler_type_cube |  |

#### `uniform_src`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | uniform_src_uniform |  |
| 3 (0x03) | uniform_src_temporary |  |

#### `vec4_mul_op`

Opcodes 0-7 (not listed in the enumeration) are arg0 x arg1 x 2^x with x = the opcode as a 3-bit two's-complement number (1-3 =
x2..x8, 4-7 = /16../2; limadriver wiki), see MaliUtgard.md section 11.4.

| Value | Name | Note |
|-------|------|------|
| 8 (0x08) | vec4_mul_op_not | logical NOT |
| 9 (0x09) | vec4_mul_op_and | logical AND |
| 10 (0x0a) | vec4_mul_op_or | logical OR |
| 11 (0x0b) | vec4_mul_op_xor | logical XOR |
| 12 (0x0c) | vec4_mul_op_ne | 1.0 if a != b |
| 13 (0x0d) | vec4_mul_op_gt | 1.0 if a > b |
| 14 (0x0e) | vec4_mul_op_ge | 1.0 if a >= b |
| 15 (0x0f) | vec4_mul_op_eq | 1.0 if a == b |
| 16 (0x10) | vec4_mul_op_min | min(a, b) |
| 17 (0x11) | vec4_mul_op_max | max(a, b) |
| 31 (0x1f) | vec4_mul_op_mov | move; the operand is in the arg0 field (the low operand field), where Mesa writes it; see MaliUtgard.md section 11.4 |

#### `outmod`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | outmod_none |  |
| 1 (0x01) | outmod_clamp_fraction |  |
| 2 (0x02) | outmod_clamp_positive |  |
| 3 (0x03) | outmod_round |  |

#### `vec4_acc_op`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | vec4_acc_op_add |  |
| 4 (0x04) | vec4_acc_op_fract | fractional part (name uncertain in Mesa) |
| 8 (0x08) | vec4_acc_op_ne | 1.0 if a != b |
| 9 (0x09) | vec4_acc_op_gt | 1.0 if a > b |
| 10 (0x0a) | vec4_acc_op_ge | 1.0 if a >= b |
| 11 (0x0b) | vec4_acc_op_eq | 1.0 if a == b |
| 12 (0x0c) | vec4_acc_op_floor |  |
| 13 (0x0d) | vec4_acc_op_ceil |  |
| 14 (0x0e) | vec4_acc_op_min |  |
| 15 (0x0f) | vec4_acc_op_max |  |
| 16 (0x10) | vec4_acc_op_sum3 | x+y+z of arg0 to every component |
| 17 (0x11) | vec4_acc_op_sum4 | x+y+z+w of arg0 to every component |
| 20 (0x14) | vec4_acc_op_dFdx |  |
| 21 (0x15) | vec4_acc_op_dFdy |  |
| 23 (0x17) | vec4_acc_op_sel | multiplier result of this instruction ? arg0 : arg1 |
| 31 (0x1f) | vec4_acc_op_mov | move (operand in arg0) |

#### `float_mul_op`

Opcodes 0-7 (not listed in the enumeration) are arg0 x arg1 x 2^x with x = the opcode as a 3-bit two's-complement number (1-3 =
x2..x8, 4-7 = /16../2; limadriver wiki), see MaliUtgard.md section 11.4.

| Value | Name | Note |
|-------|------|------|
| 8 (0x08) | float_mul_op_not | logical NOT |
| 9 (0x09) | float_mul_op_and | logical AND |
| 10 (0x0a) | float_mul_op_or | logical OR |
| 11 (0x0b) | float_mul_op_xor | logical XOR |
| 12 (0x0c) | float_mul_op_ne | 1.0 if a != b |
| 13 (0x0d) | float_mul_op_gt | 1.0 if a > b |
| 14 (0x0e) | float_mul_op_ge | 1.0 if a >= b |
| 15 (0x0f) | float_mul_op_eq | 1.0 if a == b |
| 16 (0x10) | float_mul_op_min | min(a, b) |
| 17 (0x11) | float_mul_op_max | max(a, b) |
| 31 (0x1f) | float_mul_op_mov | move; the operand is in the arg0 field (the low operand field), where Mesa writes it; see MaliUtgard.md section 11.4 |

#### `float_acc_op`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | float_acc_op_add |  |
| 4 (0x04) | float_acc_op_fract |  |
| 8 (0x08) | float_acc_op_ne | 1.0 if a != b |
| 9 (0x09) | float_acc_op_gt | 1.0 if a > b |
| 10 (0x0a) | float_acc_op_ge | 1.0 if a >= b |
| 11 (0x0b) | float_acc_op_eq | 1.0 if a == b |
| 12 (0x0c) | float_acc_op_floor |  |
| 13 (0x0d) | float_acc_op_ceil |  |
| 14 (0x0e) | float_acc_op_min |  |
| 15 (0x0f) | float_acc_op_max |  |
| 20 (0x14) | float_acc_op_dFdx |  |
| 21 (0x15) | float_acc_op_dFdy |  |
| 23 (0x17) | float_acc_op_sel | multiplier result of this instruction ? arg0 : arg1 |
| 31 (0x1f) | float_acc_op_mov | move; the operand is in the arg0 field (the low operand field), where Mesa writes it; see MaliUtgard.md section 11.4 |

#### `combine_scalar_op`

| Value | Name | Note |
|-------|------|------|
| 0 (0x00) | combine_scalar_op_rcp | 1/x |
| 1 (0x01) | combine_scalar_op_mov | move |
| 2 (0x02) | combine_scalar_op_sqrt | sqrt(x) |
| 3 (0x03) | combine_scalar_op_rsqrt | 1/sqrt(x) |
| 4 (0x04) | combine_scalar_op_exp2 | 2^x |
| 5 (0x05) | combine_scalar_op_log2 | log2(x) |
| 6 (0x06) | combine_scalar_op_sin | sine (table based, scaled argument) |
| 7 (0x07) | combine_scalar_op_cos | cosine (table based, scaled argument) |
| 8 (0x08) | combine_scalar_op_atan | atan, first step |
| 9 (0x09) | combine_scalar_op_atan2 | atan2, first step |

### Discard encoding

A discard is the branch field (73 bits) with these contents:

- word0 = 0x007F0003
- word1 = 0x00000000
- word2 = 0x000

## Notes from other sources

Added by hand (not generated); sources are named in MaliUtgard.md section 2.

- GP `complex_op` 10 sets the temporary-store address register and the first load address register at once from the pass unit's
  result (limadriver wiki "Lima ISA", which numbers them address registers 0 and 1; Mesa does not define it).
- GP source 8 was seen in an Arm workaround shader in a position where 21 (unused) is expected (limadriver wiki); 9-11 are unknown.
- PP vec4 and scalar adder opcodes 1-3 and 5-7 are scaled additions, (arg0 + arg1) x 2^x with the same opcode encoding as the
  multipliers (GX525 erratum 654867 names opcodes 1-3 and 5-7 of both adders as scaled additions; Mesa's scalar-adder encoder uses
  the multiplier's shift-to-opcode mapping for them).
- PP varying field: `source_type` x 4 + `perspective` is one 4-bit source code when `source_type` is 2 or 3: 8 varying as cube
  coordinates, 9 register as cube coordinates, 10 normalise a vec3 register, 11 gl_FragCoord, 12 gl_PointCoord, 13 gl_FrontFacing
  (limadriver wiki; Mesa's values agree).
