# Arm Mali Midgard shader opcodes

Companion to [MaliShaderIsa.md](MaliShaderIsa.md). Generated from the Mesa Midgard opcode enumerations and property
tables (Mesa commit 3a97c266). The bundle, word and field layouts are in the main document; this file lists opcode
values only. The "Name" column is the enumeration name with its prefix removed; "Mnemonic" is the assembler spelling.

## Bundle tags

| Tag | Kind | Quadwords |
|---|---|---|
| 0 | invalid | 0 |
| 1 | break | 0 |
| 2 | tex/vt | 1 |
| 3 | tex | 1 |
| 4 | tex/bar | 1 |
| 5 | ldst | 1 |
| 6 | unk1 | 1 |
| 7 | unk2 | 1 |
| 8 | alu/4 | 1 |
| 9 | alu/8 | 2 |
| 10 | alu/12 | 3 |
| 11 | alu/16 | 4 |
| 12 | aluw/4 | 1 |
| 13 | aluw/8 | 2 |
| 14 | aluw/12 | 3 |
| 15 | aluw/16 | 4 |

## ALU opcodes (8-bit `op` field of vector and scalar ALU bodies)

Units: VMUL and SADD are pipeline stage 1, VADD, SMUL and VLUT stage 2. A unit list gives the units the opcode may be
scheduled to. "Channels" is the fixed number of components some reduction opcodes produce or consume.

