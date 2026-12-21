# Arm Mali v15 instruction encodings

Companion to [MaliShaderIsa.md](MaliShaderIsa.md). Generated from Arm's machine-readable instruction description
(`isa-v15.xml`, Mesa commit 3a97c266) by a script; the main document explains the notation.

Notation: the syntax line lists the mnemonic, its optional modifiers in braces, a colon, then the operands.
`name[pos:width]` is a bit field (bit 0 is the least significant bit of the instruction). "Match" and
"mask" give the bits fixed by the opcode and by must-be-zero fields: an instruction word `w` is this instruction
when `(w & mask) == match`. Enumerated values are written `name(value)`. "Computed" fields are derived from the
syntax modifiers by the expression shown: `a[h:l]` is bits h..l of a, `ones(n)` is `(1 << n) - 1`, `popcount` counts
set bits, `(x if c; ...; else y)` picks the first true condition, and `first of [v if c; ...]` likewise yields the
value v of the first true condition. "States" are named conditions; fields marked "when S" exist only in state S.

Enumerations used by the fields are in [MaliShaderIsa.V15Enums.md](MaliShaderIsa.V15Enums.md).

## Instructions

#### ACMPXCHG.i32

Unit `msg`, architecture 15. Match `0x032800C20F000000` under mask `0x03FE00FF3F000000`.
- Syntax: `ACMPXCHG.i32 {.message_slot_index} {.flow} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_opc[24:4]=axchg(15); atom_memory_width[29:1]=i32(0); sr_count[32:3]=count2(2); sr_write_count[35:3]=write1(0);
  sr_control2[38:1]=read_write(1); sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=ATOM_CMP_RETURN(10); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [28:1]
- Fields: staging_register_write_index[16:8] uint, max 127; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(4)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ACMPXCHG.i64

Unit `msg`, architecture 15. Match `0x032800CC2F000000` under mask `0x03FE00FF3F000000`.
- Syntax: `ACMPXCHG.i64 {.message_slot_index} {.flow} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_opc[24:4]=axchg(15); atom_memory_width[29:1]=i64(1); sr_count[32:3]=count4(4); sr_write_count[35:3]=write2(1);
  sr_control2[38:1]=read_write(1); sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=ATOM_CMP_RETURN(10); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [28:1]
- Fields: staging_register_write_index[16:8] uint, max 127; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(8)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ADR (alias of IADD_IMM.i32)

Unit `cvt`, architecture 15. Match `0xC06D0000000000FE` under mask `0xC3FF0000000000FF`.
- Syntax: `ADR {.flow} : dest{.dest_width}, @imm1w:pc_rel_label_signed`
- Fixed: src0_lo[0:8]=254; src0_hi[48:1]=1; imm_opcode[49:4]=ADD_IMM_I32(6); dest_width[53:2]=none(3);
  instruction_class[55:3]=dst32_operands01(0); fau_page_index[62:2]=3
- Fields: dest_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; imm1w[8:32] pc_rel_label_signed

#### AND.i32 (alias of LSHIFT_AND.i32)

Unit `cvt`, architecture 15. Match `0x010A00005000C000` under mask `0x039A0003FF00FF00`.
- Syntax: `AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); lanes1[26:4]=b0(4); opcode2[30:4]=lshift_and(1); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### AND.i64 (alias of LSHIFT_AND.i64)

Unit `sfu`, architecture 15. Match `0x028A00005000C000` under mask `0x03FA0003FF00FF00`.
- Syntax: `AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); lanes1[26:4]=b0(4); opcode2[30:4]=lshift_and(1); src1_hi[49:1]=1;
  operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### AND.v2i16 (alias of LSHIFT_AND.v2i16)

Unit `sfu`, architecture 15. Match `0x010A00004100C000` under mask `0x039A0003FF00FF00`.
- Syntax: `AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); lanes1[26:4]=b02(0); opcode2[30:4]=lshift_and(1); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### AND.v4i8 (alias of LSHIFT_AND.v4i8)

Unit `sfu`, architecture 15. Match `0x010A00004200C000` under mask `0x039A0003FF00FF00`.
- Syntax: `AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); lanes1[26:4]=b0123(0); opcode2[30:4]=lshift_and(1); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### AND_IMM.i32

Unit `cvt`, architecture 15. Match `0x0010000000000000` under mask `0x039E000000000000`.
- Syntax: `AND_IMM.i32 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: imm_opcode[49:4]=AND_IMM_I32(8); instruction_class[55:3]=dst32_operands01(0)
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  imm1w[8:32] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ARSHIFT.i32 (alias of ARSHIFT_OR.i32)

Unit `cvt`, architecture 15. Match `0x010C000340C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `ARSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=i32(0); opcode2[30:4]=arshift_or(13); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT.i64 (alias of ARSHIFT_OR.i64)

Unit `sfu`, architecture 15. Match `0x028C000340C00000` under mask `0x03FC000BC3FF0000`.
- Syntax: `ARSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=arshift_or(13); not2[35:1]=none(0); src2_hi[50:1]=1;
  operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT.v2i16 (alias of ARSHIFT_OR.v2i16)

Unit `sfu`, architecture 15. Match `0x010C000341C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `ARSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v2i16(1); opcode2[30:4]=arshift_or(13); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT.v4i8 (alias of ARSHIFT_OR.v4i8)

Unit `sfu`, architecture 15. Match `0x010C000342C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `ARSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v4i8(2); opcode2[30:4]=arshift_or(13); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_AND.i32

Unit `cvt`, architecture 15. Match `0x0108000300000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=arshift_and(12); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_AND.i64

Unit `sfu`, architecture 15. Match `0x0288000300000000` under mask `0x03F80003C3000000`.
- Syntax: `ARSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=arshift_and(12); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_AND.v2i16

Unit `sfu`, architecture 15. Match `0x0108000301000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=arshift_and(12); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_AND.v4i8

Unit `sfu`, architecture 15. Match `0x0108000302000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=arshift_and(12); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_OR.i32

Unit `cvt`, architecture 15. Match `0x0108000340000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=arshift_or(13); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_OR.i64

Unit `sfu`, architecture 15. Match `0x0288000340000000` under mask `0x03F80003C3000000`.
- Syntax: `ARSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=arshift_or(13); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_OR.v2i16

Unit `sfu`, architecture 15. Match `0x0108000341000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=arshift_or(13); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_OR.v4i8

Unit `sfu`, architecture 15. Match `0x0108000342000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=arshift_or(13); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_XOR.i32

Unit `cvt`, architecture 15. Match `0x01080002C0000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=arshift_xor(11); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_XOR.i64

Unit `sfu`, architecture 15. Match `0x02880002C0000000` under mask `0x03F80003C3000000`.
- Syntax: `ARSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=arshift_xor(11); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_XOR.v2i16

Unit `sfu`, architecture 15. Match `0x01080002C1000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=arshift_xor(11); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ARSHIFT_XOR.v4i8

Unit `sfu`, architecture 15. Match `0x01080002C2000000` under mask `0x03980003C3000000`.
- Syntax: `ARSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=arshift_xor(11); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ATEST

Unit `msg`, architecture 15. Match `0x03D0000100000000` under mask `0x03F800FFF3000000`.
- Syntax: `ATEST {.message_slot_index} {.flow} : sw(out), src0, src1{.widen1}, src2`
- Fixed: message_slot_index[30:2]=slot0(0); sr_count[32:3]=count1(1); opcode2[35:3]=ATEST(0); sr_control[39:1]=write(0);
  opcode1[51:3]=PIXEL_SHADER_FLOW(2); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [24:2], [28:2], [38:1]
- Fields: widen1[26:2] widen_m, default none; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2]
  uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ATOM.i32

Unit `msg`, architecture 15. Match `0x032C008100000000` under mask `0x03FE00FF30FF0000`.
- Syntax: `ATOM.i32 {.message_slot_index} {.flow} {.atom_opc} : sr(in), src0, #offset:uint`
- Fixed: atom_memory_width[29:1]=i32(0); sr_count[32:3]=count1(1); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=ATOM(11); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [16:8], [28:1], [35:3]
- Fields: atom_opc[24:4] atom_operation_m, only aadd/asmin/asmax/aumin/aumax/aand/aor/axor; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint; offset[8:8] uint, encoded align(4)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ATOM.i64

Unit `msg`, architecture 15. Match `0x032C008020000000` under mask `0x03FE00F830FF0000`.
- Syntax: `ATOM.i64 {.message_slot_index} {.flow} {.atom_opc} : sr(in), src0, #offset:uint`
- Fixed: atom_memory_width[29:1]=i64(1); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=ATOM(11); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [16:8], [28:1], [35:3]
- Fields: atom_opc[24:4] atom_operation_m, only aaddu/aadds/aadd/asmin/asmax/aumin/aumax/aand/aor/axor; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint; offset[8:8] uint, encoded align(8)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = (count1 if atom_opc
  in {aaddu, aadds}; else count2) (sr_count_t, only count1/count2); src0_hi[48:1] = src0[8:8]

#### ATOM1.i32

Unit `msg`, architecture 15. Match `0x0328008000000000` under mask `0x03FEFFFF38FF0000`.
- Syntax: `ATOM1.i32 {.message_slot_index} {.flow} {.atom1_opc} : src0, #offset:uint`
- Fixed: atom_memory_width[29:1]=i32(0); sr_count[32:3]=count0(0); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  staging_register_index[40:8]=0; operands[49:1]=msg_operands01(0); opcode1[50:4]=ATOM1(10); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Must be zero: [16:8], [27:2], [35:3]
- Fields: atom1_opc[24:3] atom1_operation_m; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(4)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ATOM1.i64

Unit `msg`, architecture 15. Match `0x0328008020000000` under mask `0x03FEFFFF38FF0000`.
- Syntax: `ATOM1.i64 {.message_slot_index} {.flow} {.atom1_opc} : src0, #offset:uint`
- Fixed: atom_memory_width[29:1]=i64(1); sr_count[32:3]=count0(0); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  staging_register_index[40:8]=0; operands[49:1]=msg_operands01(0); opcode1[50:4]=ATOM1(10); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Must be zero: [16:8], [27:2], [35:3]
- Fields: atom1_opc[24:3] atom1_operation_m; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(8)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ATOM1_RETURN.i32

Unit `msg`, architecture 15. Match `0x0328000100000000` under mask `0x03FE00FF38FF0000`.
- Syntax: `ATOM1_RETURN.i32 {.message_slot_index} {.flow} {.atom1_opc} : sw(out), src0, #offset:uint`
- Fixed: atom_memory_width[29:1]=i32(0); sr_count[32:3]=count1(1); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=ATOM1_RETURN(10); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [16:8], [27:2], [35:4]
- Fields: atom1_opc[24:3] atom1_operation_m; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(4)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ATOM1_RETURN.i64

Unit `msg`, architecture 15. Match `0x0328000220000000` under mask `0x03FE00FF38FF0000`.
- Syntax: `ATOM1_RETURN.i64 {.message_slot_index} {.flow} {.atom1_opc} : sw(out), src0, #offset:uint`
- Fixed: atom_memory_width[29:1]=i64(1); sr_count[32:3]=count2(2); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=ATOM1_RETURN(10); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [16:8], [27:2], [35:4]
- Fields: atom1_opc[24:3] atom1_operation_m; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(8)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ATOM_RETURN.i32

Unit `msg`, architecture 15. Match `0x032400C100000000` under mask `0x03FE00FF30000000`.
- Syntax: `ATOM_RETURN.i32 {.message_slot_index} {.flow} {.atom_opc} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_memory_width[29:1]=i32(0); sr_count[32:3]=count1(1); sr_write_count[35:3]=write1(0); sr_control2[38:1]=read_write(1);
  sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands01(0); opcode1[50:4]=ATOM_RETURN(9); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Must be zero: [28:1]
- Fields: staging_register_write_index[16:8] uint, max 127; atom_opc[24:4] atom_operation_m, only
  aadd/asmin/asmax/aumin/aumax/aand/aor/axor/axchg; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(4)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ATOM_RETURN.i64

Unit `msg`, architecture 15. Match `0x032400C820000000` under mask `0x03FE00F830000000`.
- Syntax: `ATOM_RETURN.i64 {.message_slot_index} {.flow} {.atom_opc} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_memory_width[29:1]=i64(1); sr_write_count[35:3]=write2(1); sr_control2[38:1]=read_write(1);
  sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands01(0); opcode1[50:4]=ATOM_RETURN(9); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Must be zero: [28:1]
- Fields: staging_register_write_index[16:8] uint, max 127; atom_opc[24:4] atom_operation_m; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint; offset[8:8] uint, encoded align(8)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = (count1 if atom_opc
  in {aaddu, aadds}; else count2) (sr_count_t, only count1/count2); src0_hi[48:1] = src0[8:8]

#### AXCHG.i32 (alias of ATOM_RETURN.i32)

Unit `msg`, architecture 15. Match `0x032400C10F000000` under mask `0x03FE00FF3F000000`.
- Syntax: `AXCHG.i32 {.message_slot_index} {.flow} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_opc[24:4]=axchg(15); atom_memory_width[29:1]=i32(0); sr_count[32:3]=count1(1); sr_write_count[35:3]=write1(0);
  sr_control2[38:1]=read_write(1); sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands01(0); opcode1[50:4]=ATOM_RETURN(9);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [28:1]
- Fields: staging_register_write_index[16:8] uint, max 127; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(4)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### AXCHG.i64 (alias of ATOM_RETURN.i64)

Unit `msg`, architecture 15. Match `0x032400CA2F000000` under mask `0x03FE00FF3F000000`.
- Syntax: `AXCHG.i64 {.message_slot_index} {.flow} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_opc[24:4]=axchg(15); atom_memory_width[29:1]=i64(1); sr_count[32:3]=count2(2); sr_write_count[35:3]=write2(1);
  sr_control2[38:1]=read_write(1); sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands01(0); opcode1[50:4]=ATOM_RETURN(9);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [28:1]
- Fields: staging_register_write_index[16:8] uint, max 127; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint, encoded align(8)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### BARRIER

Unit `msg`, architecture 15. Match `0x033D0080C00000C0` under mask `0xC3FFFFFFFFFFFFFF`.
- Syntax: `BARRIER {.message_slot_index} {.flow} : `
- Fixed: src0_lo[0:8]=192; message_slot_index[30:2]=slot7(3); sr_count[32:3]=count0(0); sr_control2[38:1]=read(0);
  sr_control[39:1]=read_or_read_write(1); staging_register_index[40:8]=0; src0_hi[48:1]=1; operands[49:1]=msg_operands01(0);
  opcode1[50:4]=BARRIER(15); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6); fau_page_index[62:2]=0
- Must be zero: [35:3], [8:22]
- Fields: flow[58:4] flow_control_m

#### BITREV.i32

Unit `sfu`, architecture 15. Match `0x00000000002D0000` under mask `0x039E00FFFFFFFF00`.
- Syntax: `BITREV.i32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=BITREV(13); opcode1[21:4]=MOV(1); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:15], [8:8]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### BLEND

Unit `msg`, architecture 15. Match `0x031A008000000000` under mask `0x03FA00F808000000`.
- Syntax: `BLEND {.message_slot_index} {.flow} {.vecsize} {.register_format} : sr(in), src0, @offset:pc_rel_label_unsigned, src2`
- Fixed: sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=BLEND(3);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:1], [35:3]
- Fields: register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint; offset[8:8] pc_rel_label_unsigned, max 2040, encoded shr(3)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; sr_count[32:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only
  count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### BRANCH

Unit `cvt`, architecture 15. Match `0x02B8000000000000` under mask `0x03FEFF0000000000`.
- Syntax: `BRANCH {.flow} {.conservative} {.not} : src0{.combine}, @offset:pc_rel_label_signed`
- Fixed: opcode1[49:2]=BRANCH(0); operands[51:2]=dst0_operands1imm(3); subclass[53:2]=dst0(1); instruction_class[55:3]=misc(5)
- Must be zero: [40:8]
- Fields: conservative[35:1] branch_conservative_m, default none; not[36:1] branch_negate_m, default none; combine[37:3] branch_combine_m,
  default none; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:27] pc_rel_label_signed, encoded shr(3)
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### CLPER

Unit `cvt`, architecture 15. Match `0x00800000000F0000` under mask `0x039C0000CC3F0000`.
- Syntax: `CLPER {.flow} {.subgroup} {.lane_op} {.inactive_result} : dest{.dest_width}, src0, src1{.lane1}`
- Fixed: opcode2[16:5]=CLPER(15); datatype[50:3]=u32(0); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:1], [26:2], [30:2]
- Fields: inactive_result[22:4] clper_inactive_result_m, default zero; lane1[28:2] lane8_m, default b0; lane_op[32:4] clper_lane_op_m;
  subgroup[36:4] clper_subgroup_size_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### CLPER_OR

Unit `cvt`, architecture 15. Match `0x0118000040000000` under mask `0x0398000FC8000000`.
- Syntax: `CLPER_OR {.flow} {.subgroup} {.lane_select} : dest{.dest_width}, src0, src1{.lane1}, src2`
- Fixed: opcode2[30:4]=CLPER_OR(1); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [27:1], [34:2]
- Fields: lane_select[24:3] clper_or_lane_select_m; lane1[28:2] lane8_m, default b0; subgroup[36:4] clper_subgroup_size_m, only
  subgroup8/subgroup16; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### CLZ.u32

Unit `sfu`, architecture 15. Match `0x0000000000240000` under mask `0x039E00FFBFFFFF00`.
- Syntax: `CLZ.u32 {.flow} {.mask} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=CLZ_U32(4); opcode1[21:4]=MOV(1); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:5], [31:9], [8:8]
- Fields: mask[30:1] clz_mask_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### CLZ.v2u16

Unit `sfu`, architecture 15. Match `0x0000000000250000` under mask `0x039E00FF8FFFFF00`.
- Syntax: `CLZ.v2u16 {.flow} {.mask} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=CLZ_V2U16(5); opcode1[21:4]=MOV(1); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [31:9], [8:8]
- Fields: swz0[28:2] swiz_m, default h01; mask[30:1] clz_mask_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### CLZ.v4u8

Unit `sfu`, architecture 15. Match `0x0000000000260000` under mask `0x039E00FFBFFFFF00`.
- Syntax: `CLZ.v4u8 {.flow} {.mask} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=CLZ_V4U8(6); opcode1[21:4]=MOV(1); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:5], [31:9], [8:8]
- Fields: mask[30:1] clz_mask_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### CSEL.f32

Unit `cvt`, architecture 15. Match `0x0210008000000000` under mask `0x039000F100000000`.
- Syntax: `CSEL.f32 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: opcode2[36:1]=CSEL(0); datatype[37:3]=f32(4); opcode1[52:1]=CSEL(1); instruction_class[55:3]=dst32_operands4(4)
- Must be zero: [32:1]
- Fields: cmpf[33:3] cmpf_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src3 (virtual) = src3_lo | (src3_hi << 8)
  (SourceEncoding); src2_lo[16:8] = src2[7:0]; src3_lo[24:8] = src3[7:0]; src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src3_hi[51:1] = src3[8:8]; src1_lo[8:8] = src1[7:0]

#### CSEL.s32

Unit `cvt`, architecture 15. Match `0x0210004000000000` under mask `0x039000F100000000`.
- Syntax: `CSEL.s32 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: opcode2[36:1]=CSEL(0); datatype[37:3]=s32(2); opcode1[52:1]=CSEL(1); instruction_class[55:3]=dst32_operands4(4)
- Must be zero: [32:1]
- Fields: cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src3 (virtual) = src3_lo | (src3_hi << 8)
  (SourceEncoding); src2_lo[16:8] = src2[7:0]; src3_lo[24:8] = src3[7:0]; src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src3_hi[51:1] = src3[8:8]; src1_lo[8:8] = src1[7:0]

#### CSEL.u32

Unit `cvt`, architecture 15. Match `0x0210000000000000` under mask `0x039000F100000000`.
- Syntax: `CSEL.u32 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: opcode2[36:1]=CSEL(0); datatype[37:3]=u32(0); opcode1[52:1]=CSEL(1); instruction_class[55:3]=dst32_operands4(4)
- Must be zero: [32:1]
- Fields: cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src3 (virtual) = src3_lo | (src3_hi << 8)
  (SourceEncoding); src2_lo[16:8] = src2[7:0]; src3_lo[24:8] = src3[7:0]; src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src3_hi[51:1] = src3[8:8]; src1_lo[8:8] = src1[7:0]

#### CSEL.v2f16

Unit `cvt`, architecture 15. Match `0x021000A000000000` under mask `0x039000F100000000`.
- Syntax: `CSEL.v2f16 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: opcode2[36:1]=CSEL(0); datatype[37:3]=v2f16(5); opcode1[52:1]=CSEL(1); instruction_class[55:3]=dst32_operands4(4)
- Must be zero: [32:1]
- Fields: cmpf[33:3] cmpf_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src3 (virtual) = src3_lo | (src3_hi << 8)
  (SourceEncoding); src2_lo[16:8] = src2[7:0]; src3_lo[24:8] = src3[7:0]; src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src3_hi[51:1] = src3[8:8]; src1_lo[8:8] = src1[7:0]

