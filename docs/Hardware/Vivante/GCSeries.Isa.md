# Vivante GC series: shader instruction set tables

Generated companion to [GCSeries.md](GCSeries.md) (section "Shader instruction set"), from the isaspec description
`src/etnaviv/isa/etnaviv.xml` in Mesa. Every instruction is 128 bits, stored as four little-endian 32-bit words; bit n
of the instruction is bit (n % 32) of word n / 32. Patterns are written most significant bit first; `x` is "any".

## Enumerations

### cond

| Value | Name | Assembler suffix |
|---|---|---|
| 0 | .true | (none) |
| 1 |  | `.gt` |
| 2 |  | `.lt` |
| 3 |  | `.ge` |
| 4 |  | `.le` |
| 5 |  | `.eq` |
| 6 |  | `.ne` |
| 7 |  | `.and` |
| 8 |  | `.or` |
| 9 |  | `.xor` |
| 10 |  | `.not` |
| 11 |  | `.nz` |
| 12 |  | `.gez` |
| 13 |  | `.gz` |
| 14 |  | `.lez` |
| 15 |  | `.lz` |
| 22 |  | `.selmsb` |
| 24 |  | `.hlp` |

### swiz

| Value | Name | Assembler suffix |
|---|---|---|
| 0 |  | `x` |
| 1 |  | `y` |
| 2 |  | `z` |
| 3 |  | `w` |

### type

| Value | Name | Assembler suffix |
|---|---|---|
| 0 | .f32 | (none) |
| 1 |  | `.s32` |
| 2 |  | `.s8` |
| 3 |  | `.u16` |
| 4 |  | `.f16` |
| 5 |  | `.s16` |
| 6 |  | `.u32` |
| 7 |  | `.u8` |

### reg_group

| Value | Name | Assembler suffix |
|---|---|---|
| 0 | temp | `t` |
| 1 | internal | `i` |
| 2 | uniform_0 | `u` |
| 3 | uniform_1 | `u` |
| 4 |  | `th` |
| 7 | immed | (none) |

### reg_addressing_mode

| Value | Name | Assembler suffix |
|---|---|---|
| 0 | direct | (none) |
| 1 |  | `[a.x]` |
| 2 |  | `[a.y]` |
| 3 |  | `[a.z]` |
| 4 |  | `[a.w]` |

### rounding

| Value | Name | Assembler suffix |
|---|---|---|
| 0 |  | (none) |
| 1 |  | `.rtz` |
| 2 |  | `.rtne` |
| 3 |  | `.unkown` |
| 4 |  | `.unkown2` |

### wrmask

| Value | Name | Assembler suffix |
|---|---|---|
| 0 |  | `.____` |
| 1 |  | `.x___` |
| 2 |  | `._y__` |
| 3 |  | `.xy__` |
| 4 |  | `.__z_` |
| 5 |  | `.zx` |
| 6 |  | `.zy` |
| 7 |  | `.xyz_` |
| 8 |  | `.___w` |
| 9 |  | `.x__w` |
| 10 |  | `._y_w` |
| 11 |  | `.xy_w` |
| 12 |  | `.__zw` |
| 13 |  | `.x_zw` |
| 14 |  | `._yzw` |
| 15 | xyzw | (none) |

### thread

| Value | Name | Assembler suffix |
|---|---|---|
| 0 |  | (none) |
| 1 |  | `.t0` |
| 2 |  | `.t1` |

## Sub-fields

### instruction-dst (14 bits)

| Bits | Field | Type |
|---|---|---|
| 2:0 | AMODE | reg_addressing_mode |
| 9:3 | REG | uint |
| 13:10 | COMPS | wrmask |

### instruction-src (10 bits)

| Bits | Field | Type |
|---|---|---|
| 7:0 | SRC_SWIZ | src-swizzle |
| 8 | SRC_NEG | bool |
| 9 | SRC_ABS | bool |

### src-swizzle (8 bits)

| Bits | Field | Type |
|---|---|---|
| 1:0 | SWIZ_X | swiz |
| 3:2 | SWIZ_Y | swiz |
| 5:4 | SWIZ_Z | swiz |
| 7:6 | SWIZ_W | swiz |