| Opcode | Name | Mnemonic | Units | Flags |
|---|---|---|---|---|
| 0x10 | fadd | FADD | SADD VADD | commutative |
| 0x11 | fadd_rtz | FADD.rtz | SADD VADD | commutative |
| 0x12 | fadd_rtn | FADD.rtn | SADD VADD | commutative |
| 0x13 | fadd_rtp | FADD.rtp | SADD VADD | commutative |
| 0x14 | fmul | FMUL | VMUL SMUL VLUT | commutative |
| 0x15 | fmul_rtz | FMUL.rtz | VMUL SMUL VLUT | commutative |
| 0x16 | fmul_rtn | FMUL.rtn | VMUL SMUL VLUT | commutative |
| 0x17 | fmul_rtp | FMUL.rtp | VMUL SMUL VLUT | commutative |
| 0x28 | fmin | FMIN | VMUL SADD VADD SMUL | commutative |
| 0x29 | fmin_nan | FMIN.nan | VMUL SADD VADD SMUL | commutative |
| 0x2A | fabsmin | FABSMIN | VMUL SADD VADD SMUL | commutative |
| 0x2B | fabsmin_nan | FABSMIN.nan | VMUL SADD VADD SMUL | commutative |
| 0x2C | fmax | FMAX | VMUL SADD VADD SMUL | commutative |
| 0x2D | fmax_nan | FMAX.nan | VMUL SADD VADD SMUL | commutative |
| 0x2E | fabsmax | FABSMAX | VMUL SADD VADD SMUL | commutative |
| 0x2F | fabsmax_nan | FABSMAX.nan | VMUL SADD VADD SMUL | commutative |
| 0x30 | fmov | FMOV | VMUL SADD VADD SMUL VLUT | operand in source 2, r24 in source 1 |
| 0x31 | fmov_rtz | FMOV.rtz | VMUL SADD VADD SMUL VLUT | operand in source 2, r24 in source 1 |
| 0x32 | fmov_rtn | FMOV.rtn | VMUL SADD VADD SMUL VLUT | operand in source 2, r24 in source 1 |
| 0x33 | fmov_rtp | FMOV.rtp | VMUL SADD VADD SMUL VLUT | operand in source 2, r24 in source 1 |
| 0x34 | froundeven | FROUNDEVEN | SADD VADD |  |
| 0x35 | ftrunc | FTRUNC | SADD VADD |  |
| 0x36 | ffloor | FFLOOR | SADD VADD |  |
| 0x37 | fceil | FCEIL | SADD VADD |  |
| 0x38 | ffma | FMA | VLUT |  |
| 0x39 | ffma_rtz | FMA.rtz | VLUT |  |
| 0x3A | ffma_rtn | FMA.rtn | VLUT |  |
| 0x3B | ffma_rtp | FMA.rtp | VLUT |  |
| 0x3C | fdot3 | FDOT3 | VMUL | channels 3; commutative |
| 0x3D | fdot3r | FDOT3R | VMUL | channels 3; commutative |
| 0x3E | fdot4 | FDOT4 | VMUL | channels 4; commutative |
| 0x3F | freduce | FREDUCE |  |  |
| 0x40 | iadd | ADD | VMUL SADD VADD SMUL | commutative |
| 0x41 | ishladd | ADD | VMUL SMUL |  |
| 0x46 | isub | SUB | VMUL SADD VADD SMUL |  |
| 0x47 | ishlsub | SUB | VMUL SMUL |  |
| 0x48 | iaddsat | ADDSAT | SADD VADD | commutative |
| 0x49 | uaddsat | ADDSAT | SADD VADD | commutative |
| 0x4E | isubsat | SUBSAT | SADD VADD |  |
| 0x4F | usubsat | SUBSAT | SADD VADD |  |
| 0x58 | imul | MUL | VMUL SMUL | commutative |
| 0x59 | iwmul | WMUL.s | VMUL | commutative |
| 0x5A | uwmul | WMUL.u | VMUL | commutative |
| 0x5B | iuwmul | WMUL.su | VMUL | commutative |
| 0x60 | imin | MIN | VMUL SADD VADD SMUL | commutative |
| 0x61 | umin | MIN | VMUL SADD VADD SMUL | commutative |
| 0x62 | imax | MAX | VMUL SADD VADD SMUL | commutative |
| 0x63 | umax | MAX | VMUL SADD VADD SMUL | commutative |
| 0x64 | iavg | AVG.rtz | SADD VADD | commutative |
| 0x65 | uavg | AVG.rtz | SADD VADD | commutative |
| 0x66 | iravg | AVG.round | SADD VADD | commutative |
| 0x67 | uravg | AVG.round | SADD VADD | commutative |
| 0x68 | iasr | ASR | SADD VADD |  |
| 0x69 | ilsr | LSR | SADD VADD |  |
| 0x6C | ishlsat | SHL.sat | SADD VADD |  |
| 0x6D | ushlsat | SHL.sat | SADD VADD |  |
| 0x6E | ishl | SHL | SADD VADD |  |
| 0x70 | iand | AND | VMUL SADD VADD SMUL | commutative |
| 0x71 | ior | OR | VMUL SADD VADD SMUL | commutative |
| 0x72 | inand | NAND | VMUL SADD VADD SMUL |  |
| 0x73 | inor | NOR | VMUL SADD VADD SMUL | commutative |
| 0x74 | iandnot | ANDNOT | VMUL SADD VADD SMUL |  |
| 0x75 | iornot | ORNOT | VMUL SADD VADD SMUL | commutative |
| 0x76 | ixor | XOR | VMUL SADD VADD SMUL | commutative |
| 0x77 | inxor | NXOR | VMUL SADD VADD SMUL | commutative |
| 0x78 | iclz | CLZ | SADD VADD |  |
| 0x7A | ipopcnt | POPCNT | VADD |  |
| 0x7B | imov | MOV | VMUL SADD VADD SMUL VLUT | operand in source 2, r24 in source 1 |
| 0x7C | iabsdiff | ABSDIFF | SADD VADD |  |
| 0x7D | uabsdiff | ABSDIFF | SADD VADD |  |
| 0x7E | ichoose | CHOOSE | SADD VADD |  |
| 0x80 | feq | FCMP.eq | VMUL SADD VADD SMUL | int/float conversion; commutative |
| 0x81 | fne | FCMP.ne | VMUL SADD VADD SMUL | int/float conversion; commutative |
| 0x82 | flt | FCMP.lt | VMUL SADD VADD SMUL | int/float conversion |
| 0x83 | fle | FCMP.le | VMUL SADD VADD SMUL | int/float conversion |
| 0x88 | fball_eq | FCMP.all.eq | VMUL VADD | channels 4; commutative; int/float conversion |
| 0x89 | fball_neq | FCMP.all.ne | VMUL VADD | channels 4; commutative; int/float conversion |
| 0x8A | fball_lt | FCMP.all.lt | VMUL VADD | channels 4; commutative; int/float conversion |
| 0x8B | fball_lte | FCMP.all.le | VMUL VADD | channels 4; commutative; int/float conversion |
| 0x90 | fbany_eq | FCMP.any.eq | VMUL VADD | channels 4; commutative; int/float conversion |
| 0x91 | fbany_neq | FCMP.any.ne | VMUL VADD | channels 4; commutative; int/float conversion |
| 0x92 | fbany_lt | FCMP.any.lt | VMUL VADD | channels 4; commutative; int/float conversion |
| 0x93 | fbany_lte | FCMP.any.le | VMUL VADD | channels 4; commutative; int/float conversion |
| 0x98 | f2i_rte | F2I | SADD VADD | int/float conversion; takes rounding mode (base of rte/rtz/rtn/rtp group) |
| 0x99 | f2i_rtz | F2I.rtz | SADD VADD | int/float conversion |
| 0x9A | f2i_rtn | F2I.rtn | SADD VADD | int/float conversion |
| 0x9B | f2i_rtp | F2I.rtp | SADD VADD | int/float conversion |
| 0x9C | f2u_rte | F2U | SADD VADD | int/float conversion; takes rounding mode (base of rte/rtz/rtn/rtp group) |
| 0x9D | f2u_rtz | F2U.rtz | SADD VADD | int/float conversion |
| 0x9E | f2u_rtn | F2U.rtn | SADD VADD | int/float conversion |
| 0x9F | f2u_rtp | F2U.rtp | SADD VADD | int/float conversion |
| 0xA0 | ieq | CMP.eq | VMUL SADD VADD SMUL | commutative |
| 0xA1 | ine | CMP.ne | VMUL SADD VADD SMUL | commutative |
| 0xA2 | ult | CMP.lt | VMUL SADD VADD SMUL |  |
| 0xA3 | ule | CMP.le | VMUL SADD VADD SMUL |  |
| 0xA4 | ilt | CMP.lt | VMUL SADD VADD SMUL |  |
| 0xA5 | ile | CMP.le | VMUL SADD VADD SMUL |  |
| 0xA8 | iball_eq | CMP.all.eq | VMUL VADD | channels 4; commutative |
| 0xA9 | iball_neq | CMP.all.ne | VMUL VADD | channels 4; commutative |
| 0xAA | uball_lt | CMP.all.lt | VMUL VADD | channels 4; commutative |
| 0xAB | uball_lte | CMP.all.le | VMUL VADD | channels 4; commutative |
| 0xAC | iball_lt | CMP.all.lt | VMUL VADD | channels 4; commutative |
| 0xAD | iball_lte | CMP.all.le | VMUL VADD | channels 4; commutative |
| 0xB0 | ibany_eq | CMP.any.eq | VMUL VADD | channels 4; commutative |
| 0xB1 | ibany_neq | CMP.any.ne | VMUL VADD | channels 4; commutative |
| 0xB2 | ubany_lt | CMP.any.lt | VMUL VADD | channels 4; commutative |
| 0xB3 | ubany_lte | CMP.any.le | VMUL VADD | channels 4; commutative |
| 0xB4 | ibany_lt | CMP.any.lt | VMUL VADD | channels 4; commutative |
| 0xB5 | ibany_lte | CMP.any.le | VMUL VADD | channels 4; commutative |
| 0xB8 | i2f_rte | I2F | SADD VADD | int/float conversion |
| 0xB9 | i2f_rtz | I2F.rtz | SADD VADD | int/float conversion |
| 0xBA | i2f_rtn | I2F.rtn | SADD VADD | int/float conversion |
| 0xBB | i2f_rtp | I2F.rtp | SADD VADD | int/float conversion |
| 0xBC | u2f_rte | U2F | SADD VADD | int/float conversion |
| 0xBD | u2f_rtz | U2F.rtz | SADD VADD | int/float conversion |
| 0xBE | u2f_rtn | U2F.rtn | SADD VADD | int/float conversion |
| 0xBF | u2f_rtp | U2F.rtp | SADD VADD | int/float conversion |
| 0xC0 | icsel_v | CSEL.vector | VADD |  |
| 0xC1 | icsel | CSEL.scalar | VADD SMUL |  |
| 0xC4 | fcsel_v | FCSEL.vector | VADD |  |
| 0xC5 | fcsel | FCSEL.scalar | VADD SMUL |  |
| 0xC6 | froundaway | FROUNDAWAY | SADD VADD |  |
| 0xE8 | fatan2_pt2 | FATAN2_PT2 | VLUT |  |
| 0xEC | fpow_pt1 | FPOW_PT1 | VLUT |  |
| 0xED | fpown_pt1 | FPOWN_PT1 | VLUT |  |
| 0xEE | fpowr_pt1 | FPOWR_PT1 | VLUT |  |
| 0xF0 | frcp | FRCP | VLUT |  |
| 0xF2 | frsqrt | FRSQRT | VLUT |  |
| 0xF3 | fsqrt | FSQRT | VLUT |  |
| 0xF4 | fexp2 | FEXP2 | VLUT |  |
| 0xF5 | flog2 | FLOG2 | VLUT |  |
| 0xF6 | fsinpi | FSINPI | VLUT |  |
| 0xF7 | fcospi | FCOSPI | VLUT |  |
| 0xF9 | fatan2_pt1 | FATAN2_PT1 | VLUT |  |