#### CSEL.v2s16

Unit `cvt`, architecture 15. Match `0x0210006000000000` under mask `0x039000F100000000`.
- Syntax: `CSEL.v2s16 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: opcode2[36:1]=CSEL(0); datatype[37:3]=v2s16(3); opcode1[52:1]=CSEL(1); instruction_class[55:3]=dst32_operands4(4)
- Must be zero: [32:1]
- Fields: cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src3 (virtual) = src3_lo | (src3_hi << 8)
  (SourceEncoding); src2_lo[16:8] = src2[7:0]; src3_lo[24:8] = src3[7:0]; src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src3_hi[51:1] = src3[8:8]; src1_lo[8:8] = src1[7:0]

#### CSEL.v2u16

Unit `cvt`, architecture 15. Match `0x0210002000000000` under mask `0x039000F100000000`.
- Syntax: `CSEL.v2u16 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: opcode2[36:1]=CSEL(0); datatype[37:3]=v2u16(1); opcode1[52:1]=CSEL(1); instruction_class[55:3]=dst32_operands4(4)
- Must be zero: [32:1]
- Fields: cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src3 (virtual) = src3_lo | (src3_hi << 8)
  (SourceEncoding); src2_lo[16:8] = src2[7:0]; src3_lo[24:8] = src3[7:0]; src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src3_hi[51:1] = src3[8:8]; src1_lo[8:8] = src1[7:0]

#### CUBEFACE1

Unit `cvt`, architecture 15. Match `0x0118000300000000` under mask `0x03980003C0000000`.
- Syntax: `CUBEFACE1 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2{.widen2}{.abs2}{.neg2}`
- Fixed: opcode2[30:4]=CUBEFACE1(12); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Fields: widen2[24:2] widen_m, default none; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; neg2[34:1] neg_m,
  default none; abs2[35:1] abs_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### CUBEFACE2

Unit `cvt`, architecture 15. Match `0x0118000340000000` under mask `0x03980003C0000000`.
- Syntax: `CUBEFACE2 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2{.widen2}{.abs2}{.neg2}`
- Fixed: opcode2[30:4]=CUBEFACE2(13); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Fields: widen2[24:2] widen_m, default none; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; neg2[34:1] neg_m,
  default none; abs2[35:1] abs_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### CUBE_SSEL

Unit `sfu`, architecture 15. Match `0x01180003C0000000` under mask `0x0398000FC3000000`.
- Syntax: `CUBE_SSEL {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2`
- Fixed: coord_select[24:1]=s(0); opcode2[30:4]=CUBE(15); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [25:1], [34:2]
- Fields: widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### CUBE_TSEL

Unit `sfu`, architecture 15. Match `0x01180003C1000000` under mask `0x0398000FC3000000`.
- Syntax: `CUBE_TSEL {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2`
- Fixed: coord_select[24:1]=t(1); opcode2[30:4]=CUBE(15); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [25:1], [34:2]
- Fields: widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### DISCARD.f32

Unit `cvt`, architecture 15. Match `0x02B0000000000000` under mask `0x03FCFF01C3FF0000`.
- Syntax: `DISCARD.f32 {.flow} {.cmpf} : src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=DISCARD(0); operands[51:2]=dst0_operands2(2); subclass[53:2]=dst0(1); instruction_class[55:3]=misc(5)
- Must be zero: [21:5], [30:3], [40:8], [50:1]
- Fields: widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; cmpf[33:3] cmpf_m; neg1[36:1] neg_m, default none;
  abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### DOORBELL

Unit `msg`, architecture 15. Match `0x03390080000000C0` under mask `0xC3FFFFFFFFFFFFFF`.
- Syntax: `DOORBELL {.flow} : `
- Fixed: src0_lo[0:8]=192; sr_count[32:3]=count0(0); opcode2[35:3]=DOORBELL(0); sr_control2[38:1]=read(0);
  sr_control[39:1]=read_or_read_write(1); staging_register_index[40:8]=0; src0_hi[48:1]=1; operands[49:1]=msg_operands01(0);
  opcode1[50:4]=JOB_SIGNAL(14); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6); fau_page_index[62:2]=0
- Must be zero: [8:24]
- Fields: flow[58:4] flow_control_m

#### EUREKA

Unit `msg`, architecture 15. Match `0x03390088000000C0` under mask `0xC3FFFFFFFFFFFFFF`.
- Syntax: `EUREKA {.flow} : `
- Fixed: src0_lo[0:8]=192; sr_count[32:3]=count0(0); opcode2[35:3]=EUREKA(1); sr_control2[38:1]=read(0);
  sr_control[39:1]=read_or_read_write(1); staging_register_index[40:8]=0; src0_hi[48:1]=1; operands[49:1]=msg_operands01(0);
  opcode1[50:4]=JOB_SIGNAL(14); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6); fau_page_index[62:2]=0
- Must be zero: [8:24]
- Fields: flow[58:4] flow_control_m

#### F16_TO_F32

Unit `cvt`, architecture 15. Match `0x00000000004B0000` under mask `0x039E003FEFFFFF00`.
- Syntax: `F16_TO_F32 {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F16_TO_F32(11); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [29:9], [8:8]
- Fields: lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### F32_TO_F16 (alias of FADD.f32)

Unit `fma`, architecture 15. Match `0x009200000000C000` under mask `0x039E00283FFFFF00`.
- Syntax: `F32_TO_F16 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=ADD(0); widen1[26:2]=none(0); widen0[28:2]=none(0); abs2[37:1]=none(0); src1_hi[49:1]=1; datatype[50:3]=f32(4);
  instruction_class[55:3]=dst32_operands2(1); src1_lo[8:8]=192
- Must be zero: [21:5], [35:1]
- Fields: clamp[30:2] clamp_m, default none; round[32:3] round_extended_m, default none, only none/round_up/round_down/round_zero;
  neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width_narrow[53:2]
  dest_width_narrow_m, only h0/h1/h01; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; neg1[36:1] = (none if (round ==
  round_down); else neg) (neg_m); src0_hi[48:1] = src0[8:8]

#### F32_TO_S32

Unit `cvt`, architecture 15. Match `0x00000000004C0000` under mask `0x039E0038CFFFFF00`.
- Syntax: `F32_TO_S32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F32_TO_S32(12); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:2], [35:3], [8:8]
- Fields: widen0[28:2] widen_m, default none; round[32:3] round_integer_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m,
  default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2]
  uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### F32_TO_U32

Unit `cvt`, architecture 15. Match `0x00000000005C0000` under mask `0x039E0038CFFFFF00`.
- Syntax: `F32_TO_U32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F32_TO_U32(28); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:2], [35:3], [8:8]
- Fields: widen0[28:2] widen_m, default none; round[32:3] round_integer_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m,
  default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2]
  uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FABS.f32 (alias of FADD.f32)

Unit `fma`, architecture 15. Match `0x009200900000C000` under mask `0x039E00FF0FFFFF00`.
- Syntax: `FABS.f32 {.flow} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}`
- Fixed: opcode2[16:5]=ADD(0); widen1[26:2]=none(0); round[32:3]=none(0); neg1[36:1]=neg(1); abs1[37:1]=none(0); neg0[38:1]=none(0);
  abs0[39:1]=abs(1); src1_hi[49:1]=1; datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1); src1_lo[8:8]=192
- Must be zero: [21:5], [35:1]
- Fields: widen0[28:2] widen_m, default none; clamp[30:2] clamp_m, default none; dest_register_index[40:8] uint, max 127;
  dest_width_narrow[53:2] dest_width_narrow_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FABS.v2f16 (alias of FADD.v2f16)

Unit `fma`, architecture 15. Match `0x009600900800C000` under mask `0x039E00FF0FFFFF00`.
- Syntax: `FABS.v2f16 {.flow} {.clamp} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=ADD(0); swz1[26:2]=h01(2); round[32:3]=none(0); neg1[36:1]=neg(1); abs1[37:1]=none(0); neg0[38:1]=none(0);
  abs0[39:1]=abs(1); src1_hi[49:1]=1; datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1); src1_lo[8:8]=192
- Must be zero: [21:5], [35:1]
- Fields: swz0[28:2] swiz_m, default h01; clamp[30:2] clamp_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FADD.f32

Unit `fma`, architecture 15. Match `0x0090000000000000` under mask `0x039C000803FF0000`.
- Syntax: `FADD.f32 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=ADD(0); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [35:1]
- Fields: widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; clamp[30:2] clamp_m, default none; round[32:3]
  round_extended_m, default none, only none/round_up/round_down/round_zero/round_odd; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127;
  dest_width_narrow[53:2] dest_width_narrow_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FADD.v2f16

Unit `fma`, architecture 15. Match `0x0094000000000000` under mask `0x039C000803FF0000`.
- Syntax: `FADD.v2f16 {.flow} {.round} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=ADD(0); datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [35:1]
- Fields: swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; clamp[30:2] clamp_m, default none; round[32:3] round_extended_m,
  default none, only none/round_up/round_down/round_zero/round_odd; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none;
  neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FADD_IMM.f32

Unit `fma`, architecture 15. Match `0x0004000000000000` under mask `0x039E000000000000`.
- Syntax: `FADD_IMM.f32 {.flow} : dest{.dest_width}, src0, #imm1w:float`
- Fixed: imm_opcode[49:4]=ADD_IMM_F32(2); instruction_class[55:3]=dst32_operands01(0)
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  imm1w[8:32] float
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FADD_IMM.v2f16

Unit `fma`, architecture 15. Match `0x0002000000000000` under mask `0x039E000000000000`.
- Syntax: `FADD_IMM.v2f16 {.flow} : dest{.dest_width}, src0, #imm1w:float`
- Fixed: imm_opcode[49:4]=ADD_IMM_V2F16(1); instruction_class[55:3]=dst32_operands01(0)
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  imm1w[8:32] V2F16
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FADD_LSCALE.f32

Unit `fma`, architecture 15. Match `0x0090000000090000` under mask `0x039C000803FF0000`.
- Syntax: `FADD_LSCALE.f32 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=FADD_LSCALE(9); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [35:1]
- Fields: widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; clamp[30:2] clamp_m, default none; round[32:3]
  round_extended_m, default none, only none/round_up/round_down/round_zero/round_odd; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127;
  dest_width_narrow[53:2] dest_width_narrow_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FADD_RSCALE.f32 (alias of FMA_RSCALE.f32)

Unit `fma`, architecture 15. Match `0x020200000000D000` under mask `0x039200300000FF00`.
- Syntax: `FADD_RSCALE.f32 {.flow} {.special} {.clamp} : dest{.dest_width}, src0{.abs0}{.neg0}, src2{.neg2}, src3`
- Fixed: neg1[36:1]=none(0); abs1[37:1]=none(0); src1_hi[49:1]=1; opcode1[52:1]=FMA_RSCALE_F32(0);
  instruction_class[55:3]=dst32_operands4(4); src1_lo[8:8]=208
- Fields: neg2[35:1] neg_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint,
  max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: clamp (virtual) = (encoded_clamp_special_round if (encoded_clamp_special_round != n_add); else none) (clamp_m, default none);
  special (virtual) = (n_add if (encoded_clamp_special_round == n_add); else none) (fma_rscale_special_m, only none/n_add); src0 (virtual)
  = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src3
  (virtual) = src3_lo | (src3_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src3_lo[24:8] = src3[7:0];
  encoded_clamp_special_round[32:3] = (n_add if (special == n_add); else clamp) (fma_rscale_32_clamp_special_round_t, only
  none/clamp_0_inf/clamp_m1_1/clamp_0_1/n_add); src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; src3_hi[51:1] = src3[8:8]

#### FATAN_ASSIST.f32

Unit `sfu`, architecture 15. Match `0x00900000000E0000` under mask `0x039C00FFFFFF0000`.
- Syntax: `FATAN_ASSIST.f32 {.flow} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:5]=TABLE(14); opcode3[24:2]=FATAN_ASSIST(0); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:3], [26:14]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FATAN_TABLE.f32

Unit `sfu`, architecture 15. Match `0x00900000010E0000` under mask `0x039C00FFFFFF0000`.
- Syntax: `FATAN_TABLE.f32 {.flow} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:5]=TABLE(14); opcode3[24:2]=FATAN_TABLE(1); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:3], [26:14]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FCLAMP.f32

Unit `cvt`, architecture 15. Match `0x0198000080000000` under mask `0x03980001C0000000`.
- Syntax: `FCLAMP.f32 {.flow} {.sem} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1},
  src2{.widen2}{.abs2}{.neg2}`
- Fixed: datatype_float[30:1]=f32(0); opcode2[31:2]=FCLAMP(1); opcode1[51:2]=MINMAX3(3); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: widen2[24:2] widen_m, default none; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; sem[33:1] sem_m,
  default nan_suppress; neg2[34:1] neg_m, default none; abs2[35:1] abs_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### FCLAMP.v2f16

Unit `cvt`, architecture 15. Match `0x01980000C0000000` under mask `0x03980001C0000000`.
- Syntax: `FCLAMP.v2f16 {.flow} {.sem} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1},
  src2{.swz2}{.abs2}{.neg2}`
- Fixed: datatype_float[30:1]=v2f16(1); opcode2[31:2]=FCLAMP(1); opcode1[51:2]=MINMAX3(3); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: swz2[24:2] swiz_m, default h01; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; sem[33:1] sem_m, default
  nan_suppress; neg2[34:1] neg_m, default none; abs2[35:1] abs_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default
  none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### FCMP.f32 (alias of FCMP_OR.f32)

Unit `cvt`, architecture 15. Match `0x0184000100C00000` under mask `0x039C0001C0FF0000`.
- Syntax: `FCMP.f32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: src2_lo[16:8]=192; datatype[30:3]=f32(4); src2_hi[50:1]=1; opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:2] widen_m, default none; widen0[28:2] widen_m,
  default none; cmpf[33:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FCMP.v2f16 (alias of FCMP_OR.v2f16)

Unit `cvt`, architecture 15. Match `0x0184000140C00000` under mask `0x039C0001C0FF0000`.
- Syntax: `FCMP.v2f16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: src2_lo[16:8]=192; datatype[30:3]=v2f16(5); src2_hi[50:1]=1; opcode1[51:2]=CMP_OR(0);
  instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01;
  cmpf[33:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m,
  default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2]
  uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FCMP_AND.f32

Unit `cvt`, architecture 15. Match `0x0188000100000000` under mask `0x03980001C0000000`.
- Syntax: `FCMP_AND.f32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1},
  src2`
- Fixed: datatype[30:3]=f32(4); opcode1[51:2]=CMP_AND(1); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:2] widen_m, default none; widen0[28:2] widen_m,
  default none; cmpf[33:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### FCMP_AND.v2f16

Unit `cvt`, architecture 15. Match `0x0188000140000000` under mask `0x03980001C0000000`.
- Syntax: `FCMP_AND.v2f16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}, src2`
- Fixed: datatype[30:3]=v2f16(5); opcode1[51:2]=CMP_AND(1); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01;
  cmpf[33:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m,
  default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2]
  uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### FCMP_OR.f32

Unit `cvt`, architecture 15. Match `0x0180000100000000` under mask `0x03980001C0000000`.
- Syntax: `FCMP_OR.f32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2`
- Fixed: datatype[30:3]=f32(4); opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:2] widen_m, default none; widen0[28:2] widen_m,
  default none; cmpf[33:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### FCMP_OR.v2f16

Unit `cvt`, architecture 15. Match `0x0180000140000000` under mask `0x03980001C0000000`.
- Syntax: `FCMP_OR.v2f16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}, src2`
- Fixed: datatype[30:3]=v2f16(5); opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01;
  cmpf[33:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m,
  default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2]
  uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### FCOS_TABLE.u6

Unit `sfu`, architecture 15. Match `0x0000000001850000` under mask `0x039E00FFBFFFFF00`.
- Syntax: `FCOS_TABLE.u6 {.flow} {.offset} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FCOS_TABLE(5); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:5], [31:9], [8:8]
- Fields: offset[30:1] table_sincos_offset_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FEXP.f16 (alias of FPOW.f16)

Unit `sfu`, architecture 15. Match `0x00950000130D00DC` under mask `0x039D00CFFBFF00FF`.
- Syntax: `FEXP.f16 {.flow} : dest{.dest_width_replicate}, src1{.lane1}{.abs1}{.neg1}`
- Fixed: src0_lo[0:8]=220; opcode2[16:5]=FPOW(13); opcode3[24:2]=FPOW(3); lane0[28:1]=h1(1); neg0[38:1]=none(0); abs0[39:1]=none(0);
  src0_hi[48:1]=1; datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:3], [27:1], [29:7]
- Fields: lane1[26:1] lane16_m, default h0; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width_replicate[53:2] dest_width_replicate_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FEXP.f32

Unit `sfu`, architecture 15. Match `0x0090000000080000` under mask `0x039C00CFF3FF0000`.
- Syntax: `FEXP.f32 {.flow} : dest{.dest_width}, src0, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=FEXP(8); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [28:8], [38:2]
- Fields: widen1[26:2] widen_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FEXPF.f32

Unit `sfu`, architecture 15. Match `0x0000000001910000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FEXPF.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FEXPF_F32(17); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FEXP_TABLE.u4

Unit `sfu`, architecture 15. Match `0x00000000018D0000` under mask `0x039E00FE7FFFFF00`.
- Syntax: `FEXP_TABLE.u4 {.flow} {.adj} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FEXP_TABLE(13); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:6], [33:7], [8:8]
- Fields: adj[31:2] fexp_adj_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FLOG.f16

Unit `sfu`, architecture 15. Match `0x0000000001890000` under mask `0x039E003FEFFFFF00`.
- Syntax: `FLOG.f16 {.flow} : dest{.dest_width_replicate}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLOG_F16(9); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [29:9], [8:8]
- Fields: lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width_replicate[53:2] dest_width_replicate_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FLOG.f32

Unit `sfu`, architecture 15. Match `0x0000000001900000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FLOG.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLOG_F32(16); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FLOGD.f32

Unit `sfu`, architecture 15. Match `0x0000000001880000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FLOGD.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLOGD_F32(8); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FLOG_TABLE.f32

Unit `sfu`, architecture 15. Match `0x00000000018C0000` under mask `0x039E00384FFFFF00`.
- Syntax: `FLOG_TABLE.f32 {.flow} {.mode} {.precision} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLOG_TABLE(12); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:1], [35:3], [8:8]
- Fields: widen0[28:2] widen_m, default none; mode[31:2] table_flog_mode_m; precision[33:2] table_flog_precision_m; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FLUSH.f32

Unit `cvt`, architecture 15. Match `0x0000000001000000` under mask `0x039E003C0FFFFF00`.
- Syntax: `FLUSH.f32 {.flow} {.flush_to_zero_mode} {.inf_mode} {.nan_mode} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLUSH_F32(0); opcode1[21:4]=FLOAT(8); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [34:4], [8:8]
- Fields: widen0[28:2] widen_m, default none; nan_mode[30:2] flush_nan_m; flush_to_zero_mode[32:1] flush_ftz_m; inf_mode[33:1]
  flush_inf_m; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FLUSH.v2f16

Unit `cvt`, architecture 15. Match `0x0000000001010000` under mask `0x039E003C0FFFFF00`.
- Syntax: `FLUSH.v2f16 {.flow} {.flush_to_zero_mode} {.inf_mode} {.nan_mode} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLUSH_V2F16(1); opcode1[21:4]=FLOAT(8); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [34:4], [8:8]
- Fields: swz0[28:2] swiz_m, default h01; nan_mode[30:2] flush_nan_m; flush_to_zero_mode[32:1] flush_ftz_m; inf_mode[33:1] flush_inf_m;
  neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FMA.f32

Unit `fma`, architecture 15. Match `0x0100000000000000` under mask `0x0398004000000000`.
- Syntax: `FMA.f32 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1},
  src2{.widen2}{.abs2}{.neg2}`
- Fixed: datatype_float[38:1]=f32(0); opcode1[51:2]=FMA(0); instruction_class[55:3]=dst32_operands3(2)
- Fields: widen2[24:2] widen_m, default none; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; clamp[30:2] clamp_m,
  default none; round[32:2] round_m, default none; neg2[34:1] neg_m, default none; abs2[35:1] abs_m, default none; abs1[37:1] abs_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width_narrow[53:2] dest_width_narrow_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: neg0 (virtual) = none (neg_m, default none); neg1 (virtual) = negX (neg_m, default none); src0 (virtual) = src0_lo | (src0_hi
  << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); src2 (virtual) = src2_lo |
  (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; negX[36:1] = neg0 ^ neg1 (neg_m); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] =
  src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### FMA.v2f16

Unit `fma`, architecture 15. Match `0x0100004000000000` under mask `0x0398004000000000`.
- Syntax: `FMA.v2f16 {.flow} {.round} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1},
  src2{.swz2}{.abs2}{.neg2}`
- Fixed: datatype_float[38:1]=v2f16(1); opcode1[51:2]=FMA(0); instruction_class[55:3]=dst32_operands3(2)
- Fields: swz2[24:2] swiz_m, default h01; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; clamp[30:2] clamp_m, default
  none; round[32:2] round_m, default none; neg2[34:1] neg_m, default none; abs2[35:1] abs_m, default none; abs1[37:1] abs_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: neg0 (virtual) = none (neg_m, default none); neg1 (virtual) = negX (neg_m, default none); src0 (virtual) = src0_lo | (src0_hi
  << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); src2 (virtual) = src2_lo |
  (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; negX[36:1] = neg0 ^ neg1 (neg_m); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] =
  src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### FMAX.f32

Unit `cvt`, architecture 15. Match `0x0090000000030000` under mask `0x039C000D03FF0000`.
- Syntax: `FMAX.f32 {.flow} {.sem} {.clamp} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=MAX(3); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [32:1], [34:2]
- Fields: widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; clamp[30:2] clamp_m, default none; sem[33:1] sem_m,
  default nan_suppress; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m,
  default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2]
  uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FMAX.v2f16