### left-shift (3 bits)

| Bits | Field | Type |
|---|---|---|
| 2:0 | LEFT_SHIFT | uint |

## Instruction formats

Each format lists every bit range of the 128-bit word: a named field, or a fixed pattern. Fields of type
`instruction-dst` and `instruction-src` are the sub-fields above. Source operands n = 0, 1, 2 take the fields
SRCn_USE, SRCn_REG, SRCn (swizzle, negate, absolute), SRCn_AMODE and SRCn_RGROUP. Formats inherit from the one named
in "extends" and replace the overlapping ranges.

### instruction

| Bits | Content | Type |
|---|---|---|
| 11 | SAT | bool |
| 53 | TYPE_BIT2 | uint |
| 95:94 | TYPE_BIT01 | int |
| derived | TYPE = {TYPE_BIT2} << 2 OR {TYPE_BIT01} | type |

### instruction-alu

extends instruction; type=alu.

| Bits | Content | Type |
|---|---|---|
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 53 | TYPE_BIT2 | uint |
| 95:94 | TYPE_BIT01 | int |
| 109 | LOW_HALF | bool |
| 120 | HIGH_HALF | bool |
| 127 | DST_FULL | bool |
| derived | THREAD = {HIGH_HALF} << 1 OR {LOW_HALF} | thread |

### instruction-alu-no-src

extends instruction-alu; type=alu.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `0` | |
| 52:44 | fixed `000000000` | |
| 53 | TYPE_BIT2 | uint |
| 61:54 | fixed `00000000` | |
| 62 | fixed `0` | |
| 63 | fixed `0` | |
| 66:64 | fixed `000` | |
| 69:67 | fixed `000` | |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |

### instruction-alu-no-dst-no-src

extends instruction-alu; type=alu.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `0` | |
| 52:44 | fixed `000000000` | |
| 53 | TYPE_BIT2 | uint |
| 61:54 | fixed `00000000` | |
| 62 | fixed `0` | |
| 63 | fixed `0` | |
| 66:64 | fixed `000` | |
| 69:67 | fixed `000` | |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |

### instruction-alu-cond-no-src

extends instruction-alu; type=alu_cond; has_dest=true; valid_srcs=.

| Bits | Content | Type |
|---|---|---|
| 10:6 | COND | cond |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `0` | |
| 52:44 | fixed `000000000` | |
| 53 | TYPE_BIT2 | uint |
| 61:54 | fixed `00000000` | |
| 62 | fixed `0` | |
| 63 | fixed `0` | |
| 66:64 | fixed `000` | |
| 69:67 | fixed `000` | |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |

### instruction-alu-no-dst-cond-src0

extends instruction-alu; type=alu_cond; has_dest=false; valid_srcs=0.

| Bits | Content | Type |
|---|---|---|
| 10:6 | COND | cond |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |

### instruction-alu-no-dst-cond-src0-src1

extends instruction-alu; type=alu_cond; has_dest=false; valid_srcs=0,1.

| Bits | Content | Type |
|---|---|---|
| 10:6 | COND | cond |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |

### instruction-alu-src0

extends instruction-alu; type=alu; has_dest=true; valid_srcs=0.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |

### instruction-alu-src2

extends instruction-alu; type=alu; has_dest=true; valid_srcs=2.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `0` | |
| 52:44 | fixed `000000000` | |
| 53 | TYPE_BIT2 | uint |
| 61:54 | fixed `00000000` | |
| 62 | fixed `0` | |
| 63 | fixed `0` | |
| 66:64 | fixed `000` | |
| 69:67 | fixed `000` | |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | fixed `1` | |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | DST_FULL | bool |

### instruction-alu-src0-src1

extends instruction-alu; type=alu; has_dest=true; valid_srcs=0,1.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |

### instruction-alu-cond-src0-src1

extends instruction-alu; type=alu_cond; has_dest=true; valid_srcs=0,1.

| Bits | Content | Type |
|---|---|---|
| 10:6 | COND | cond |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |

### instruction-alu-src0-src2

extends instruction-alu; type=alu; has_dest=true; valid_srcs=0,2.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | fixed `1` | |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | DST_FULL | bool |

### instruction-alu-src1-src2

extends instruction-alu; type=alu; has_dest=true; valid_srcs=1,2.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `0` | |
| 52:44 | fixed `000000000` | |
| 53 | TYPE_BIT2 | uint |
| 61:54 | fixed `00000000` | |
| 62 | fixed `0` | |
| 63 | fixed `0` | |
| 66:64 | fixed `000` | |
| 69:67 | fixed `000` | |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `1` | |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | DST_FULL | bool |

### instruction-alu-src0-src1-src2

extends instruction-alu; type=alu; has_dest=true; valid_srcs=0,1,2.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `1` | |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | DST_FULL | bool |

### instruction-alu-cond-src0-src1-src2

extends instruction-alu; type=alu_cond; has_dest=true; valid_srcs=0,1,2.

| Bits | Content | Type |
|---|---|---|
| 10:6 | COND | cond |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `1` | |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | DST_FULL | bool |

### instruction-tex

extends instruction; type=tex.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 31:27 | TEX_ID | uint |
| 34:32 | RMODE | reg_addressing_mode |
| 42:35 | TEX_SWIZ | src-swizzle |
| 53 | TYPE_BIT2 | uint |
| 95:94 | TYPE_BIT01 | int |
| 109 | LOW_HALF | bool |
| 120 | HIGH_HALF | bool |
| 127 | fixed `0` | |
| derived | THREAD = {HIGH_HALF} << 1 OR {LOW_HALF} | thread |

### instruction-tex-src0-maybe-src2

extends instruction-tex; type=tex; has_dest=true; valid_srcs=0.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 31:27 | TEX_ID | uint |
| 34:32 | RMODE | reg_addressing_mode |
| 42:35 | TEX_SWIZ | src-swizzle |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | SRC2_USE | bool |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | fixed `0` | |

### instruction-tex-src0-src1

extends instruction-tex; type=tex; has_dest=true; valid_srcs=0,1.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 31:27 | TEX_ID | uint |
| 34:32 | RMODE | reg_addressing_mode |
| 42:35 | TEX_SWIZ | src-swizzle |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | fixed `0` | |

### instruction-tex-src0-src1-src2

extends instruction-tex; type=tex; has_dest=true; valid_srcs=0,1,2.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 31:27 | TEX_ID | uint |
| 34:32 | RMODE | reg_addressing_mode |
| 42:35 | TEX_SWIZ | src-swizzle |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `1` | |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | fixed `0` | |

### instruction-tex-src0-maybe-src1-src2

extends instruction-tex; type=tex; has_dest=true; valid_srcs=0,1.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 31:27 | TEX_ID | uint |
| 34:32 | RMODE | reg_addressing_mode |
| 42:35 | TEX_SWIZ | src-swizzle |
| 43 | SRC0_USE | bool |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | SRC1_USE | bool |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | SRC2_USE | bool |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | fixed `0` | |

### instruction-cf

extends instruction; type=cf.

| Bits | Content | Type |
|---|---|---|
| 11 | SAT | bool |
| 31:12 | fixed `00000000000000000000` | |
| 33:32 | fixed `00` | |
| 34 | fixed `x` | |
| 42:35 | fixed `00000000` | |
| 53 | TYPE_BIT2 | uint |
| 95:94 | TYPE_BIT01 | int |
| 102:99 | fixed `0000` | |
| 117:103 | TARGET | absbranch |
| 127:118 | fixed `0000000000` | |

### instruction-cf-no-src