## Load/store opcodes (8-bit `op` field of a load/store word)

"Size" is the register access width in bits (the register mode used for the primary register). Flags: store = the
primary register is a source; special-mask = the mask field does not select components; side-effects = must not be
removed even with an empty mask; address = the address is computed from the base, index, shift and offset fields;
atomic = swizzle and index fields carry the operand registers (see the main document); attrib = goes through an
attribute or varying descriptor.

| Opcode | Name | Mnemonic | Size | Flags |
|---|---|---|---|---|
| 0x03 | ld_st_noop | NOP |  |  |
| 0x04 | unpack_colour_f32 | UNPACK.f32 | 32 |  |
| 0x05 | unpack_colour_f16 | UNPACK.f16 | 32 |  |
| 0x06 | unpack_colour_u32 | UNPACK.u32 | 32 |  |
| 0x07 | unpack_colour_s32 | UNPACK.s32 | 32 |  |
| 0x08 | pack_colour_f32 | PACK.f32 | 32 |  |
| 0x09 | pack_colour_f16 | PACK.f16 | 32 |  |
| 0x0A | pack_colour_u32 | PACK.u32 | 32 |  |
| 0x0B | pack_colour_s32 | PACK.s32 | 32 |  |
| 0x0C | lea | LEA | 32 | address |
| 0x0D | lea_image | LEA_IMAGE | 32 | attrib |
| 0x0E | ld_cubemap_coords | CUBEMAP | 32 |  |
| 0x10 | ldst_mov | LDST_MOV | 32 |  |
| 0x11 | ldst_perspective_div_y | LDST_PERSPECTIVE_DIV_Y | 32 |  |
| 0x12 | ldst_perspective_div_z | LDST_PERSPECTIVE_DIV_Z | 32 |  |
| 0x13 | ldst_perspective_div_w | LDST_PERSPECTIVE_DIV_W | 32 |  |
| 0x40 | atomic_add | AADD.32 | 32 | side-effects; address; atomic |
| 0x41 | atomic_add64 | AADD.64 | 64 | side-effects; address; atomic |
| 0x42 | atomic_add_be | AADD.32.be | 32 | side-effects; address; atomic |
| 0x43 | atomic_add64_be | AADD.64.be | 64 | side-effects; address; atomic |
| 0x44 | atomic_and | AAND.32 | 32 | side-effects; address; atomic |
| 0x45 | atomic_and64 | AAND.64 | 64 | side-effects; address; atomic |
| 0x46 | atomic_and_be | AAND.32.be | 32 | side-effects; address; atomic |
| 0x47 | atomic_and64_be | AAND.64.be | 64 | side-effects; address; atomic |
| 0x48 | atomic_or | AOR.32 | 32 | side-effects; address; atomic |
| 0x49 | atomic_or64 | AOR.64 | 64 | side-effects; address; atomic |
| 0x4A | atomic_or_be | AOR.32.be | 32 | side-effects; address; atomic |
| 0x4B | atomic_or64_be | AOR.64.be | 64 | side-effects; address; atomic |
| 0x4C | atomic_xor | AXOR.32 | 32 | side-effects; address; atomic |
| 0x4D | atomic_xor64 | AXOR.64 | 64 | side-effects; address; atomic |
| 0x4E | atomic_xor_be | AXOR.32.be | 32 | side-effects; address; atomic |
| 0x4F | atomic_xor64_be | AXOR.64.be | 64 | side-effects; address; atomic |
| 0x50 | atomic_imin | AMIN.s32 | 32 | side-effects; address; atomic |
| 0x51 | atomic_imin64 | AMIN.s64 | 64 | side-effects; address; atomic |
| 0x52 | atomic_imin_be | AMIN.s32.be | 32 | side-effects; address; atomic |
| 0x53 | atomic_imin64_be | AMIN.s64.be | 64 | side-effects; address; atomic |
| 0x54 | atomic_umin | AMIN.u32 | 32 | side-effects; address; atomic |
| 0x55 | atomic_umin64 | AMIN.u64 | 64 | side-effects; address; atomic |
| 0x56 | atomic_umin_be | AMIN.u32.be | 32 | side-effects; address; atomic |
| 0x57 | atomic_umin64_be | AMIN.u64.be | 64 | side-effects; address; atomic |
| 0x58 | atomic_imax | AMAX.s32 | 32 | side-effects; address; atomic |
| 0x59 | atomic_imax64 | AMAX.s64 | 64 | side-effects; address; atomic |
| 0x5A | atomic_imax_be | AMAX.s32.be | 32 | side-effects; address; atomic |
| 0x5B | atomic_imax64_be | AMAX.s64.be | 64 | side-effects; address; atomic |
| 0x5C | atomic_umax | AMAX.u32 | 32 | side-effects; address; atomic |
| 0x5D | atomic_umax64 | AMAX.u64 | 64 | side-effects; address; atomic |
| 0x5E | atomic_umax_be | AMAX.u32.be | 32 | side-effects; address; atomic |
| 0x5F | atomic_umax64_be | AMAX.u64.be | 64 | side-effects; address; atomic |
| 0x60 | atomic_xchg | XCHG.32 | 32 | side-effects; address; atomic |
| 0x61 | atomic_xchg64 | XCHG.64 | 64 | side-effects; address; atomic |
| 0x62 | atomic_xchg_be | XCHG.32.be | 32 | side-effects; address; atomic |
| 0x63 | atomic_xchg64_be | XCHG.64.be | 64 | side-effects; address; atomic |
| 0x64 | atomic_cmpxchg | CMPXCHG.32 | 32 | side-effects; address; atomic |
| 0x65 | atomic_cmpxchg64 | CMPXCHG.64 | 64 | side-effects; address; atomic |
| 0x66 | atomic_cmpxchg_be | CMPXCHG.32.be | 32 | side-effects; address; atomic |
| 0x67 | atomic_cmpxchg64_be | CMPXCHG.64.be | 64 | side-effects; address; atomic |
| 0x80 | ld_u8 | LD.u8 | 32 | address |
| 0x81 | ld_i8 | LD.s8 | 32 | address |
| 0x84 | ld_u16 | LD.u16 | 32 | address |
| 0x85 | ld_i16 | LD.s16 | 32 | address |
| 0x86 | ld_u16_be | LD.u16.be | 32 | address |
| 0x87 | ld_i16_be | LD.s16.be | 32 | address |
| 0x88 | ld_32 | LD.32 | 32 | address |
| 0x89 | ld_32_bswap2 | LD.32.bswap2 | 32 | address |
| 0x8A | ld_32_bswap4 | LD.32.bswap4 | 32 | address |
| 0x8C | ld_64 | LD.64 | 32 | address |
| 0x8D | ld_64_bswap2 | LD.64.bswap2 | 32 | address |
| 0x8E | ld_64_bswap4 | LD.64.bswap4 | 32 | address |
| 0x8F | ld_64_bswap8 | LD.64.bswap8 | 32 | address |
| 0x90 | ld_128 | LD.128 | 32 | address |
| 0x91 | ld_128_bswap2 | LD.128.bswap2 | 32 | address |
| 0x92 | ld_128_bswap4 | LD.128.bswap4 | 32 | address |
| 0x93 | ld_128_bswap8 | LD.128.bswap8 | 32 | address |
| 0x94 | ld_attr_32 | LD_ATTR.f32 | 32 | attrib |
| 0x95 | ld_attr_16 | LD_ATTR.f16 | 32 | attrib |
| 0x96 | ld_attr_32u | LD_ATTR.u32 | 32 | attrib |
| 0x97 | ld_attr_32i | LD_ATTR.s32 | 32 | attrib |
| 0x98 | ld_vary_32 | LD_VARY.f32 | 32 | attrib |
| 0x99 | ld_vary_16 | LD_VARY.f16 | 32 | attrib |
| 0x9A | ld_vary_32u | LD_VARY.u32 | 32 | attrib |
| 0x9B | ld_vary_32i | LD_VARY.s32 | 32 | attrib |
| 0x9C | ld_special_32f | LD_SPECIAL.f32 | 32 | special-mask |
| 0x9D | ld_special_16f | LD_SPECIAL.f16 | 16 | special-mask |
| 0x9E | ld_special_32u | LD_SPECIAL.u32 | 32 |  |
| 0x9F | ld_special_32i | LD_SPECIAL.s32 | 32 |  |
| 0xA0 | ld_ubo_u8 | LD_UBO.u8 | 32 |  |
| 0xA1 | ld_ubo_i8 | LD_UBO.s8 | 32 |  |
| 0xA4 | ld_ubo_u16 | LD_UBO.u16 | 16 |  |
| 0xA5 | ld_ubo_i16 | LD_UBO.s16 | 16 |  |
| 0xA6 | ld_ubo_u16_be | LD_UBO.u16.be | 16 |  |
| 0xA7 | ld_ubo_i16_be | LD_UBO.s16.be | 16 |  |
| 0xA8 | ld_ubo_32 | LD_UBO.32 | 32 |  |
| 0xA9 | ld_ubo_32_bswap2 | LD_UBO.32.bswap2 | 32 |  |
| 0xAA | ld_ubo_32_bswap4 | LD_UBO.32.bswap4 | 32 |  |
| 0xAC | ld_ubo_64 | LD_UBO.64 | 32 |  |
| 0xAD | ld_ubo_64_bswap2 | LD_UBO.64.bswap2 | 32 |  |
| 0xAE | ld_ubo_64_bswap4 | LD_UBO.64.bswap4 | 32 |  |
| 0xAF | ld_ubo_64_bswap8 | LD_UBO.64.bswap8 | 32 |  |
| 0xB0 | ld_ubo_128 | LD_UBO.128 | 32 |  |
| 0xB1 | ld_ubo_128_bswap2 | LD_UBO.128.bswap2 | 32 |  |
| 0xB2 | ld_ubo_128_bswap4 | LD_UBO.128.bswap4 | 32 |  |
| 0xB3 | ld_ubo_128_bswap8 | LD_UBO.128.bswap8 | 32 |  |
| 0xB4 | ld_image_32f | LD_IMAGE.f32 | 32 | attrib |
| 0xB5 | ld_image_16f | LD_IMAGE.f16 | 16 | attrib |
| 0xB6 | ld_image_32u | LD_IMAGE.u32 | 32 | attrib |
| 0xB7 | ld_image_32i | LD_IMAGE.s32 | 32 | attrib |
| 0xB8 | ld_tilebuffer_32f | LD_TILEBUFFER.f32 | 32 |  |
| 0xB9 | ld_tilebuffer_16f | LD_TILEBUFFER.f16 | 16 |  |
| 0xBA | ld_tilebuffer_raw | LD_TILEBUFFER.raw | 32 |  |
| 0xC0 | st_u8 | ST.u8 | 32 | store; address |
| 0xC1 | st_i8 | ST.s8 | 32 | store; address |
| 0xC4 | st_u16 | ST.u16 | 32 | store; address |
| 0xC5 | st_i16 | ST.s16 | 32 | store; address |
| 0xC6 | st_u16_be | ST.u16.be | 32 | store; address |
| 0xC7 | st_i16_be | ST.s16.be | 32 | store; address |
| 0xC8 | st_32 | ST.32 | 32 | store; address |
| 0xC9 | st_32_bswap2 | ST.32.bswap2 | 32 | store; address |
| 0xCA | st_32_bswap4 | ST.32.bswap4 | 32 | store; address |
| 0xCC | st_64 | ST.64 | 32 | store; address |
| 0xCD | st_64_bswap2 | ST.64.bswap2 | 32 | store; address |
| 0xCE | st_64_bswap4 | ST.64.bswap4 | 32 | store; address |
| 0xCF | st_64_bswap8 | ST.64.bswap8 | 32 | store; address |
| 0xD0 | st_128 | ST.128 | 32 | store; address |
| 0xD1 | st_128_bswap2 | ST.128.bswap2 | 32 | store; address |
| 0xD2 | st_128_bswap4 | ST.128.bswap4 | 32 | store; address |
| 0xD3 | st_128_bswap8 | ST.128.bswap8 | 32 | store; address |
| 0xD4 | st_vary_32 | ST_VARY.f32 | 32 | store; attrib |
| 0xD5 | st_vary_16 | ST_VARY.f16 | 16 | store; attrib |
| 0xD6 | st_vary_32u | ST_VARY.u32 | 32 | store; attrib |
| 0xD7 | st_vary_32i | ST_VARY.s32 | 32 | store; attrib |
| 0xD8 | st_image_32f | ST_IMAGE.f32 | 32 | store; attrib |
| 0xD9 | st_image_16f | ST_IMAGE.f16 | 16 | store; attrib |
| 0xDA | st_image_32u | ST_IMAGE.s32 | 32 | store; attrib |
| 0xDB | st_image_32i | ST_IMAGE.u32 | 32 | store; attrib |
| 0xDC | st_special_32f | ST_SPECIAL.f32 | 32 |  |
| 0xDD | st_special_16f | ST_SPECIAL.f16 | 16 |  |
| 0xDE | st_special_32u | ST_SPECIAL.u32 | 32 |  |
| 0xDF | st_special_32i | ST_SPECIAL.s32 | 32 |  |
| 0xE8 | st_tilebuffer_32f | ST_TILEBUFFER.f32 | 32 |  |
| 0xE9 | st_tilebuffer_16f | ST_TILEBUFFER.f16 | 16 |  |
| 0xEA | st_tilebuffer_raw | ST_TILEBUFFER.raw | 32 |  |
| 0xFC | trap |  |  | no properties in reference |

## Texture opcodes (4-bit `op` field of a texture word)

| Opcode | Name | Mnemonic |
|---|---|---|
| 1 | normal | TEX |
| 2 | gradient | TEX_GRAD |
| 4 | fetch | TEX_FETCH |
| 9 | grad_from_derivative | DER_TO_GRAD |
| 10 | mov | MOV |
| 11 | barrier | BARRIER |
| 12 | grad_from_coords | COORDS_TO_GRAD |
| 13 | derivative | DERIVATIVE |