Unit `cvt`, architecture 15. Match `0x0094000000030000` under mask `0x039C000D03FF0000`.
- Syntax: `FMAX.v2f16 {.flow} {.sem} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=MAX(3); datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [32:1], [34:2]
- Fields: swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; clamp[30:2] clamp_m, default none; sem[33:1] sem_m, default
  nan_suppress; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default
  none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FMA_RSCALE.f32

Unit `fma`, architecture 15. Match `0x0200000000000000` under mask `0x0390000000000000`.
- Syntax: `FMA_RSCALE.f32 {.flow} {.special} {.round} {.clamp} : dest{.dest_width}, src0{.abs0}{.neg0}, src1{.abs1}{.neg1}, src2{.neg2},
  src3`
- Fixed: opcode1[52:1]=FMA_RSCALE_F32(0); instruction_class[55:3]=dst32_operands4(4)
- Fields: neg2[35:1] neg_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: clamp (virtual) = (encoded_clamp_special_round if (encoded_clamp_special_round < n_round_zero); else none) (clamp_m, default
  none); round (virtual) = (round_zero if (encoded_clamp_special_round == n_round_zero); else none) (fma_rscale_32_round_m); special
  (virtual) = (n if (encoded_clamp_special_round == n_round_zero); encoded_clamp_special_round & 3 if (encoded_clamp_special_round >
  n_round_zero); else none) (fma_rscale_special_m); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0];
  src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src3 (virtual) =
  src3_lo | (src3_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src3_lo[24:8] = src3[7:0]; encoded_clamp_special_round[32:3] =
  (n_round_zero if ((special == n) && (round == round_zero)); special | 4 if (special != none); else clamp)
  (fma_rscale_32_clamp_special_round_t); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src3_hi[51:1] =
  src3[8:8]; src1_lo[8:8] = src1[7:0]

#### FMIN.f32

Unit `cvt`, architecture 15. Match `0x0090000000020000` under mask `0x039C000D03FF0000`.
- Syntax: `FMIN.f32 {.flow} {.sem} {.clamp} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=MIN(2); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [32:1], [34:2]
- Fields: widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; clamp[30:2] clamp_m, default none; sem[33:1] sem_m,
  default nan_suppress; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m,
  default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2]
  uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FMIN.v2f16

Unit `cvt`, architecture 15. Match `0x0094000000020000` under mask `0x039C000D03FF0000`.
- Syntax: `FMIN.v2f16 {.flow} {.sem} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=MIN(2); datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [32:1], [34:2]
- Fields: swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; clamp[30:2] clamp_m, default none; sem[33:1] sem_m, default
  nan_suppress; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default
  none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FMUL.f32 (alias of FMA.f32)

Unit `fma`, architecture 15. Match `0x0104000000C00000` under mask `0x039C004803FF0000`.
- Syntax: `FMUL.f32 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: src2_lo[16:8]=192; widen2[24:2]=none(0); abs2[35:1]=none(0); datatype_float[38:1]=f32(0); src2_hi[50:1]=1; opcode1[51:2]=FMA(0);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; clamp[30:2] clamp_m, default none; round[32:2] round_m,
  default none; abs1[37:1] abs_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127;
  dest_width_narrow[53:2] dest_width_narrow_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: neg0 (virtual) = none (neg_m, default none); neg1 (virtual) = negX (neg_m, default none); src0 (virtual) = src0_lo | (src0_hi
  << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); neg2[34:1] = (none if
  (round == round_down); else neg) (neg_m); negX[36:1] = neg0 ^ neg1 (neg_m); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src1_lo[8:8] = src1[7:0]

#### FMUL.v2f16 (alias of FMA.v2f16)

Unit `fma`, architecture 15. Match `0x0104004002C00000` under mask `0x039C004803FF0000`.
- Syntax: `FMUL.v2f16 {.flow} {.round} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: src2_lo[16:8]=192; swz2[24:2]=h01(2); abs2[35:1]=none(0); datatype_float[38:1]=v2f16(1); src2_hi[50:1]=1; opcode1[51:2]=FMA(0);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; clamp[30:2] clamp_m, default none; round[32:2] round_m, default
  none; abs1[37:1] abs_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: neg0 (virtual) = none (neg_m, default none); neg1 (virtual) = negX (neg_m, default none); src0 (virtual) = src0_lo | (src0_hi
  << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); neg2[34:1] = (none if
  (round == round_down); else neg) (neg_m); negX[36:1] = neg0 ^ neg1 (neg_m); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src1_lo[8:8] = src1[7:0]

#### FMUL_CSLICE

Unit `fma`, architecture 15. Match `0x00940000000A0000` under mask `0x039C003FEFFF0000`.
- Syntax: `FMUL_CSLICE {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}, src1`
- Fixed: opcode2[16:5]=MUL(10); datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:7], [29:9]
- Fields: lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FMUL_RSCALE.f32 (alias of FMA_RSCALE.f32)

Unit `fma`, architecture 15. Match `0x0204000800C00000` under mask `0x0394000800FF0000`.
- Syntax: `FMUL_RSCALE.f32 {.flow} {.special} {.round} {.clamp} : dest{.dest_width}, src0{.abs0}{.neg0}, src1{.abs1}{.neg1}, src3`
- Fixed: src2_lo[16:8]=192; neg2[35:1]=neg(1); src2_hi[50:1]=1; opcode1[52:1]=FMA_RSCALE_F32(0);
  instruction_class[55:3]=dst32_operands4(4)
- Fields: neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: clamp (virtual) = (encoded_clamp_special_round if (encoded_clamp_special_round < n_round_zero); else none) (clamp_m, default
  none); round (virtual) = (round_zero if (encoded_clamp_special_round == n_round_zero); else none) (fma_rscale_32_round_m); special
  (virtual) = (n if (encoded_clamp_special_round == n_round_zero); encoded_clamp_special_round & 3 if (encoded_clamp_special_round >
  n_round_zero); else none) (fma_rscale_special_m, only none/n/left); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding);
  src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); src3 (virtual) = src3_lo | (src3_hi << 8)
  (SourceEncoding); src3_lo[24:8] = src3[7:0]; encoded_clamp_special_round[32:3] = (n_round_zero if ((special == n) && (round ==
  round_zero)); special | 4 if (special != none); else clamp) (fma_rscale_32_clamp_special_round_t, only
  none/clamp_0_inf/clamp_m1_1/clamp_0_1/n_round_zero/n/left); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src3_hi[51:1] =
  src3[8:8]; src1_lo[8:8] = src1[7:0]

#### FMUL_SLICE.f32

Unit `fma`, architecture 15. Match `0x00900000000A0000` under mask `0x039C00FFFFFF0000`.
- Syntax: `FMUL_SLICE.f32 {.flow} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:5]=MUL(10); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:19]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FNEG.f32 (alias of FADD.f32)

Unit `fma`, architecture 15. Match `0x009200500000C000` under mask `0x039E007F0FFFFF00`.
- Syntax: `FNEG.f32 {.flow} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}`
- Fixed: opcode2[16:5]=ADD(0); widen1[26:2]=none(0); round[32:3]=none(0); neg1[36:1]=neg(1); abs1[37:1]=none(0); neg0[38:1]=neg(1);
  src1_hi[49:1]=1; datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1); src1_lo[8:8]=192
- Must be zero: [21:5], [35:1]
- Fields: widen0[28:2] widen_m, default none; clamp[30:2] clamp_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width_narrow[53:2] dest_width_narrow_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FNEG.v2f16 (alias of FADD.v2f16)

Unit `fma`, architecture 15. Match `0x009600500800C000` under mask `0x039E007F0FFFFF00`.
- Syntax: `FNEG.v2f16 {.flow} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}`
- Fixed: opcode2[16:5]=ADD(0); swz1[26:2]=h01(2); round[32:3]=none(0); neg1[36:1]=neg(1); abs1[37:1]=none(0); neg0[38:1]=neg(1);
  src1_hi[49:1]=1; datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1); src1_lo[8:8]=192
- Must be zero: [21:5], [35:1]
- Fields: swz0[28:2] swiz_m, default h01; clamp[30:2] clamp_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FPCLASS.f16

Unit `sfu`, architecture 15. Match `0x00000000018B0000` under mask `0x039E003FEFFFFF00`.
- Syntax: `FPCLASS.f16 {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FPCLASS_F16(11); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [29:9], [8:8]
- Fields: lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FPCLASS.f32

Unit `sfu`, architecture 15. Match `0x00000000018A0000` under mask `0x039E003FFFFFFF00`.
- Syntax: `FPCLASS.f32 {.flow} : dest{.dest_width}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FPCLASS_F32(10); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:13], [8:8]
- Fields: neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FPOW.f16

Unit `sfu`, architecture 15. Match `0x00940000030D0000` under mask `0x039C000FEBFF0000`.
- Syntax: `FPOW.f16 {.flow} : dest{.dest_width_replicate}, src0{.lane0}{.abs0}{.neg0}, src1{.lane1}{.abs1}{.neg1}`
- Fixed: opcode2[16:5]=FPOW(13); opcode3[24:2]=FPOW(3); datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:3], [27:1], [29:7]
- Fields: lane1[26:1] lane16_m, default h0; lane0[28:1] lane16_m, default h0; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default
  none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8] uint, max 127;
  dest_width_replicate[53:2] dest_width_replicate_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FPOW_SC_APPLY

Unit `sfu`, architecture 15. Match `0x00900000010D0000` under mask `0x039C00FFFFFF0000`.
- Syntax: `FPOW_SC_APPLY {.flow} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:5]=FPOW(13); opcode3[24:2]=FPOW_SC_APPLY(1); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:3], [26:14]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FPOW_SC_DET.f32

Unit `sfu`, architecture 15. Match `0x00900000000D0000` under mask `0x039C00FFFF3F0000`.
- Syntax: `FPOW_SC_DET.f32 {.flow} {.func} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:5]=FPOW(13); opcode3[24:2]=FPOW_SC_DET(0); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:1], [26:14]
- Fields: func[22:2] fpow_sc_det_function_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FRCBRT_APPROX_A.f32

Unit `sfu`, architecture 15. Match `0x0000000001C00000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FRCBRT_APPROX_A.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCBRT_APPROX_A(0); opcode1[21:4]=FRCBRT(14); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FRCBRT_APPROX_B.f32

Unit `sfu`, architecture 15. Match `0x0000000001C10000` under mask `0x039E00FFFFFFFF00`.
- Syntax: `FRCBRT_APPROX_B.f32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FRCBRT_APPROX_B(1); opcode1[21:4]=FRCBRT(14); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:15], [8:8]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FRCBRT_APPROX_C.f32

Unit `sfu`, architecture 15. Match `0x0000000001C20000` under mask `0x039E00FFFFFFFF00`.
- Syntax: `FRCBRT_APPROX_C.f32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FRCBRT_APPROX_C(2); opcode1[21:4]=FRCBRT(14); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:15], [8:8]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FRCP.f16

Unit `sfu`, architecture 15. Match `0x0000000001810000` under mask `0x039E003FEFFFFF00`.
- Syntax: `FRCP.f16 {.flow} : dest{.dest_width_replicate}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCP_F16(1); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [29:9], [8:8]
- Fields: lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width_replicate[53:2] dest_width_replicate_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FRCP.f32

Unit `sfu`, architecture 15. Match `0x0000000001800000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FRCP.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCP_F32(0); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FRCP_APPROX.f32

Unit `sfu`, architecture 15. Match `0x00000000018E0000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FRCP_APPROX.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCP_APPROX(14); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FREXPE.f32

Unit `cvt`, architecture 15. Match `0x0000000001220000` under mask `0x039E00FB0FFFFF00`.
- Syntax: `FREXPE.f32 {.flow} {.special} {.neg_result} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=FREXPE_F32(2); opcode1[21:4]=FREXP(9); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [32:2], [35:5], [8:8]
- Fields: widen0[28:2] widen_m, default none; special[30:2] frexp_special_m, default none; neg_result[34:1] neg_m, default none;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FREXPM.f32

Unit `cvt`, architecture 15. Match `0x0000000001200000` under mask `0x039E003F0FFFFF00`.
- Syntax: `FREXPM.f32 {.flow} {.special} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FREXPM_F32(0); opcode1[21:4]=FREXP(9); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [32:6], [8:8]
- Fields: widen0[28:2] widen_m, default none; special[30:2] frexp_special_m, default none; neg0[38:1] neg_m, default none; abs0[39:1]
  abs_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FROUND.f32

Unit `fma`, architecture 15. Match `0x00600000004D0000` under mask `0x03FE0038FFFFFF00`.
- Syntax: `FROUND.f32 {.flow} {.round} : dest{.dest_width}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FROUND_F32(13); opcode1[21:4]=CONVERT(2); widen0[28:2]=none(0); imm_opcode[49:4]=NON_WIDE_IMM(0);
  dest_width[53:2]=none(3); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:2], [35:3], [8:8]
- Fields: round[32:3] round_integer_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FRSQ.f16

Unit `sfu`, architecture 15. Match `0x0000000001830000` under mask `0x039E003FEFFFFF00`.
- Syntax: `FRSQ.f16 {.flow} : dest{.dest_width_replicate}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRSQ_F16(3); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [29:9], [8:8]
- Fields: lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width_replicate[53:2] dest_width_replicate_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FRSQ.f32

Unit `sfu`, architecture 15. Match `0x0000000001820000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FRSQ.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRSQ_F32(2); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FRSQ_APPROX.f32

Unit `sfu`, architecture 15. Match `0x00000000018F0000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FRSQ_APPROX.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRSQ_APPROX(15); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FSINCOS.f32

Unit `sfu`, architecture 15. Match `0x00900000020E0000` under mask `0x039C00FFBFFF0000`.
- Syntax: `FSINCOS.f32 {.flow} {.operation} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:5]=TABLE(14); opcode3[24:2]=FSINCOS(2); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:3], [26:4], [31:9]
- Fields: operation[30:1] table_sincos_operation_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### FSINCOS_OFFSET.u6

Unit `sfu`, architecture 15. Match `0x0000000001860000` under mask `0x039E00FFBFFFFF00`.
- Syntax: `FSINCOS_OFFSET.u6 {.flow} {.scale} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FSINCOS_OFFSET(6); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:5], [31:9], [8:8]
- Fields: scale[30:1] table_sincos_scale_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FSIN_TABLE.u6

Unit `sfu`, architecture 15. Match `0x0000000001840000` under mask `0x039E00FFBFFFFF00`.
- Syntax: `FSIN_TABLE.u6 {.flow} {.offset} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FSIN_TABLE(4); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:5], [31:9], [8:8]
- Fields: offset[30:1] table_sincos_offset_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### FSQRT.f32

Unit `sfu`, architecture 15. Match `0x0000000001870000` under mask `0x039E003FCFFFFF00`.
- Syntax: `FSQRT.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FSQRT_F32(7); opcode1[21:4]=TABLE(12); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:8], [8:8]
- Fields: widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### IABS.s32

Unit `cvt`, architecture 15. Match `0x0000000000280000` under mask `0x039E000FFFFFFF00`.
- Syntax: `IABS.s32 {.flow} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=IABS_S32(8); opcode1[21:4]=MOV(1); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:11], [8:8]
- Fields: widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### IABS.v2s16

Unit `cvt`, architecture 15. Match `0x0000000000290000` under mask `0x039E000FFFFFFF00`.
- Syntax: `IABS.v2s16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=IABS_V2S16(9); opcode1[21:4]=MOV(1); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:11], [8:8]
- Fields: swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### IADD.s32

Unit `cvt`, architecture 15. Match `0x0088000000000000` under mask `0x039C000FC1FF0000`.
- Syntax: `IADD.s32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=ADD(0); datatype[50:3]=s32(2); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IADD.s64

Unit `cvt`, architecture 15. Match `0x0298000000000000` under mask `0x03FC000FC3FF0000`.
- Syntax: `IADD.s64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=ADD(0); saturate[25:1]=none(0); operands[51:2]=dst64_operands2_s64(3); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Must be zero: [21:4], [30:6], [50:1]
- Fields: widen1[26:4] widen_int_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3/w0;
  dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IADD.u32

Unit `cvt`, architecture 15. Match `0x0080000000000000` under mask `0x039C000FC1FF0000`.
- Syntax: `IADD.u32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=ADD(0); datatype[50:3]=u32(0); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IADD.u64

Unit `cvt`, architecture 15. Match `0x0290000000000000` under mask `0x03FC000FC3FF0000`.
- Syntax: `IADD.u64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=ADD(0); saturate[25:1]=none(0); operands[51:2]=dst64_operands2_u64(2); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Must be zero: [21:4], [30:6], [50:1]
- Fields: widen1[26:4] widen_int_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3/w0;
  dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IADD.v2s16

Unit `cvt`, architecture 15. Match `0x008C000000000000` under mask `0x039C000FC1FF0000`.
- Syntax: `IADD.v2s16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:5]=ADD(0); datatype[50:3]=v2s16(3); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; swz1[26:4] swiz_int_m, default h01; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IADD.v2u16

Unit `cvt`, architecture 15. Match `0x0084000000000000` under mask `0x039C000FC1FF0000`.
- Syntax: `IADD.v2u16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:5]=ADD(0); datatype[50:3]=v2u16(1); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; swz1[26:4] swiz_int_m, default h01; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IADDC.u32

Unit `cvt`, architecture 15. Match `0x0118000000000000` under mask `0x039800FFFB000000`.
- Syntax: `IADDC.u32 {.flow} {.return_carry} : dest{.dest_width}, src0, src1, src2`
- Fixed: opcode3[24:2]=IADDC(0); opcode2[30:4]=MULTI(0); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [27:3], [34:6]
- Fields: return_carry[26:1] iaddc_return_carry_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### IADD_IMM.i32

Unit `cvt`, architecture 15. Match `0x000C000000000000` under mask `0x039E000000000000`.
- Syntax: `IADD_IMM.i32 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: imm_opcode[49:4]=ADD_IMM_I32(6); instruction_class[55:3]=dst32_operands01(0)
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  imm1w[8:32] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### IADD_IMM.v2i16

Unit `cvt`, architecture 15. Match `0x000A000000000000` under mask `0x039E000000000000`.
- Syntax: `IADD_IMM.v2i16 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: imm_opcode[49:4]=ADD_IMM_V2I16(5); instruction_class[55:3]=dst32_operands01(0)
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  imm1w[8:32] V2I16
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ICMP.s32 (alias of ICMP_OR.s32)

Unit `cvt`, architecture 15. Match `0x0184000080C00000` under mask `0x039C0001C0FF0000`.
- Syntax: `ICMP.s32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: src2_lo[16:8]=192; datatype[30:3]=s32(2); src2_hi[50:1]=1; opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP.u32 (alias of ICMP_OR.u32)

Unit `cvt`, architecture 15. Match `0x0184000000C00000` under mask `0x039C0001C0FF0000`.
- Syntax: `ICMP.u32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: src2_lo[16:8]=192; datatype[30:3]=u32(0); src2_hi[50:1]=1; opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP.v2s16 (alias of ICMP_OR.v2s16)

Unit `cvt`, architecture 15. Match `0x01840000C0C00000` under mask `0x039C0001C0FF0000`.
- Syntax: `ICMP.v2s16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: src2_lo[16:8]=192; datatype[30:3]=v2s16(3); src2_hi[50:1]=1; opcode1[51:2]=CMP_OR(0);
  instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:4] swiz_int_m, default h01; cmpf[33:3] cmpf_m, only
  eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP.v2u16 (alias of ICMP_OR.v2u16)

Unit `cvt`, architecture 15. Match `0x0184000040C00000` under mask `0x039C0001C0FF0000`.
- Syntax: `ICMP.v2u16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: src2_lo[16:8]=192; datatype[30:3]=v2u16(1); src2_hi[50:1]=1; opcode1[51:2]=CMP_OR(0);
  instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:4] swiz_int_m, default h01; cmpf[33:3] cmpf_m, only
  eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_AND.s32