extends instruction-cf; type=cf.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 31:12 | fixed `00000000000000000000` | |
| 33:32 | fixed `00` | |
| 34 | fixed `x` | |
| 42:35 | fixed `00000000` | |
| 52:43 | fixed `0000000000` | |
| 53 | TYPE_BIT2 | uint |
| 63:54 | fixed `0000000000` | |
| 66:64 | fixed `000` | |
| 79:67 | fixed `0000000000000` | |
| 93:81 | fixed `0000000000000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 102:99 | fixed `0000` | |
| 117:103 | TARGET | absbranch |
| 127:118 | fixed `0000000000` | |

### instruction-cf-src0

extends instruction-cf; type=cf_cond; valid_srcs=0.

| Bits | Content | Type |
|---|---|---|
| 10:6 | COND | cond |
| 11 | SAT | bool |
| 31:12 | fixed `00000000000000000000` | |
| 33:32 | fixed `00` | |
| 34 | fixed `x` | |
| 42:35 | fixed `00000000` | |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 102:99 | fixed `0000` | |
| 117:103 | TARGET | absbranch |
| 127:118 | fixed `0000000000` | |

### instruction-cf-src0-src1

extends instruction-cf; type=cf_cond; valid_srcs=0,1.

| Bits | Content | Type |
|---|---|---|
| 10:6 | COND | cond |
| 11 | SAT | bool |
| 31:12 | fixed `00000000000000000000` | |
| 33:32 | fixed `00` | |
| 34 | fixed `x` | |
| 42:35 | fixed `00000000` | |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 102:99 | fixed `0000` | |
| 117:103 | TARGET | absbranch |
| 127:118 | fixed `0000000000` | |

### instruction-load

extends instruction; type=load_store; has_dest=true; valid_srcs=0,1.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 31:27 | fixed `00000` | |
| 33:32 | fixed `00` | |
| 34 | PMODE | bool_inv |
| 37:35 | LEFT_SHIFT | left-shift |
| 38 | fixed `0` | |
| 39 | SKPHP | bool |
| 40 | LOCAL | bool |
| 41 | fixed `0` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `0` | |
| 108:100 | fixed `000000000` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `000` | |
| 126:124 | fixed `000` | |
| 127 | DST_FULL | bool |
| derived | THREAD = {HIGH_HALF} << 1 OR {LOW_HALF} | thread |

### instruction-store

extends instruction; type=load_store; has_dest=true; valid_srcs=0,1,2.

| Bits | Content | Type |
|---|---|---|
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 15:13 | DST_AMODE | reg_addressing_mode |
| 22:16 | DST_REG | uint |
| 26:23 | COMPS | wrmask |
| 31:27 | fixed `xxxxx` | |
| 33:32 | fixed `xx` | |
| 34 | PMODE | bool_inv |
| 37:35 | LEFT_SHIFT | left-shift |
| 38 | fixed `0` | |
| 39 | SKPHP | bool |
| 40 | LOCAL | bool |
| 41 | fixed `x` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `1` | |
| 108:100 | SRC2_REG | uint |
| 109 | LOW_HALF | bool |
| 119:110 | SRC2 | instruction-src |
| 120 | HIGH_HALF | bool |
| 123:121 | SRC2_AMODE | reg_addressing_mode |
| 126:124 | SRC2_RGROUP | reg_group |
| 127 | DST_FULL | bool |
| derived | THREAD = {HIGH_HALF} << 1 OR {LOW_HALF} | thread |

### extended-instruction-tex

extends instruction-tex; type=tex.

| Bits | Content | Type |
|---|---|---|
| 5:0 | fixed `111111` | |
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 31:27 | TEX_ID | uint |
| 34:32 | RMODE | reg_addressing_mode |
| 42:35 | TEX_SWIZ | src-swizzle |
| 53 | TYPE_BIT2 | uint |
| 80 | fixed `1` | |
| 95:94 | TYPE_BIT01 | int |
| 109 | LOW_HALF | bool |
| 120 | HIGH_HALF | bool |
| 127 | fixed `0` | |

### extended-instruction-tex-src0-src1

extends extended-instruction-tex; type=tex; has_dest=true; valid_srcs=0,1.

| Bits | Content | Type |
|---|---|---|
| 5:0 | fixed `111111` | |
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 31:27 | TEX_ID | uint |
| 34:32 | RMODE | reg_addressing_mode |
| 42:35 | TEX_SWIZ | src-swizzle |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `1` | |
| 79:71 | SRC1_REG | uint |
| 80 | fixed `1` | |
| 90:81 | SRC1 | instruction-src |
| 93:91 | SRC1_AMODE | reg_addressing_mode |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | SRC1_RGROUP | reg_group |
| 99 | fixed `1` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `100` | |
| 126:124 | fixed `111` | |
| 127 | fixed `0` | |

### extended-instruction-alu

extends instruction-alu; type=alu.

| Bits | Content | Type |
|---|---|---|
| 5:0 | fixed `111111` | |
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 53 | TYPE_BIT2 | uint |
| 80 | fixed `1` | |
| 95:94 | TYPE_BIT01 | int |
| 109 | LOW_HALF | bool |
| 120 | HIGH_HALF | bool |
| 127 | DST_FULL | bool |

### extended-instruction-alu-src0

extends extended-instruction-alu; type=alu; has_dest=true; valid_srcs=0.

| Bits | Content | Type |
|---|---|---|
| 5:0 | fixed `111111` | |
| 10:6 | fixed `00000` | |
| 11 | SAT | bool |
| 12 | DST_USE | bool |
| 26:13 | DST | instruction-dst |
| 27 | UNK | bool |
| 31:28 | fixed `0000` | |
| 33:32 | RMODE | rounding |
| 34 | PMODE | bool_inv |
| 38:35 | fixed `0000` | |
| 39 | SKPHP | bool |
| 41:40 | fixed `00` | |
| 42 | DENORM | bool |
| 43 | fixed `1` | |
| 52:44 | SRC0_REG | uint |
| 53 | TYPE_BIT2 | uint |
| 63:54 | SRC0 | instruction-src |
| 66:64 | SRC0_AMODE | reg_addressing_mode |
| 69:67 | SRC0_RGROUP | reg_group |
| 70 | fixed `0` | |
| 79:71 | fixed `000000000` | |
| 80 | fixed `1` | |
| 88:81 | fixed `00000000` | |
| 89 | fixed `0` | |
| 90 | fixed `0` | |
| 93:91 | fixed `000` | |
| 95:94 | TYPE_BIT01 | int |
| 98:96 | fixed `000` | |
| 99 | fixed `1` | |
| 109 | LOW_HALF | bool |
| 117:110 | fixed `00000000` | |
| 118 | fixed `0` | |
| 119 | fixed `0` | |
| 120 | HIGH_HALF | bool |
| 123:121 | fixed `100` | |
| 126:124 | fixed `111` | |
| 127 | DST_FULL | bool |

## Opcodes

OPC is bits 5:0 and OPCODE_BIT6 is bit 80, so the full opcode is OPC | BIT6 << 6. Extended instructions use opcode
0x7F (OPC 0x3F, BIT6 1); their sub-opcode is the 9-bit SRC2_REG field (bits 108:100) of an immediate SRC2 (SRC2_USE 1,
RGROUP 7, AMODE 4 = unsigned 20-bit immediate). "Format" names the operand layout; "Sources" lists the source slots
the format uses.

| Mnemonic | Opcode | OPC | BIT6 | Ext | Format | Class | Dest | Sources | Other fixed bits |
|---|---|---|---|---|---|---|---|---|---|
| nop | 0x00 | 0x00 | 0 |  | instruction-alu-no-src | alu | false | none |  |
| add | 0x01 | 0x01 | 0 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| mad | 0x02 | 0x02 | 0 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| mul | 0x03 | 0x03 | 0 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| dp3 | 0x05 | 0x05 | 0 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| dp4 | 0x06 | 0x06 | 0 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| dsx | 0x07 | 0x07 | 0 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| dsy | 0x08 | 0x08 | 0 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| mov | 0x09 | 0x09 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| movar | 0x0A | 0x0A | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| rcp | 0x0C | 0x0C | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| rsq | 0x0D | 0x0D | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| select | 0x0F | 0x0F | 0 |  | instruction-alu-cond-src0-src1-src2 | alu_cond | true | 0, 1, 2 |  |
| set | 0x10 | 0x10 | 0 |  | instruction-alu-cond-src0-src1 | alu_cond | true | 0, 1 |  |
| set_no_src | 0x10 | 0x10 | 0 |  | instruction-alu-cond-no-src | alu_cond | true |  |  |
| exp | 0x11 | 0x11 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| log | 0x12 | 0x12 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| frc | 0x13 | 0x13 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| call | 0x14 | 0x14 | 0 |  | instruction-cf-no-src | cf | false | none |  |
| ret | 0x15 | 0x15 | 0 |  | instruction-alu-no-src | alu | false | none |  |
| branch | 0x16 | 0x16 | 0 |  | instruction-cf-no-src | cf | false | none |  |
| branch_binary | 0x16 | 0x16 | 0 |  | instruction-cf-src0-src1 | cf_cond | false | 0, 1 |  |
| branch_unary | 0x16 | 0x16 | 0 |  | instruction-cf-src0 | cf_cond | false | 0 |  |
| texkill | 0x17 | 0x17 | 0 |  | instruction-alu-no-dst-no-src | alu | false | none |  |
| texkill_binary | 0x17 | 0x17 | 0 |  | instruction-alu-no-dst-cond-src0-src1 | alu_cond | false | 0, 1 |  |
| texkill_unary | 0x17 | 0x17 | 0 |  | instruction-alu-no-dst-cond-src0 | alu_cond | false | 0 |  |
| texld | 0x18 | 0x18 | 0 |  | instruction-tex-src0-maybe-src2 | tex | true | 0 |  |
| texldb | 0x19 | 0x19 | 0 |  | instruction-tex-src0-maybe-src1-src2 | tex | true | 0, 1 |  |
| texldd | 0x1A | 0x1A | 0 |  | instruction-tex-src0-src1-src2 | tex | true | 0, 1, 2 |  |
| texldl | 0x1B | 0x1B | 0 |  | instruction-tex-src0-maybe-src1-src2 | tex | true | 0, 1 |  |
| sqrt | 0x21 | 0x21 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| sin | 0x22 | 0x22 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| cos | 0x23 | 0x23 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| branch_any | 0x24 | 0x24 | 0 |  | instruction-cf-src0-src1 | cf_cond | false | 0, 1 |  |
| floor | 0x25 | 0x25 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| ceil | 0x26 | 0x26 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| sign | 0x27 | 0x27 | 0 |  | instruction-alu-src2 | alu | true | 2 |  |
| addlo | 0x28 | 0x28 | 0 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| mullo | 0x29 | 0x29 | 0 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| barrier | 0x2A | 0x2A | 0 |  | instruction-alu-no-src | alu | false | none |  |
| swizzle | 0x2B | 0x2B | 0 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| i2i | 0x2C | 0x2C | 0 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| i2f | 0x2D | 0x2D | 0 |  | instruction-alu-src0 | alu | true | 0 |  |
| f2i | 0x2E | 0x2E | 0 |  | instruction-alu-src0 | alu | true | 0 |  |
| f2irnd | 0x2F | 0x2F | 0 |  | instruction-alu-src0 | alu | true | 0 |  |
| cmp | 0x31 | 0x31 | 0 |  | instruction-alu-cond-src0-src1-src2 | alu_cond | true | 0, 1, 2 |  |
| load | 0x32 | 0x32 | 0 |  | instruction-load | load_store | true | 0, 1 |  |
| store | 0x33 | 0x33 | 0 |  | instruction-store | load_store | true | 0, 1, 2 |  |
| img_load_3d | 0x34 | 0x34 | 0 |  | instruction-load | load_store | true | 0, 1 |  |
| img_store_3d | 0x35 | 0x35 | 0 |  | instruction-store | load_store | true | 0, 1, 2 |  |
| clamp0_max | 0x36 | 0x36 | 0 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| img_addr | 0x37 | 0x37 | 0 |  | instruction-load | load_store | true | 0, 1 |  |
| img_addr_3d | 0x38 | 0x38 | 0 |  | instruction-load | load_store | true | 0, 1 |  |
| iaddsat | 0x3B | 0x3B | 0 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| imullo0 | 0x3C | 0x3C | 0 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| imulhi0 | 0x40 | 0x00 | 1 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| idiv0 | 0x44 | 0x04 | 1 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| imod | 0x48 | 0x08 | 1 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| txf | 0x49 | 0x09 | 1 |  | instruction-tex-src0-src1-src2 | tex | true | 0, 1, 2 |  |
| imadlo0 | 0x4C | 0x0C | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| imadlosat0 | 0x4E | 0x0E | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| bit_insert | 0x55 | 0x15 | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| movai | 0x56 | 0x16 | 1 |  | instruction-alu-src2 | alu | false | 2 |  |
| iabs | 0x57 | 0x17 | 1 |  | instruction-alu-src2 | alu | true | 2 |  |
| leadzero | 0x58 | 0x18 | 1 |  | instruction-alu-src2 | alu | true | 2 |  |
| lshift | 0x59 | 0x19 | 1 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| rshift | 0x5A | 0x1A | 1 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| rotate | 0x5B | 0x1B | 1 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| or | 0x5C | 0x1C | 1 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| and | 0x5D | 0x1D | 1 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| xor | 0x5E | 0x1E | 1 |  | instruction-alu-src0-src2 | alu | true | 0, 2 |  |
| not | 0x5F | 0x1F | 1 |  | instruction-alu-src2 | alu | true | 2 |  |
| bit_extract | 0x60 | 0x20 | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| popcount | 0x61 | 0x21 | 1 |  | instruction-alu-src2 | alu | true | 2 |  |
| div | 0x64 | 0x24 | 1 |  | instruction-alu-src1-src2 | alu | true | 1, 2 |  |
| atomic_add | 0x65 | 0x25 | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| atomic_xchg | 0x66 | 0x26 | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| atomic_cmp_xchg | 0x67 | 0x27 | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| atomic_min | 0x68 | 0x28 | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| atomic_max | 0x69 | 0x29 | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| atomic_or | 0x6A | 0x2A | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| atomic_and | 0x6B | 0x2B | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| atomic_xor | 0x6C | 0x2C | 1 |  | instruction-alu-src0-src1-src2 | alu | true | 0, 1, 2 |  |
| bit_rev | 0x6D | 0x2D | 1 |  | instruction-alu-src0 | alu | true | 0 |  |
| texldlpcf | 0x6F | 0x2F | 1 |  | instruction-tex-src0-src1-src2 | tex | true | 0, 1, 2 |  |
| texldgpcf | 0x70 | 0x30 | 1 |  | instruction-tex-src0-src1-src2 | tex | true | 0, 1, 2 |  |
| conv | 0x72 | 0x32 | 1 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| dp2 | 0x73 | 0x33 | 1 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| norm_dp2 | 0x74 | 0x34 | 1 |  | instruction-alu-src0 | alu | true | 0 |  |
| norm_dp3 | 0x75 | 0x35 | 1 |  | instruction-alu-src0 | alu | true | 0 |  |
| norm_dp4 | 0x76 | 0x36 | 1 |  | instruction-alu-src0 | alu | true | 0 |  |
| norm_mul | 0x77 | 0x37 | 1 |  | instruction-alu-src0-src1 | alu | true | 0, 1 |  |
| img_load | 0x79 | 0x39 | 1 |  | instruction-load | load_store | true | 0, 1 |  |
| img_store | 0x7A | 0x3A | 1 |  | instruction-store | load_store | true | 0, 1, 2 |  |
| tg4 | 0x7D | 0x3D | 1 |  | instruction-tex-src0-src1 | tex | true | 0, 1 |  |
| tg4pcf | 0x7D | 0x3D | 1 |  | instruction-tex-src0-src1-src2 | tex | true | 0, 1, 2 |  |
| bit_findlsb | 0x7F | 0x3F | 1 | 0x00B | extended-instruction-alu-src0 | alu | true | 0 |  |
| bit_findmsb | 0x7F | 0x3F | 1 | 0x00C | extended-instruction-alu-src0 | alu | true | 0 |  |
| txf_ms | 0x7F | 0x3F | 1 | 0x00D | extended-instruction-tex-src0-src1 | tex | true | 0, 1 |  |