Unit `cvt`, architecture 15. Match `0x0188000080000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_AND.s32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: datatype[30:3]=s32(2); opcode1[51:2]=CMP_AND(1); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_AND.u32

Unit `cvt`, architecture 15. Match `0x0188000000000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_AND.u32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: datatype[30:3]=u32(0); opcode1[51:2]=CMP_AND(1); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_AND.v2s16

Unit `cvt`, architecture 15. Match `0x01880000C0000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_AND.v2s16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2`
- Fixed: datatype[30:3]=v2s16(3); opcode1[51:2]=CMP_AND(1); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:4] swiz_int_m, default h01; cmpf[33:3] cmpf_m, only
  eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_AND.v2u16

Unit `cvt`, architecture 15. Match `0x0188000040000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_AND.v2u16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2`
- Fixed: datatype[30:3]=v2u16(1); opcode1[51:2]=CMP_AND(1); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:4] swiz_int_m, default h01; cmpf[33:3] cmpf_m, only
  eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_MULTI.s32

Unit `cvt`, architecture 15. Match `0x0190000080000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_MULTI.s32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: datatype_signed_unsigned_int[30:2]=s32(2); opcode2[32:1]=CMP_MULTI(0); opcode1[51:2]=MISC(2);
  instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_MULTI.u32

Unit `cvt`, architecture 15. Match `0x0190000000000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_MULTI.u32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: datatype_signed_unsigned_int[30:2]=u32(0); opcode2[32:1]=CMP_MULTI(0); opcode1[51:2]=MISC(2);
  instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; cmpf[33:3]
  cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max
  127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_OR.s32

Unit `cvt`, architecture 15. Match `0x0180000080000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_OR.s32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: datatype[30:3]=s32(2); opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_OR.u32

Unit `cvt`, architecture 15. Match `0x0180000000000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_OR.u32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: datatype[30:3]=u32(0); opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; widen1[26:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; cmpf[33:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_OR.v2s16

Unit `cvt`, architecture 15. Match `0x01800000C0000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_OR.v2s16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2`
- Fixed: datatype[30:3]=v2s16(3); opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:4] swiz_int_m, default h01; cmpf[33:3] cmpf_m, only
  eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ICMP_OR.v2u16

Unit `cvt`, architecture 15. Match `0x0180000040000000` under mask `0x03980001C0000000`.
- Syntax: `ICMP_OR.v2u16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2`
- Fixed: datatype[30:3]=v2u16(1); opcode1[51:2]=CMP_OR(0); instruction_class[55:3]=dst32_operands3cmp(3)
- Fields: result_type[24:2] cmp_result_type_m, default i1, only i1/f1/m1; swz1[26:4] swiz_int_m, default h01; cmpf[33:3] cmpf_m, only
  eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### IDPADD.v4s8

Unit `fma`, architecture 15. Match `0x0118000100000000` under mask `0x039800FFF1000000`.
- Syntax: `IDPADD.v4s8 {.flow} {.saturate} : dest{.dest_width}, src0{.unsigned0}, src1{.unsigned1}, src2`
- Fixed: signedness[24:1]=op_signed(0); opcode2[30:4]=IDPADD_V4I8(4); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [28:2], [34:6]
- Fields: saturate[25:1] saturate_m, default none; unsigned0[26:1] v4u8_m; unsigned1[27:1] v4u8_m; dest_register_index[40:8] uint, max
  127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### IDPADD.v4u8

Unit `fma`, architecture 15. Match `0x0118000101000000` under mask `0x039800FFFD000000`.
- Syntax: `IDPADD.v4u8 {.flow} {.saturate} : dest{.dest_width}, src0, src1, src2`
- Fixed: signedness[24:1]=op_unsigned(1); opcode2[30:4]=IDPADD_V4I8(4); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [26:4], [34:6]
- Fields: saturate[25:1] saturate_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### IMUL.s32

Unit `sfu`, architecture 15. Match `0x00880000000A0000` under mask `0x039C000FC1FF0000`.
- Syntax: `IMUL.s32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=MUL(10); datatype[50:3]=s32(2); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IMUL.s64

Unit `sfu`, architecture 15. Match `0x02980000000A0000` under mask `0x03FC000FC3FF0000`.
- Syntax: `IMUL.s64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=MUL(10); operands[51:2]=dst64_operands2_s64(3); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Must be zero: [21:5], [30:6], [50:1]
- Fields: widen1[26:4] widen_int_m, only h0/h1/b0/b1/b2/b3/w0; widen0[36:4] widen_int_m, only h0/h1/b0/b1/b2/b3/w0;
  dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IMUL.u32

Unit `sfu`, architecture 15. Match `0x00800000000A0000` under mask `0x039C000FC1FF0000`.
- Syntax: `IMUL.u32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=MUL(10); datatype[50:3]=u32(0); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IMUL.u64

Unit `sfu`, architecture 15. Match `0x02900000000A0000` under mask `0x03FC000FC3FF0000`.
- Syntax: `IMUL.u64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=MUL(10); operands[51:2]=dst64_operands2_u64(2); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Must be zero: [21:5], [30:6], [50:1]
- Fields: widen1[26:4] widen_int_m, only h0/h1/b0/b1/b2/b3/w0; widen0[36:4] widen_int_m, only h0/h1/b0/b1/b2/b3/w0;
  dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IMUL.v2s16

Unit `sfu`, architecture 15. Match `0x008C0000000A0000` under mask `0x039C000FC1FF0000`.
- Syntax: `IMUL.v2s16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:5]=MUL(10); datatype[50:3]=v2s16(3); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; swz1[26:4] swiz_int_m, default h01; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IMUL.v2u16

Unit `sfu`, architecture 15. Match `0x00840000000A0000` under mask `0x039C000FC1FF0000`.
- Syntax: `IMUL.v2u16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:5]=MUL(10); datatype[50:3]=v2u16(1); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; swz1[26:4] swiz_int_m, default h01; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IMUL.v4s8

Unit `sfu`, architecture 15. Match `0x009C0000000A0000` under mask `0x039C000FC1FF0000`.
- Syntax: `IMUL.v4s8 {.flow} {.saturate} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:5]=MUL(10); datatype[50:3]=v4s8(7); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; lanes1[26:4] lanes_int_m, default b0123; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### IMUL.v4u8

Unit `sfu`, architecture 15. Match `0x00980000000A0000` under mask `0x039C000FC1FF0000`.
- Syntax: `IMUL.v4u8 {.flow} {.saturate} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:5]=MUL(10); datatype[50:3]=v4u8(6); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; lanes1[26:4] lanes_int_m, default b0123; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ISUB.s32

Unit `cvt`, architecture 15. Match `0x0088000000010000` under mask `0x039C000FC1FF0000`.
- Syntax: `ISUB.s32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=SUB(1); datatype[50:3]=s32(2); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ISUB.s64

Unit `cvt`, architecture 15. Match `0x0298000000010000` under mask `0x03FC000FC3FF0000`.
- Syntax: `ISUB.s64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=SUB(1); saturate[25:1]=none(0); operands[51:2]=dst64_operands2_s64(3); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Must be zero: [21:4], [30:6], [50:1]
- Fields: widen1[26:4] widen_int_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3/w0;
  dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ISUB.u32

Unit `cvt`, architecture 15. Match `0x0080000000010000` under mask `0x039C000FC1FF0000`.
- Syntax: `ISUB.u32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=SUB(1); datatype[50:3]=u32(0); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ISUB.u64

Unit `cvt`, architecture 15. Match `0x0290000000010000` under mask `0x03FC000FC3FF0000`.
- Syntax: `ISUB.u64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:5]=SUB(1); saturate[25:1]=none(0); operands[51:2]=dst64_operands2_u64(2); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Must be zero: [21:4], [30:6], [50:1]
- Fields: widen1[26:4] widen_int_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3/w0;
  dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ISUB.v2s16

Unit `cvt`, architecture 15. Match `0x008C000000010000` under mask `0x039C000FC1FF0000`.
- Syntax: `ISUB.v2s16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:5]=SUB(1); datatype[50:3]=v2s16(3); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; swz1[26:4] swiz_int_m, default h01; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ISUB.v2u16

Unit `cvt`, architecture 15. Match `0x0084000000010000` under mask `0x039C000FC1FF0000`.
- Syntax: `ISUB.v2u16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:5]=SUB(1); datatype[50:3]=v2u16(1); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:4], [30:6]
- Fields: saturate[25:1] saturate_m, default none; swz1[26:4] swiz_int_m, default h01; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### ISUBB.u32

Unit `cvt`, architecture 15. Match `0x0118000001000000` under mask `0x039800FFFB000000`.
- Syntax: `ISUBB.u32 {.flow} {.return_carry} : dest{.dest_width}, src0, src1, src2`
- Fixed: opcode3[24:2]=ISUBB(1); opcode2[30:4]=MULTI(0); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [27:3], [34:6]
- Fields: return_carry[26:1] iaddc_return_carry_m, default none; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### JUMP

Unit `cvt`, architecture 15. Match `0x02B00000800F0000` under mask `0x03FCFF07FFFF0000`.
- Syntax: `JUMP {.flow} {.conservative} {.not} {.address_mode} : src0{.combine}, src1`
- Fixed: opcode2[16:5]=JUMP(15); address_mode[31:1]=absolute(1); operands[51:2]=dst0_operands2(2); subclass[53:2]=dst0(1);
  instruction_class[55:3]=misc(5)
- Must be zero: [21:10], [32:3], [40:8], [50:1]
- Fields: conservative[35:1] branch_conservative_m, default none; not[36:1] branch_negate_m, default none; combine[37:3] branch_combine_m,
  default none; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### JUMP_EX

Unit `cvt`, architecture 15. Match `0x02A8000000000000` under mask `0x03F8FF00FF000000`.
- Syntax: `JUMP_EX {.flow} {.conservative} {.not} {.stack_mode} {.diverge} : src0{.combine}, src1, src2`
- Fixed: opcode1[24:2]=JUMP_EX(0); operands[51:2]=dst0_operands3(1); subclass[53:2]=dst0(1); instruction_class[55:3]=misc(5)
- Must be zero: [26:6], [40:8]
- Fields: diverge[32:1] jump_divergence_mode_m, default none; stack_mode[33:2] jump_stack_mode_m, default none; conservative[35:1]
  branch_conservative_m, default none; not[36:1] branch_negate_m, default none; combine[37:3] branch_combine_m, default none; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### KABOOM

Unit `msg`, architecture 15. Match `0x033900B8000000C0` under mask `0xC3FFFFFFFFFFFFFF`.
- Syntax: `KABOOM {.flow} : `
- Fixed: src0_lo[0:8]=192; sr_count[32:3]=count0(0); opcode2[35:3]=KABOOM(7); sr_control2[38:1]=read(0);
  sr_control[39:1]=read_or_read_write(1); staging_register_index[40:8]=0; src0_hi[48:1]=1; operands[49:1]=msg_operands01(0);
  opcode1[50:4]=JOB_SIGNAL(14); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6); fau_page_index[62:2]=0
- Must be zero: [8:24]
- Fields: flow[58:4] flow_control_m

#### LDEXP.f32

Unit `fma`, architecture 15. Match `0x0090000000060000` under mask `0x039C0038CFFF0000`.
- Syntax: `LDEXP.f32 {.flow} {.round} {.inf} : dest{.dest_width}, src0{.abs0}{.neg0}, src1`
- Fixed: opcode2[16:5]=LDEXP(6); datatype[50:3]=f32(4); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:7], [30:2], [35:3]
- Fields: inf[28:2] ldexp_inf_m, default none; round[32:3] round_extended_m, default none, only
  none/round_up/round_down/round_zero/round_na; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LDEXP.v2f16

Unit `fma`, architecture 15. Match `0x0094000000060000` under mask `0x039C0038CFFF0000`.
- Syntax: `LDEXP.v2f16 {.flow} {.round} {.inf} : dest{.dest_width}, src0{.abs0}{.neg0}, src1`
- Fixed: opcode2[16:5]=LDEXP(6); datatype[50:3]=v2f16(5); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:7], [30:2], [35:3]
- Fields: inf[28:2] ldexp_inf_m, default none; round[32:3] round_extended_m, default none, only
  none/round_up/round_down/round_zero/round_na; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:8]
  uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_ATTR

Unit `msg`, architecture 15. Match `0x03C8000000000000` under mask `0x03F800F808000000`.
- Syntax: `LD_ATTR {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0, src1, src2`
- Fixed: opcode2[35:3]=LD_ATTR(0); sr_control[39:1]=write(0); opcode1[51:3]=ATTR(1); subclass[54:1]=msg_operands3_or_var_tex(1);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:1], [38:1]
- Fields: register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; sr_count[32:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_ATTR_IMM

Unit `msg`, architecture 15. Match `0x0384000000000000` under mask `0x03FC00F808000000`.
- Syntax: `LD_ATTR_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0, src1, #attribute_index:uint,
  #attribute_table_index:uint`
- Fixed: opcode2[35:3]=LD_ATTR(0); sr_control[39:1]=write(0); opcode1[50:4]=ATTR_IMM(1); subclass[54:1]=msg_operands2(0);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:1], [38:1]
- Fields: attribute_index[20:4] uint; register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m, default none;
  message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: attribute_table_index (virtual) = (encoded_attribute_table_index | 60 if ((encoded_attribute_table_index & 12) == 12); else
  encoded_attribute_table_index) (uint); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1
  (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); encoded_attribute_table_index[16:4] = attribute_table_index & 15; sr_count[32:3]
  = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] =
  src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED.i128

Unit `msg`, architecture 15. Match `0x03F8001C00000000` under mask `0x03F800BF38000000`.
- Syntax: `LD_CHECKED.i128 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: sr_count[32:3]=count4(4); memory_width_large[35:2]=i128(3); sr_control[39:1]=write(0); opcode1[51:3]=LD_CHECKED(7);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED.i16

Unit `msg`, architecture 15. Match `0x03F8000900000000` under mask `0x03F800BF38000000`.
- Syntax: `LD_CHECKED.i16 {.message_slot_index} {.flow} {.oob_mode} {.access} {.lane} : sw(out), src0, src1, src2`
- Fixed: lane (virtual)=h0(0); sr_count[32:3]=count1(1); memory_width_small[35:2]=i16(1); sr_control[39:1]=write(0);
  opcode1[51:3]=LD_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED.i24

Unit `msg`, architecture 15. Match `0x03F8001100000000` under mask `0x03F800BF38000000`.
- Syntax: `LD_CHECKED.i24 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i24(2); sr_control[39:1]=write(0); opcode1[51:3]=LD_CHECKED(7);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED.i32

Unit `msg`, architecture 15. Match `0x03F8001900000000` under mask `0x03F800BF38000000`.
- Syntax: `LD_CHECKED.i32 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i32(3); sr_control[39:1]=write(0); opcode1[51:3]=LD_CHECKED(7);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED.i48

Unit `msg`, architecture 15. Match `0x03F8000200000000` under mask `0x03F800BF38000000`.
- Syntax: `LD_CHECKED.i48 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i48(0); sr_control[39:1]=write(0); opcode1[51:3]=LD_CHECKED(7);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED.i64

Unit `msg`, architecture 15. Match `0x03F8000A00000000` under mask `0x03F800BF38000000`.
- Syntax: `LD_CHECKED.i64 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i64(1); sr_control[39:1]=write(0); opcode1[51:3]=LD_CHECKED(7);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED.i8

Unit `msg`, architecture 15. Match `0x03F8000100000000` under mask `0x03F800BF38000000`.
- Syntax: `LD_CHECKED.i8 {.message_slot_index} {.flow} {.oob_mode} {.access} {.lane} : sw(out), src0, src1, src2`
- Fixed: lane (virtual)=b0(0); sr_count[32:3]=count1(1); memory_width_small[35:2]=i8(0); sr_control[39:1]=write(0);
  opcode1[51:3]=LD_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED.i96

Unit `msg`, architecture 15. Match `0x03F8001300000000` under mask `0x03F800BF38000000`.
- Syntax: `LD_CHECKED.i96 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: sr_count[32:3]=count3(3); memory_width_large[35:2]=i96(2); sr_control[39:1]=write(0); opcode1[51:3]=LD_CHECKED(7);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_CHECKED_IMM.i128

Unit `msg`, architecture 15. Match `0x0302001C00000000` under mask `0x03FA009F00000000`.
- Syntax: `LD_CHECKED_IMM.i128 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count4(4); memory_width_large[35:2]=i128(3); sr_control[39:1]=write(0); operands[49:1]=msg_operands2_src02(1);
  opcode1[51:3]=LD_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### LD_CHECKED_IMM.i16

Unit `msg`, architecture 15. Match `0x0302000900000000` under mask `0x03FA009F00000000`.
- Syntax: `LD_CHECKED_IMM.i16 {.message_slot_index} {.flow} {.oob_mode} {.access} {.lane} : sw(out), src0, #offset:uint, src2`
- Fixed: lane (virtual)=h0(0); sr_count[32:3]=count1(1); memory_width_small[35:2]=i16(1); sr_control[39:1]=write(0);
  operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=LD_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### LD_CHECKED_IMM.i24

Unit `msg`, architecture 15. Match `0x0302001100000000` under mask `0x03FA009F00000000`.
- Syntax: `LD_CHECKED_IMM.i24 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i24(2); sr_control[39:1]=write(0); operands[49:1]=msg_operands2_src02(1);
  opcode1[51:3]=LD_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### LD_CHECKED_IMM.i32

Unit `msg`, architecture 15. Match `0x0302001900000000` under mask `0x03FA009F00000000`.
- Syntax: `LD_CHECKED_IMM.i32 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i32(3); sr_control[39:1]=write(0); operands[49:1]=msg_operands2_src02(1);
  opcode1[51:3]=LD_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### LD_CHECKED_IMM.i48

Unit `msg`, architecture 15. Match `0x0302000200000000` under mask `0x03FA009F00000000`.
- Syntax: `LD_CHECKED_IMM.i48 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i48(0); sr_control[39:1]=write(0); operands[49:1]=msg_operands2_src02(1);
  opcode1[51:3]=LD_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### LD_CHECKED_IMM.i64

Unit `msg`, architecture 15. Match `0x0302000A00000000` under mask `0x03FA009F00000000`.
- Syntax: `LD_CHECKED_IMM.i64 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i64(1); sr_control[39:1]=write(0); operands[49:1]=msg_operands2_src02(1);
  opcode1[51:3]=LD_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### LD_CHECKED_IMM.i8

Unit `msg`, architecture 15. Match `0x0302000100000000` under mask `0x03FA009F00000000`.
- Syntax: `LD_CHECKED_IMM.i8 {.message_slot_index} {.flow} {.oob_mode} {.access} {.lane} : sw(out), src0, #offset:uint, src2`
- Fixed: lane (virtual)=b0(0); sr_count[32:3]=count1(1); memory_width_small[35:2]=i8(0); sr_control[39:1]=write(0);
  operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=LD_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### LD_CHECKED_IMM.i96

Unit `msg`, architecture 15. Match `0x0302001300000000` under mask `0x03FA009F00000000`.
- Syntax: `LD_CHECKED_IMM.i96 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count3(3); memory_width_large[35:2]=i96(2); sr_control[39:1]=write(0); operands[49:1]=msg_operands2_src02(1);
  opcode1[51:3]=LD_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  oob_mode[38:1] oob_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### LD_CVT

Unit `msg`, architecture 15. Match `0x0312000000000000` under mask `0x03FA00C008000000`.
- Syntax: `LD_CVT {.message_slot_index} {.flow} {.access} {.vecsize} {.register_format} : sw(out), src0, #offset:uint, src2`
- Fixed: sr_control[39:1]=write(0); operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=LD_CVT(2); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:1], [38:1]
- Fields: register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; access[35:3] access_load_m, default none; staging_register_index[40:8] uint, max
  127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; sr_count[32:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only
  count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### LD_GCLK

Unit `msg`, architecture 15. Match `0x033D0002000000C0` under mask `0xC3FF00FF3FFFF8FF`.
- Syntax: `LD_GCLK {.message_slot_index} {.flow} {.source} : sw(out)`
- Fixed: src0_lo[0:8]=192; sr_count[32:3]=count2(2); sr_control[39:1]=write(0); src0_hi[48:1]=1; operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LD_GCLK(15); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6); fau_page_index[62:2]=0
- Must be zero: [11:19], [35:4]
- Fields: message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127;
  flow[58:4] flow_control_m; source[8:3] ld_gclk_source_m

#### LD_MULTI

Unit `msg`, architecture 15. Match `0x0324000000000000` under mask `0x03FE00C038000000`.
- Syntax: `LD_MULTI {.sr_count} {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0); opcode1[50:4]=LD_MULTI(9); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [38:1]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  sr_count[32:6] ls_multi_sr_count_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LD_PKA.i128

Unit `msg`, architecture 15. Match `0x0388001C00000000` under mask `0x03FC00FF38FF0000`.
- Syntax: `LD_PKA.i128 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count4(4); memory_width_large[35:2]=i128(3); sr_control[39:1]=write(0); opcode1[50:4]=LD_PKA(2);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8], [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_PKA.i16

Unit `msg`, architecture 15. Match `0x0388000900000000` under mask `0x03FC00FF30FF0000`.
- Syntax: `LD_PKA.i16 {.message_slot_index} {.flow} {.access} {.lane} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i16(1); sr_control[39:1]=write(0); opcode1[50:4]=LD_PKA(2);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8], [28:2], [37:2]
- Fields: access[24:3] access_load_m, default none; lane[27:1] lane16_m, default h0; message_slot_index[30:2] message_slot_narrow_index_m,
  only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_PKA.i24

Unit `msg`, architecture 15. Match `0x0388001100000000` under mask `0x03FC00FF38FF0000`.
- Syntax: `LD_PKA.i24 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i24(2); sr_control[39:1]=write(0); opcode1[50:4]=LD_PKA(2);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8], [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_PKA.i32

Unit `msg`, architecture 15. Match `0x0388001900000000` under mask `0x03FC00FF38FF0000`.
- Syntax: `LD_PKA.i32 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i32(3); sr_control[39:1]=write(0); opcode1[50:4]=LD_PKA(2);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8], [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_PKA.i48

Unit `msg`, architecture 15. Match `0x0388000200000000` under mask `0x03FC00FF38FF0000`.
- Syntax: `LD_PKA.i48 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i48(0); sr_control[39:1]=write(0); opcode1[50:4]=LD_PKA(2);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8], [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_PKA.i64

Unit `msg`, architecture 15. Match `0x0388000A00000000` under mask `0x03FC00FF38FF0000`.
- Syntax: `LD_PKA.i64 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i64(1); sr_control[39:1]=write(0); opcode1[50:4]=LD_PKA(2);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8], [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_PKA.i8

Unit `msg`, architecture 15. Match `0x0388000100000000` under mask `0x03FC00FF20FF0000`.
- Syntax: `LD_PKA.i8 {.message_slot_index} {.flow} {.access} {.lane} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i8(0); sr_control[39:1]=write(0); opcode1[50:4]=LD_PKA(2);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8], [29:1], [37:2]
- Fields: access[24:3] access_load_m, default none; lane[27:2] lane8_m, default b0; message_slot_index[30:2] message_slot_narrow_index_m,
  only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_PKA.i96

Unit `msg`, architecture 15. Match `0x0388001300000000` under mask `0x03FC00FF38FF0000`.
- Syntax: `LD_PKA.i96 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count3(3); memory_width_large[35:2]=i96(2); sr_control[39:1]=write(0); opcode1[50:4]=LD_PKA(2);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8], [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_TEX

Unit `msg`, architecture 15. Match `0x03C8000800000000` under mask `0x03F800F808000000`.
- Syntax: `LD_TEX {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0, src1, src2`
- Fixed: opcode2[35:3]=LD_TEX(1); sr_control[39:1]=write(0); opcode1[51:3]=ATTR(1); subclass[54:1]=msg_operands3_or_var_tex(1);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:1], [38:1]
- Fields: register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; sr_count[32:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_TEX_IMM

Unit `msg`, architecture 15. Match `0x0384000800000000` under mask `0x03FC00F808000000`.
- Syntax: `LD_TEX_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0, src1, #texture_index:uint,
  #texture_table_index:uint`
- Fixed: opcode2[35:3]=LD_TEX(1); sr_control[39:1]=write(0); opcode1[50:4]=ATTR_IMM(1); subclass[54:1]=msg_operands2(0);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:1], [38:1]
- Fields: texture_index[20:4] uint; register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m, default none;
  message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); texture_table_index (virtual) = (encoded_texture_table_index | 60 if ((encoded_texture_table_index & 12) == 12);
  else encoded_texture_table_index) (uint); encoded_texture_table_index[16:4] = texture_table_index & 15; sr_count[32:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src1_lo[8:8] = src1[7:0]

#### LD_TILE

Unit `msg`, architecture 15. Match `0x03C0000000000000` under mask `0x03F800E008000000`.
- Syntax: `LD_TILE {.message_slot_index} {.flow} {.z_stencil} {.z_last_read} {.vecsize} {.register_format} : sw(out), src0, src1, src2`
- Fixed: sr_control[39:1]=write(0); opcode1[51:3]=LD_TILE(0); subclass[54:1]=msg_operands3_or_var_tex(1);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:1], [37:2]
- Fields: register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; z_last_read[35:1] ls_z_last_read_m; z_stencil[36:1] ls_z_stencil_m;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; sr_count[32:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_VAR

Unit `msg`, architecture 15. Match `0x0380000000000000` under mask `0x03FC008008FF0000`.
- Syntax: `LD_VAR {.message_slot_index} {.flow} {.vecsize} {.register_format} {.sample_position} {.update} : sw(out), src0, src1`
- Fixed: opcode2[27:1]=ld_var(0); sr_control[39:1]=write(0); opcode1[50:4]=LD_VAR(0); subclass[54:1]=msg_operands2(0);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8]
- Fields: register_format[24:3] register_file_format_general_m, only auto32/f32/f16; vecsize[28:2] vecsize_varying_m, default none;
  message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; update[35:2] update_mode_m; staging_register_index[40:8]
  uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); src0 (virtual) =
  src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding);
  sr_count[32:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); encoded_sample[37:2] =
  (center_or_none if (sample_position == none); else sample_position) (encoded_sample_position_none_m); src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LD_VAR_BUF.f16

Unit `msg`, architecture 15. Match `0x038000000C000000` under mask `0x03FC00800CFF0000`.
- Syntax: `LD_VAR_BUF.f16 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0, src1`
- Fixed: opcode3[26:1]=f16(1); opcode2[27:1]=ld_var_buf(1); sr_control[39:1]=write(0); opcode1[50:4]=LD_VAR(0);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8]
- Fields: source_format[24:2] ld_var_buf_source_format_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; update[35:2] update_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); src0 (virtual) =
  src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding);
  sr_count[32:3] = (vecsize >> 1) + 1 (sr_count_t, only count1/count2); encoded_sample[37:2] = (center_or_none if (sample_position ==
  none); else sample_position) (encoded_sample_position_none_m); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] =
  src1[7:0]

#### LD_VAR_BUF.f32

Unit `msg`, architecture 15. Match `0x0380000008000000` under mask `0x03FC00800CFF0000`.
- Syntax: `LD_VAR_BUF.f32 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0, src1`
- Fixed: opcode3[26:1]=f32(0); opcode2[27:1]=ld_var_buf(1); sr_control[39:1]=write(0); opcode1[50:4]=LD_VAR(0);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:8]
- Fields: source_format[24:2] ld_var_buf_source_format_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; update[35:2] update_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); src0 (virtual) =
  src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding);
  sr_count[32:3] = vecsize + 1 (sr_count_t, only count1/count2/count3/count4); encoded_sample[37:2] = (center_or_none if (sample_position
  == none); else sample_position) (encoded_sample_position_none_m); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] =
  src1[7:0]

#### LD_VAR_BUF_FLAT

Unit `msg`, architecture 15. Match `0x0314000008000000` under mask `0x03FE00F00CFFFF00`.
- Syntax: `LD_VAR_BUF_FLAT {.message_slot_index} {.flow} {.vecsize} {.register_format} {.vertex_type} : sw(out), src0`
- Fixed: opcode2[27:1]=ld_var_buf(1); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0); opcode1[50:4]=LD_VAR_FLAT(5);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [26:1], [36:3], [8:16]
- Fields: register_format[24:2] ld_var_buf_flat_format_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; vertex_type[35:1] vertex_type_m; staging_register_index[40:8] uint, max 127;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]

#### LD_VAR_BUF_FLAT_IMM

Unit `msg`, architecture 15. Match `0x03390000080000C0` under mask `0x03FF00C00CF800FF`.
- Syntax: `LD_VAR_BUF_FLAT_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} {.vertex} : sw(out), #offset:uint`
- Fixed: src0_lo[0:8]=192; opcode2[27:1]=ld_var_buf(1); sr_control[39:1]=write(0); src0_hi[48:1]=1; operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LD_VAR_FLAT_IMM(14); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [19:5], [26:1], [38:1]
- Fields: register_format[24:2] ld_var_buf_flat_format_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint; offset[8:11] uint
- Computed: vertex (virtual) = (none if (vertex_type == none); else vertex_id + 1) (vertex_m); sr_count[32:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); vertex_type[35:1] = (none if (vertex == none); else
  explicit_vertex) (vertex_type_m); vertex_id[36:2] = (0 if (vertex == none); else vertex - 1)

#### LD_VAR_BUF_IMM.f16

Unit `msg`, architecture 15. Match `0x031000000C000000` under mask `0x03FE00800CF80000`.
- Syntax: `LD_VAR_BUF_IMM.f16 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0,
  #offset:uint`
- Fixed: opcode3[26:1]=f16(1); opcode2[27:1]=ld_var_buf(1); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LD_VAR_IMM(4); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [19:5]
- Fields: source_format[24:2] ld_var_buf_source_format_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; update[35:2] update_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; offset[8:11] uint
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); src0 (virtual) =
  src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = (vecsize >> 1) + 1 (sr_count_t, only
  count1/count2); encoded_sample[37:2] = (center_or_none if (sample_position == none); else sample_position)
  (encoded_sample_position_none_m); src0_hi[48:1] = src0[8:8]

#### LD_VAR_BUF_IMM.f32

Unit `msg`, architecture 15. Match `0x0310000008000000` under mask `0x03FE00800CF80000`.
- Syntax: `LD_VAR_BUF_IMM.f32 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0,
  #offset:uint`
- Fixed: opcode3[26:1]=f32(0); opcode2[27:1]=ld_var_buf(1); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LD_VAR_IMM(4); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [19:5]
- Fields: source_format[24:2] ld_var_buf_source_format_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; update[35:2] update_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; offset[8:11] uint
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); src0 (virtual) =
  src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = vecsize + 1 (sr_count_t, only
  count1/count2/count3/count4); encoded_sample[37:2] = (center_or_none if (sample_position == none); else sample_position)
  (encoded_sample_position_none_m); src0_hi[48:1] = src0[8:8]

#### LD_VAR_FLAT

Unit `msg`, architecture 15. Match `0x0314000000000000` under mask `0x03FE00F008FFFF00`.
- Syntax: `LD_VAR_FLAT {.message_slot_index} {.flow} {.vecsize} {.register_format} {.vertex_type} : sw(out), src0`
- Fixed: opcode2[27:1]=ld_var(0); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0); opcode1[50:4]=LD_VAR_FLAT(5);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [36:3], [8:16]
- Fields: register_format[24:3] register_file_format_general_m, only auto32/f32/f16/u32/s32; vecsize[28:2] vecsize_varying_m, default
  none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; vertex_type[35:1] vertex_type_m;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]

#### LD_VAR_FLAT_IMM

Unit `msg`, architecture 15. Match `0x03390000000000C0` under mask `0xC3FF00C008F000FF`.
- Syntax: `LD_VAR_FLAT_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} {.vertex} : sw(out), #varying_index:uint,
  #varying_table_index:uint`
- Fixed: src0_lo[0:8]=192; opcode2[27:1]=ld_var(0); sr_control[39:1]=write(0); src0_hi[48:1]=1; operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LD_VAR_FLAT_IMM(14); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6); fau_page_index[62:2]=0
- Must be zero: [20:4], [38:1]
- Fields: varying_index[12:8] uint; register_format[24:3] register_file_format_general_m, only auto32/f32/f16/u32/s32; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m
- Computed: varying_table_index (virtual) = (encoded_varying_table_index | 60 if ((encoded_varying_table_index & 12) == 12); else
  encoded_varying_table_index) (uint); vertex (virtual) = (none if (vertex_type == none); else vertex_id + 1) (vertex_m); sr_count[32:3] =
  (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); vertex_type[35:1] = (none if (vertex == none);
  else explicit_vertex) (vertex_type_m); vertex_id[36:2] = (0 if (vertex == none); else vertex - 1); encoded_varying_table_index[8:4] =
  varying_table_index & 15

#### LD_VAR_IMM

Unit `msg`, architecture 15. Match `0x0310000000000000` under mask `0x03FE008008F00000`.
- Syntax: `LD_VAR_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} {.sample_position} {.update} : sw(out), src0,
  #varying_index:uint, #varying_table_index:uint`
- Fixed: opcode2[27:1]=ld_var(0); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0); opcode1[50:4]=LD_VAR_IMM(4);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [20:4]
- Fields: varying_index[12:8] uint; register_format[24:3] register_file_format_general_m, only auto32/f32/f16; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; update[35:2]
  update_mode_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); src0 (virtual) =
  src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; varying_table_index (virtual) = (encoded_varying_table_index | 60
  if ((encoded_varying_table_index & 12) == 12); else encoded_varying_table_index) (uint); sr_count[32:3] = (vecsize >> (register_format &
  1)) + 1 (sr_count_t, only count1/count2/count3/count4); encoded_sample[37:2] = (center_or_none if (sample_position == none); else
  sample_position) (encoded_sample_position_none_m); src0_hi[48:1] = src0[8:8]; encoded_varying_table_index[8:4] = varying_table_index &
  15

#### LD_VAR_SPECIAL

Unit `msg`, architecture 15. Match `0x0318000002000000` under mask `0x03FE00800FFF8F00`.
- Syntax: `LD_VAR_SPECIAL {.message_slot_index} {.flow} {.varying_name} {.vecsize} {.register_format} {.sample_position} {.update} :
  sw(out), src0`
- Fixed: register_format[24:3]=f32(2); opcode2[27:1]=ld_var(0); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LD_VAR_SPECIAL(6); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [15:9], [8:4]
- Fields: varying_name[12:3] varying_name_m; vecsize[28:2] vecsize_varying_m, default none, only none/v2; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: sample_position (virtual) = (none if (encoded_update == retrieve); else encoded_sample) (sample_position_none_m); src0
  (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; update (virtual) = (none if (varying_name == frag_z);
  else encoded_update) (update_mode_special_m); sr_count[32:3] = vecsize + 1 (sr_count_t, only count1/count2); encoded_update[35:2] =
  (clobber_or_none if (update == none); else update) (encoded_update_mode_special_m); encoded_sample[37:2] = (center_or_none if
  (sample_position == none); else sample_position) (encoded_sample_position_none_m); src0_hi[48:1] = src0[8:8]

#### LEA_ATTR

Unit `msg`, architecture 15. Match `0x03C8002300000000` under mask `0x03F800FF3F000000`.
- Syntax: `LEA_ATTR {.message_slot_index} {.flow} : sw(out), src0, src1, src2`
- Fixed: sr_count[32:3]=count3(3); opcode2[35:3]=LEA_ATTR(4); sr_control[39:1]=write(0); opcode1[51:3]=ATTR(1);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [24:6], [38:1]
- Fields: message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LEA_ATTR_IMM

Unit `msg`, architecture 15. Match `0x0384002300000000` under mask `0x03FC00FF3F000000`.
- Syntax: `LEA_ATTR_IMM {.message_slot_index} {.flow} : sw(out), src0, src1, #attribute_index:uint, #attribute_table_index:uint`
- Fixed: sr_count[32:3]=count3(3); opcode2[35:3]=LEA_ATTR(4); sr_control[39:1]=write(0); opcode1[50:4]=ATTR_IMM(1);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [24:6], [38:1]
- Fields: attribute_index[20:4] uint; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: attribute_table_index (virtual) = (encoded_attribute_table_index | 60 if ((encoded_attribute_table_index & 12) == 12); else
  encoded_attribute_table_index) (uint); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1
  (virtual) = src1_lo | (src1_hi << 8) (SourceEncoding); encoded_attribute_table_index[16:4] = attribute_table_index & 15; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LEA_BUF

Unit `msg`, architecture 15. Match `0x0398000200000000` under mask `0x03FC00FF3FFF0000`.
- Syntax: `LEA_BUF {.message_slot_index} {.flow} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count2(2); sr_control[39:1]=write(0); opcode1[50:4]=LEA_BUF(6); subclass[54:1]=msg_operands2(0);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:14], [35:4]
- Fields: message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LEA_BUF_IMM

Unit `msg`, architecture 15. Match `0x0308000200000000` under mask `0x03FE00FF3FF00000`.
- Syntax: `LEA_BUF_IMM {.message_slot_index} {.flow} : sw(out), src0, #buffer_index:uint, #buffer_table_index:uint`
- Fixed: sr_count[32:3]=count2(2); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0); opcode1[50:4]=LEA_BUF_IMM(2);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [20:10], [35:4]
- Fields: buffer_index[12:8] uint; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: buffer_table_index (virtual) = (encoded_buffer_table_index | 60 if ((encoded_buffer_table_index & 12) == 12); else
  encoded_buffer_table_index) (uint); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1]
  = src0[8:8]; encoded_buffer_table_index[8:4] = buffer_table_index & 15

#### LEA_PKA

Unit `msg`, architecture 15. Match `0x038C000200000000` under mask `0x03FC00FF3FFF0000`.
- Syntax: `LEA_PKA {.message_slot_index} {.flow} : sw(out), src0, src1`
- Fixed: sr_count[32:3]=count2(2); sr_control[39:1]=write(0); opcode1[50:4]=LEA_PKA(3); subclass[54:1]=msg_operands2(0);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [16:14], [35:4]
- Fields: message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LEA_TEX

Unit `msg`, architecture 15. Match `0x03C8002B00000000` under mask `0x03F800FF3F000000`.
- Syntax: `LEA_TEX {.message_slot_index} {.flow} : sw(out), src0, src1, src2`
- Fixed: sr_count[32:3]=count3(3); opcode2[35:3]=LEA_TEX(5); sr_control[39:1]=write(0); opcode1[51:3]=ATTR(1);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [24:6], [38:1]
- Fields: message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LEA_TEX_IMM

Unit `msg`, architecture 15. Match `0x0384002B00000000` under mask `0x03FC00FF3F000000`.
- Syntax: `LEA_TEX_IMM {.message_slot_index} {.flow} : sw(out), src0, src1, #texture_index:uint, #texture_table_index:uint`
- Fixed: sr_count[32:3]=count3(3); opcode2[35:3]=LEA_TEX(5); sr_control[39:1]=write(0); opcode1[50:4]=ATTR_IMM(1);
  subclass[54:1]=msg_operands2(0); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [24:6], [38:1]
- Fields: texture_index[20:4] uint; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); texture_table_index (virtual) = (encoded_texture_table_index | 60 if ((encoded_texture_table_index & 12) == 12);
  else encoded_texture_table_index) (uint); encoded_texture_table_index[16:4] = texture_table_index & 15; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LOAD.i128

Unit `msg`, architecture 15. Match `0x0320001C00000000` under mask `0x03FE00FF38000000`.
- Syntax: `LOAD.i128 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: sr_count[32:3]=count4(4); memory_width_large[35:2]=i128(3); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LOAD(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LOAD.i16

Unit `msg`, architecture 15. Match `0x0320000900000000` under mask `0x03FE00FF30000000`.
- Syntax: `LOAD.i16 {.message_slot_index} {.flow} {.access} {.lane} : sw(out), src0, #offset:int`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i16(1); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LOAD(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [28:2], [37:2]
- Fields: access[24:3] access_load_m, default none; lane[27:1] lane16_m, default h0; message_slot_index[30:2] message_slot_narrow_index_m,
  only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16]
  int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LOAD.i24

Unit `msg`, architecture 15. Match `0x0320001100000000` under mask `0x03FE00FF38000000`.
- Syntax: `LOAD.i24 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i24(2); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LOAD(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LOAD.i32

Unit `msg`, architecture 15. Match `0x0320001900000000` under mask `0x03FE00FF38000000`.
- Syntax: `LOAD.i32 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i32(3); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LOAD(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LOAD.i48

Unit `msg`, architecture 15. Match `0x0320000200000000` under mask `0x03FE00FF38000000`.
- Syntax: `LOAD.i48 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i48(0); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LOAD(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LOAD.i64

Unit `msg`, architecture 15. Match `0x0320000A00000000` under mask `0x03FE00FF38000000`.
- Syntax: `LOAD.i64 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i64(1); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LOAD(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LOAD.i8

Unit `msg`, architecture 15. Match `0x0320000100000000` under mask `0x03FE00FF20000000`.
- Syntax: `LOAD.i8 {.message_slot_index} {.flow} {.access} {.lane} : sw(out), src0, #offset:int`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i8(0); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LOAD(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [29:1], [37:2]
- Fields: access[24:3] access_load_m, default none; lane[27:2] lane8_m, default b0; message_slot_index[30:2] message_slot_narrow_index_m,
  only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16]
  int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LOAD.i96

Unit `msg`, architecture 15. Match `0x0320001300000000` under mask `0x03FE00FF38000000`.
- Syntax: `LOAD.i96 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: sr_count[32:3]=count3(3); memory_width_large[35:2]=i96(2); sr_control[39:1]=write(0); operands[49:1]=msg_operands01(0);
  opcode1[50:4]=LOAD(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:2]
- Fields: access[24:3] access_load_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### LROT.i32 (alias of LROT_OR.i32)

Unit `sfu`, architecture 15. Match `0x010C0001C0C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `LROT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=i32(0); opcode2[30:4]=lrot_or(7); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT.i64 (alias of LROT_OR.i64)

Unit `sfu`, architecture 15. Match `0x028C0001C0C00000` under mask `0x03FC000BC3FF0000`.
- Syntax: `LROT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=lrot_or(7); not2[35:1]=none(0); src2_hi[50:1]=1;
  operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT.v2i16 (alias of LROT_OR.v2i16)

Unit `sfu`, architecture 15. Match `0x010C0001C1C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `LROT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v2i16(1); opcode2[30:4]=lrot_or(7); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT.v4i8 (alias of LROT_OR.v4i8)

Unit `sfu`, architecture 15. Match `0x010C0001C2C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `LROT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v4i8(2); opcode2[30:4]=lrot_or(7); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_AND.i32

Unit `sfu`, architecture 15. Match `0x01080000C0000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=lrot_and(3); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_AND.i64

Unit `sfu`, architecture 15. Match `0x02880000C0000000` under mask `0x03F80003C3000000`.
- Syntax: `LROT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=lrot_and(3); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_AND.v2i16

Unit `sfu`, architecture 15. Match `0x01080000C1000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=lrot_and(3); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_AND.v4i8

Unit `sfu`, architecture 15. Match `0x01080000C2000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=lrot_and(3); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_OR.i32

Unit `sfu`, architecture 15. Match `0x01080001C0000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=lrot_or(7); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_OR.i64

Unit `sfu`, architecture 15. Match `0x02880001C0000000` under mask `0x03F80003C3000000`.
- Syntax: `LROT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=lrot_or(7); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_OR.v2i16

Unit `sfu`, architecture 15. Match `0x01080001C1000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=lrot_or(7); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_OR.v4i8

Unit `sfu`, architecture 15. Match `0x01080001C2000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=lrot_or(7); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_XOR.i32

Unit `sfu`, architecture 15. Match `0x0108000380000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=lrot_xor(14); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_XOR.i64

Unit `sfu`, architecture 15. Match `0x0288000380000000` under mask `0x03F80003C3000000`.
- Syntax: `LROT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=lrot_xor(14); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_XOR.v2i16

Unit `sfu`, architecture 15. Match `0x0108000381000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=lrot_xor(14); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LROT_XOR.v4i8

Unit `sfu`, architecture 15. Match `0x0108000382000000` under mask `0x03980003C3000000`.
- Syntax: `LROT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=lrot_xor(14); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT.i32 (alias of LSHIFT_OR.i32)

Unit `cvt`, architecture 15. Match `0x010C000140C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `LSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=i32(0); opcode2[30:4]=lshift_or(5); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT.i64 (alias of LSHIFT_OR.i64)

Unit `sfu`, architecture 15. Match `0x028C000140C00000` under mask `0x03FC000BC3FF0000`.
- Syntax: `LSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=lshift_or(5); not2[35:1]=none(0); src2_hi[50:1]=1;
  operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT.v2i16 (alias of LSHIFT_OR.v2i16)

Unit `sfu`, architecture 15. Match `0x010C000141C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `LSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v2i16(1); opcode2[30:4]=lshift_or(5); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT.v4i8 (alias of LSHIFT_OR.v4i8)

Unit `sfu`, architecture 15. Match `0x010C000142C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `LSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v4i8(2); opcode2[30:4]=lshift_or(5); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_AND.i32

Unit `cvt`, architecture 15. Match `0x0108000040000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=lshift_and(1); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_AND.i64

Unit `sfu`, architecture 15. Match `0x0288000040000000` under mask `0x03F80003C3000000`.
- Syntax: `LSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=lshift_and(1); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_AND.v2i16

Unit `sfu`, architecture 15. Match `0x0108000041000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=lshift_and(1); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_AND.v4i8

Unit `sfu`, architecture 15. Match `0x0108000042000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=lshift_and(1); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_OR.i32

Unit `cvt`, architecture 15. Match `0x0108000140000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=lshift_or(5); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_OR.i64

Unit `sfu`, architecture 15. Match `0x0288000140000000` under mask `0x03F80003C3000000`.
- Syntax: `LSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=lshift_or(5); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_OR.v2i16

Unit `sfu`, architecture 15. Match `0x0108000141000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=lshift_or(5); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_OR.v4i8

Unit `sfu`, architecture 15. Match `0x0108000142000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=lshift_or(5); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_XOR.i32

Unit `cvt`, architecture 15. Match `0x0108000240000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=lshift_xor(9); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_XOR.i64

Unit `sfu`, architecture 15. Match `0x0288000240000000` under mask `0x03F80003C3000000`.
- Syntax: `LSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=lshift_xor(9); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_XOR.v2i16

Unit `sfu`, architecture 15. Match `0x0108000241000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=lshift_xor(9); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### LSHIFT_XOR.v4i8

Unit `sfu`, architecture 15. Match `0x0108000242000000` under mask `0x03980003C3000000`.
- Syntax: `LSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=lshift_xor(9); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### MKVEC.v2i16

Unit `cvt`, architecture 15. Match `0x0084000000050000` under mask `0x039C00FFEBFF0000`.
- Syntax: `MKVEC.v2i16 {.flow} : dest{.dest_width}, src0{.lane0}, src1{.lane1}`
- Fixed: opcode2[16:5]=MKVEC(5); datatype[50:3]=v2u16(1); instruction_class[55:3]=dst32_operands2(1)
- Must be zero: [21:5], [27:1], [29:11]
- Fields: lane1[26:1] lane16_m, default h0; lane0[28:1] lane16_m, default h0; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### MKVEC.v2i8

Unit `cvt`, architecture 15. Match `0x01180000C0000000` under mask `0x0398000FFF000000`.
- Syntax: `MKVEC.v2i8 {.flow} : dest{.dest_width}, src0{.lane0}, src1{.lane1}, src2{.lanes2}`
- Fixed: lanes2 (virtual)=b01(4); opcode2[30:4]=MKVEC_V2I8(3); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [24:6], [34:2]
- Fields: lane1[36:2] lane8_m, default b0; lane0[38:2] lane8_m, default b0; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### MMUL.f16

Unit `fma`, architecture 15. Match `0x0178002148000000` under mask `0xC3F800FFCF000000`.
- Syntax: `MMUL.f16 {.flow} : dest{.dest_width}, src0{.sub0}, src1, src2`
- Fixed: sub1[26:2]=none(2); opcode2[30:4]=MMUL(5); mmul_variant[36:4]=MMUL_F16(2); opcode1[51:2]=MISC(3); dest_width[53:2]=none(3);
  instruction_class[55:3]=dst32_operands3(2); fau_page_index[62:2]=0
- Must be zero: [24:2], [34:2]
- Fields: sub0[28:2] submatrix_sel_m, only f0/f1; dest_register_index[40:8] uint, max 127; flow[58:4] flow_control_m
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### MMUL.f32

Unit `fma`, architecture 15. Match `0x0178001140000000` under mask `0xC3F800FFC3000000`.
- Syntax: `MMUL.f32 {.flow} : dest{.dest_width}, src0{.sub0}, src1{.sub1}, src2`
- Fixed: opcode2[30:4]=MMUL(5); mmul_variant[36:4]=MMUL_F32(1); opcode1[51:2]=MISC(3); dest_width[53:2]=none(3);
  instruction_class[55:3]=dst32_operands3(2); fau_page_index[62:2]=0
- Must be zero: [24:2], [34:2]
- Fields: sub1[26:2] submatrix_sel_m; sub0[28:2] submatrix_sel_m; dest_register_index[40:8] uint, max 127; flow[58:4] flow_control_m
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### MMUL.v4s8

Unit `fma`, architecture 15. Match `0x0178000140000000` under mask `0xC3F800FFF3000000`.
- Syntax: `MMUL.v4s8 {.flow} : dest{.dest_width}, src0{.unsigned0}, src1{.unsigned1}, src2`
- Fixed: signedness[24:1]=op_signed(0); saturate[25:1]=none(0); opcode2[30:4]=MMUL(5); mmul_variant[36:4]=MMUL_V4I8(0);
  opcode1[51:2]=MISC(3); dest_width[53:2]=none(3); instruction_class[55:3]=dst32_operands3(2); fau_page_index[62:2]=0
- Must be zero: [28:2], [34:2]
- Fields: unsigned0[26:1] v4u8_m; unsigned1[27:1] v4u8_m; dest_register_index[40:8] uint, max 127; flow[58:4] flow_control_m
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### MMUL.v4u8

Unit `fma`, architecture 15. Match `0x0178000141000000` under mask `0xC3F800FFFD000000`.
- Syntax: `MMUL.v4u8 {.flow} {.saturate} : dest{.dest_width}, src0, src1, src2`
- Fixed: signedness[24:1]=op_unsigned(1); opcode2[30:4]=MMUL(5); mmul_variant[36:4]=MMUL_V4I8(0); opcode1[51:2]=MISC(3);
  dest_width[53:2]=none(3); instruction_class[55:3]=dst32_operands3(2); fau_page_index[62:2]=0
- Must be zero: [26:4], [34:2]
- Fields: saturate[25:1] saturate_m, default none; dest_register_index[40:8] uint, max 127; flow[58:4] flow_control_m
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### MOV.i32

Unit `cvt`, architecture 15. Match `0x0000000000200000` under mask `0x039E00FFFFFFFF00`.
- Syntax: `MOV.i32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=MOV(0); opcode1[21:4]=MOV(1); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:15], [8:8]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### MOV_IMM.i32 (alias of IADD_IMM.i32)

Unit `cvt`, architecture 15. Match `0x000D0000000000C0` under mask `0xC39F0000000000FF`.
- Syntax: `MOV_IMM.i32 {.flow} : dest{.dest_width}, #imm1w:uint`
- Fixed: src0_lo[0:8]=192; src0_hi[48:1]=1; imm_opcode[49:4]=ADD_IMM_I32(6); instruction_class[55:3]=dst32_operands01(0);
  fau_page_index[62:2]=0
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; imm1w[8:32] uint

#### MOV_IMM.v2i16 (alias of IADD_IMM.v2i16)

Unit `cvt`, architecture 15. Match `0x000B0000000000C0` under mask `0xC39F0000000000FF`.
- Syntax: `MOV_IMM.v2i16 {.flow} : dest{.dest_width}, #imm1w:uint`
- Fixed: src0_lo[0:8]=192; src0_hi[48:1]=1; imm_opcode[49:4]=ADD_IMM_V2I16(5); instruction_class[55:3]=dst32_operands01(0);
  fau_page_index[62:2]=0
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; imm1w[8:32] V2I16

#### MUX.i32

Unit `sfu`, architecture 15. Match `0x0118000080000000` under mask `0x039800F3FF000000`.
- Syntax: `MUX.i32 {.flow} {.muxf} : dest{.dest_width}, src0, src1, src2`
- Fixed: opcode2[30:4]=MUX(2); datatype_int[36:2]=i32(0); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [24:6], [38:2]
- Fields: muxf[34:2] mux_cmpf_m, default int_zero; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### MUX.v2i16

Unit `sfu`, architecture 15. Match `0x0118001080000000` under mask `0x039800F3C0000000`.
- Syntax: `MUX.v2i16 {.flow} {.muxf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2{.swz2}`
- Fixed: opcode2[30:4]=MUX(2); datatype_int[36:2]=v2i16(1); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [38:2]
- Fields: swz2[24:2] swiz_m, default h01; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; muxf[34:2] mux_cmpf_m, default
  int_zero; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### MUX.v4i8

Unit `sfu`, architecture 15. Match `0x0118002080000000` under mask `0x039800F3FF000000`.
- Syntax: `MUX.v4i8 {.flow} {.muxf} : dest{.dest_width}, src0, src1, src2`
- Fixed: opcode2[30:4]=MUX(2); datatype_int[36:2]=v4i8(2); opcode1[51:2]=MISC(3); instruction_class[55:3]=dst32_operands3(2)
- Must be zero: [24:6], [38:2]
- Fields: muxf[34:2] mux_cmpf_m, default int_zero, only neg/int_zero/bit; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### NOP

Unit `cvt`, architecture 15. Match `0x02A1000001E000C0` under mask `0xC3FFFFFFFFFFFFFF`.
- Syntax: `NOP {.flow} : `
- Fixed: src0_lo[0:8]=192; opcode2[16:5]=NOP(0); opcode1[21:4]=ZERO_OPERANDS(15); src0_hi[48:1]=1; operands[51:2]=dst0_operands01(0);
  subclass[53:2]=dst0(1); instruction_class[55:3]=misc(5); fau_page_index[62:2]=0
- Must be zero: [25:23], [49:2], [8:8]
- Fields: flow[58:4] flow_control_m

#### NOT.i32 (alias of LSHIFT_XOR.i32)

Unit `cvt`, architecture 15. Match `0x010E000A50C0C000` under mask `0x039E000FFFFFFF00`.
- Syntax: `NOT.i32 {.flow} : dest{.dest_width}, src0{.widen0}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=i32(0); lanes1[26:4]=b0(4); opcode2[30:4]=lshift_xor(9); not_result[34:1]=none(0);
  not2[35:1]=not(1); src1_hi[49:1]=1; src2_hi[50:1]=1; opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2);
  src1_lo[8:8]=192
- Fields: widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### NOT.i64 (alias of LSHIFT_XOR.i64)

Unit `sfu`, architecture 15. Match `0x028E000A50C0C000` under mask `0x03FE000FFFFFFF00`.
- Syntax: `NOT.i64 {.flow} : dest, src0{.widen0}`
- Fixed: src2_lo[16:8]=192; opcode1[24:2]=SHIFT_BITWISE_I64(0); lanes1[26:4]=b0(4); opcode2[30:4]=lshift_xor(9); not_result[34:1]=none(0);
  not2[35:1]=not(1); src1_hi[49:1]=1; src2_hi[50:1]=1; operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5); src1_lo[8:8]=192
- Fields: widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### NOT.v2i16 (alias of LSHIFT_XOR.v2i16)

Unit `sfu`, architecture 15. Match `0x010E000A41C0C000` under mask `0x039E000FFFFFFF00`.
- Syntax: `NOT.v2i16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v2i16(1); lanes1[26:4]=b02(0); opcode2[30:4]=lshift_xor(9); not_result[34:1]=none(0);
  not2[35:1]=not(1); src1_hi[49:1]=1; src2_hi[50:1]=1; opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2);
  src1_lo[8:8]=192
- Fields: swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### NOT.v4i8 (alias of LSHIFT_XOR.v4i8)

Unit `sfu`, architecture 15. Match `0x010E000A42C0C000` under mask `0x039E000FFFFFFF00`.
- Syntax: `NOT.v4i8 {.flow} : dest{.dest_width}, src0{.lanes0}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v4i8(2); lanes1[26:4]=b0123(0); opcode2[30:4]=lshift_xor(9); not_result[34:1]=none(0);
  not2[35:1]=not(1); src1_hi[49:1]=1; src2_hi[50:1]=1; opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2);
  src1_lo[8:8]=192
- Fields: lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### OR.i32 (alias of LSHIFT_OR.i32)

Unit `cvt`, architecture 15. Match `0x010A00015000C000` under mask `0x039A0003FF00FF00`.
- Syntax: `OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); lanes1[26:4]=b0(4); opcode2[30:4]=lshift_or(5); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### OR.i64 (alias of LSHIFT_OR.i64)

Unit `sfu`, architecture 15. Match `0x028A00015000C000` under mask `0x03FA0003FF00FF00`.
- Syntax: `OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); lanes1[26:4]=b0(4); opcode2[30:4]=lshift_or(5); src1_hi[49:1]=1;
  operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### OR.v2i16 (alias of LSHIFT_OR.v2i16)

Unit `sfu`, architecture 15. Match `0x010A00014100C000` under mask `0x039A0003FF00FF00`.
- Syntax: `OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); lanes1[26:4]=b02(0); opcode2[30:4]=lshift_or(5); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### OR.v4i8 (alias of LSHIFT_OR.v4i8)

Unit `sfu`, architecture 15. Match `0x010A00014200C000` under mask `0x039A0003FF00FF00`.
- Syntax: `OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); lanes1[26:4]=b0123(0); opcode2[30:4]=lshift_or(5); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### OR_IMM.i32

Unit `cvt`, architecture 15. Match `0x0012000000000000` under mask `0x039E000000000000`.
- Syntax: `OR_IMM.i32 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: imm_opcode[49:4]=OR_IMM_I32(9); instruction_class[55:3]=dst32_operands01(0)
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  imm1w[8:32] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### POPCOUNT.i32

Unit `sfu`, architecture 15. Match `0x00000000002C0000` under mask `0x039E00FFFFFFFF00`.
- Syntax: `POPCOUNT.i32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=POPCOUNT(12); opcode1[21:4]=MOV(1); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:15], [8:8]
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### RROT.i32 (alias of RROT_OR.i32)

Unit `sfu`, architecture 15. Match `0x010C000180C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `RROT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=i32(0); opcode2[30:4]=rrot_or(6); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT.i64 (alias of RROT_OR.i64)

Unit `sfu`, architecture 15. Match `0x028C000180C00000` under mask `0x03FC000BC3FF0000`.
- Syntax: `RROT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=rrot_or(6); not2[35:1]=none(0); src2_hi[50:1]=1;
  operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT.v2i16 (alias of RROT_OR.v2i16)

Unit `sfu`, architecture 15. Match `0x010C000181C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `RROT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v2i16(1); opcode2[30:4]=rrot_or(6); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT.v4i8 (alias of RROT_OR.v4i8)

Unit `sfu`, architecture 15. Match `0x010C000182C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `RROT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v4i8(2); opcode2[30:4]=rrot_or(6); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_AND.i32

Unit `sfu`, architecture 15. Match `0x0108000080000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=rrot_and(2); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_AND.i64

Unit `sfu`, architecture 15. Match `0x0288000080000000` under mask `0x03F80003C3000000`.
- Syntax: `RROT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=rrot_and(2); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_AND.v2i16

Unit `sfu`, architecture 15. Match `0x0108000081000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=rrot_and(2); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_AND.v4i8

Unit `sfu`, architecture 15. Match `0x0108000082000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=rrot_and(2); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_OR.i32

Unit `sfu`, architecture 15. Match `0x0108000180000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=rrot_or(6); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_OR.i64

Unit `sfu`, architecture 15. Match `0x0288000180000000` under mask `0x03F80003C3000000`.
- Syntax: `RROT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=rrot_or(6); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_OR.v2i16

Unit `sfu`, architecture 15. Match `0x0108000181000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=rrot_or(6); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_OR.v4i8

Unit `sfu`, architecture 15. Match `0x0108000182000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=rrot_or(6); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_XOR.i32

Unit `sfu`, architecture 15. Match `0x0108000280000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=rrot_xor(10); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_XOR.i64

Unit `sfu`, architecture 15. Match `0x0288000280000000` under mask `0x03F80003C3000000`.
- Syntax: `RROT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=rrot_xor(10); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_XOR.v2i16

Unit `sfu`, architecture 15. Match `0x0108000281000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=rrot_xor(10); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RROT_XOR.v4i8

Unit `sfu`, architecture 15. Match `0x0108000282000000` under mask `0x03980003C3000000`.
- Syntax: `RROT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=rrot_xor(10); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT.i32 (alias of RSHIFT_OR.i32)

Unit `cvt`, architecture 15. Match `0x010C000100C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `RSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=i32(0); opcode2[30:4]=rshift_or(4); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT.i64 (alias of RSHIFT_OR.i64)

Unit `sfu`, architecture 15. Match `0x028C000100C00000` under mask `0x03FC000BC3FF0000`.
- Syntax: `RSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=rshift_or(4); not2[35:1]=none(0); src2_hi[50:1]=1;
  operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT.v2i16 (alias of RSHIFT_OR.v2i16)

Unit `sfu`, architecture 15. Match `0x010C000101C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `RSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v2i16(1); opcode2[30:4]=rshift_or(4); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT.v4i8 (alias of RSHIFT_OR.v4i8)

Unit `sfu`, architecture 15. Match `0x010C000102C00000` under mask `0x039C000BC3FF0000`.
- Syntax: `RSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2_lo[16:8]=192; datatype_int[24:2]=v4i8(2); opcode2[30:4]=rshift_or(4); not2[35:1]=none(0); src2_hi[50:1]=1;
  opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_AND.i32

Unit `cvt`, architecture 15. Match `0x0108000000000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=rshift_and(0); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_AND.i64

Unit `sfu`, architecture 15. Match `0x0288000000000000` under mask `0x03F80003C3000000`.
- Syntax: `RSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=rshift_and(0); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_AND.v2i16

Unit `sfu`, architecture 15. Match `0x0108000001000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=rshift_and(0); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_AND.v4i8

Unit `sfu`, architecture 15. Match `0x0108000002000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=rshift_and(0); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_OR.i32

Unit `cvt`, architecture 15. Match `0x0108000100000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=rshift_or(4); opcode1[51:2]=SHIFT_BITWISE(1); instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_OR.i64

Unit `sfu`, architecture 15. Match `0x0288000100000000` under mask `0x03F80003C3000000`.
- Syntax: `RSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=rshift_or(4); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_OR.v2i16

Unit `sfu`, architecture 15. Match `0x0108000101000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=rshift_or(4); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_OR.v4i8

Unit `sfu`, architecture 15. Match `0x0108000102000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=rshift_or(4); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_XOR.i32

Unit `cvt`, architecture 15. Match `0x0108000200000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); opcode2[30:4]=rshift_xor(8); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2]
  dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_XOR.i64

Unit `sfu`, architecture 15. Match `0x0288000200000000` under mask `0x03F80003C3000000`.
- Syntax: `RSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); opcode2[30:4]=rshift_xor(8); operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Fields: lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2);
  flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] =
  src0[8:8]; src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_XOR.v2i16

Unit `sfu`, architecture 15. Match `0x0108000201000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); opcode2[30:4]=rshift_xor(8); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[34:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### RSHIFT_XOR.v4i8

Unit `sfu`, architecture 15. Match `0x0108000202000000` under mask `0x03980003C3000000`.
- Syntax: `RSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); opcode2[30:4]=rshift_xor(8); opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2)
- Fields: lanes1[26:4] lanes_int_m, default b0123; not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### S16_TO_S32

Unit `cvt`, architecture 15. Match `0x0000000000440000` under mask `0x039E00FFEFFFFF00`.
- Syntax: `S16_TO_S32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=S16_TO_S32(4); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [29:11], [8:8]
- Fields: lane0[28:1] lane16_m, default h0; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### S32_TO_F32

Unit `cvt`, architecture 15. Match `0x0000000000490000` under mask `0x039E0008FFFFFF00`.
- Syntax: `S32_TO_F32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=S32_TO_F32(9); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:7], [35:1], [8:8]
- Fields: round[32:3] round_extended_m, default none, only none/round_up/round_down/round_zero/round_na; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### S8_TO_S32

Unit `cvt`, architecture 15. Match `0x0000000000400000` under mask `0x039E00FFCFFFFF00`.
- Syntax: `S8_TO_S32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=S8_TO_S32(0); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:10], [8:8]
- Fields: lane0[28:2] lane8_m, default b0; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### SEG_ADD.u64

Unit `cvt`, architecture 15. Match `0x0290000000060000` under mask `0x03FC007FC3FF0000`.
- Syntax: `SEG_ADD.u64 {.flow} {.preserve_null} : dest, src0, src1{.widen1}`
- Fixed: opcode2[16:5]=SEG_ADD(6); neg[38:1]=none(0); operands[51:2]=dst64_operands2_u64(2); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Must be zero: [21:5], [30:8], [50:1]
- Fields: widen1[26:4] widen_int_m, default none; preserve_null[39:1] segadd_preserve_null_m, default none; dest_register_index[40:8]
  uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### SEG_SUB.u64

Unit `cvt`, architecture 15. Match `0x0290004000060000` under mask `0x03FC007FC3FF0000`.
- Syntax: `SEG_SUB.u64 {.flow} {.preserve_null} : dest, src0, src1{.widen1}`
- Fixed: opcode2[16:5]=SEG_ADD(6); neg[38:1]=neg(1); operands[51:2]=dst64_operands2_u64(2); subclass[53:2]=dst64(0);
  instruction_class[55:3]=misc(5)
- Must be zero: [21:5], [30:8], [50:1]
- Fields: widen1[26:4] widen_int_m, default none; preserve_null[39:1] segadd_preserve_null_m, default none; dest_register_index[40:8]
  uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### SHADD.s64

Unit `cvt`, architecture 15. Match `0x0298000000070000` under mask `0x03FC00FFC31F0000`.
- Syntax: `SHADD.s64 {.flow} : dest, src0, src1{.widen1}, #shift:uint`
- Fixed: opcode2[16:5]=SHADD(7); operands[51:2]=dst64_operands2_s64(3); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Must be zero: [24:2], [30:10], [50:1]
- Fields: shift[21:3] uint; widen1[26:4] widen_int_m, default none; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### SHADD.u64

Unit `cvt`, architecture 15. Match `0x0290000000070000` under mask `0x03FC00FFC31F0000`.
- Syntax: `SHADD.u64 {.flow} : dest, src0, src1{.widen1}, #shift:uint`
- Fixed: opcode2[16:5]=SHADD(7); operands[51:2]=dst64_operands2_u64(2); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5)
- Must be zero: [24:2], [30:10], [50:1]
- Fields: shift[21:3] uint; widen1[26:4] widen_int_m, default none; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding64); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8]; src1_lo[8:8] = src1[7:0]

#### STORE.i128

Unit `msg`, architecture 15. Match `0x0320009C00000000` under mask `0x03FE00FF38000000`.
- Syntax: `STORE.i128 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: sr_count[32:3]=count4(4); memory_width_large[35:2]=i128(3); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=STORE(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### STORE.i16

Unit `msg`, architecture 15. Match `0x0320008900000000` under mask `0x03FE00FF30000000`.
- Syntax: `STORE.i16 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:int`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i16(1); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=STORE(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [28:2], [37:1]
- Fields: access[24:3] access_store_m, default none; lane[27:1] lane16_m, default h0; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### STORE.i24

Unit `msg`, architecture 15. Match `0x0320009100000000` under mask `0x03FE00FF38000000`.
- Syntax: `STORE.i24 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i24(2); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=STORE(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### STORE.i32

Unit `msg`, architecture 15. Match `0x0320009900000000` under mask `0x03FE00FF38000000`.
- Syntax: `STORE.i32 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i32(3); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=STORE(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### STORE.i48

Unit `msg`, architecture 15. Match `0x0320008200000000` under mask `0x03FE00FF38000000`.
- Syntax: `STORE.i48 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i48(0); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=STORE(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### STORE.i64

Unit `msg`, architecture 15. Match `0x0320008A00000000` under mask `0x03FE00FF38000000`.
- Syntax: `STORE.i64 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i64(1); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=STORE(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### STORE.i8

Unit `msg`, architecture 15. Match `0x0320008100000000` under mask `0x03FE00FF20000000`.
- Syntax: `STORE.i8 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:int`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i8(0); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=STORE(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [29:1], [37:1]
- Fields: access[24:3] access_store_m, default none; lane[27:2] lane8_m, default b0; message_slot_index[30:2] message_slot_narrow_index_m,
  only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16]
  int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### STORE.i96

Unit `msg`, architecture 15. Match `0x0320009300000000` under mask `0x03FE00FF38000000`.
- Syntax: `STORE.i96 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: sr_count[32:3]=count3(3); memory_width_large[35:2]=i96(2); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands01(0); opcode1[50:4]=STORE(8); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ST_CHECKED.i128

Unit `msg`, architecture 15. Match `0x03F8009C00000000` under mask `0x03F800FF38000000`.
- Syntax: `ST_CHECKED.i128 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: sr_count[32:3]=count4(4); memory_width_large[35:2]=i128(3); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_write_var_tex(1);
  opcode1[51:3]=ST_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ST_CHECKED.i16

Unit `msg`, architecture 15. Match `0x03F8008900000000` under mask `0x03F800FF38000000`.
- Syntax: `ST_CHECKED.i16 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, src1, src2`
- Fixed: lane (virtual)=h0(0); sr_count[32:3]=count1(1); memory_width_small[35:2]=i16(1); sr_control2[38:1]=read(0);
  sr_control[39:1]=read_or_write_var_tex(1); opcode1[51:3]=ST_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ST_CHECKED.i24

Unit `msg`, architecture 15. Match `0x03F8009100000000` under mask `0x03F800FF38000000`.
- Syntax: `ST_CHECKED.i24 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i24(2); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_write_var_tex(1);
  opcode1[51:3]=ST_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ST_CHECKED.i32

Unit `msg`, architecture 15. Match `0x03F8009900000000` under mask `0x03F800FF38000000`.
- Syntax: `ST_CHECKED.i32 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i32(3); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_write_var_tex(1);
  opcode1[51:3]=ST_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ST_CHECKED.i48

Unit `msg`, architecture 15. Match `0x03F8008200000000` under mask `0x03F800FF38000000`.
- Syntax: `ST_CHECKED.i48 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i48(0); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_write_var_tex(1);
  opcode1[51:3]=ST_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ST_CHECKED.i64

Unit `msg`, architecture 15. Match `0x03F8008A00000000` under mask `0x03F800FF38000000`.
- Syntax: `ST_CHECKED.i64 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i64(1); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_write_var_tex(1);
  opcode1[51:3]=ST_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ST_CHECKED.i8

Unit `msg`, architecture 15. Match `0x03F8008100000000` under mask `0x03F800FF38000000`.
- Syntax: `ST_CHECKED.i8 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, src1, src2`
- Fixed: lane (virtual)=b0(0); sr_count[32:3]=count1(1); memory_width_small[35:2]=i8(0); sr_control2[38:1]=read(0);
  sr_control[39:1]=read_or_write_var_tex(1); opcode1[51:3]=ST_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ST_CHECKED.i96

Unit `msg`, architecture 15. Match `0x03F8009300000000` under mask `0x03F800FF38000000`.
- Syntax: `ST_CHECKED.i96 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: sr_count[32:3]=count3(3); memory_width_large[35:2]=i96(2); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_write_var_tex(1);
  opcode1[51:3]=ST_CHECKED(7); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:3], [37:1]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### ST_CHECKED_IMM.i128

Unit `msg`, architecture 15. Match `0x0302009C00000000` under mask `0x03FA00DF00000000`.
- Syntax: `ST_CHECKED_IMM.i128 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count4(4); memory_width_large[35:2]=i128(3); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=ST_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### ST_CHECKED_IMM.i16

Unit `msg`, architecture 15. Match `0x0302008900000000` under mask `0x03FA00DF00000000`.
- Syntax: `ST_CHECKED_IMM.i16 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:uint, src2`
- Fixed: lane (virtual)=h0(0); sr_count[32:3]=count1(1); memory_width_small[35:2]=i16(1); sr_control2[38:1]=read(0);
  sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=ST_CHECKED_IMM(0);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### ST_CHECKED_IMM.i24

Unit `msg`, architecture 15. Match `0x0302009100000000` under mask `0x03FA00DF00000000`.
- Syntax: `ST_CHECKED_IMM.i24 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i24(2); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=ST_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### ST_CHECKED_IMM.i32

Unit `msg`, architecture 15. Match `0x0302009900000000` under mask `0x03FA00DF00000000`.
- Syntax: `ST_CHECKED_IMM.i32 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count1(1); memory_width_small[35:2]=i32(3); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=ST_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### ST_CHECKED_IMM.i48

Unit `msg`, architecture 15. Match `0x0302008200000000` under mask `0x03FA00DF00000000`.
- Syntax: `ST_CHECKED_IMM.i48 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i48(0); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=ST_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### ST_CHECKED_IMM.i64

Unit `msg`, architecture 15. Match `0x0302008A00000000` under mask `0x03FA00DF00000000`.
- Syntax: `ST_CHECKED_IMM.i64 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count2(2); memory_width_large[35:2]=i64(1); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=ST_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### ST_CHECKED_IMM.i8

Unit `msg`, architecture 15. Match `0x0302008100000000` under mask `0x03FA00DF00000000`.
- Syntax: `ST_CHECKED_IMM.i8 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:uint, src2`
- Fixed: lane (virtual)=b0(0); sr_count[32:3]=count1(1); memory_width_small[35:2]=i8(0); sr_control2[38:1]=read(0);
  sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=ST_CHECKED_IMM(0);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### ST_CHECKED_IMM.i96

Unit `msg`, architecture 15. Match `0x0302009300000000` under mask `0x03FA00DF00000000`.
- Syntax: `ST_CHECKED_IMM.i96 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: sr_count[32:3]=count3(3); memory_width_large[35:2]=i96(2); sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1);
  operands[49:1]=msg_operands2_src02(1); opcode1[51:3]=ST_CHECKED_IMM(0); subclass[54:1]=is_not_tex(0);
  instruction_class[55:3]=msg_group_a(6)
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) | (offset_ext << 11) (uint); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0];
  offset_hi[27:3] = offset[10:8]; offset_ext[37:1] = offset[11:11]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]; offset_lo[8:8] =
  offset[7:0]

#### ST_CVT

Unit `msg`, architecture 15. Match `0x0312008000000000` under mask `0x03FA00C008000000`.
- Syntax: `ST_CVT {.message_slot_index} {.flow} {.access} {.vecsize} {.register_format} : sr(in), src0, #offset:uint, src2`
- Fixed: sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands2_src02(1);
  opcode1[51:3]=ST_CVT(2); subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:1]
- Fields: register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; access[35:3] access_store_m, default none; staging_register_index[40:8] uint, max
  127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; offset[8:8] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; sr_count[32:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only
  count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### ST_MULTI

Unit `msg`, architecture 15. Match `0x0324008000000000` under mask `0x03FE00C038000000`.
- Syntax: `ST_MULTI {.sr_count} {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: sr_control2[38:1]=read(0); sr_control[39:1]=read_or_read_write(1); operands[49:1]=msg_operands01(0); opcode1[50:4]=ST_MULTI(9);
  subclass[54:1]=is_not_tex(0); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [27:3]
- Fields: access[24:3] access_store_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  sr_count[32:6] ls_multi_sr_count_m; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  offset[8:16] int
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ST_TILE

Unit `msg`, architecture 15. Match `0x03C0008000000000` under mask `0x03F800F808000000`.
- Syntax: `ST_TILE {.message_slot_index} {.flow} {.vecsize} {.register_format} : sr(in), src0, src1, src2`
- Fixed: sr_control2[38:1]=read(0); sr_control[39:1]=read_or_write_var_tex(1); opcode1[51:3]=ST_TILE(0);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [27:1], [35:3]
- Fields: register_format[24:3] register_file_format_general_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; sr_count[32:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); src0_hi[48:1] = src0[8:8]; src1_hi[49:1] = src1[8:8];
  src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]

#### SWZ.v2i16 (alias of IADD.v2u16)

Unit `cvt`, architecture 15. Match `0x008600000800C000` under mask `0x039E000FFFFFFF00`.
- Syntax: `SWZ.v2i16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=ADD(0); saturate[25:1]=none(0); swz1[26:4]=h01(2); src1_hi[49:1]=1; datatype[50:3]=v2u16(1);
  instruction_class[55:3]=dst32_operands2(1); src1_lo[8:8]=192
- Must be zero: [21:4], [30:6]
- Fields: swz0[36:4] swiz_int_m, default h01; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### TEX_DUAL

Unit `msg`, architecture 15. Match `0x0340000000000000` under mask `0x03F6000000000100`.
- Syntax: `TEX_DUAL {.message_slot_index} {.flow} {.skip} {.dimensionality} {.projection_enable} {.primary_width} {.primary_write_mask}
  {.secondary_width} {.secondary_write_mask} {.array_enable} {.texel_offset} {.compare_enable} {.lod_mode} : sw(out), sr(in), src0`
- Fixed: opcode1[52:2]=TEX_DUAL(0); subclass[54:1]=is_tex(1); instruction_class[55:3]=msg_group_a(6); wide_indices[8:1]=none(0)
- Must be zero: [49:2]
- Fields: array_enable[10:1] tex_dual_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default none;
  compare_enable[12:1] tex_compare_enable_m, default none; lod_mode[13:3] tex_dual_lod_mode_m; staging_register_write_index[16:8] uint,
  max 127; primary_write_mask[24:4] tex_dual_primary_write_mask_m, default primary_rgba; dimensionality[28:2] tex_dimensionality_m;
  message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; primary_width[38:1] tex_dual_primary_width_m; skip[39:1]
  tex_skip_m, default none; staging_register_index[40:8] uint, max 127; secondary_width[51:1] tex_dual_secondary_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; projection_enable[9:1] tex_projection_enable_m, default none
- Computed: secondary_write_mask (virtual) = ones((sr_write_count - ((popcount(primary_write_mask) - 1) >> (primary_width ^ 1))) <<
  (secondary_width ^ 1)) (tex_dual_secondary_write_mask_m, default secondary_rgba); src0 (virtual) = src0_lo | (src0_hi << 8)
  (SourceEncoding64); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = ((2 if (dimensionality == tex2d); else dimensionality ^ 1) +
  projection_enable + array_enable + texel_offset + compare_enable + (2 if (lod_mode == grdesc); 1 if lod_mode in {explicit,
  computed_bias, computed_bias_force_delta}; else 0)) & 7 (sr_count_tex_t); sr_write_count[35:3] = ((popcount(primary_write_mask) - 1) >>
  (primary_width ^ 1)) + ((popcount(secondary_write_mask) - 1) >> (secondary_width ^ 1)) + 1 (sr_write_count_t, only
  write2/write3/write4/write5/write6/write7/write8); src0_hi[48:1] = src0[8:8]

#### TEX_FETCH

Unit `msg`, architecture 15. Match `0x0368000000000000` under mask `0x03FE00000000F200`.
- Syntax: `TEX_FETCH {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.array_enable} {.texel_offset} : sw(out), sr(in), src0`
- Fixed: opcode1[51:3]=TEX_FETCH(5); subclass[54:1]=is_tex(1); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [12:4], [49:2], [9:1]
- Fields: array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_si_m, default none;
  staging_register_write_index[16:8] uint, max 127; write_mask[24:4] tex_write_mask_m, default rgba; dimensionality[28:2]
  tex_dimensionality_m, only tex1d/tex2d/tex3d; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  register_width[38:1] tex_width_m; skip[39:1] tex_skip_m, default none; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = (2 if (dimensionality
  == tex2d); else dimensionality ^ 1) + array_enable + texel_offset (sr_count_tex_t, only count1/count2/count3/count4);
  sr_write_count[35:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4);
  src0_hi[48:1] = src0[8:8]

#### TEX_GATHER

Unit `msg`, architecture 15. Match `0x0370000000000000` under mask `0x03FE000000000000`.
- Syntax: `TEX_GATHER {.message_slot_index} {.flow} {.skip} {.dimensionality} {.projection_enable} {.register_width} {.write_mask}
  {.wide_indices} {.array_enable} {.texel_offset} {.compare_enable} {.coordinate_mode} {.gather_component} : sw(out), sr(in), src0`
- Fixed: opcode1[51:3]=TEX_GATHER(6); subclass[54:1]=is_tex(1); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [49:2]
- Fields: array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default none; compare_enable[12:1]
  tex_compare_enable_m, default none; coordinate_mode[13:1] tex_coordinate_mode_m, default float_coordinates; gather_component[14:2]
  tex_gather_component_m; staging_register_write_index[16:8] uint, max 127; write_mask[24:4] tex_write_mask_m, default rgba;
  dimensionality[28:2] tex_dimensionality_m, only tex2d/cube; message_slot_index[30:2] message_slot_narrow_index_m, only
  slot0/slot1/slot2; register_width[38:1] tex_width_m; skip[39:1] tex_skip_m, default none; staging_register_index[40:8] uint, max 127;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1]
  tex_projection_enable_m, default none
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = 2 + projection_enable
  + array_enable + compare_enable + texel_offset (sr_count_tex_t, only count2/count3/count4/count5/count6); sr_write_count[35:3] =
  (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4); src0_hi[48:1] = src0[8:8]

#### TEX_GRADIENT

Unit `msg`, architecture 15. Match `0x0360000000000000` under mask `0x03FE000000000C00`.
- Syntax: `TEX_GRADIENT {.message_slot_index} {.flow} {.skip} {.dimensionality} {.projection_enable} {.register_width} {.write_mask}
  {.wide_indices} {.coordinate_or_derivative} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), sr(in), src0`
- Fixed: opcode1[51:3]=TEX_GRADIENT(4); subclass[54:1]=is_tex(1); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [10:2], [49:2]
- Fields: lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m;
  staging_register_write_index[16:8] uint, max 127; write_mask[24:4] tex_gradient_write_mask_m, default rgba; dimensionality[28:2]
  tex_dimensionality_m; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; register_width[38:1]
  tex_gradient_width_m; skip[39:1] tex_gradient_skip_m, default none; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1]
  tex_projection_enable_m, default none
- Computed: coordinate_or_derivative (virtual) = force_delta_enable | (derivative_enable << 1) (tex_coordinate_or_derivative_m); src0
  (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; force_delta_enable[12:1] = coordinate_or_derivative &
  1 (tex_force_delta_enable_m); derivative_enable[15:1] = coordinate_or_derivative >> 1 (tex_derivative_enable_m); sr_count[32:3] = ((2 if
  (dimensionality == tex2d); else dimensionality ^ 1) << (coordinate_or_derivative >> 1)) + projection_enable (sr_count_tex_t, only
  count1/count2/count3/count4/count6); sr_write_count[35:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only
  write1/write2/write3/write4); src0_hi[48:1] = src0[8:8]

#### TEX_SINGLE

Unit `msg`, architecture 15. Match `0x0350000000000000` under mask `0x03FE000000000000`.
- Syntax: `TEX_SINGLE {.message_slot_index} {.flow} {.skip} {.dimensionality} {.projection_enable} {.register_width} {.write_mask}
  {.wide_indices} {.array_enable} {.texel_offset} {.compare_enable} {.lod_mode} : sw(out), sr(in), src0`
- Fixed: opcode1[51:3]=TEX_SINGLE(2); subclass[54:1]=is_tex(1); instruction_class[55:3]=msg_group_a(6)
- Must be zero: [49:2]
- Fields: array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default none; compare_enable[12:1]
  tex_compare_enable_m, default none; lod_mode[13:3] tex_lod_mode_m; staging_register_write_index[16:8] uint, max 127; write_mask[24:4]
  tex_write_mask_m, default rgba; dimensionality[28:2] tex_dimensionality_m; message_slot_index[30:2] message_slot_narrow_index_m, only
  slot0/slot1/slot2; register_width[38:1] tex_width_m; skip[39:1] tex_skip_m, default none; staging_register_index[40:8] uint, max 127;
  flow[58:4] flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1]
  tex_projection_enable_m, default none
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; sr_count[32:3] = ((2 if
  (dimensionality == tex2d); else dimensionality ^ 1) + projection_enable + array_enable + texel_offset + compare_enable + (2 if (lod_mode
  == grdesc); 1 if lod_mode in {explicit, computed_bias, computed_bias_force_delta}; else 0)) & 7 (sr_count_tex_t); sr_write_count[35:3] =
  (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4); src0_hi[48:1] = src0[8:8]

#### U16_TO_U32

Unit `cvt`, architecture 15. Match `0x0000000000540000` under mask `0x039E00FFEFFFFF00`.
- Syntax: `U16_TO_U32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=U16_TO_U32(20); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [29:11], [8:8]
- Fields: lane0[28:1] lane16_m, default h0; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### U32_TO_F32

Unit `cvt`, architecture 15. Match `0x0000000000590000` under mask `0x039E0008FFFFFF00`.
- Syntax: `U32_TO_F32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=U32_TO_F32(25); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:7], [35:1], [8:8]
- Fields: round[32:3] round_extended_m, default none, only none/round_up/round_down/round_zero/round_na; widen0[36:4] widen_int_m, default
  none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### U8_TO_U32

Unit `cvt`, architecture 15. Match `0x0000000000500000` under mask `0x039E00FFCFFFFF00`.
- Syntax: `U8_TO_U32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=U8_TO_U32(16); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:3], [30:10], [8:8]
- Fields: lane0[28:2] lane8_m, default b0; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### V2S8_TO_V2S16

Unit `cvt`, architecture 15. Match `0x0000000000420000` under mask `0x039E000FFFFFFF00`.
- Syntax: `V2S8_TO_V2S16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=V2S8_TO_V2S16(2); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:11], [8:8]
- Fields: swz0[36:4] swiz8_2_full_m, default b02; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### V2U8_TO_V2U16

Unit `cvt`, architecture 15. Match `0x0000000000520000` under mask `0x039E000FFFFFFF00`.
- Syntax: `V2U8_TO_V2U16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=V2U8_TO_V2U16(18); opcode1[21:4]=CONVERT(2); imm_opcode[49:4]=NON_WIDE_IMM(0);
  instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:11], [8:8]
- Fields: swz0[36:4] swiz8_2_full_m, default b02; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### VAR_TEX_BUF_DUAL

Unit `msg`, architecture 15. Match `0x03C200C000000000` under mask `0x03F200C00C000100`.
- Syntax: `VAR_TEX_BUF_DUAL {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.projection_enable} {.primary_width} {.primary_write_mask} {.secondary_width} {.secondary_write_mask} {.array_enable} {.compare_enable}
  {.lod_mode} : sw(out), src0, src2`
- Fixed: primary_write_mask (virtual)=primary_rgba(15); sr_control2[38:1]=write_var_tex(1); sr_control[39:1]=read_or_write_var_tex(1);
  var_tex_or_buf[49:1]=is_var_tex_buf(1); opcode1[52:2]=VAR_TEX_DUAL(0); subclass[54:1]=msg_operands3_or_var_tex(1);
  instruction_class[55:3]=msg_group_b(7); wide_indices[8:1]=none(0)
- Must be zero: [26:2]
- Fields: array_enable[10:1] var_tex_dual_array_enable_m, default none; source_format[11:1] var_tex_buf_source_format_m, default src_f32;
  compare_enable[12:1] var_tex_compare_enable_m, default none; lod_mode[13:3] var_tex_dual_lod_mode_m; primary_width[24:1]
  tex_dual_primary_width_m; skip[25:1] tex_skip_m, default none; dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; secondary_width[51:1]
  tex_dual_secondary_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint; projection_enable[9:1] var_tex_projection_enable_m,
  default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); secondary_write_mask (virtual) = ones((sr_write_count - ((primary_width << 1) + 1)) << (secondary_width ^ 1))
  (tex_dual_secondary_write_mask_m, default secondary_rgba); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] =
  src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); update (virtual) = (retrieve if (encoded_sample_and_update ==
  retrieve); clobber if (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); src2_lo[16:8] = src2[7:0];
  encoded_sample_and_update[32:3] = (retrieve if (update == retrieve); else sample_position | (4 if (update == clobber); else 0))
  (encoded_sample_and_update_m); sr_write_count[35:3] = (2 if (primary_width == primary_dst16); else 4) + ((popcount(secondary_write_mask)
  - 1) >> (secondary_width ^ 1)) (sr_write_count_t, only write3/write4/write5/write6/write7/write8); src0_hi[48:1] = src0[8:8];
  src2_hi[50:1] = src2[8:8]

#### VAR_TEX_BUF_GATHER

Unit `msg`, architecture 15. Match `0x03F200C010000000` under mask `0x03FA00C03C002000`.
- Syntax: `VAR_TEX_BUF_GATHER {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.projection_enable} {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.gather_component} : sw(out),
  src0, src2`
- Fixed: coordinate_mode[13:1]=float_coordinates(0); dimensionality[28:2]=tex2d(1); sr_control2[38:1]=write_var_tex(1);
  sr_control[39:1]=read_or_write_var_tex(1); var_tex_or_buf[49:1]=is_var_tex_buf(1); opcode1[51:3]=VAR_TEX_GATHER(6);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [26:2]
- Fields: array_enable[10:1] var_tex_array_enable_m, default none; source_format[11:1] var_tex_buf_source_format_m, default src_f32;
  compare_enable[12:1] var_tex_compare_enable_m, default none; gather_component[14:2] tex_gather_component_m; register_width[24:1]
  tex_width_m; skip[25:1] tex_skip_m, default none; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1]
  tex_wide_indices_enable_m, default none; projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) =
  src2_lo | (src2_hi << 8) (SourceEncoding); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if
  (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) <<
  (register_width ^ 1)) (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); src2_lo[16:8] = src2[7:0]; encoded_sample_and_update[32:3] =
  (retrieve if (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m);
  sr_write_count[35:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4);
  src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### VAR_TEX_BUF_GRADIENT

Unit `msg`, architecture 15. Match `0x03E200C000000000` under mask `0x03FA00C00C009400`.
- Syntax: `VAR_TEX_BUF_GRADIENT {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.projection_enable} {.register_width} {.write_mask} {.wide_indices} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), src0, src2`
- Fixed: force_delta_enable[12:1]=none(0); derivative_enable[15:1]=none(0); sr_control2[38:1]=write_var_tex(1);
  sr_control[39:1]=read_or_write_var_tex(1); var_tex_or_buf[49:1]=is_var_tex_buf(1); opcode1[51:3]=VAR_TEX_GRADIENT(4);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [10:1], [26:2]
- Fields: source_format[11:1] var_tex_buf_source_format_m, default src_f32; lod_bias_disable[13:1] tex_lod_bias_disable_m;
  lod_clamp_disable[14:1] tex_lod_clamp_disable_m; register_width[24:1] tex_gradient_width_m; skip[25:1] tex_gradient_skip_m, default
  none; dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1]
  tex_wide_indices_enable_m, default none; projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) =
  src2_lo | (src2_hi << 8) (SourceEncoding); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if
  (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) <<
  (register_width ^ 1)) (tex_gradient_write_mask_m, default rgba, only r/rg/rgb/rgba); src2_lo[16:8] = src2[7:0];
  encoded_sample_and_update[32:3] = (retrieve if (update == retrieve); else sample_position | (4 if (update == clobber); else 0))
  (encoded_sample_and_update_m); sr_write_count[35:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only
  write1/write2/write3/write4); src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### VAR_TEX_BUF_SINGLE

Unit `msg`, architecture 15. Match `0x03D200C000000000` under mask `0x03FA00C00C000000`.
- Syntax: `VAR_TEX_BUF_SINGLE {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.projection_enable} {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.lod_mode} : sw(out), src0,
  src2`
- Fixed: sr_control2[38:1]=write_var_tex(1); sr_control[39:1]=read_or_write_var_tex(1); var_tex_or_buf[49:1]=is_var_tex_buf(1);
  opcode1[51:3]=VAR_TEX_SINGLE(2); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [26:2]
- Fields: array_enable[10:1] var_tex_array_enable_m, default none; source_format[11:1] var_tex_buf_source_format_m, default src_f32;
  compare_enable[12:1] var_tex_compare_enable_m, default none; lod_mode[13:3] var_tex_lod_mode_m; register_width[24:1] tex_width_m;
  skip[25:1] tex_skip_m, default none; dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:2]
  message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1]
  var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) =
  src2_lo | (src2_hi << 8) (SourceEncoding); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if
  (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) <<
  (register_width ^ 1)) (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); src2_lo[16:8] = src2[7:0]; encoded_sample_and_update[32:3] =
  (retrieve if (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m);
  sr_write_count[35:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4);
  src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### VAR_TEX_DUAL

Unit `msg`, architecture 15. Match `0x03C000C000000000` under mask `0x03F200C00C000900`.
- Syntax: `VAR_TEX_DUAL {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.projection_enable}
  {.primary_width} {.primary_write_mask} {.secondary_width} {.secondary_write_mask} {.array_enable} {.compare_enable} {.lod_mode} :
  sw(out), src0, src2`
- Fixed: primary_write_mask (virtual)=primary_rgba(15); texel_offset[11:1]=none(0); sr_control2[38:1]=write_var_tex(1);
  sr_control[39:1]=read_or_write_var_tex(1); var_tex_or_buf[49:1]=is_var_tex(0); opcode1[52:2]=VAR_TEX_DUAL(0);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7); wide_indices[8:1]=none(0)
- Must be zero: [26:2]
- Fields: array_enable[10:1] var_tex_dual_array_enable_m, default none; compare_enable[12:1] var_tex_compare_enable_m, default none;
  lod_mode[13:3] var_tex_dual_lod_mode_m; primary_width[24:1] tex_dual_primary_width_m; skip[25:1] tex_skip_m, default none;
  dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2;
  staging_register_index[40:8] uint, max 127; secondary_width[51:1] tex_dual_secondary_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint; projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); secondary_write_mask (virtual) = ones((sr_write_count - ((primary_width << 1) + 1)) << (secondary_width ^ 1))
  (tex_dual_secondary_write_mask_m, default secondary_rgba); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] =
  src0[7:0]; src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); update (virtual) = (retrieve if (encoded_sample_and_update ==
  retrieve); clobber if (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); src2_lo[16:8] = src2[7:0];
  encoded_sample_and_update[32:3] = (retrieve if (update == retrieve); else sample_position | (4 if (update == clobber); else 0))
  (encoded_sample_and_update_m); sr_write_count[35:3] = (2 if (primary_width == primary_dst16); else 4) + ((popcount(secondary_write_mask)
  - 1) >> (secondary_width ^ 1)) (sr_write_count_t, only write3/write4/write5/write6/write7/write8); src0_hi[48:1] = src0[8:8];
  src2_hi[50:1] = src2[8:8]

#### VAR_TEX_GATHER

Unit `msg`, architecture 15. Match `0x03F000C010000000` under mask `0x03FA00C03C002800`.
- Syntax: `VAR_TEX_GATHER {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.projection_enable}
  {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.gather_component} : sw(out), src0, src2`
- Fixed: texel_offset[11:1]=none(0); coordinate_mode[13:1]=float_coordinates(0); dimensionality[28:2]=tex2d(1);
  sr_control2[38:1]=write_var_tex(1); sr_control[39:1]=read_or_write_var_tex(1); var_tex_or_buf[49:1]=is_var_tex(0);
  opcode1[51:3]=VAR_TEX_GATHER(6); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [26:2]
- Fields: array_enable[10:1] var_tex_array_enable_m, default none; compare_enable[12:1] var_tex_compare_enable_m, default none;
  gather_component[14:2] tex_gather_component_m; register_width[24:1] tex_width_m; skip[25:1] tex_skip_m, default none;
  message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1]
  var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) =
  src2_lo | (src2_hi << 8) (SourceEncoding); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if
  (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) <<
  (register_width ^ 1)) (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); src2_lo[16:8] = src2[7:0]; encoded_sample_and_update[32:3] =
  (retrieve if (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m);
  sr_write_count[35:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4);
  src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### VAR_TEX_GRADIENT

Unit `msg`, architecture 15. Match `0x03E000C000000000` under mask `0x03FA00C00C009C00`.
- Syntax: `VAR_TEX_GRADIENT {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.projection_enable}
  {.register_width} {.write_mask} {.wide_indices} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), src0, src2`
- Fixed: force_delta_enable[12:1]=none(0); derivative_enable[15:1]=none(0); sr_control2[38:1]=write_var_tex(1);
  sr_control[39:1]=read_or_write_var_tex(1); var_tex_or_buf[49:1]=is_var_tex(0); opcode1[51:3]=VAR_TEX_GRADIENT(4);
  subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [10:2], [26:2]
- Fields: lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m; register_width[24:1]
  tex_gradient_width_m; skip[25:1] tex_gradient_skip_m, default none; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1]
  var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) =
  src2_lo | (src2_hi << 8) (SourceEncoding); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if
  (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) <<
  (register_width ^ 1)) (tex_gradient_write_mask_m, default rgba, only r/rg/rgb/rgba); src2_lo[16:8] = src2[7:0];
  encoded_sample_and_update[32:3] = (retrieve if (update == retrieve); else sample_position | (4 if (update == clobber); else 0))
  (encoded_sample_and_update_m); sr_write_count[35:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only
  write1/write2/write3/write4); src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### VAR_TEX_SINGLE

Unit `msg`, architecture 15. Match `0x03D000C000000000` under mask `0x03FA00C00C000800`.
- Syntax: `VAR_TEX_SINGLE {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.projection_enable}
  {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.lod_mode} : sw(out), src0, src2`
- Fixed: texel_offset[11:1]=none(0); sr_control2[38:1]=write_var_tex(1); sr_control[39:1]=read_or_write_var_tex(1);
  var_tex_or_buf[49:1]=is_var_tex(0); opcode1[51:3]=VAR_TEX_SINGLE(2); subclass[54:1]=msg_operands3_or_var_tex(1);
  instruction_class[55:3]=msg_group_b(7)
- Must be zero: [26:2]
- Fields: array_enable[10:1] var_tex_array_enable_m, default none; compare_enable[12:1] var_tex_compare_enable_m, default none;
  lod_mode[13:3] var_tex_lod_mode_m; register_width[24:1] tex_width_m; skip[25:1] tex_skip_m, default none; dimensionality[28:2]
  var_tex_dimensionality_m; message_slot_index[30:2] message_slot_narrow_index_m, only slot0/slot1/slot2; staging_register_index[40:8]
  uint, max 127; flow[58:4] flow_control_m; fau_page_index[62:2] uint; wide_indices[8:1] tex_wide_indices_enable_m, default none;
  projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) =
  src2_lo | (src2_hi << 8) (SourceEncoding); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if
  (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) <<
  (register_width ^ 1)) (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); src2_lo[16:8] = src2[7:0]; encoded_sample_and_update[32:3] =
  (retrieve if (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m);
  sr_write_count[35:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4);
  src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### WMASK

Unit `cvt`, architecture 15. Match `0x0000000000A00000` under mask `0x039E000FFFFFFF00`.
- Syntax: `WMASK {.flow} {.subgroup} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=WMASK(0); opcode1[21:4]=WMASK(5); imm_opcode[49:4]=NON_WIDE_IMM(0); instruction_class[55:3]=dst32_operands01(0)
- Must be zero: [25:11], [8:8]
- Fields: subgroup[36:4] clper_subgroup_size_m; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### XOR.i32 (alias of LSHIFT_XOR.i32)

Unit `cvt`, architecture 15. Match `0x010A00025000C000` under mask `0x039A0003FF00FF00`.
- Syntax: `XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: datatype_int[24:2]=i32(0); lanes1[26:4]=b0(4); opcode2[30:4]=lshift_xor(9); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m;
  fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### XOR.i64 (alias of LSHIFT_XOR.i64)

Unit `sfu`, architecture 15. Match `0x028A00025000C000` under mask `0x03FA0003FF00FF00`.
- Syntax: `XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: opcode1[24:2]=SHIFT_BITWISE_I64(0); lanes1[26:4]=b0(4); opcode2[30:4]=lshift_xor(9); src1_hi[49:1]=1;
  operands[51:2]=dst64_operands3(1); subclass[53:2]=dst64(0); instruction_class[55:3]=misc(5); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:8] uint, max 126, encoded align(2); flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding64); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding64); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### XOR.v2i16 (alias of LSHIFT_XOR.v2i16)

Unit `sfu`, architecture 15. Match `0x010A00024100C000` under mask `0x039A0003FF00FF00`.
- Syntax: `XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: datatype_int[24:2]=v2i16(1); lanes1[26:4]=b02(0); opcode2[30:4]=lshift_xor(9); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### XOR.v4i8 (alias of LSHIFT_XOR.v4i8)

Unit `sfu`, architecture 15. Match `0x010A00024200C000` under mask `0x039A0003FF00FF00`.
- Syntax: `XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: datatype_int[24:2]=v4i8(2); lanes1[26:4]=b0123(0); opcode2[30:4]=lshift_xor(9); src1_hi[49:1]=1; opcode1[51:2]=SHIFT_BITWISE(1);
  instruction_class[55:3]=dst32_operands3(2); src1_lo[8:8]=192
- Fields: not_result[34:1] not_m, default none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src2 (virtual) = src2_lo | (src2_hi <<
  8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8]; src2_hi[50:1] = src2[8:8]

#### XOR_IMM.i32

Unit `cvt`, architecture 15. Match `0x0014000000000000` under mask `0x039E000000000000`.
- Syntax: `XOR_IMM.i32 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: imm_opcode[49:4]=XOR_IMM_I32(10); instruction_class[55:3]=dst32_operands01(0)
- Fields: dest_register_index[40:8] uint, max 127; dest_width[53:2] dest_width_m; flow[58:4] flow_control_m; fau_page_index[62:2] uint;
  imm1w[8:32] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src0_hi[48:1] = src0[8:8]

#### ZS_EMIT

Unit `msg`, architecture 15. Match `0x03D0000900000000` under mask `0x03F800FFFC000000`.
- Syntax: `ZS_EMIT {.message_slot_index} {.flow} {.z} {.stencil} : sw(out), src0, src1, src2`
- Fixed: message_slot_index[30:2]=slot0(0); sr_count[32:3]=count1(1); opcode2[35:3]=ZS_EMIT(1); sr_control[39:1]=write(0);
  opcode1[51:3]=PIXEL_SHADER_FLOW(2); subclass[54:1]=msg_operands3_or_var_tex(1); instruction_class[55:3]=msg_group_b(7)
- Must be zero: [26:4], [38:1]
- Fields: stencil[24:1] stencil_m, default none; z[25:1] z_m, default none; staging_register_index[40:8] uint, max 127; flow[58:4]
  flow_control_m; fau_page_index[62:2] uint
- Computed: src0 (virtual) = src0_lo | (src0_hi << 8) (SourceEncoding); src0_lo[0:8] = src0[7:0]; src1 (virtual) = src1_lo | (src1_hi <<
  8) (SourceEncoding); src2 (virtual) = src2_lo | (src2_hi << 8) (SourceEncoding); src2_lo[16:8] = src2[7:0]; src0_hi[48:1] = src0[8:8];
  src1_hi[49:1] = src1[8:8]; src2_hi[50:1] = src2[8:8]; src1_lo[8:8] = src1[7:0]
