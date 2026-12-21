# Arm Mali Valhall and fifth generation (v9 to v14) instruction encodings, part 1 of 2 (ACMPXCHG.i32 to ST_CHECKED.i128)

Companion to [MaliShaderIsa.md](MaliShaderIsa.md). Generated from Arm's machine-readable instruction description
(`isa-v9-v14.xml`, Mesa commit 3a97c266) by a script; the main document explains the notation.

Notation: the syntax line lists the mnemonic, its optional modifiers in braces, a colon, then the operands.
`name[pos:width]` is a bit field (bit 0 is the least significant bit of the instruction). "Match" and
"mask" give the bits fixed by the opcode and by must-be-zero fields: an instruction word `w` is this instruction
when `(w & mask) == match`. Enumerated values are written `name(value)`. "Computed" fields are derived from the
syntax modifiers by the expression shown: `a[h:l]` is bits h..l of a, `ones(n)` is `(1 << n) - 1`, `popcount` counts
set bits, `(x if c; ...; else y)` picks the first true condition, and `first of [v if c; ...]` likewise yields the
value v of the first true condition. "States" are named conditions; fields marked "when S" exist only in state S.

Parts: [ACMPXCHG.i32 to ST_CHECKED.i128](MaliShaderIsa.Valhall1.md), [ST_CHECKED.i128 to ZS_EMIT](MaliShaderIsa.Valhall2.md).

Enumerations used by the fields are in [MaliShaderIsa.ValhallEnums.md](MaliShaderIsa.ValhallEnums.md).

## Instructions

#### ACMPXCHG.i32

Unit `msg`, architecture 9 to 14. Match `0x0120C0041FC00000` under mask `0x81FFC0FE3FC00000`.
- Syntax: `ACMPXCHG.i32 {.message_slot_index} {.flow} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_opc[22:4]=axchg(15); compare[26:1]=compare(1); memory_width[27:3]=i32(3); sr_count[33:3]=count2(2);
  sr_write_count[36:3]=write1(0); staging_register_control_32[46:2]=read_write(3); opcode1[48:4]=ATOM_RETURN(0);
  instruction_class[52:5]=S2RW(18)
- Must be zero: [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; staging_register_write_index[16:6] uint; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded
  align(4)

#### ACMPXCHG.i64

Unit `msg`, architecture 9 to 14. Match `0x0120C0182FC00000` under mask `0x81FFC0FE3FC00000`.
- Syntax: `ACMPXCHG.i64 {.message_slot_index} {.flow} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_opc[22:4]=axchg(15); compare[26:1]=compare(1); memory_width[27:3]=i64(5); sr_count[33:3]=count4(4);
  sr_write_count[36:3]=write2(1); staging_register_control_32[46:2]=read_write(3); opcode1[48:4]=ATOM_RETURN(0);
  instruction_class[52:5]=S2RW(18)
- Must be zero: [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; staging_register_write_index[16:6] uint; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded
  align(8)

#### ADR (alias of IADD_IMM.i32)

Unit `cvt`, architecture 9 to 14. Match `0x0710C000000000FE` under mask `0x87FFC000000000FF`.
- Syntax: `ADR {.flow} : dest{.dest_width}, @imm1w:pc_rel_label_signed`
- Fixed: src0[0:8]=254; dest_width[46:2]=none(3); opcode1[48:4]=ADD_IMM_I32(0); instruction_class[52:5]=R1I(17); fau_page_index[57:2]=3
- Must be zero: [63:1]
- Fields: dest_register_index[40:6] uint; flow[59:4] flow_control_m; imm1w[8:32] pc_rel_label_signed

#### AND.i32 (alias of LSHIFT_AND.i32)

Unit `sfu`, architecture 9 to 10. Match `0x00B400011000C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### AND.i32 (alias of LSHIFT_AND.i32)

Unit `cvt`, architecture 11 to 13. Match `0x00B400011000C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### AND.i32 (alias of LSHIFT_AND.i32)

Unit `cvt`, architecture 14. Match `0x00B400011000C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### AND.i64 (alias of LSHIFT_AND.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C0011000C000` under mask `0x81FFC007BF00FF00`.
- Syntax: `AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### AND.i64 (alias of LSHIFT_AND.i64)

Unit `sfu`, architecture 14. Match `0x01B7C0011000C000` under mask `0x81FFC007BF00FF00`.
- Syntax: `AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### AND.v2i16 (alias of LSHIFT_AND.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B500010000C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b02(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### AND.v2i16 (alias of LSHIFT_AND.v2i16)

Unit `sfu`, architecture 14. Match `0x00B500010000C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b02(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### AND.v4i8 (alias of LSHIFT_AND.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B600010000C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b0123(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### AND.v4i8 (alias of LSHIFT_AND.v4i8)

Unit `sfu`, architecture 14. Match `0x00B600010000C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); lanes1[26:4]=b0123(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### AND_IMM.i32

Unit `cvt`, architecture 11 to 14. Match `0x0118000000000000` under mask `0x81FF000000000000`.
- Syntax: `AND_IMM.i32 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: opcode1[48:4]=AND_IMM_I32(8); instruction_class[52:5]=R1I(17)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; imm1w[8:32] uint

#### ARSHIFT.i32 (alias of ARSHIFT_OR.i32)

Unit `sfu`, architecture 9 to 10. Match `0x00B4000401C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `ARSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT.i32 (alias of ARSHIFT_OR.i32)

Unit `cvt`, architecture 11 to 13. Match `0x00B4000401C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `ARSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT.i32 (alias of ARSHIFT_OR.i32)

Unit `cvt`, architecture 14. Match `0x00B4000401C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `ARSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT.i64 (alias of ARSHIFT_OR.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00401C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `ARSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ARSHIFT.i64 (alias of ARSHIFT_OR.i64)

Unit `sfu`, architecture 14. Match `0x01B7C00401C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `ARSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ARSHIFT.v2i16 (alias of ARSHIFT_OR.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B5000401C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `ARSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT.v2i16 (alias of ARSHIFT_OR.v2i16)

Unit `sfu`, architecture 14. Match `0x00B5000401C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `ARSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT.v4i8 (alias of ARSHIFT_OR.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B6000401C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `ARSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT.v4i8 (alias of ARSHIFT_OR.v4i8)

Unit `sfu`, architecture 14. Match `0x00B6000401C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `ARSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_AND.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000400000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_AND.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000400000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_AND.i32

Unit `cvt`, architecture 14. Match `0x00B4000400000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_AND.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00400000000` under mask `0x81FFC00783000000`.
- Syntax: `ARSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ARSHIFT_AND.i64

Unit `sfu`, architecture 14. Match `0x01B7C00400000000` under mask `0x81FFC00783000000`.
- Syntax: `ARSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ARSHIFT_AND.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000400000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_AND.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000400000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_AND.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000400000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_AND.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000400000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_OR.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000401000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_OR.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000401000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_OR.i32

Unit `cvt`, architecture 14. Match `0x00B4000401000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_OR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00401000000` under mask `0x81FFC00783000000`.
- Syntax: `ARSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ARSHIFT_OR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00401000000` under mask `0x81FFC00783000000`.
- Syntax: `ARSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ARSHIFT_OR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000401000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_OR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000401000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_OR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000401000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_OR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000401000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_XOR.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000402000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_XOR.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000402000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_XOR.i32

Unit `cvt`, architecture 14. Match `0x00B4000402000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ARSHIFT_XOR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00402000000` under mask `0x81FFC00783000000`.
- Syntax: `ARSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ARSHIFT_XOR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00402000000` under mask `0x81FFC00783000000`.
- Syntax: `ARSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ARSHIFT_XOR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000402000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_XOR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000402000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_XOR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000402000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ARSHIFT_XOR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000402000000` under mask `0x81FF000783000000`.
- Syntax: `ARSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=arshift(4); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ATEST

Unit `msg`, architecture 9 to 14. Match `0x007D800200000000` under mask `0x81FFC0FFF3000000`.
- Syntax: `ATEST {.message_slot_index} {.flow} : sw(out), src0, src1{.widen1}, src2`
- Fixed: message_slot_index[30:3]=slot0(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=ATEST(13);
  instruction_class[52:5]=S3(7)
- Must be zero: [24:2], [28:2], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:2] widen_m, default none; staging_register_index[40:6] uint;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ATOM.i32

Unit `msg`, architecture 9 to 14. Match `0x0068400218000000` under mask `0x81FFC0FE3C3F0000`.
- Syntax: `ATOM.i32 {.message_slot_index} {.flow} {.atom_opc} : sr(in), src0, #offset:uint`
- Fixed: compare[26:1]=no_compare(0); memory_width[27:3]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ATOM(8); instruction_class[52:5]=S2(6)
- Must be zero: [16:6], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; atom_opc[22:4] atom_operation_m, only aadd/asmin/asmax/aumin/aumax/aand/aor/axor;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; offset[8:8] uint, encoded align(4)

#### ATOM.i64

Unit `msg`, architecture 9 to 14. Match `0x0068400028000000` under mask `0x81FFC0F03C3F0000`.
- Syntax: `ATOM.i64 {.message_slot_index} {.flow} {.atom_opc} : sr(in), src0, #offset:uint`
- Fixed: compare[26:1]=no_compare(0); memory_width[27:3]=i64(5); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ATOM(8);
  instruction_class[52:5]=S2(6)
- Must be zero: [16:6], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; atom_opc[22:4] atom_operation_m, only aaddu/aadds/aadd/asmin/asmax/aumin/aumax/aand/aor/axor;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; offset[8:8] uint, encoded align(8)
- Computed: sr_count[33:3] = (count1 if atom_opc in {aaddu, aadds}; else count2) (sr_count_t, only count1/count2)

#### ATOM1.i32

Unit `msg`, architecture 9 to 14. Match `0x0069400018000000` under mask `0x81FFFFFE3E3F0000`.
- Syntax: `ATOM1.i32 {.message_slot_index} {.flow} {.atom1_opc} : src0, #offset:uint`
- Fixed: compare[26:1]=no_compare(0); memory_width[27:3]=i32(3); sr_count[33:3]=count0(0); staging_register_index[40:6]=0;
  staging_register_control_32[46:2]=read(1); opcode1[48:4]=ATOM1(9); instruction_class[52:5]=S2(6)
- Must be zero: [16:6], [25:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; atom1_opc[22:3] atom1_operation_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded align(4)

#### ATOM1.i64

Unit `msg`, architecture 9 to 14. Match `0x0069400028000000` under mask `0x81FFFFFE3E3F0000`.
- Syntax: `ATOM1.i64 {.message_slot_index} {.flow} {.atom1_opc} : src0, #offset:uint`
- Fixed: compare[26:1]=no_compare(0); memory_width[27:3]=i64(5); sr_count[33:3]=count0(0); staging_register_index[40:6]=0;
  staging_register_control_32[46:2]=read(1); opcode1[48:4]=ATOM1(9); instruction_class[52:5]=S2(6)
- Must be zero: [16:6], [25:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; atom1_opc[22:3] atom1_operation_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded align(8)

#### ATOM1_RETURN.i32

Unit `msg`, architecture 9 to 14. Match `0x0069800218000000` under mask `0x81FFC0FE3E3F0000`.
- Syntax: `ATOM1_RETURN.i32 {.message_slot_index} {.flow} {.atom1_opc} : sw(out), src0, #offset:uint`
- Fixed: compare[26:1]=no_compare(0); memory_width[27:3]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=ATOM1(9); instruction_class[52:5]=S2(6)
- Must be zero: [16:6], [25:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; atom1_opc[22:3] atom1_operation_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded
  align(4)

#### ATOM1_RETURN.i64

Unit `msg`, architecture 9 to 14. Match `0x0069800428000000` under mask `0x81FFC0FE3E3F0000`.
- Syntax: `ATOM1_RETURN.i64 {.message_slot_index} {.flow} {.atom1_opc} : sw(out), src0, #offset:uint`
- Fixed: compare[26:1]=no_compare(0); memory_width[27:3]=i64(5); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=ATOM1(9); instruction_class[52:5]=S2(6)
- Must be zero: [16:6], [25:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; atom1_opc[22:3] atom1_operation_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded
  align(8)

#### ATOM_RETURN.i32

Unit `msg`, architecture 9 to 14. Match `0x0120C00218000000` under mask `0x81FFC0FE3C000000`.
- Syntax: `ATOM_RETURN.i32 {.message_slot_index} {.flow} {.atom_opc} : sw(out), sr(in), src0, #offset:uint`
- Fixed: compare[26:1]=no_compare(0); memory_width[27:3]=i32(3); sr_count[33:3]=count1(1); sr_write_count[36:3]=write1(0);
  staging_register_control_32[46:2]=read_write(3); opcode1[48:4]=ATOM_RETURN(0); instruction_class[52:5]=S2RW(18)
- Must be zero: [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; staging_register_write_index[16:6] uint; atom_opc[22:4] atom_operation_m, only
  aadd/asmin/asmax/aumin/aumax/aand/aor/axor/axchg; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded align(4)

#### ATOM_RETURN.i64

Unit `msg`, architecture 9 to 14. Match `0x0120C01028000000` under mask `0x81FFC0F03C000000`.
- Syntax: `ATOM_RETURN.i64 {.message_slot_index} {.flow} {.atom_opc} : sw(out), sr(in), src0, #offset:uint`
- Fixed: compare[26:1]=no_compare(0); memory_width[27:3]=i64(5); sr_write_count[36:3]=write2(1);
  staging_register_control_32[46:2]=read_write(3); opcode1[48:4]=ATOM_RETURN(0); instruction_class[52:5]=S2RW(18)
- Must be zero: [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; staging_register_write_index[16:6] uint; atom_opc[22:4] atom_operation_m; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  offset[8:8] uint, encoded align(8)
- Computed: sr_count[33:3] = (count1 if atom_opc in {aaddu, aadds}; else count2) (sr_count_t, only count1/count2)

#### AXCHG.i32 (alias of ATOM_RETURN.i32)

Unit `msg`, architecture 9 to 14. Match `0x0120C0021BC00000` under mask `0x81FFC0FE3FC00000`.
- Syntax: `AXCHG.i32 {.message_slot_index} {.flow} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_opc[22:4]=axchg(15); compare[26:1]=no_compare(0); memory_width[27:3]=i32(3); sr_count[33:3]=count1(1);
  sr_write_count[36:3]=write1(0); staging_register_control_32[46:2]=read_write(3); opcode1[48:4]=ATOM_RETURN(0);
  instruction_class[52:5]=S2RW(18)
- Must be zero: [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; staging_register_write_index[16:6] uint; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded
  align(4)

#### AXCHG.i64 (alias of ATOM_RETURN.i64)

Unit `msg`, architecture 9 to 14. Match `0x0120C0142BC00000` under mask `0x81FFC0FE3FC00000`.
- Syntax: `AXCHG.i64 {.message_slot_index} {.flow} : sw(out), sr(in), src0, #offset:uint`
- Fixed: atom_opc[22:4]=axchg(15); compare[26:1]=no_compare(0); memory_width[27:3]=i64(5); sr_count[33:3]=count2(2);
  sr_write_count[36:3]=write2(1); staging_register_control_32[46:2]=read_write(3); opcode1[48:4]=ATOM_RETURN(0);
  instruction_class[52:5]=S2RW(18)
- Must be zero: [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; staging_register_write_index[16:6] uint; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint, encoded
  align(8)

#### BARRIER

Unit `msg`, architecture 9 to 14. Match `0x0045C001C0000000` under mask `0x87FFFFFFFFFFFFFF`.
- Syntax: `BARRIER {.message_slot_index} {.flow} : `
- Fixed: message_slot_index[30:3]=slot7(7); sr_count[33:3]=count0(0); staging_register_index[40:6]=0; dest_width[46:2]=none(3);
  opcode1[48:4]=BARRIER(5); instruction_class[52:5]=S0(4); fau_page_index[57:2]=0
- Must be zero: [0:30], [36:4], [63:1]
- Fields: flow[59:4] flow_control_m

#### BITREV.i32

Unit `sfu`, architecture 9 to 14. Match `0x00910000000D0000` under mask `0x81FF00FFFFFFFF00`.
- Syntax: `BITREV.i32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=BITREV(13); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:19], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### BLEND

Unit `msg`, architecture 9 to 13. Match `0x007F400030000000` under mask `0x81FFC0F038000000`.
- Syntax: `BLEND {.message_slot_index} {.flow} {.vecsize} {.register_format} : sr(in), src0, @offset:pc_rel_label_unsigned, src2`
- Fixed: vecsize[28:2]=v4(3); staging_register_control_32[46:2]=read(1); opcode1[48:4]=BLEND(15); instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; offset[8:8] pc_rel_label_unsigned, max 2040, encoded shr(3)
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count2/count4)

#### BLEND

Unit `msg`, architecture 14. Match `0x007F400030000000` under mask `0x81FFC0F038000000`.
- Syntax: `BLEND {.message_slot_index} {.flow} {.vecsize} {.register_format} : sr(in), src0, @offset:pc_rel_label_unsigned, src2`
- Fixed: vecsize[28:2]=v4(3); staging_register_control_32[46:2]=read(1); opcode1[48:4]=BLEND(15); instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; offset[8:8] pc_rel_label_unsigned, max 2040, encoded shr(3)
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count2/count4)

#### BRANCH

Unit `cvt`, architecture 9 to 14. Match `0x001FC00000000000` under mask `0x81FFFF0000000000`.
- Syntax: `BRANCH {.flow} {.conservative} {.not} : src0{.combine}, @offset:pc_rel_label_signed`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=BRANCH(15); instruction_class[52:5]=N1(1)
- Must be zero: [40:6], [63:1]
- Fields: src0[0:8] SourceEncoding; conservative[35:1] branch_conservative_m, default none; not[36:1] branch_negate_m, default none;
  combine[37:3] branch_combine_m, default none; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:27] pc_rel_label_signed,
  encoded shr(3)

#### CLPER

Unit `sfu`, architecture 9 to 10. Match `0x00A00000000F0000` under mask `0x81FF0000C03F0000`.
- Syntax: `CLPER {.flow} {.subgroup} {.lane_op} {.inactive_result} : dest{.dest_width}, src0, src1{.lanes1}`
- Fixed: opcode2[16:4]=CLPER(15); datatype[48:4]=u32(0); instruction_class[52:5]=R2(10)
- Must be zero: [20:2], [30:2], [63:1]
- Fields: src0[0:8] SourceEncoding; inactive_result[22:4] clper_inactive_result_m, default zero; lanes1[26:4] shift_bitwise_i32_lanes_m,
  default b0; lane_op[32:4] clper_lane_op_m; subgroup[36:4] clper_subgroup_size_m; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### CLPER

Unit `cvt`, architecture 11 to 14. Match `0x00A00000000F0000` under mask `0x81FF0000C03F0000`.
- Syntax: `CLPER {.flow} {.subgroup} {.lane_op} {.inactive_result} : dest{.dest_width}, src0, src1{.lanes1}`
- Fixed: opcode2[16:4]=CLPER(15); datatype[48:4]=u32(0); instruction_class[52:5]=R2(10)
- Must be zero: [20:2], [30:2], [63:1]
- Fields: src0[0:8] SourceEncoding; inactive_result[22:4] clper_inactive_result_m, default zero; lanes1[26:4] shift_bitwise_i32_lanes_m,
  default b0; lane_op[32:4] clper_lane_op_m; subgroup[36:4] clper_subgroup_size_m; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### CLPER_OR

Unit `cvt`, architecture 14. Match `0x00B1000000000000` under mask `0x81FF0001C3000000`.
- Syntax: `CLPER_OR {.flow} {.subgroup} {.lane_select} : dest{.dest_width}, src0, src1{.lanes1}, src2`
- Fixed: opcode1[48:4]=CLPER_OR(1); instruction_class[52:5]=R3(11)
- Must be zero: [24:2], [30:3], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; lane_select[33:3]
  clper_or_lane_select_m; subgroup[36:4] clper_subgroup_size_m, only subgroup8/subgroup16; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### CLZ.u32

Unit `sfu`, architecture 9 to 14. Match `0x0091000000040000` under mask `0x81FF00FFBFFFFF00`.
- Syntax: `CLZ.u32 {.flow} {.mask} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=CLZ_U32(4); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [31:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; mask[30:1] clz_mask_m; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### CLZ.v2u16

Unit `sfu`, architecture 9 to 14. Match `0x0091000000050000` under mask `0x81FF00FF8FFFFF00`.
- Syntax: `CLZ.v2u16 {.flow} {.mask} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=CLZ_V2U16(5); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [31:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[28:2] swiz_m, default h01; mask[30:1] clz_mask_m; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### CLZ.v4u8

Unit `sfu`, architecture 9 to 14. Match `0x0091000000060000` under mask `0x81FF00FFBFFFFF00`.
- Syntax: `CLZ.v4u8 {.flow} {.mask} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=CLZ_V4U8(6); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [31:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; mask[30:1] clz_mask_m; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### CSEL.f32

Unit `cvt`, architecture 9 to 14. Match `0x0154000000000000` under mask `0x81FF00F800000000`.
- Syntax: `CSEL.f32 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: datatype[48:4]=f32(4); instruction_class[52:5]=R4_CSEL(21)
- Must be zero: [35:5], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; src3[24:8] SourceEncoding; cmpf[32:3] cmpf_m; dest_register_index[40:6]
  uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### CSEL.s32

Unit `cvt`, architecture 9 to 14. Match `0x0158000000000000` under mask `0x81FF00F800000000`.
- Syntax: `CSEL.s32 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: datatype[48:4]=s32(8); instruction_class[52:5]=R4_CSEL(21)
- Must be zero: [35:5], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; src3[24:8] SourceEncoding; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### CSEL.u32

Unit `cvt`, architecture 9 to 14. Match `0x0150000000000000` under mask `0x81FF00F800000000`.
- Syntax: `CSEL.u32 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: datatype[48:4]=u32(0); instruction_class[52:5]=R4_CSEL(21)
- Must be zero: [35:5], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; src3[24:8] SourceEncoding; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### CSEL.v2f16

Unit `cvt`, architecture 9 to 14. Match `0x0155000000000000` under mask `0x81FF00F800000000`.
- Syntax: `CSEL.v2f16 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: datatype[48:4]=v2f16(5); instruction_class[52:5]=R4_CSEL(21)
- Must be zero: [35:5], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; src3[24:8] SourceEncoding; cmpf[32:3] cmpf_m; dest_register_index[40:6]
  uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### CSEL.v2s16

Unit `cvt`, architecture 9 to 14. Match `0x0159000000000000` under mask `0x81FF00F800000000`.
- Syntax: `CSEL.v2s16 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: datatype[48:4]=v2s16(9); instruction_class[52:5]=R4_CSEL(21)
- Must be zero: [35:5], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; src3[24:8] SourceEncoding; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### CSEL.v2u16

Unit `cvt`, architecture 9 to 14. Match `0x0151000000000000` under mask `0x81FF00F800000000`.
- Syntax: `CSEL.v2u16 {.flow} {.cmpf} : dest{.dest_width}, src0, src1, src2, src3`
- Fixed: datatype[48:4]=v2u16(1); instruction_class[52:5]=R4_CSEL(21)
- Must be zero: [35:5], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; src3[24:8] SourceEncoding; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### CUBEFACE1

Unit `cvt`, architecture 9 to 14. Match `0x00C0000000000000` under mask `0x81FF0003C0000000`.
- Syntax: `CUBEFACE1 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2{.widen2}{.abs2}{.neg2}`
- Fixed: opcode1[48:4]=CUBEFACE1(0); instruction_class[52:5]=R3A(12)
- Must be zero: [30:4], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen2[24:2] widen_m, default none; widen1[26:2] widen_m, default none;
  widen0[28:2] widen_m, default none; neg2[34:1] neg_m, default none; abs2[35:1] abs_m, default none; neg1[36:1] neg_m, default none;
  abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### CUBEFACE2

Unit `cvt`, architecture 9 to 14. Match `0x00C1000000000000` under mask `0x81FF0003C0000000`.
- Syntax: `CUBEFACE2 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2{.widen2}{.abs2}{.neg2}`
- Fixed: opcode1[48:4]=CUBEFACE2(1); instruction_class[52:5]=R3A(12)
- Must be zero: [30:4], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen2[24:2] widen_m, default none; widen1[26:2] widen_m, default none;
  widen0[28:2] widen_m, default none; neg2[34:1] neg_m, default none; abs2[35:1] abs_m, default none; neg1[36:1] neg_m, default none;
  abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### CUBE_SSEL

Unit `sfu`, architecture 9 to 14. Match `0x00BC000000000000` under mask `0x81FF000FC3000000`.
- Syntax: `CUBE_SSEL {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2`
- Fixed: coord_select[24:1]=s(0); opcode1[48:4]=CUBE(12); instruction_class[52:5]=R3(11)
- Must be zero: [25:1], [30:6], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none;
  neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### CUBE_TSEL

Unit `sfu`, architecture 9 to 14. Match `0x00BC000001000000` under mask `0x81FF000FC3000000`.
- Syntax: `CUBE_TSEL {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2`
- Fixed: coord_select[24:1]=t(1); opcode1[48:4]=CUBE(12); instruction_class[52:5]=R3(11)
- Must be zero: [25:1], [30:6], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none;
  neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### DISCARD.f32

Unit `cvt`, architecture 9 to 14. Match `0x0020C00000000000` under mask `0x81FFFF08C3FF0000`.
- Syntax: `DISCARD.f32 {.flow} {.cmpf} : src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=DISCARD(0); instruction_class[52:5]=N2(2)
- Must be zero: [16:10], [30:2], [35:1], [40:6], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; cmpf[32:3] cmpf_m; neg1[36:1]
  neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### DOORBELL

Unit `msg`, architecture 9 to 14. Match `0x0004C00000000000` under mask `0x87FFFFFFFFFFFFFF`.
- Syntax: `DOORBELL {.flow} : `
- Fixed: sr_count[33:3]=count0(0); staging_register_index[40:6]=0; dest_width[46:2]=none(3); opcode1[48:4]=DOORBELL(4);
  instruction_class[52:5]=N0(0); fau_page_index[57:2]=0
- Must be zero: [0:33], [36:4], [63:1]
- Fields: flow[59:4] flow_control_m

#### EUREKA

Unit `msg`, architecture 9 to 14. Match `0x0005C00000000000` under mask `0x87FFFFFFFFFFFFFF`.
- Syntax: `EUREKA {.flow} : `
- Fixed: sr_count[33:3]=count0(0); staging_register_index[40:6]=0; dest_width[46:2]=none(3); opcode1[48:4]=EUREKA(5);
  instruction_class[52:5]=N0(0); fau_page_index[57:2]=0
- Must be zero: [0:33], [36:4], [63:1]
- Fields: flow[59:4] flow_control_m

#### F16_TO_F32

Unit `cvt`, architecture 9 to 13. Match `0x00900000000B0000` under mask `0x81FF003FEFFFFF00`.
- Syntax: `F16_TO_F32 {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F16_TO_F32(11); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### F16_TO_F32

Unit `cvt`, architecture 14. Match `0x00900000000B0000` under mask `0x81FF003FEFFFFF00`.
- Syntax: `F16_TO_F32 {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:4]=F16_TO_F32(11); signedness[20:1]=op_signed(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### F16_TO_S32

Unit `cvt`, architecture 9 to 10. Match `0x00900000000A0000` under mask `0x81FF00322FFFFF00`.
- Syntax: `F16_TO_S32 {.flow} {.round} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F16_TO_S32(10); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:1], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### F16_TO_U32

Unit `cvt`, architecture 9 to 10. Match `0x00900000001A0000` under mask `0x81FF00322FFFFF00`.
- Syntax: `F16_TO_U32 {.flow} {.round} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F16_TO_U32(26); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:1], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### F32_TO_F16 (alias of FADD.f32)

Unit `fma`, architecture 11 to 14. Match `0x00A400000000C000` under mask `0x81FF002C3FFFFF00`.
- Syntax: `F32_TO_F16 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:4]=ADD(0); widen1[26:2]=none(0); widen0[28:2]=none(0); sticky[34:1]=none(0); abs2[37:1]=none(0);
  datatype[48:4]=f32(4); instruction_class[52:5]=R2(10); src1[8:8]=192
- Must be zero: [20:6], [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; round[30:2] round_m, default none; clamp[32:2] clamp_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width_narrow[46:2] dest_width_narrow_m, only h0/h1/h01;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: neg1[36:1] = (none if (round == round_down); else neg) (neg_m)

#### F32_TO_S32

Unit `cvt`, architecture 9 to 10. Match `0x00900000000C0000` under mask `0x81FF00323FFFFF00`.
- Syntax: `F32_TO_S32 {.flow} {.round} : dest{.dest_width}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F32_TO_S32(12); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default
  none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### F32_TO_S32

Unit `cvt`, architecture 11 to 13. Match `0x00900000000C0000` under mask `0x81FF00320FFFFF00`.
- Syntax: `F32_TO_S32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F32_TO_S32(12); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; round[30:3] round_integer_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### F32_TO_S32

Unit `cvt`, architecture 14. Match `0x00900000000C0000` under mask `0x81FF00320FFFFF00`.
- Syntax: `F32_TO_S32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:4]=F32_TO_I32(12); signedness[20:1]=op_signed(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; round[30:3] round_integer_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### F32_TO_U32

Unit `cvt`, architecture 9 to 10. Match `0x00900000001C0000` under mask `0x81FF00323FFFFF00`.
- Syntax: `F32_TO_U32 {.flow} {.round} : dest{.dest_width}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F32_TO_U32(28); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default
  none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### F32_TO_U32

Unit `cvt`, architecture 11 to 13. Match `0x00900000001C0000` under mask `0x81FF00320FFFFF00`.
- Syntax: `F32_TO_U32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=F32_TO_U32(28); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; round[30:3] round_integer_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### F32_TO_U32

Unit `cvt`, architecture 14. Match `0x00900000001C0000` under mask `0x81FF00320FFFFF00`.
- Syntax: `F32_TO_U32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:4]=F32_TO_I32(12); signedness[20:1]=op_unsigned(1); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; round[30:3] round_integer_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### FABS.f32 (alias of FADD.f32)

Unit `fma`, architecture 9 to 14. Match `0x00A400900000C000` under mask `0x81FF00FCCFFFFF00`.
- Syntax: `FABS.f32 {.flow} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}`
- Fixed: opcode2[16:4]=ADD(0); widen1[26:2]=none(0); round[30:2]=none(0); sticky[34:1]=none(0); neg1[36:1]=neg(1); abs1[37:1]=none(0);
  neg0[38:1]=none(0); abs0[39:1]=abs(1); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10); src1[8:8]=192
- Must be zero: [20:6], [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; clamp[32:2] clamp_m, default none; dest_register_index[40:6] uint;
  dest_width_narrow[46:2] dest_width_narrow_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FABS.v2f16 (alias of FADD.v2f16)

Unit `fma`, architecture 9 to 14. Match `0x00A500900800C000` under mask `0x81FF00FCCFFFFF00`.
- Syntax: `FABS.v2f16 {.flow} {.clamp} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:4]=ADD(0); swz1[26:2]=h01(2); round[30:2]=none(0); sticky[34:1]=none(0); neg1[36:1]=neg(1); abs1[37:1]=none(0);
  neg0[38:1]=none(0); abs0[39:1]=abs(1); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10); src1[8:8]=192
- Must be zero: [20:6], [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; swz0[28:2] swiz_m, default h01; clamp[32:2] clamp_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FADD.f32

Unit `fma`, architecture 9 to 14. Match `0x00A4000000000000` under mask `0x81FF000803FF0000`.
- Syntax: `FADD.f32 {.flow} {.round} {.sticky} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0},
  src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=ADD(0); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; round[30:2] round_m, default
  none; clamp[32:2] clamp_m, default none; sticky[34:1] fadd_sticky_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width_narrow[46:2]
  dest_width_narrow_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FADD.v2f16

Unit `fma`, architecture 9 to 14. Match `0x00A5000000000000` under mask `0x81FF000803FF0000`.
- Syntax: `FADD.v2f16 {.flow} {.round} {.sticky} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=ADD(0); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; round[30:2] round_m, default none;
  clamp[32:2] clamp_m, default none; sticky[34:1] fadd_sticky_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default
  none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FADD_IMM.f32

Unit `fma`, architecture 9 to 14. Match `0x0114000000000000` under mask `0x81FF000000000000`.
- Syntax: `FADD_IMM.f32 {.flow} : dest{.dest_width}, src0, #imm1w:float`
- Fixed: opcode1[48:4]=ADD_IMM_F32(4); instruction_class[52:5]=R1I(17)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; imm1w[8:32] float

#### FADD_IMM.v2f16

Unit `fma`, architecture 9 to 14. Match `0x0115000000000000` under mask `0x81FF000000000000`.
- Syntax: `FADD_IMM.v2f16 {.flow} : dest{.dest_width}, src0, #imm1w:float`
- Fixed: opcode1[48:4]=ADD_IMM_V2F16(5); instruction_class[52:5]=R1I(17)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; imm1w[8:32] V2F16

#### FADD_LSCALE.f32

Unit `fma`, architecture 9 to 14. Match `0x00A4000000090000` under mask `0x81FF000803FF0000`.
- Syntax: `FADD_LSCALE.f32 {.flow} {.round} {.sticky} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0},
  src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=FADD_LSCALE(9); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; round[30:2] round_m, default
  none; clamp[32:2] clamp_m, default none; sticky[34:1] fadd_sticky_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width_narrow[46:2]
  dest_width_narrow_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FADD_RSCALE.f32 (alias of FMA_RSCALE.f32)

Unit `fma`, architecture 9 to 14. Match `0x016000000000D000` under mask `0x81F800300000FF00`.
- Syntax: `FADD_RSCALE.f32 {.flow} {.special} {.round} {.clamp} : dest{.dest_width}, src0{.abs0}{.neg0}, src2{.abs2}{.neg2}, src3`
- Fixed: neg1[36:1]=none(0); abs1[37:1]=none(0); opcode1[51:1]=FMA_RSCALE_F32(0); instruction_class[52:5]=R4_FMAR(22); src1[8:8]=208
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; src3[24:8] SourceEncoding; clamp[32:2] clamp_m, default none; neg2[34:1]
  neg_m, default none; abs2[35:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; special[48:2] fma_rscale_special_32_m, only none/n_add; round[50:1]
  fma_rscale_round_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FATAN_ASSIST.f32

Unit `sfu`, architecture 9 to 14. Match `0x00A40000000E0000` under mask `0x81FF00FFFFFF0000`.
- Syntax: `FATAN_ASSIST.f32 {.flow} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:4]=TABLE(14); opcode3[24:2]=FATAN_ASSIST(0); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:4], [26:14], [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### FATAN_TABLE.f32

Unit `sfu`, architecture 9 to 14. Match `0x00A40000010E0000` under mask `0x81FF00FFFFFF0000`.
- Syntax: `FATAN_TABLE.f32 {.flow} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:4]=TABLE(14); opcode3[24:2]=FATAN_TABLE(1); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:4], [26:14], [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### FCMP.f32 (alias of FCMP_OR.f32)

Unit `cvt`, architecture 9 to 14. Match `0x00F4000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `FCMP.f32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: src2[16:8]=192; combine[24:2]=or(0); datatype[48:4]=f32(4); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; result_type[30:2]
  cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none;
  neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FCMP.v2f16 (alias of FCMP_OR.v2f16)

Unit `cvt`, architecture 9 to 14. Match `0x00F5000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `FCMP.v2f16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: src2[16:8]=192; combine[24:2]=or(0); datatype[48:4]=v2f16(5); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; result_type[30:2] cmp_result_type_m,
  default i1, only i1/f1/m1; cmpf[32:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FCMP_AND.f32

Unit `cvt`, architecture 9 to 14. Match `0x00F4000001000000` under mask `0x81FF000803000000`.
- Syntax: `FCMP_AND.f32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1},
  src2`
- Fixed: combine[24:2]=and(1); datatype[48:4]=f32(4); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FCMP_AND.v2f16

Unit `cvt`, architecture 9 to 14. Match `0x00F5000001000000` under mask `0x81FF000803000000`.
- Syntax: `FCMP_AND.v2f16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}, src2`
- Fixed: combine[24:2]=and(1); datatype[48:4]=v2f16(5); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FCMP_OR.f32

Unit `cvt`, architecture 9 to 14. Match `0x00F4000000000000` under mask `0x81FF000803000000`.
- Syntax: `FCMP_OR.f32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2`
- Fixed: combine[24:2]=or(0); datatype[48:4]=f32(4); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FCMP_OR.v2f16

Unit `cvt`, architecture 9 to 14. Match `0x00F5000000000000` under mask `0x81FF000803000000`.
- Syntax: `FCMP_OR.v2f16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}, src2`
- Fixed: combine[24:2]=or(0); datatype[48:4]=v2f16(5); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m; neg1[36:1] neg_m, default none; abs1[37:1] abs_m,
  default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FCOS_TABLE.u6

Unit `sfu`, architecture 9 to 14. Match `0x009C000000050000` under mask `0x81FF00FFBFFFFF00`.
- Syntax: `FCOS_TABLE.u6 {.flow} {.offset} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FCOS_TABLE(5); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [31:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; offset[30:1] table_sincos_offset_m; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FEXP.f16 (alias of FPOW.f16)

Unit `sfu`, architecture 12 to 14. Match `0x00A60000130D00DC` under mask `0x81FF00CFFBFF00FF`.
- Syntax: `FEXP.f16 {.flow} : dest{.dest_width_replicate}, src1{.lane1}{.abs1}{.neg1}`
- Fixed: src0[0:8]=220; opcode2[16:4]=FPOW(13); opcode3[24:2]=FPOW(3); lane0[28:1]=h1(1); neg0[38:1]=none(0); abs0[39:1]=none(0);
  datatype[48:4]=f16(6); instruction_class[52:5]=R2(10)
- Must be zero: [20:4], [27:1], [29:7], [63:1]
- Fields: lane1[26:1] lane16_m, default h0; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; dest_register_index[40:6]
  uint; dest_width_replicate[46:2] dest_width_replicate_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FEXP.f32

Unit `sfu`, architecture 9 to 14. Match `0x00A4000000080000` under mask `0x81FF00CFF3FF0000`.
- Syntax: `FEXP.f32 {.flow} : dest{.dest_width}, src0, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=FEXP(8); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [28:8], [38:2], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### FEXPF.f32

Unit `sfu`, architecture 14. Match `0x009C000000110000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FEXPF.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FEXPF_F32(17); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FEXP_TABLE.u4

Unit `sfu`, architecture 9 to 14. Match `0x009C0000000D0000` under mask `0x81FF00FE7FFFFF00`.
- Syntax: `FEXP_TABLE.u4 {.flow} {.adj} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FEXP_TABLE(13); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:10], [33:7], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; adj[31:2] fexp_adj_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FLOG.f16

Unit `sfu`, architecture 12 to 14. Match `0x009C000000090000` under mask `0x81FF003FEFFFFF00`.
- Syntax: `FLOG.f16 {.flow} : dest{.dest_width_replicate}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLOG_F16(9); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width_replicate[46:2] dest_width_replicate_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FLOG.f32

Unit `sfu`, architecture 14. Match `0x009C000000100000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FLOG.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLOG_F32(16); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FLOGD.f32

Unit `sfu`, architecture 9 to 14. Match `0x009C000000080000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FLOGD.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLOGD_F32(8); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FLOG_TABLE.f32

Unit `sfu`, architecture 9 to 14. Match `0x009C0000000C0000` under mask `0x81FF00384FFFFF00`.
- Syntax: `FLOG_TABLE.f32 {.flow} {.mode} {.precision} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLOG_TABLE(12); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:1], [35:3], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; mode[31:2] table_flog_mode_m; precision[33:2]
  table_flog_precision_m; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FLUSH.f32

Unit `cvt`, architecture 9 to 14. Match `0x0098000000000000` under mask `0x81FF003FCFFFF000`.
- Syntax: `FLUSH.f32 {.flow} {.flush_to_zero_mode} {.inf_mode} {.nan_mode} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLUSH_F32(0); opcode1[48:4]=FLOAT(8); instruction_class[52:5]=R1(9)
- Must be zero: [12:4], [21:7], [30:8], [63:1]
- Fields: src0[0:8] SourceEncoding; flush_to_zero_mode[10:1] flush_ftz_m; inf_mode[11:1] flush_inf_m; widen0[28:2] widen_m, default none;
  neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; nan_mode[8:2] flush_nan_m

#### FLUSH.v2f16

Unit `cvt`, architecture 9 to 14. Match `0x0098000000010000` under mask `0x81FF003FCFFFF000`.
- Syntax: `FLUSH.v2f16 {.flow} {.flush_to_zero_mode} {.inf_mode} {.nan_mode} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FLUSH_V2F16(1); opcode1[48:4]=FLOAT(8); instruction_class[52:5]=R1(9)
- Must be zero: [12:4], [21:7], [30:8], [63:1]
- Fields: src0[0:8] SourceEncoding; flush_to_zero_mode[10:1] flush_ftz_m; inf_mode[11:1] flush_inf_m; swz0[28:2] swiz_m, default h01;
  neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; nan_mode[8:2] flush_nan_m

#### FMA.f32

Unit `fma`, architecture 9 to 14. Match `0x00B2000000000000` under mask `0x81FF000000000000`.
- Syntax: `FMA.f32 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1},
  src2{.widen2}{.abs2}{.neg2}`
- Fixed: opcode1[48:4]=FMA_F32(2); instruction_class[52:5]=R3(11)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen2[24:2] widen_m, default none; widen1[26:2] widen_m, default none;
  widen0[28:2] widen_m, default none; round[30:2] round_m, default none; clamp[32:2] clamp_m, default none; neg2[34:1] neg_m, default
  none; abs2[35:1] abs_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width_narrow[46:2] dest_width_narrow_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FMA.v2f16

Unit `fma`, architecture 9 to 14. Match `0x00B3000000000000` under mask `0x81FF000000000000`.
- Syntax: `FMA.v2f16 {.flow} {.round} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1},
  src2{.swz2}{.abs2}{.neg2}`
- Fixed: opcode1[48:4]=FMA_V2F16(3); instruction_class[52:5]=R3(11)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; swz2[24:2] swiz_m, default h01; swz1[26:2] swiz_m, default h01; swz0[28:2]
  swiz_m, default h01; round[30:2] round_m, default none; clamp[32:2] clamp_m, default none; neg2[34:1] neg_m, default none; abs2[35:1]
  abs_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m,
  default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### FMAX.f32

Unit `cvt`, architecture 9 to 14. Match `0x00A4000000030000` under mask `0x81FF000C03FF0000`.
- Syntax: `FMAX.f32 {.flow} {.sem} {.clamp} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=MAX(3); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [34:2], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; sem[30:2] sem_m, default
  nan_suppress; clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FMAX.v2f16

Unit `cvt`, architecture 9 to 14. Match `0x00A5000000030000` under mask `0x81FF000C03FF0000`.
- Syntax: `FMAX.v2f16 {.flow} {.sem} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=MAX(3); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [34:2], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; sem[30:2] sem_m, default nan_suppress;
  clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### FMA_RSCALE.f32

Unit `fma`, architecture 9 to 14. Match `0x0160000000000000` under mask `0x81F8000000000000`.
- Syntax: `FMA_RSCALE.f32 {.flow} {.special} {.round} {.clamp} : dest{.dest_width}, src0{.abs0}{.neg0}, src1{.abs1}{.neg1},
  src2{.abs2}{.neg2}, src3`
- Fixed: opcode1[51:1]=FMA_RSCALE_F32(0); instruction_class[52:5]=R4_FMAR(22)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; src3[24:8] SourceEncoding; clamp[32:2] clamp_m, default none; neg2[34:1]
  neg_m, default none; abs2[35:1] abs_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; special[48:2]
  fma_rscale_special_32_m; round[50:1] fma_rscale_round_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FMIN.f32

Unit `cvt`, architecture 9 to 14. Match `0x00A4000000020000` under mask `0x81FF000C03FF0000`.
- Syntax: `FMIN.f32 {.flow} {.sem} {.clamp} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=MIN(2); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [34:2], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; sem[30:2] sem_m, default
  nan_suppress; clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FMIN.v2f16

Unit `cvt`, architecture 9 to 14. Match `0x00A5000000020000` under mask `0x81FF000C03FF0000`.
- Syntax: `FMIN.v2f16 {.flow} {.sem} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=MIN(2); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [34:2], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; sem[30:2] sem_m, default nan_suppress;
  clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### FMUL.f32 (alias of FMA.f32)

Unit `fma`, architecture 9 to 13. Match `0x00B2000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `FMUL.f32 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: src2[16:8]=192; widen2[24:2]=none(0); abs2[35:1]=none(0); opcode1[48:4]=FMA_F32(2); instruction_class[52:5]=R3(11)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; round[30:2] round_m, default
  none; clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width_narrow[46:2] dest_width_narrow_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: neg2[34:1] = (none if (round == round_down); else neg) (neg_m, default none)

#### FMUL.f32 (alias of FMA.f32)

Unit `fma`, architecture 14. Match `0x00B2000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `FMUL.f32 {.flow} {.round} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: src2[16:8]=192; widen2[24:2]=none(0); abs2[35:1]=none(0); opcode1[48:4]=FMA_F32(2); instruction_class[52:5]=R3(11)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:2] widen_m, default none; widen0[28:2] widen_m, default none; round[30:2] round_m, default
  none; clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width_narrow[46:2] dest_width_narrow_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: neg2[34:1] = (none if (round == round_down); else neg) (neg_m)

#### FMUL.v2f16 (alias of FMA.v2f16)

Unit `fma`, architecture 9 to 13. Match `0x00B3000002C00000` under mask `0x81FF000803FF0000`.
- Syntax: `FMUL.v2f16 {.flow} {.round} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: src2[16:8]=192; swz2[24:2]=h01(2); abs2[35:1]=none(0); opcode1[48:4]=FMA_V2F16(3); instruction_class[52:5]=R3(11)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; round[30:2] round_m, default none;
  clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding
- Computed: neg2[34:1] = (none if (round == round_down); else neg) (neg_m, default none)

#### FMUL.v2f16 (alias of FMA.v2f16)

Unit `fma`, architecture 14. Match `0x00B3000002C00000` under mask `0x81FF000803FF0000`.
- Syntax: `FMUL.v2f16 {.flow} {.round} {.clamp} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: src2[16:8]=192; swz2[24:2]=h01(2); abs2[35:1]=none(0); opcode1[48:4]=FMA_V2F16(3); instruction_class[52:5]=R3(11)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:2] swiz_m, default h01; swz0[28:2] swiz_m, default h01; round[30:2] round_m, default none;
  clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none; abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none;
  abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding
- Computed: neg2[34:1] = (none if (round == round_down); else neg) (neg_m)

#### FMUL_CSLICE

Unit `fma`, architecture 9 to 14. Match `0x00A50000000A0000` under mask `0x81FF003FEFFF0000`.
- Syntax: `FMUL_CSLICE {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}, src1`
- Fixed: opcode2[16:4]=MUL(10); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10)
- Must be zero: [20:8], [29:9], [63:1]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### FMUL_RSCALE.f32 (alias of FMA_RSCALE.f32)

Unit `fma`, architecture 9 to 14. Match `0x0160000400C00000` under mask `0x81F8000C00FF0000`.
- Syntax: `FMUL_RSCALE.f32 {.flow} {.special} {.round} {.clamp} : dest{.dest_width}, src0{.abs0}{.neg0}, src1{.abs1}{.neg1}, src3`
- Fixed: src2[16:8]=192; neg2[34:1]=neg(1); abs2[35:1]=none(0); opcode1[51:1]=FMA_RSCALE_F32(0); instruction_class[52:5]=R4_FMAR(22)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; src3[24:8] SourceEncoding; clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none;
  abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; special[48:2] fma_rscale_special_32_m, only none/n/left; round[50:1] fma_rscale_round_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FMUL_SLICE.f32

Unit `fma`, architecture 9 to 14. Match `0x00A40000000A0000` under mask `0x81FF00FFFFFF0000`.
- Syntax: `FMUL_SLICE.f32 {.flow} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:4]=MUL(10); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:20], [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### FNEG.f32 (alias of FADD.f32)

Unit `fma`, architecture 9 to 14. Match `0x00A400500000C000` under mask `0x81FF00FCCFFFFF00`.
- Syntax: `FNEG.f32 {.flow} {.clamp} : dest{.dest_width_narrow}, src0{.widen0}`
- Fixed: opcode2[16:4]=ADD(0); widen1[26:2]=none(0); round[30:2]=none(0); sticky[34:1]=none(0); neg1[36:1]=neg(1); abs1[37:1]=none(0);
  neg0[38:1]=neg(1); abs0[39:1]=none(0); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10); src1[8:8]=192
- Must be zero: [20:6], [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; clamp[32:2] clamp_m, default none; dest_register_index[40:6] uint;
  dest_width_narrow[46:2] dest_width_narrow_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FNEG.v2f16 (alias of FADD.v2f16)

Unit `fma`, architecture 9 to 14. Match `0x00A500500800C000` under mask `0x81FF00FCCFFFFF00`.
- Syntax: `FNEG.v2f16 {.flow} {.clamp} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:4]=ADD(0); swz1[26:2]=h01(2); round[30:2]=none(0); sticky[34:1]=none(0); neg1[36:1]=neg(1); abs1[37:1]=none(0);
  neg0[38:1]=neg(1); abs0[39:1]=none(0); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10); src1[8:8]=192
- Must be zero: [20:6], [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; swz0[28:2] swiz_m, default h01; clamp[32:2] clamp_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FPCLASS.f16

Unit `sfu`, architecture 9 to 14. Match `0x009C0000000B0000` under mask `0x81FF003FEFFFFF00`.
- Syntax: `FPCLASS.f16 {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FPCLASS_F16(11); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FPCLASS.f32

Unit `sfu`, architecture 9 to 14. Match `0x009C0000000A0000` under mask `0x81FF003FFFFFFF00`.
- Syntax: `FPCLASS.f32 {.flow} : dest{.dest_width}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FPCLASS_F32(10); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:17], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FPOW.f16

Unit `sfu`, architecture 12 to 14. Match `0x00A60000030D0000` under mask `0x81FF000FEBFF0000`.
- Syntax: `FPOW.f16 {.flow} : dest{.dest_width_replicate}, src0{.lane0}{.abs0}{.neg0}, src1{.lane1}{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=FPOW(13); opcode3[24:2]=FPOW(3); datatype[48:4]=f16(6); instruction_class[52:5]=R2(10)
- Must be zero: [20:4], [27:1], [29:7], [63:1]
- Fields: src0[0:8] SourceEncoding; lane1[26:1] lane16_m, default h0; lane0[28:1] lane16_m, default h0; neg1[36:1] neg_m, default none;
  abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint;
  dest_width_replicate[46:2] dest_width_replicate_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FPOW_SC_APPLY

Unit `sfu`, architecture 9 to 14. Match `0x00A40000010D0000` under mask `0x81FF00FFFFFF0000`.
- Syntax: `FPOW_SC_APPLY {.flow} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:4]=FPOW(13); opcode3[24:2]=FPOW_SC_APPLY(1); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:4], [26:14], [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### FPOW_SC_DET.f32

Unit `sfu`, architecture 9 to 14. Match `0x00A40000000D0000` under mask `0x81FF00FFFFCF0000`.
- Syntax: `FPOW_SC_DET.f32 {.flow} {.func} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:4]=FPOW(13); opcode3[24:2]=FPOW_SC_DET(0); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [22:2], [26:14], [63:1]
- Fields: src0[0:8] SourceEncoding; func[20:2] fpow_sc_det_function_m; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FRCBRT_APPROX_A.f32

Unit `sfu`, architecture 9 to 14. Match `0x009E000000000000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FRCBRT_APPROX_A.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCBRT_APPROX_A(0); opcode1[48:4]=FRCBRT(14); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FRCBRT_APPROX_B.f32

Unit `sfu`, architecture 9 to 14. Match `0x009E000000010000` under mask `0x81FF00FFFFFFFF00`.
- Syntax: `FRCBRT_APPROX_B.f32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FRCBRT_APPROX_B(1); opcode1[48:4]=FRCBRT(14); instruction_class[52:5]=R1(9)
- Must be zero: [21:19], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### FRCBRT_APPROX_C.f32

Unit `sfu`, architecture 9 to 14. Match `0x009E000000020000` under mask `0x81FF00FFFFFFFF00`.
- Syntax: `FRCBRT_APPROX_C.f32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FRCBRT_APPROX_C(2); opcode1[48:4]=FRCBRT(14); instruction_class[52:5]=R1(9)
- Must be zero: [21:19], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### FRCP.f16

Unit `sfu`, architecture 9 to 10. Match `0x009C000000010000` under mask `0x81FF003FEFFFFF00`.
- Syntax: `FRCP.f16 {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCP_F16(1); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_single_lane_16_bit_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FRCP.f16

Unit `sfu`, architecture 11 to 14. Match `0x009C000000010000` under mask `0x81FF003FEFFFFF00`.
- Syntax: `FRCP.f16 {.flow} : dest{.dest_width_replicate}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCP_F16(1); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width_replicate[46:2] dest_width_replicate_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FRCP.f32

Unit `sfu`, architecture 9 to 14. Match `0x009C000000000000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FRCP.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCP_F32(0); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FRCP_APPROX.f32

Unit `sfu`, architecture 9 to 14. Match `0x009C0000000E0000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FRCP_APPROX.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRCP_APPROX(14); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FREXPE.f32

Unit `cvt`, architecture 9 to 14. Match `0x0099000000020000` under mask `0x81FF00FF8CFFFF00`.
- Syntax: `FREXPE.f32 {.flow} {.special} {.neg_result} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=FREXPE_F32(2); opcode1[48:4]=FREXP(9); instruction_class[52:5]=R1(9)
- Must be zero: [21:3], [26:2], [31:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; special[24:2] frexp_special_m, default none; widen0[28:2] widen_m, default none; neg_result[30:1]
  neg_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FREXPE.v2f16

Unit `cvt`, architecture 9 to 10. Match `0x0099000000030000` under mask `0x81FF00FF8CFFFF00`.
- Syntax: `FREXPE.v2f16 {.flow} {.special} {.neg_result} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=FREXPE_V2F16(3); opcode1[48:4]=FREXP(9); instruction_class[52:5]=R1(9)
- Must be zero: [21:3], [26:2], [31:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; special[24:2] frexp_special_m, default none; swz0[28:2] swiz_m, default h01; neg_result[30:1] neg_m,
  default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FREXPM.f32

Unit `cvt`, architecture 9 to 14. Match `0x0099000000000000` under mask `0x81FF003FCCFFFF00`.
- Syntax: `FREXPM.f32 {.flow} {.special} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FREXPM_F32(0); opcode1[48:4]=FREXP(9); instruction_class[52:5]=R1(9)
- Must be zero: [21:3], [26:2], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; special[24:2] frexp_special_m, default none; widen0[28:2] widen_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### FREXPM.v2f16

Unit `cvt`, architecture 9 to 10. Match `0x0099000000010000` under mask `0x81FF003FCCFFFF00`.
- Syntax: `FREXPM.v2f16 {.flow} {.special} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FREXPM_V2F16(1); opcode1[48:4]=FREXP(9); instruction_class[52:5]=R1(9)
- Must be zero: [21:3], [26:2], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; special[24:2] frexp_special_m, default none; swz0[28:2] swiz_m, default h01; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### FROUND.f32

Unit `cvt`, architecture 9 to 10. Match `0x00900000000D0000` under mask `0x81FF003E0FFFFF00`.
- Syntax: `FROUND.f32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FROUND_F32(13); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:5], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; round[30:3] round_integer_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### FROUND.f32

Unit `fma`, architecture 11 to 13. Match `0x0090C000000D0000` under mask `0x81FFC03E3FFFFF00`.
- Syntax: `FROUND.f32 {.flow} {.round} : dest{.dest_width}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FROUND_F32(13); widen0[28:2]=none(0); dest_width[46:2]=none(3); opcode1[48:4]=CONVERT(0);
  instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:5], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default
  none; dest_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FROUND.f32

Unit `fma`, architecture 14. Match `0x0090C000000D0000` under mask `0x81FFC03E3FFFFF00`.
- Syntax: `FROUND.f32 {.flow} {.round} : dest{.dest_width}, src0{.abs0}{.neg0}`
- Fixed: opcode2[16:4]=FROUND_F32(13); signedness[20:1]=op_signed(0); widen0[28:2]=none(0); dest_width[46:2]=none(3);
  opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:5], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default
  none; dest_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FROUND.v2f16

Unit `cvt`, architecture 9 to 10. Match `0x00900000000F0000` under mask `0x81FF003E0FFFFF00`.
- Syntax: `FROUND.v2f16 {.flow} {.round} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FROUND_V2F16(15); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:5], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[28:2] swiz_m, default h01; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### FRSQ.f16

Unit `sfu`, architecture 9 to 10. Match `0x009C000000030000` under mask `0x81FF003FEFFFFF00`.
- Syntax: `FRSQ.f16 {.flow} : dest{.dest_width}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRSQ_F16(3); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_single_lane_16_bit_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FRSQ.f16

Unit `sfu`, architecture 11 to 14. Match `0x009C000000030000` under mask `0x81FF003FEFFFFF00`.
- Syntax: `FRSQ.f16 {.flow} : dest{.dest_width_replicate}, src0{.lane0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRSQ_F16(3); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width_replicate[46:2] dest_width_replicate_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FRSQ.f32

Unit `sfu`, architecture 9 to 14. Match `0x009C000000020000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FRSQ.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRSQ_F32(2); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FRSQ_APPROX.f32

Unit `sfu`, architecture 9 to 14. Match `0x009C0000000F0000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FRSQ_APPROX.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FRSQ_APPROX(15); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FSINCOS.f32

Unit `sfu`, architecture 14. Match `0x00A40000020E0000` under mask `0x81FF00FFBFFF0000`.
- Syntax: `FSINCOS.f32 {.flow} {.operation} : dest{.dest_width}, src0, src1`
- Fixed: opcode2[16:4]=TABLE(14); opcode3[24:2]=FSINCOS(2); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:4], [26:4], [31:9], [63:1]
- Fields: src0[0:8] SourceEncoding; operation[30:1] table_sincos_operation_m; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### FSINCOS_OFFSET.u6

Unit `sfu`, architecture 9 to 14. Match `0x009C000000060000` under mask `0x81FF00FFBFFFFF00`.
- Syntax: `FSINCOS_OFFSET.u6 {.flow} {.scale} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FSINCOS_OFFSET(6); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [31:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; scale[30:1] table_sincos_scale_m; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FSIN_TABLE.u6

Unit `sfu`, architecture 9 to 14. Match `0x009C000000040000` under mask `0x81FF00FFBFFFFF00`.
- Syntax: `FSIN_TABLE.u6 {.flow} {.offset} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=FSIN_TABLE(4); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [31:9], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; offset[30:1] table_sincos_offset_m; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### FSQRT.f32

Unit `sfu`, architecture 14. Match `0x009C000000070000` under mask `0x81FF003FCFFFFF00`.
- Syntax: `FSQRT.f32 {.flow} : dest{.dest_width}, src0{.widen0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=FSQRT_F32(7); opcode1[48:4]=TABLE(12); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:8], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### HADD.s32

Unit `cvt`, architecture 9 to 10. Match `0x00A80000000B0000` under mask `0x81FF000F83FF0000`.
- Syntax: `HADD.s32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=HADD(11); datatype[48:4]=s32(8); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; round[30:1] hadd_round_m, default
  round_down; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### HADD.u32

Unit `cvt`, architecture 9 to 10. Match `0x00A00000000B0000` under mask `0x81FF000F83FF0000`.
- Syntax: `HADD.u32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=HADD(11); datatype[48:4]=u32(0); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; round[30:1] hadd_round_m, default
  round_down; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### HADD.v2s16

Unit `cvt`, architecture 9 to 10. Match `0x00A90000000B0000` under mask `0x81FF000F83FF0000`.
- Syntax: `HADD.v2s16 {.flow} {.round} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:4]=HADD(11); datatype[48:4]=v2s16(9); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; round[30:1] hadd_round_m, default round_down; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### HADD.v2u16

Unit `cvt`, architecture 9 to 10. Match `0x00A10000000B0000` under mask `0x81FF000F83FF0000`.
- Syntax: `HADD.v2u16 {.flow} {.round} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:4]=HADD(11); datatype[48:4]=v2u16(1); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; round[30:1] hadd_round_m, default round_down; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### HADD.v4s8

Unit `cvt`, architecture 9 to 10. Match `0x00AA0000000B0000` under mask `0x81FF000F83FF0000`.
- Syntax: `HADD.v4s8 {.flow} {.round} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:4]=HADD(11); datatype[48:4]=v4s8(10); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; round[30:1] hadd_round_m, default round_down; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### HADD.v4u8

Unit `cvt`, architecture 9 to 10. Match `0x00A20000000B0000` under mask `0x81FF000F83FF0000`.
- Syntax: `HADD.v4u8 {.flow} {.round} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:4]=HADD(11); datatype[48:4]=v4u8(2); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; round[30:1] hadd_round_m, default round_down; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### IABS.s32

Unit `cvt`, architecture 9 to 14. Match `0x0091000000080000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `IABS.s32 {.flow} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=IABS_S32(8); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### IABS.v2s16

Unit `cvt`, architecture 9 to 14. Match `0x0091000000090000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `IABS.v2s16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=IABS_V2S16(9); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### IABS.v4s8

Unit `cvt`, architecture 9 to 10. Match `0x00910000000A0000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `IABS.v4s8 {.flow} : dest{.dest_width}, src0{.lanes0}`
- Fixed: opcode2[16:5]=IABS_V4S8(10); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### IADD.s32

Unit `cvt`, architecture 9 to 14. Match `0x00A8000000000000` under mask `0x81FF000F83FF0000`.
- Syntax: `IADD.s32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=ADD(0); datatype[48:4]=s32(8); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; saturate[30:1] saturate_m,
  default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### IADD.s64

Unit `cvt`, architecture 9 to 10. Match `0x01ABC00000000000` under mask `0x81FFC00F83FF0000`.
- Syntax: `IADD.s64 {.flow} {.saturate} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=ADD(0); double_width_instruction[46:2]=3; datatype[48:4]=s64(11); instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; saturate[30:1] saturate_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### IADD.s64

Unit `cvt`, architecture 11 to 14. Match `0x01ABC00000000000` under mask `0x81FFC00FC3FF0000`.
- Syntax: `IADD.s64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=ADD(0); saturate[30:1]=none(0); double_width_instruction[46:2]=3; datatype[48:4]=s64(11);
  instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding64

#### IADD.u32

Unit `cvt`, architecture 9 to 14. Match `0x00A0000000000000` under mask `0x81FF000F83FF0000`.
- Syntax: `IADD.u32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=ADD(0); datatype[48:4]=u32(0); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; saturate[30:1] saturate_m,
  default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### IADD.u64

Unit `cvt`, architecture 9 to 10. Match `0x01A3C00000000000` under mask `0x81FFC00F83FF0000`.
- Syntax: `IADD.u64 {.flow} {.saturate} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=ADD(0); double_width_instruction[46:2]=3; datatype[48:4]=u64(3); instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; saturate[30:1] saturate_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### IADD.u64

Unit `cvt`, architecture 11 to 14. Match `0x01A3C00000000000` under mask `0x81FFC00FC3FF0000`.
- Syntax: `IADD.u64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=ADD(0); saturate[30:1]=none(0); double_width_instruction[46:2]=3; datatype[48:4]=u64(3);
  instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding64

#### IADD.v2s16

Unit `cvt`, architecture 9 to 14. Match `0x00A9000000000000` under mask `0x81FF000F83FF0000`.
- Syntax: `IADD.v2s16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:4]=ADD(0); datatype[48:4]=v2s16(9); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; saturate[30:1] saturate_m, default none; swz0[36:4] swiz_int_m,
  default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### IADD.v2u16

Unit `cvt`, architecture 9 to 14. Match `0x00A1000000000000` under mask `0x81FF000F83FF0000`.
- Syntax: `IADD.v2u16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:4]=ADD(0); datatype[48:4]=v2u16(1); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; saturate[30:1] saturate_m, default none; swz0[36:4] swiz_int_m,
  default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### IADD.v4s8

Unit `cvt`, architecture 9 to 10. Match `0x00AA000000000000` under mask `0x81FF000F83FF0000`.
- Syntax: `IADD.v4s8 {.flow} {.saturate} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:4]=ADD(0); datatype[48:4]=v4s8(10); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; saturate[30:1] saturate_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### IADD.v4u8

Unit `cvt`, architecture 9 to 10. Match `0x00A2000000000000` under mask `0x81FF000F83FF0000`.
- Syntax: `IADD.v4u8 {.flow} {.saturate} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:4]=ADD(0); datatype[48:4]=v4u8(2); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; saturate[30:1] saturate_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### IADDC.u32

Unit `cvt`, architecture 9 to 14. Match `0x00B0000000000000` under mask `0x81FF00FFBF000000`.
- Syntax: `IADDC.u32 {.flow} {.return_carry} : dest{.dest_width}, src0, src1, src2`
- Fixed: opcode3[24:2]=IADDC(0); opcode1[48:4]=MULTI(0); instruction_class[52:5]=R3(11)
- Must be zero: [26:4], [31:9], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; return_carry[30:1] iaddc_return_carry_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### IADD_IMM.i32

Unit `cvt`, architecture 9 to 14. Match `0x0110000000000000` under mask `0x81FF000000000000`.
- Syntax: `IADD_IMM.i32 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: opcode1[48:4]=ADD_IMM_I32(0); instruction_class[52:5]=R1I(17)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; imm1w[8:32] uint

#### IADD_IMM.v2i16

Unit `cvt`, architecture 9 to 14. Match `0x0111000000000000` under mask `0x81FF000000000000`.
- Syntax: `IADD_IMM.v2i16 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: opcode1[48:4]=ADD_IMM_V2I16(1); instruction_class[52:5]=R1I(17)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; imm1w[8:32] V2I16

#### IADD_IMM.v4i8

Unit `cvt`, architecture 9 to 10. Match `0x0112000000000000` under mask `0x81FF000000000000`.
- Syntax: `IADD_IMM.v4i8 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: opcode1[48:4]=ADD_IMM_V4I8(2); instruction_class[52:5]=R1I(17)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; imm1w[8:32] V4I8

#### ICMP.s32 (alias of ICMP_OR.s32)

Unit `cvt`, architecture 9 to 14. Match `0x00F8000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `ICMP.s32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: src2[16:8]=192; combine[24:2]=or(0); datatype[48:4]=s32(8); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; result_type[30:2]
  cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ICMP.u32 (alias of ICMP_OR.u32)

Unit `cvt`, architecture 9 to 14. Match `0x00F0000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `ICMP.u32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: src2[16:8]=192; combine[24:2]=or(0); datatype[48:4]=u32(0); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; result_type[30:2]
  cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ICMP.v2s16 (alias of ICMP_OR.v2s16)

Unit `cvt`, architecture 9 to 14. Match `0x00F9000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `ICMP.v2s16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: src2[16:8]=192; combine[24:2]=or(0); datatype[48:4]=v2s16(9); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1;
  cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP.v2u16 (alias of ICMP_OR.v2u16)

Unit `cvt`, architecture 9 to 14. Match `0x00F1000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `ICMP.v2u16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: src2[16:8]=192; combine[24:2]=or(0); datatype[48:4]=v2u16(1); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1;
  cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP.v4s8 (alias of ICMP_OR.v4s8)

Unit `cvt`, architecture 9 to 10. Match `0x00FA000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `ICMP.v4s8 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; combine[24:2]=or(0); datatype[48:4]=v4s8(10); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; result_type[30:2] cmp_result_type_m, default i1, only i1/m1;
  cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP.v4u8 (alias of ICMP_OR.v4u8)

Unit `cvt`, architecture 9 to 10. Match `0x00F2000000C00000` under mask `0x81FF000803FF0000`.
- Syntax: `ICMP.v4u8 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; combine[24:2]=or(0); datatype[48:4]=v4u8(2); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; result_type[30:2] cmp_result_type_m, default i1, only i1/m1;
  cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_AND.s32

Unit `cvt`, architecture 9 to 14. Match `0x00F8000001000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_AND.s32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: combine[24:2]=and(1); datatype[48:4]=s32(8); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m,
  default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_AND.u32

Unit `cvt`, architecture 9 to 14. Match `0x00F0000001000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_AND.u32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: combine[24:2]=and(1); datatype[48:4]=u32(0); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m,
  default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_AND.v2s16

Unit `cvt`, architecture 9 to 14. Match `0x00F9000001000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_AND.v2s16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2`
- Fixed: combine[24:2]=and(1); datatype[48:4]=v2s16(9); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; result_type[30:2] cmp_result_type_m,
  default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6]
  uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_AND.v2u16

Unit `cvt`, architecture 9 to 14. Match `0x00F1000001000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_AND.v2u16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2`
- Fixed: combine[24:2]=and(1); datatype[48:4]=v2u16(1); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; result_type[30:2] cmp_result_type_m,
  default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6]
  uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_AND.v4s8

Unit `cvt`, architecture 9 to 10. Match `0x00FA000001000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_AND.v4s8 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2`
- Fixed: combine[24:2]=and(1); datatype[48:4]=v4s8(10); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; result_type[30:2]
  cmp_result_type_m, default i1, only i1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ICMP_AND.v4u8

Unit `cvt`, architecture 9 to 10. Match `0x00F2000001000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_AND.v4u8 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2`
- Fixed: combine[24:2]=and(1); datatype[48:4]=v4u8(2); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; result_type[30:2]
  cmp_result_type_m, default i1, only i1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ICMP_MULTI.s32

Unit `cvt`, architecture 9 to 14. Match `0x00F8000002000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_MULTI.s32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: combine[24:2]=multi(2); datatype[48:4]=s32(8); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m,
  default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_MULTI.u32

Unit `cvt`, architecture 9 to 14. Match `0x00F0000002000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_MULTI.u32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: combine[24:2]=multi(2); datatype[48:4]=u32(0); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  result_type[30:2] cmp_result_type_m, default i1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ICMP_OR.s32

Unit `cvt`, architecture 9 to 14. Match `0x00F8000000000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_OR.s32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: combine[24:2]=or(0); datatype[48:4]=s32(8); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m,
  default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_OR.u32

Unit `cvt`, architecture 9 to 14. Match `0x00F0000000000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_OR.u32 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.widen0}, src1{.widen1}, src2`
- Fixed: combine[24:2]=or(0); datatype[48:4]=u32(0); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  result_type[30:2] cmp_result_type_m, default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; widen0[36:4] widen_int_m,
  default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_OR.v2s16

Unit `cvt`, architecture 9 to 14. Match `0x00F9000000000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_OR.v2s16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2`
- Fixed: combine[24:2]=or(0); datatype[48:4]=v2s16(9); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; result_type[30:2] cmp_result_type_m,
  default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6]
  uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_OR.v2u16

Unit `cvt`, architecture 9 to 14. Match `0x00F1000000000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_OR.v2u16 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2`
- Fixed: combine[24:2]=or(0); datatype[48:4]=v2u16(1); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; result_type[30:2] cmp_result_type_m,
  default i1, only i1/f1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6]
  uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ICMP_OR.v4s8

Unit `cvt`, architecture 9 to 10. Match `0x00FA000000000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_OR.v4s8 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2`
- Fixed: combine[24:2]=or(0); datatype[48:4]=v4s8(10); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; result_type[30:2]
  cmp_result_type_m, default i1, only i1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### ICMP_OR.v4u8

Unit `cvt`, architecture 9 to 10. Match `0x00F2000000000000` under mask `0x81FF000803000000`.
- Syntax: `ICMP_OR.v4u8 {.flow} {.result_type} {.cmpf} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2`
- Fixed: combine[24:2]=or(0); datatype[48:4]=v4u8(2); instruction_class[52:5]=R3_CMP(15)
- Must be zero: [35:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; result_type[30:2]
  cmp_result_type_m, default i1, only i1/m1; cmpf[32:3] cmpf_m, only eq/gt/ge/ne/lt/le; lanes0[36:4] lanes_int_m, default b0123;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### IDPADD.v4s8

Unit `fma`, architecture 9 to 13. Match `0x00C2000000000000` under mask `0x81FF00FFBF000000`.
- Syntax: `IDPADD.v4s8 {.flow} {.saturate} : dest{.dest_width}, src0, src1, src2`
- Fixed: signedness[24:1]=op_signed(0); opcode1[48:4]=IDPADD_V4I8(2); instruction_class[52:5]=R3A(12)
- Must be zero: [25:5], [31:9], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; saturate[30:1] saturate_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### IDPADD.v4s8

Unit `fma`, architecture 14. Match `0x00C2000000000000` under mask `0x81FF00FFB3000000`.
- Syntax: `IDPADD.v4s8 {.flow} {.saturate} : dest{.dest_width}, src0{.unsigned0}, src1{.unsigned1}, src2`
- Fixed: signedness[24:1]=op_signed(0); opcode1[48:4]=IDPADD_V4I8(2); instruction_class[52:5]=R3A(12)
- Must be zero: [25:1], [28:2], [31:9], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; unsigned0[26:1] v4u8_m; unsigned1[27:1] v4u8_m; saturate[30:1] saturate_m,
  default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### IDPADD.v4u8

Unit `fma`, architecture 9 to 14. Match `0x00C2000001000000` under mask `0x81FF00FFBF000000`.
- Syntax: `IDPADD.v4u8 {.flow} {.saturate} : dest{.dest_width}, src0, src1, src2`
- Fixed: signedness[24:1]=op_unsigned(1); opcode1[48:4]=IDPADD_V4I8(2); instruction_class[52:5]=R3A(12)
- Must be zero: [25:5], [31:9], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; saturate[30:1] saturate_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ILOGB.f32

Unit `cvt`, architecture 9 to 10. Match `0x0098000000040000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `ILOGB.f32 {.flow} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=ILOGB_F32(4); opcode1[48:4]=FLOAT(8); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### ILOGB.v2f16

Unit `cvt`, architecture 9 to 10. Match `0x0098000000050000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `ILOGB.v2f16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=ILOGB_V2F16(5); opcode1[48:4]=FLOAT(8); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[28:2] swiz_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### IMUL.s32

Unit `sfu`, architecture 9 to 14. Match `0x00A80000000A0000` under mask `0x81FF000F83FF0000`.
- Syntax: `IMUL.s32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=MUL(10); datatype[48:4]=s32(8); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; saturate[30:1] saturate_m,
  default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### IMUL.s64

Unit `sfu`, architecture 9 to 14. Match `0x01ABC000000A0000` under mask `0x81FFC00FC3FF0000`.
- Syntax: `IMUL.s64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=MUL(10); double_width_instruction[46:2]=3; datatype[48:4]=s64(11); instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [30:6], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, only h0/h1/b0/b1/b2/b3/w0; widen0[36:4] widen_int_m, only
  h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding64

#### IMUL.u32

Unit `sfu`, architecture 9 to 14. Match `0x00A00000000A0000` under mask `0x81FF000F83FF0000`.
- Syntax: `IMUL.u32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=MUL(10); datatype[48:4]=u32(0); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; saturate[30:1] saturate_m,
  default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### IMUL.u64

Unit `sfu`, architecture 9 to 14. Match `0x01A3C000000A0000` under mask `0x81FFC00FC3FF0000`.
- Syntax: `IMUL.u64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=MUL(10); double_width_instruction[46:2]=3; datatype[48:4]=u64(3); instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [30:6], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, only h0/h1/b0/b1/b2/b3/w0; widen0[36:4] widen_int_m, only
  h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding64

#### IMUL.v2s16

Unit `sfu`, architecture 9 to 14. Match `0x00A90000000A0000` under mask `0x81FF000F83FF0000`.
- Syntax: `IMUL.v2s16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:4]=MUL(10); datatype[48:4]=v2s16(9); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; saturate[30:1] saturate_m, default none; swz0[36:4] swiz_int_m,
  default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### IMUL.v2u16

Unit `sfu`, architecture 9 to 14. Match `0x00A10000000A0000` under mask `0x81FF000F83FF0000`.
- Syntax: `IMUL.v2u16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:4]=MUL(10); datatype[48:4]=v2u16(1); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; saturate[30:1] saturate_m, default none; swz0[36:4] swiz_int_m,
  default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### IMUL.v4s8

Unit `sfu`, architecture 9 to 14. Match `0x00AA0000000A0000` under mask `0x81FF000F83FF0000`.
- Syntax: `IMUL.v4s8 {.flow} {.saturate} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:4]=MUL(10); datatype[48:4]=v4s8(10); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; saturate[30:1] saturate_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### IMUL.v4u8

Unit `sfu`, architecture 9 to 14. Match `0x00A20000000A0000` under mask `0x81FF000F83FF0000`.
- Syntax: `IMUL.v4u8 {.flow} {.saturate} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:4]=MUL(10); datatype[48:4]=v4u8(2); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; saturate[30:1] saturate_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ISUB.s32

Unit `cvt`, architecture 9 to 14. Match `0x00A8000000010000` under mask `0x81FF000F83FF0000`.
- Syntax: `ISUB.s32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=SUB(1); datatype[48:4]=s32(8); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; saturate[30:1] saturate_m,
  default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ISUB.s64

Unit `cvt`, architecture 9 to 10. Match `0x01ABC00000010000` under mask `0x81FFC00F83FF0000`.
- Syntax: `ISUB.s64 {.flow} {.saturate} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=SUB(1); double_width_instruction[46:2]=3; datatype[48:4]=s64(11); instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; saturate[30:1] saturate_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ISUB.s64

Unit `cvt`, architecture 11 to 14. Match `0x01ABC00000010000` under mask `0x81FFC00FC3FF0000`.
- Syntax: `ISUB.s64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=SUB(1); saturate[30:1]=none(0); double_width_instruction[46:2]=3; datatype[48:4]=s64(11);
  instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding64

#### ISUB.u32

Unit `cvt`, architecture 9 to 14. Match `0x00A0000000010000` under mask `0x81FF000F83FF0000`.
- Syntax: `ISUB.u32 {.flow} {.saturate} : dest{.dest_width}, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=SUB(1); datatype[48:4]=u32(0); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; widen1[26:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; saturate[30:1] saturate_m,
  default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### ISUB.u64

Unit `cvt`, architecture 9 to 10. Match `0x01A3C00000010000` under mask `0x81FFC00F83FF0000`.
- Syntax: `ISUB.u64 {.flow} {.saturate} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=SUB(1); double_width_instruction[46:2]=3; datatype[48:4]=u64(3); instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; saturate[30:1] saturate_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### ISUB.u64

Unit `cvt`, architecture 11 to 14. Match `0x01A3C00000010000` under mask `0x81FFC00FC3FF0000`.
- Syntax: `ISUB.u64 {.flow} : dest, src0{.widen0}, src1{.widen1}`
- Fixed: opcode2[16:4]=SUB(1); saturate[30:1]=none(0); double_width_instruction[46:2]=3; datatype[48:4]=u64(3);
  instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3/w0; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding64

#### ISUB.v2s16

Unit `cvt`, architecture 9 to 14. Match `0x00A9000000010000` under mask `0x81FF000F83FF0000`.
- Syntax: `ISUB.v2s16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:4]=SUB(1); datatype[48:4]=v2s16(9); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; saturate[30:1] saturate_m, default none; swz0[36:4] swiz_int_m,
  default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ISUB.v2u16

Unit `cvt`, architecture 9 to 14. Match `0x00A1000000010000` under mask `0x81FF000F83FF0000`.
- Syntax: `ISUB.v2u16 {.flow} {.saturate} : dest{.dest_width}, src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[16:4]=SUB(1); datatype[48:4]=v2u16(1); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz1[26:4] swiz_int_m, default h01; saturate[30:1] saturate_m, default none; swz0[36:4] swiz_int_m,
  default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ISUB.v4s8

Unit `cvt`, architecture 9 to 10. Match `0x00AA000000010000` under mask `0x81FF000F83FF0000`.
- Syntax: `ISUB.v4s8 {.flow} {.saturate} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:4]=SUB(1); datatype[48:4]=v4s8(10); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; saturate[30:1] saturate_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ISUB.v4u8

Unit `cvt`, architecture 9 to 10. Match `0x00A2000000010000` under mask `0x81FF000F83FF0000`.
- Syntax: `ISUB.v4u8 {.flow} {.saturate} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[16:4]=SUB(1); datatype[48:4]=v4u8(2); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; saturate[30:1] saturate_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### ISUBB.u32

Unit `cvt`, architecture 9 to 14. Match `0x00B0000001000000` under mask `0x81FF00FFBF000000`.
- Syntax: `ISUBB.u32 {.flow} {.return_carry} : dest{.dest_width}, src0, src1, src2`
- Fixed: opcode3[24:2]=ISUBB(1); opcode1[48:4]=MULTI(0); instruction_class[52:5]=R3(11)
- Must be zero: [26:4], [31:9], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; return_carry[30:1] iaddc_return_carry_m, default none;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### JUMP

Unit `cvt`, architecture 9 to 10. Match `0x002FC00000000000` under mask `0x81FFFE07FFFF0000`.
- Syntax: `JUMP {.flow} {.conservative} {.not} {.address_mode} : src0{.combine}, src1`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=JUMP(15); instruction_class[52:5]=N2(2)
- Must be zero: [16:19], [41:5], [63:1]
- Fields: src0[0:8] SourceEncoding; conservative[35:1] branch_conservative_m, default none; not[36:1] branch_negate_m, default none;
  combine[37:3] branch_combine_m, default none; address_mode[40:1] jump_address_mode_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### JUMP

Unit `cvt`, architecture 11 to 14. Match `0x002FC10000000000` under mask `0x81FFFF07FFFF0000`.
- Syntax: `JUMP {.flow} {.conservative} {.not} {.address_mode} : src0{.combine}, src1`
- Fixed: address_mode[40:1]=absolute(1); dest_width[46:2]=none(3); opcode1[48:4]=JUMP(15); instruction_class[52:5]=N2(2)
- Must be zero: [16:19], [41:5], [63:1]
- Fields: src0[0:8] SourceEncoding; conservative[35:1] branch_conservative_m, default none; not[36:1] branch_negate_m, default none;
  combine[37:3] branch_combine_m, default none; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### JUMP_EX

Unit `cvt`, architecture 9 to 14. Match `0x003FC00000000000` under mask `0x81FFFF00FF000000`.
- Syntax: `JUMP_EX {.flow} {.conservative} {.not} {.stack_mode} {.diverge} : src0{.combine}, src1, src2`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=JUMP_EX(15); instruction_class[52:5]=N3(3)
- Must be zero: [24:8], [40:6], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; diverge[32:1] jump_divergence_mode_m, default none; stack_mode[33:2]
  jump_stack_mode_m, default none; conservative[35:1] branch_conservative_m, default none; not[36:1] branch_negate_m, default none;
  combine[37:3] branch_combine_m, default none; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### KABOOM

Unit `msg`, architecture 9 to 14. Match `0x0006C00000000000` under mask `0x87FFFFFFFFFFFFFF`.
- Syntax: `KABOOM {.flow} : `
- Fixed: sr_count[33:3]=count0(0); staging_register_index[40:6]=0; dest_width[46:2]=none(3); opcode1[48:4]=KABOOM(6);
  instruction_class[52:5]=N0(0); fau_page_index[57:2]=0
- Must be zero: [0:33], [36:4], [63:1]
- Fields: flow[59:4] flow_control_m

#### LDEXP.f32

Unit `fma`, architecture 9 to 13. Match `0x00A4000000060000` under mask `0x81FF003E0FFF0000`.
- Syntax: `LDEXP.f32 {.flow} {.round} {.inf} : dest{.dest_width}, src0{.abs0}{.neg0}, src1`
- Fixed: opcode2[16:4]=LDEXP(6); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:8], [33:5], [63:1]
- Fields: src0[0:8] SourceEncoding; inf[28:2] ldexp_inf_m, default none; round[30:3] ldexp_round_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LDEXP.f32

Unit `fma`, architecture 14. Match `0x00A4000000060000` under mask `0x81FF003E0FFF0000`.
- Syntax: `LDEXP.f32 {.flow} {.round} {.inf} : dest{.dest_width}, src0{.abs0}{.neg0}, src1`
- Fixed: opcode2[16:4]=LDEXP(6); datatype[48:4]=f32(4); instruction_class[52:5]=R2(10)
- Must be zero: [20:8], [33:5], [63:1]
- Fields: src0[0:8] SourceEncoding; inf[28:2] ldexp_inf_m, default none; round[30:3] round_extended_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LDEXP.v2f16

Unit `fma`, architecture 9 to 13. Match `0x00A5000000060000` under mask `0x81FF003E0FFF0000`.
- Syntax: `LDEXP.v2f16 {.flow} {.round} {.inf} : dest{.dest_width}, src0{.abs0}{.neg0}, src1`
- Fixed: opcode2[16:4]=LDEXP(6); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10)
- Must be zero: [20:8], [33:5], [63:1]
- Fields: src0[0:8] SourceEncoding; inf[28:2] ldexp_inf_m, default none; round[30:3] ldexp_round_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LDEXP.v2f16

Unit `fma`, architecture 14. Match `0x00A5000000060000` under mask `0x81FF003E0FFF0000`.
- Syntax: `LDEXP.v2f16 {.flow} {.round} {.inf} : dest{.dest_width}, src0{.abs0}{.neg0}, src1`
- Fixed: opcode2[16:4]=LDEXP(6); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10)
- Must be zero: [20:8], [33:5], [63:1]
- Fields: src0[0:8] SourceEncoding; inf[28:2] ldexp_inf_m, default none; round[30:3] round_extended_m, default none; neg0[38:1] neg_m,
  default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_ATTR

Unit `msg`, architecture 9 to 14. Match `0x0076800000000000` under mask `0x81FFC0F008000000`.
- Syntax: `LD_ATTR {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0, src1, src2`
- Fixed: descriptor_type[37:2]=attribute(0); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_ATTR(6);
  instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [36:1], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_ATTR_IMM

Unit `msg`, architecture 9 to 14. Match `0x0066800000000000` under mask `0x81FFC0F008000000`.
- Syntax: `LD_ATTR_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0, src1, #attribute_index:uint,
  #attribute_table_index:uint`
- Fixed: descriptor_type[37:2]=attribute(0); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_ATTR_IMM(6);
  instruction_class[52:5]=S2(6)
- Must be zero: [27:1], [36:1], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding; attribute_index[20:4] uint; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: attribute_table_index (virtual) = (encoded_attribute_table_index | 60 if ((encoded_attribute_table_index & 12) == 12); else
  encoded_attribute_table_index) (uint); encoded_attribute_table_index[16:4] = attribute_table_index & 15; sr_count[33:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_CHECKED.i128

Unit `msg`, architecture 12 to 13. Match `0x0172800838000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LD_CHECKED.i128 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width[27:3]=i128(7); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED(2);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### LD_CHECKED.i128

Unit `msg`, architecture 14. Match `0x0172800818000000` under mask `0x81FFC0FE18000000`.
- Syntax: `LD_CHECKED.i128 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width_large[27:2]=i128(3); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_CHECKED.i16

Unit `msg`, architecture 12 to 13. Match `0x0172800208000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LD_CHECKED.i16 {.message_slot_index} {.flow} {.access} {.lane} : sw(out), src0, src1, src2`
- Fixed: lane (virtual)=h0(0); memory_width[27:3]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### LD_CHECKED.i16

Unit `msg`, architecture 14. Match `0x0172800208000000` under mask `0x81FFC0FE18000000`.
- Syntax: `LD_CHECKED.i16 {.message_slot_index} {.flow} {.oob_mode} {.access} {.lane} : sw(out), src0, src1, src2`
- Fixed: lane (virtual)=h0(0); memory_width_small[27:2]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_CHECKED.i24

Unit `msg`, architecture 12 to 13. Match `0x0172800210000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LD_CHECKED.i24 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width[27:3]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED(2);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### LD_CHECKED.i24

Unit `msg`, architecture 14. Match `0x0172800210000000` under mask `0x81FFC0FE18000000`.
- Syntax: `LD_CHECKED.i24 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width_small[27:2]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_CHECKED.i32

Unit `msg`, architecture 12 to 13. Match `0x0172800218000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LD_CHECKED.i32 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width[27:3]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED(2);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### LD_CHECKED.i32

Unit `msg`, architecture 14. Match `0x0172800218000000` under mask `0x81FFC0FE18000000`.
- Syntax: `LD_CHECKED.i32 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width_small[27:2]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_CHECKED.i48

Unit `msg`, architecture 12 to 13. Match `0x0172800420000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LD_CHECKED.i48 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width[27:3]=i48(4); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED(2);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### LD_CHECKED.i48

Unit `msg`, architecture 14. Match `0x0172800400000000` under mask `0x81FFC0FE18000000`.
- Syntax: `LD_CHECKED.i48 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width_large[27:2]=i48(0); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_CHECKED.i64

Unit `msg`, architecture 12 to 13. Match `0x0172800428000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LD_CHECKED.i64 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width[27:3]=i64(5); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED(2);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### LD_CHECKED.i64

Unit `msg`, architecture 14. Match `0x0172800408000000` under mask `0x81FFC0FE18000000`.
- Syntax: `LD_CHECKED.i64 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width_large[27:2]=i64(1); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_CHECKED.i8

Unit `msg`, architecture 12 to 13. Match `0x0172800200000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LD_CHECKED.i8 {.message_slot_index} {.flow} {.access} {.lane} : sw(out), src0, src1, src2`
- Fixed: lane (virtual)=b0(0); memory_width[27:3]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### LD_CHECKED.i8

Unit `msg`, architecture 14. Match `0x0172800200000000` under mask `0x81FFC0FE18000000`.
- Syntax: `LD_CHECKED.i8 {.message_slot_index} {.flow} {.oob_mode} {.access} {.lane} : sw(out), src0, src1, src2`
- Fixed: lane (virtual)=b0(0); memory_width_small[27:2]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_CHECKED.i96

Unit `msg`, architecture 12 to 13. Match `0x0172800630000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LD_CHECKED.i96 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width[27:3]=i96(6); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED(2);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### LD_CHECKED.i96

Unit `msg`, architecture 14. Match `0x0172800610000000` under mask `0x81FFC0FE18000000`.
- Syntax: `LD_CHECKED.i96 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, src1, src2`
- Fixed: memory_width_large[27:2]=i96(2); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED(2); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_CHECKED_IMM.i128

Unit `msg`, architecture 12 to 13. Match `0x0072800838000000` under mask `0x81FFC00E38000000`.
- Syntax: `LD_CHECKED_IMM.i128 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i128(7); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i128

Unit `msg`, architecture 14. Match `0x0072800818000000` under mask `0x81FFC00E18000000`.
- Syntax: `LD_CHECKED_IMM.i128 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width_large[27:2]=i128(3); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i16

Unit `msg`, architecture 12 to 13. Match `0x0072800208000000` under mask `0x81FFC00E38000000`.
- Syntax: `LD_CHECKED_IMM.i16 {.message_slot_index} {.flow} {.access} {.lane} : sw(out), src0, #offset:uint, src2`
- Fixed: lane (virtual)=h0(0); memory_width[27:3]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i16

Unit `msg`, architecture 14. Match `0x0072800208000000` under mask `0x81FFC00E18000000`.
- Syntax: `LD_CHECKED_IMM.i16 {.message_slot_index} {.flow} {.oob_mode} {.access} {.lane} : sw(out), src0, #offset:uint, src2`
- Fixed: lane (virtual)=h0(0); memory_width_small[27:2]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i24

Unit `msg`, architecture 12 to 13. Match `0x0072800210000000` under mask `0x81FFC00E38000000`.
- Syntax: `LD_CHECKED_IMM.i24 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED_IMM(2);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i24

Unit `msg`, architecture 14. Match `0x0072800210000000` under mask `0x81FFC00E18000000`.
- Syntax: `LD_CHECKED_IMM.i24 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width_small[27:2]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i32

Unit `msg`, architecture 12 to 13. Match `0x0072800218000000` under mask `0x81FFC00E38000000`.
- Syntax: `LD_CHECKED_IMM.i32 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED_IMM(2);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i32

Unit `msg`, architecture 14. Match `0x0072800218000000` under mask `0x81FFC00E18000000`.
- Syntax: `LD_CHECKED_IMM.i32 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width_small[27:2]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i48

Unit `msg`, architecture 12 to 13. Match `0x0072800420000000` under mask `0x81FFC00E38000000`.
- Syntax: `LD_CHECKED_IMM.i48 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i48(4); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED_IMM(2);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i48

Unit `msg`, architecture 14. Match `0x0072800400000000` under mask `0x81FFC00E18000000`.
- Syntax: `LD_CHECKED_IMM.i48 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width_large[27:2]=i48(0); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i64

Unit `msg`, architecture 12 to 13. Match `0x0072800428000000` under mask `0x81FFC00E38000000`.
- Syntax: `LD_CHECKED_IMM.i64 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i64(5); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED_IMM(2);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i64

Unit `msg`, architecture 14. Match `0x0072800408000000` under mask `0x81FFC00E18000000`.
- Syntax: `LD_CHECKED_IMM.i64 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width_large[27:2]=i64(1); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i8

Unit `msg`, architecture 12 to 13. Match `0x0072800200000000` under mask `0x81FFC00E38000000`.
- Syntax: `LD_CHECKED_IMM.i8 {.message_slot_index} {.flow} {.access} {.lane} : sw(out), src0, #offset:uint, src2`
- Fixed: lane (virtual)=b0(0); memory_width[27:3]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i8

Unit `msg`, architecture 14. Match `0x0072800200000000` under mask `0x81FFC00E18000000`.
- Syntax: `LD_CHECKED_IMM.i8 {.message_slot_index} {.flow} {.oob_mode} {.access} {.lane} : sw(out), src0, #offset:uint, src2`
- Fixed: lane (virtual)=b0(0); memory_width_small[27:2]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i96

Unit `msg`, architecture 12 to 13. Match `0x0072800630000000` under mask `0x81FFC00E38000000`.
- Syntax: `LD_CHECKED_IMM.i96 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i96(6); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CHECKED_IMM(2);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CHECKED_IMM.i96

Unit `msg`, architecture 14. Match `0x0072800610000000` under mask `0x81FFC00E18000000`.
- Syntax: `LD_CHECKED_IMM.i96 {.message_slot_index} {.flow} {.oob_mode} {.access} : sw(out), src0, #offset:uint, src2`
- Fixed: memory_width_large[27:2]=i96(2); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_CHECKED_IMM(2); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_load_m, default none; oob_mode[29:1] oob_mode_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### LD_CVT

Unit `msg`, architecture 9 to 14. Match `0x0070800000000000` under mask `0x81FFC01008000000`.
- Syntax: `LD_CVT {.message_slot_index} {.flow} {.access} {.vecsize} {.register_format} : sw(out), src0, #offset:uint, src2`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_CVT(0); instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [36:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; access[37:3] access_load_m,
  default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_GCLK

Unit `msg`, architecture 9 to 14. Match `0x0044800400000000` under mask `0x87FFC0FE3FFFFFF8`.
- Syntax: `LD_GCLK {.message_slot_index} {.flow} {.source} : sw(out)`
- Fixed: sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_GCLK(4); instruction_class[52:5]=S0(4);
  fau_page_index[57:2]=0
- Must be zero: [3:27], [36:4], [63:1]
- Fields: source[0:3] ld_gclk_source_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; flow[59:4] flow_control_m

#### LD_MULTI

Unit `msg`, architecture 14. Match `0x0062800000000000` under mask `0x81FFC08038000000`.
- Syntax: `LD_MULTI {.sr_count} {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_MULTI(2); instruction_class[52:5]=S2(6)
- Must be zero: [27:3], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; sr_count[33:6] ls_multi_sr_count_m; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; offset[8:16] int

#### LD_PKA.i128

Unit `msg`, architecture 9 to 14. Match `0x006A80F838000000` under mask `0x81FFC0FE38FF0000`.
- Syntax: `LD_PKA.i128 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: memory_width[27:3]=i128(7); sr_count[33:3]=count4(4); lane[36:3]=d0(7); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_PKA(10); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [63:1]
- Fields: src0[0:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_PKA.i16

Unit `msg`, architecture 9 to 14. Match `0x006A800008000000` under mask `0x81FFC04038FF0000`.
- Syntax: `LD_PKA.i16 {.message_slot_index} {.flow} {.access} {.lane} {.extend} : sw(out), src0, src1`
- Fixed: memory_width[27:3]=i16(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_PKA(10); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [38:1], [63:1]
- Fields: src0[0:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; lane[36:2] load_lane_16_m, default h0; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding
- Computed: extend (virtual) = (none if (lane < w0); else encoded_extend) (sign_extend_or_none_m); sr_count[33:3] = (count2 if (lane ==
  d0); else count1) (sr_count_t, only count1/count2); encoded_extend[39:1] = (zext_or_none if (extend == none); else extend)
  (sign_extend_or_none_compressed_encoding_m)

#### LD_PKA.i24

Unit `msg`, architecture 9 to 14. Match `0x006A808210000000` under mask `0x81FFC0FE38FF0000`.
- Syntax: `LD_PKA.i24 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: memory_width[27:3]=i24(2); sr_count[33:3]=count1(1); lane[36:3]=b0(0); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_PKA(10); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [63:1]
- Fields: src0[0:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_PKA.i32

Unit `msg`, architecture 9 to 14. Match `0x006A800018000000` under mask `0x81FFC06038FF0000`.
- Syntax: `LD_PKA.i32 {.message_slot_index} {.flow} {.access} {.lane} {.extend} : sw(out), src0, src1`
- Fixed: memory_width[27:3]=i32(3); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_PKA(10); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [37:2], [63:1]
- Fields: src0[0:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; lane[36:1] load_lane_32_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding
- Computed: extend (virtual) = (none if (lane < d0); else encoded_extend) (sign_extend_or_none_m); sr_count[33:3] = (count2 if (lane ==
  d0); else count1) (sr_count_t, only count1/count2); encoded_extend[39:1] = (zext_or_none if (extend == none); else extend)
  (sign_extend_or_none_compressed_encoding_m)

#### LD_PKA.i48

Unit `msg`, architecture 9 to 14. Match `0x006A80C420000000` under mask `0x81FFC0FE38FF0000`.
- Syntax: `LD_PKA.i48 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: memory_width[27:3]=i48(4); sr_count[33:3]=count2(2); lane[36:3]=h0(4); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_PKA(10); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [63:1]
- Fields: src0[0:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_PKA.i64

Unit `msg`, architecture 9 to 14. Match `0x006A80F428000000` under mask `0x81FFC0FE38FF0000`.
- Syntax: `LD_PKA.i64 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: memory_width[27:3]=i64(5); sr_count[33:3]=count2(2); lane[36:3]=d0(7); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_PKA(10); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [63:1]
- Fields: src0[0:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_PKA.i8

Unit `msg`, architecture 9 to 14. Match `0x006A800000000000` under mask `0x81FFC00038FF0000`.
- Syntax: `LD_PKA.i8 {.message_slot_index} {.flow} {.access} {.lane} {.extend} : sw(out), src0, src1`
- Fixed: memory_width[27:3]=i8(0); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_PKA(10); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [63:1]
- Fields: src0[0:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; lane[36:3] lane_all_m, default b0; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding
- Computed: extend (virtual) = (none if (lane < h0); else encoded_extend) (sign_extend_or_none_m); sr_count[33:3] = (count2 if (lane ==
  d0); else count1) (sr_count_t, only count1/count2); encoded_extend[39:1] = (zext_or_none if (extend == none); else extend)
  (sign_extend_or_none_compressed_encoding_m)

#### LD_PKA.i96

Unit `msg`, architecture 9 to 14. Match `0x006A80E630000000` under mask `0x81FFC0FE38FF0000`.
- Syntax: `LD_PKA.i96 {.message_slot_index} {.flow} {.access} : sw(out), src0, src1`
- Fixed: memory_width[27:3]=i96(6); sr_count[33:3]=count3(3); lane[36:3]=w0(6); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_PKA(10); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [63:1]
- Fields: src0[0:8] SourceEncoding; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LD_TEX

Unit `msg`, architecture 9 to 14. Match `0x0076802000000000` under mask `0x81FFC0F008000000`.
- Syntax: `LD_TEX {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0, src1, src2`
- Fixed: descriptor_type[37:2]=texture_u16(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_ATTR(6);
  instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [36:1], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_TEX_IMM

Unit `msg`, architecture 9 to 14. Match `0x0066802000000000` under mask `0x81FFC0F008000000`.
- Syntax: `LD_TEX_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0, src1, #texture_index:uint,
  #texture_table_index:uint`
- Fixed: descriptor_type[37:2]=texture_u16(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_ATTR_IMM(6);
  instruction_class[52:5]=S2(6)
- Must be zero: [27:1], [36:1], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding; texture_index[20:4] uint; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: texture_table_index (virtual) = (encoded_texture_table_index | 60 if ((encoded_texture_table_index & 12) == 12); else
  encoded_texture_table_index) (uint); encoded_texture_table_index[16:4] = texture_table_index & 15; sr_count[33:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_TILE

Unit `msg`, architecture 9 to 10. Match `0x0078800000000000` under mask `0x81FFC0E008000000`.
- Syntax: `LD_TILE {.message_slot_index} {.flow} {.z_stencil} {.vecsize} {.register_format} : sw(out), src0, src1, src2`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_TILE(8); instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [37:3], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; z_stencil[36:1] ls_z_stencil_m;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_TILE

Unit `msg`, architecture 11 to 14. Match `0x0078800000000000` under mask `0x81FFC06008000000`.
- Syntax: `LD_TILE {.message_slot_index} {.flow} {.z_stencil} {.z_last_read} {.vecsize} {.register_format} : sw(out), src0, src1, src2`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_TILE(8); instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [37:2], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; z_stencil[36:1] ls_z_stencil_m;
  z_last_read[39:1] ls_z_last_read_m; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_VAR

Unit `msg`, architecture 9 to 14. Match `0x0064800000000000` under mask `0x81FFC00008FF0000`.
- Syntax: `LD_VAR {.message_slot_index} {.flow} {.vecsize} {.register_format} {.sample_position} {.update} : sw(out), src0, src1`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR(4); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [27:1], [63:1]
- Fields: src0[0:8] SourceEncoding; register_format[24:3] register_file_format_general_m, only auto32/f32/f16; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; update[36:2] update_mode_m;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); sr_count[33:3] =
  (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); encoded_sample[38:2] = (center_or_none if
  (sample_position == none); else sample_position) (encoded_sample_position_none_m)

#### LD_VAR_BUF.f16

Unit `msg`, architecture 9 to 13. Match `0x006D800000000000` under mask `0x81FFC0000CFF0000`.
- Syntax: `LD_VAR_BUF.f16 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0, src1`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_F16(13); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [26:2], [63:1]
- Fields: src0[0:8] SourceEncoding; source_format[24:2] ld_var_buf_source_format_m, only src_flat16/src_f32/src_f16; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sample_position (virtual) = (none if (encoded_update == retrieve_or_none); else encoded_sample) (sample_position_none_m);
  update (virtual) = (none if (source_format == src_flat16); else encoded_update) (update_mode_none_m); sr_count[33:3] = (vecsize >> 1) +
  1 (sr_count_t, only count1/count2); encoded_update[36:2] = (retrieve_or_none if (update == none); else update)
  (ld_var_buf_encoded_update_mode_none_m); encoded_sample[38:2] = (center_or_none if (sample_position == none); else sample_position)
  (encoded_sample_position_none_m)

#### LD_VAR_BUF.f16

Unit `msg`, architecture 14. Match `0x006D800000000000` under mask `0x81FFC0000CFF0000`.
- Syntax: `LD_VAR_BUF.f16 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0, src1`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_F16(13); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [26:2], [63:1]
- Fields: src0[0:8] SourceEncoding; source_format[24:2] ld_var_buf_source_format_m; vecsize[28:2] vecsize_varying_m, default none;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; update[36:2] update_mode_m; staging_register_index[40:6] uint;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); sr_count[33:3] =
  (vecsize >> 1) + 1 (sr_count_t, only count1/count2); encoded_sample[38:2] = (center_or_none if (sample_position == none); else
  sample_position) (encoded_sample_position_none_m)

#### LD_VAR_BUF.f32

Unit `msg`, architecture 9 to 13. Match `0x006C800000000000` under mask `0x81FFC0000CFF0000`.
- Syntax: `LD_VAR_BUF.f32 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0, src1`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_F32(12); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [26:2], [63:1]
- Fields: src0[0:8] SourceEncoding; source_format[24:2] ld_var_buf_source_format_m, only src_flat32/src_f32/src_f16; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sample_position (virtual) = (none if (encoded_update == retrieve_or_none); else encoded_sample) (sample_position_none_m);
  update (virtual) = (none if (source_format == src_flat32); else encoded_update) (update_mode_none_m); sr_count[33:3] = vecsize + 1
  (sr_count_t, only count1/count2/count3/count4); encoded_update[36:2] = (retrieve_or_none if (update == none); else update)
  (ld_var_buf_encoded_update_mode_none_m); encoded_sample[38:2] = (center_or_none if (sample_position == none); else sample_position)
  (encoded_sample_position_none_m)

#### LD_VAR_BUF.f32

Unit `msg`, architecture 14. Match `0x006C800000000000` under mask `0x81FFC0000CFF0000`.
- Syntax: `LD_VAR_BUF.f32 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0, src1`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_F32(12); instruction_class[52:5]=S2(6)
- Must be zero: [16:8], [26:2], [63:1]
- Fields: src0[0:8] SourceEncoding; source_format[24:2] ld_var_buf_source_format_m; vecsize[28:2] vecsize_varying_m, default none;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; update[36:2] update_mode_m; staging_register_index[40:6] uint;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); sr_count[33:3] =
  vecsize + 1 (sr_count_t, only count1/count2/count3/count4); encoded_sample[38:2] = (center_or_none if (sample_position == none); else
  sample_position) (encoded_sample_position_none_m)

#### LD_VAR_BUF_FLAT

Unit `msg`, architecture 14. Match `0x005F800000000000` under mask `0x81FFC0E00CFFFF00`.
- Syntax: `LD_VAR_BUF_FLAT {.message_slot_index} {.flow} {.vecsize} {.register_format} {.vertex_type} : sw(out), src0`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_FLAT(15); instruction_class[52:5]=S1(5)
- Must be zero: [26:2], [37:3], [63:1], [8:16]
- Fields: src0[0:8] SourceEncoding; register_format[24:2] ld_var_buf_flat_format_m; vecsize[28:2] vecsize_varying_m, default none;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; vertex_type[36:1] vertex_type_m; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_VAR_BUF_FLAT_IMM

Unit `msg`, architecture 14. Match `0x0040800000000000` under mask `0x81FFC0800CF800FF`.
- Syntax: `LD_VAR_BUF_FLAT_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} {.vertex} : sw(out), #offset:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_FLAT_IMM(0); instruction_class[52:5]=S0(4)
- Must be zero: [0:8], [19:5], [26:2], [39:1], [63:1]
- Fields: register_format[24:2] ld_var_buf_flat_format_m; vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  offset[8:11] uint
- Computed: vertex (virtual) = (none if (vertex_type == none); else vertex_id + 1) (vertex_m); sr_count[33:3] = (vecsize >>
  (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); vertex_type[36:1] = (none if (vertex == none); else
  explicit_vertex) (vertex_type_m); vertex_id[37:2] = (0 if (vertex == none); else vertex - 1)

#### LD_VAR_BUF_IMM.f16

Unit `msg`, architecture 9 to 10. Match `0x005D800000000000` under mask `0x81FFC0000C00FF00`.
- Syntax: `LD_VAR_BUF_IMM.f16 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0,
  #offset:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_IMM_F16(13); instruction_class[52:5]=S1(5)
- Must be zero: [26:2], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; offset[16:8] uint; source_format[24:2] ld_var_buf_source_format_m, only src_flat16/src_f32/src_f16;
  vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: sample_position (virtual) = (none if (encoded_update == retrieve_or_none); else encoded_sample) (sample_position_none_m);
  update (virtual) = (none if (source_format == src_flat16); else encoded_update) (update_mode_none_m); sr_count[33:3] = (vecsize >> 1) +
  1 (sr_count_t, only count1/count2); encoded_update[36:2] = (retrieve_or_none if (update == none); else update)
  (ld_var_buf_encoded_update_mode_none_m); encoded_sample[38:2] = (center_or_none if (sample_position == none); else sample_position)
  (encoded_sample_position_none_m)

#### LD_VAR_BUF_IMM.f16

Unit `msg`, architecture 11 to 13. Match `0x005D800000000000` under mask `0x81FFC0000CF80000`.
- Syntax: `LD_VAR_BUF_IMM.f16 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0,
  #offset:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_IMM_F16(13); instruction_class[52:5]=S1(5)
- Must be zero: [19:5], [26:2], [63:1]
- Fields: src0[0:8] SourceEncoding; source_format[24:2] ld_var_buf_source_format_m, only src_flat16/src_f32/src_f16; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:11] uint
- Computed: sample_position (virtual) = (none if (encoded_update == retrieve_or_none); else encoded_sample) (sample_position_none_m);
  update (virtual) = (none if (source_format == src_flat16); else encoded_update) (update_mode_none_m); sr_count[33:3] = (vecsize >> 1) +
  1 (sr_count_t, only count1/count2); encoded_update[36:2] = (retrieve_or_none if (update == none); else update)
  (ld_var_buf_encoded_update_mode_none_m); encoded_sample[38:2] = (center_or_none if (sample_position == none); else sample_position)
  (encoded_sample_position_none_m)

#### LD_VAR_BUF_IMM.f16

Unit `msg`, architecture 14. Match `0x005D800000000000` under mask `0x81FFC0000CF80000`.
- Syntax: `LD_VAR_BUF_IMM.f16 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0,
  #offset:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_IMM_F16(13); instruction_class[52:5]=S1(5)
- Must be zero: [19:5], [26:2], [63:1]
- Fields: src0[0:8] SourceEncoding; source_format[24:2] ld_var_buf_source_format_m; vecsize[28:2] vecsize_varying_m, default none;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; update[36:2] update_mode_m; staging_register_index[40:6] uint;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:11] uint
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); sr_count[33:3] =
  (vecsize >> 1) + 1 (sr_count_t, only count1/count2); encoded_sample[38:2] = (center_or_none if (sample_position == none); else
  sample_position) (encoded_sample_position_none_m)

#### LD_VAR_BUF_IMM.f32

Unit `msg`, architecture 9 to 10. Match `0x005C800000000000` under mask `0x81FFC0000C00FF00`.
- Syntax: `LD_VAR_BUF_IMM.f32 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0,
  #offset:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_IMM_F32(12); instruction_class[52:5]=S1(5)
- Must be zero: [26:2], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; offset[16:8] uint; source_format[24:2] ld_var_buf_source_format_m, only src_flat32/src_f32/src_f16;
  vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: sample_position (virtual) = (none if (encoded_update == retrieve_or_none); else encoded_sample) (sample_position_none_m);
  update (virtual) = (none if (source_format == src_flat32); else encoded_update) (update_mode_none_m); sr_count[33:3] = vecsize + 1
  (sr_count_t, only count1/count2/count3/count4); encoded_update[36:2] = (retrieve_or_none if (update == none); else update)
  (ld_var_buf_encoded_update_mode_none_m); encoded_sample[38:2] = (center_or_none if (sample_position == none); else sample_position)
  (encoded_sample_position_none_m)

#### LD_VAR_BUF_IMM.f32

Unit `msg`, architecture 11 to 13. Match `0x005C800000000000` under mask `0x81FFC0000CF80000`.
- Syntax: `LD_VAR_BUF_IMM.f32 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0,
  #offset:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_IMM_F32(12); instruction_class[52:5]=S1(5)
- Must be zero: [19:5], [26:2], [63:1]
- Fields: src0[0:8] SourceEncoding; source_format[24:2] ld_var_buf_source_format_m, only src_flat32/src_f32/src_f16; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:11] uint
- Computed: sample_position (virtual) = (none if (encoded_update == retrieve_or_none); else encoded_sample) (sample_position_none_m);
  update (virtual) = (none if (source_format == src_flat32); else encoded_update) (update_mode_none_m); sr_count[33:3] = vecsize + 1
  (sr_count_t, only count1/count2/count3/count4); encoded_update[36:2] = (retrieve_or_none if (update == none); else update)
  (ld_var_buf_encoded_update_mode_none_m); encoded_sample[38:2] = (center_or_none if (sample_position == none); else sample_position)
  (encoded_sample_position_none_m)

#### LD_VAR_BUF_IMM.f32

Unit `msg`, architecture 14. Match `0x005C800000000000` under mask `0x81FFC0000CF80000`.
- Syntax: `LD_VAR_BUF_IMM.f32 {.message_slot_index} {.flow} {.vecsize} {.source_format} {.sample_position} {.update} : sw(out), src0,
  #offset:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_BUF_IMM_F32(12); instruction_class[52:5]=S1(5)
- Must be zero: [19:5], [26:2], [63:1]
- Fields: src0[0:8] SourceEncoding; source_format[24:2] ld_var_buf_source_format_m; vecsize[28:2] vecsize_varying_m, default none;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; update[36:2] update_mode_m; staging_register_index[40:6] uint;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:11] uint
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); sr_count[33:3] =
  vecsize + 1 (sr_count_t, only count1/count2/count3/count4); encoded_sample[38:2] = (center_or_none if (sample_position == none); else
  sample_position) (encoded_sample_position_none_m)

#### LD_VAR_FLAT

Unit `msg`, architecture 9 to 13. Match `0x0055800000000000` under mask `0x81FFC0F008FFFF00`.
- Syntax: `LD_VAR_FLAT {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), src0`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_FLAT(5); instruction_class[52:5]=S1(5)
- Must be zero: [27:1], [36:4], [63:1], [8:16]
- Fields: src0[0:8] SourceEncoding; register_format[24:3] register_file_format_general_m, only auto32/f32/f16/u32/s32; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_VAR_FLAT

Unit `msg`, architecture 14. Match `0x0055800000000000` under mask `0x81FFC0E008FFFF00`.
- Syntax: `LD_VAR_FLAT {.message_slot_index} {.flow} {.vecsize} {.register_format} {.vertex_type} : sw(out), src0`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_FLAT(5); instruction_class[52:5]=S1(5)
- Must be zero: [27:1], [37:3], [63:1], [8:16]
- Fields: src0[0:8] SourceEncoding; register_format[24:3] register_file_format_general_m, only auto32/f32/f16/u32/s32; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; vertex_type[36:1] vertex_type_m;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### LD_VAR_FLAT_IMM

Unit `msg`, architecture 9 to 13. Match `0x0041800000000000` under mask `0x87FFC0F008F000FF`.
- Syntax: `LD_VAR_FLAT_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} : sw(out), #varying_index:uint,
  #varying_table_index:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_FLAT_IMM(1); instruction_class[52:5]=S0(4);
  fau_page_index[57:2]=0
- Must be zero: [0:8], [20:4], [27:1], [36:4], [63:1]
- Fields: varying_index[12:8] uint; register_format[24:3] register_file_format_general_m, only auto32/f32/f16/u32/s32; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; flow[59:4] flow_control_m
- Computed: varying_table_index (virtual) = (encoded_varying_table_index | 60 if ((encoded_varying_table_index & 12) == 12); else
  encoded_varying_table_index) (uint); sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only
  count1/count2/count3/count4); encoded_varying_table_index[8:4] = varying_table_index & 15

#### LD_VAR_FLAT_IMM

Unit `msg`, architecture 14. Match `0x0041800000000000` under mask `0x87FFC08008F000FF`.
- Syntax: `LD_VAR_FLAT_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} {.vertex} : sw(out), #varying_index:uint,
  #varying_table_index:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_FLAT_IMM(1); instruction_class[52:5]=S0(4);
  fau_page_index[57:2]=0
- Must be zero: [0:8], [20:4], [27:1], [39:1], [63:1]
- Fields: varying_index[12:8] uint; register_format[24:3] register_file_format_general_m, only auto32/f32/f16/u32/s32; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; flow[59:4] flow_control_m
- Computed: varying_table_index (virtual) = (encoded_varying_table_index | 60 if ((encoded_varying_table_index & 12) == 12); else
  encoded_varying_table_index) (uint); vertex (virtual) = (none if (vertex_type == none); else vertex_id + 1) (vertex_m); sr_count[33:3] =
  (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); vertex_type[36:1] = (none if (vertex == none);
  else explicit_vertex) (vertex_type_m); vertex_id[37:2] = (0 if (vertex == none); else vertex - 1); encoded_varying_table_index[8:4] =
  varying_table_index & 15

#### LD_VAR_IMM

Unit `msg`, architecture 9 to 14. Match `0x0054800000000000` under mask `0x81FFC00008F00000`.
- Syntax: `LD_VAR_IMM {.message_slot_index} {.flow} {.vecsize} {.register_format} {.sample_position} {.update} : sw(out), src0,
  #varying_index:uint, #varying_table_index:uint`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_IMM(4); instruction_class[52:5]=S1(5)
- Must be zero: [20:4], [27:1], [63:1]
- Fields: src0[0:8] SourceEncoding; varying_index[12:8] uint; register_format[24:3] register_file_format_general_m, only auto32/f32/f16;
  vecsize[28:2] vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; update[36:2]
  update_mode_m; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: sample_position (virtual) = (none if (update == retrieve); else encoded_sample) (sample_position_none_m); varying_table_index
  (virtual) = (encoded_varying_table_index | 60 if ((encoded_varying_table_index & 12) == 12); else encoded_varying_table_index) (uint);
  sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4); encoded_sample[38:2] =
  (center_or_none if (sample_position == none); else sample_position) (encoded_sample_position_none_m); encoded_varying_table_index[8:4] =
  varying_table_index & 15

#### LD_VAR_SPECIAL

Unit `msg`, architecture 9 to 13. Match `0x0056803002000000` under mask `0x81FFC0300FFF8F00`.
- Syntax: `LD_VAR_SPECIAL {.message_slot_index} {.flow} {.varying_name} {.vecsize} {.register_format} {.sample_position} {.update} :
  sw(out), src0`
- Fixed: register_format[24:3]=f32(2); encoded_update[36:2]=clobber_or_none(3); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LD_VAR_SPECIAL(6); instruction_class[52:5]=S1(5)
- Must be zero: [15:9], [27:1], [63:1], [8:4]
- Fields: src0[0:8] SourceEncoding; varying_name[12:3] varying_name_m; vecsize[28:2] vecsize_varying_m, default none, only none/v2;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; sample_position[38:2] sample_position_m;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: update (virtual) = (none if (varying_name == frag_z); else clobber) (update_mode_special_m); sr_count[33:3] = vecsize + 1
  (sr_count_t, only count1/count2)

#### LD_VAR_SPECIAL

Unit `msg`, architecture 14. Match `0x0056800002000000` under mask `0x81FFC0000FFF8F00`.
- Syntax: `LD_VAR_SPECIAL {.message_slot_index} {.flow} {.varying_name} {.vecsize} {.register_format} {.sample_position} {.update} :
  sw(out), src0`
- Fixed: register_format[24:3]=f32(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LD_VAR_SPECIAL(6);
  instruction_class[52:5]=S1(5)
- Must be zero: [15:9], [27:1], [63:1], [8:4]
- Fields: src0[0:8] SourceEncoding; varying_name[12:3] varying_name_m; vecsize[28:2] vecsize_varying_m, default none, only none/v2;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m
- Computed: sample_position (virtual) = (none if (encoded_update == retrieve); else encoded_sample) (sample_position_none_m); update
  (virtual) = (none if (varying_name == frag_z); else encoded_update) (update_mode_special_m); sr_count[33:3] = vecsize + 1 (sr_count_t,
  only count1/count2); encoded_update[36:2] = (clobber_or_none if (update == none); else update) (encoded_update_mode_special_m);
  encoded_sample[38:2] = (center_or_none if (sample_position == none); else sample_position) (encoded_sample_position_none_m)

#### LEA_ATTR

Unit `msg`, architecture 9 to 14. Match `0x0077800600000000` under mask `0x81FFC0FE3F000000`.
- Syntax: `LEA_ATTR {.message_slot_index} {.flow} : sw(out), src0, src1, src2`
- Fixed: sr_count[33:3]=count3(3); descriptor_type[37:2]=attribute(0); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LEA_ATTR(7); instruction_class[52:5]=S3(7)
- Must be zero: [24:6], [36:1], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LEA_ATTR_IMM

Unit `msg`, architecture 9 to 14. Match `0x0067800600000000` under mask `0x81FFC0FE3F000000`.
- Syntax: `LEA_ATTR_IMM {.message_slot_index} {.flow} : sw(out), src0, src1, #attribute_index:uint, #attribute_table_index:uint`
- Fixed: sr_count[33:3]=count3(3); descriptor_type[37:2]=attribute(0); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LEA_ATTR_IMM(7); instruction_class[52:5]=S2(6)
- Must be zero: [24:6], [36:1], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding; attribute_index[20:4] uint; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: attribute_table_index (virtual) = (encoded_attribute_table_index | 60 if ((encoded_attribute_table_index & 12) == 12); else
  encoded_attribute_table_index) (uint); encoded_attribute_table_index[16:4] = attribute_table_index & 15

#### LEA_BUF

Unit `msg`, architecture 9 to 14. Match `0x006E800400000000` under mask `0x81FFC0FE3FFF0000`.
- Syntax: `LEA_BUF {.message_slot_index} {.flow} : sw(out), src0, src1`
- Fixed: sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LEA_BUF(14); instruction_class[52:5]=S2(6)
- Must be zero: [16:14], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LEA_BUF_IMM

Unit `msg`, architecture 9 to 14. Match `0x005E800400000000` under mask `0x81FFC0FE3FF00000`.
- Syntax: `LEA_BUF_IMM {.message_slot_index} {.flow} : sw(out), src0, #buffer_index:uint, #buffer_table_index:uint`
- Fixed: sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LEA_BUF_IMM(14);
  instruction_class[52:5]=S1(5)
- Must be zero: [20:10], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding; buffer_index[12:8] uint; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: buffer_table_index (virtual) = (encoded_buffer_table_index | 60 if ((encoded_buffer_table_index & 12) == 12); else
  encoded_buffer_table_index) (uint); encoded_buffer_table_index[8:4] = buffer_table_index & 15

#### LEA_PKA

Unit `msg`, architecture 9 to 14. Match `0x006B800400000000` under mask `0x81FFC0FE3FFF0000`.
- Syntax: `LEA_PKA {.message_slot_index} {.flow} : sw(out), src0, src1`
- Fixed: sr_count[33:3]=count2(2); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LEA_PKA(11); instruction_class[52:5]=S2(6)
- Must be zero: [16:14], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LEA_TEX

Unit `msg`, architecture 9 to 14. Match `0x0077802600000000` under mask `0x81FFC0FE3F000000`.
- Syntax: `LEA_TEX {.message_slot_index} {.flow} : sw(out), src0, src1, src2`
- Fixed: sr_count[33:3]=count3(3); descriptor_type[37:2]=texture_u16(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LEA_ATTR(7); instruction_class[52:5]=S3(7)
- Must be zero: [24:6], [36:1], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LEA_TEX_IMM

Unit `msg`, architecture 9 to 14. Match `0x0067802600000000` under mask `0x81FFC0FE3F000000`.
- Syntax: `LEA_TEX_IMM {.message_slot_index} {.flow} : sw(out), src0, src1, #texture_index:uint, #texture_table_index:uint`
- Fixed: sr_count[33:3]=count3(3); descriptor_type[37:2]=texture_u16(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=LEA_ATTR_IMM(7); instruction_class[52:5]=S2(6)
- Must be zero: [24:6], [36:1], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding; texture_index[20:4] uint; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: texture_table_index (virtual) = (encoded_texture_table_index | 60 if ((encoded_texture_table_index & 12) == 12); else
  encoded_texture_table_index) (uint); encoded_texture_table_index[16:4] = texture_table_index & 15

#### LOAD.i128

Unit `msg`, architecture 9 to 14. Match `0x006080F838000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LOAD.i128 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: memory_width[27:3]=i128(7); sr_count[33:3]=count4(4); lane[36:3]=d0(7); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LOAD(0); instruction_class[52:5]=S2(6)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### LOAD.i16

Unit `msg`, architecture 9 to 14. Match `0x0060800008000000` under mask `0x81FFC04038000000`.
- Syntax: `LOAD.i16 {.message_slot_index} {.flow} {.access} {.lane} {.extend} : sw(out), src0, #offset:int`
- Fixed: memory_width[27:3]=i16(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LOAD(0); instruction_class[52:5]=S2(6)
- Must be zero: [38:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; lane[36:2] load_lane_16_m, default h0; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; offset[8:16] int
- Computed: extend (virtual) = (none if (lane < w0); else encoded_extend) (sign_extend_or_none_m); sr_count[33:3] = (count2 if (lane ==
  d0); else count1) (sr_count_t, only count1/count2); encoded_extend[39:1] = (zext_or_none if (extend == none); else extend)
  (sign_extend_or_none_compressed_encoding_m)

#### LOAD.i24

Unit `msg`, architecture 9 to 14. Match `0x0060808210000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LOAD.i24 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: memory_width[27:3]=i24(2); sr_count[33:3]=count1(1); lane[36:3]=b0(0); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LOAD(0); instruction_class[52:5]=S2(6)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### LOAD.i32

Unit `msg`, architecture 9 to 14. Match `0x0060800018000000` under mask `0x81FFC06038000000`.
- Syntax: `LOAD.i32 {.message_slot_index} {.flow} {.access} {.lane} {.extend} : sw(out), src0, #offset:int`
- Fixed: memory_width[27:3]=i32(3); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LOAD(0); instruction_class[52:5]=S2(6)
- Must be zero: [37:2], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; lane[36:1] load_lane_32_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; offset[8:16] int
- Computed: extend (virtual) = (none if (lane < d0); else encoded_extend) (sign_extend_or_none_m); sr_count[33:3] = (count2 if (lane ==
  d0); else count1) (sr_count_t, only count1/count2); encoded_extend[39:1] = (zext_or_none if (extend == none); else extend)
  (sign_extend_or_none_compressed_encoding_m)

#### LOAD.i48

Unit `msg`, architecture 9 to 14. Match `0x006080C420000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LOAD.i48 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: memory_width[27:3]=i48(4); sr_count[33:3]=count2(2); lane[36:3]=h0(4); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LOAD(0); instruction_class[52:5]=S2(6)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### LOAD.i64

Unit `msg`, architecture 9 to 14. Match `0x006080F428000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LOAD.i64 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: memory_width[27:3]=i64(5); sr_count[33:3]=count2(2); lane[36:3]=d0(7); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LOAD(0); instruction_class[52:5]=S2(6)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### LOAD.i8

Unit `msg`, architecture 9 to 14. Match `0x0060800000000000` under mask `0x81FFC00038000000`.
- Syntax: `LOAD.i8 {.message_slot_index} {.flow} {.access} {.lane} {.extend} : sw(out), src0, #offset:int`
- Fixed: memory_width[27:3]=i8(0); staging_register_control_32[46:2]=write(2); opcode1[48:4]=LOAD(0); instruction_class[52:5]=S2(6)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; lane[36:3] lane_all_m, default b0; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; offset[8:16] int
- Computed: extend (virtual) = (none if (lane < h0); else encoded_extend) (sign_extend_or_none_m); sr_count[33:3] = (count2 if (lane ==
  d0); else count1) (sr_count_t, only count1/count2); encoded_extend[39:1] = (zext_or_none if (extend == none); else extend)
  (sign_extend_or_none_compressed_encoding_m)

#### LOAD.i96

Unit `msg`, architecture 9 to 14. Match `0x006080E630000000` under mask `0x81FFC0FE38000000`.
- Syntax: `LOAD.i96 {.message_slot_index} {.flow} {.access} : sw(out), src0, #offset:int`
- Fixed: memory_width[27:3]=i96(6); sr_count[33:3]=count3(3); lane[36:3]=w0(6); extend[39:1]=zext_or_none(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=LOAD(0); instruction_class[52:5]=S2(6)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_load_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### LOGB.f32

Unit `cvt`, architecture 9 to 10. Match `0x0098000000060000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `LOGB.f32 {.flow} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=LOGB_F32(6); opcode1[48:4]=FLOAT(8); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; widen0[28:2] widen_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### LOGB.v2f16

Unit `cvt`, architecture 9 to 10. Match `0x0098000000070000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `LOGB.v2f16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=LOGB_V2F16(7); opcode1[48:4]=FLOAT(8); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[28:2] swiz_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### LROT.i32 (alias of LROT_OR.i32)

Unit `sfu`, architecture 9 to 13. Match `0x00B4000301C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LROT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT.i32 (alias of LROT_OR.i32)

Unit `sfu`, architecture 14. Match `0x00B4000301C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LROT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT.i64 (alias of LROT_OR.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00301C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `LROT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LROT.i64 (alias of LROT_OR.i64)

Unit `sfu`, architecture 14. Match `0x01B7C00301C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `LROT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LROT.v2i16 (alias of LROT_OR.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B5000301C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LROT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### LROT.v2i16 (alias of LROT_OR.v2i16)

Unit `sfu`, architecture 14. Match `0x00B5000301C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LROT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### LROT.v4i8 (alias of LROT_OR.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B6000301C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LROT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### LROT.v4i8 (alias of LROT_OR.v4i8)

Unit `sfu`, architecture 14. Match `0x00B6000301C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LROT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### LROT_AND.i32

Unit `sfu`, architecture 9 to 13. Match `0x00B4000300000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LROT_AND.i32

Unit `sfu`, architecture 14. Match `0x00B4000300000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LROT_AND.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00300000000` under mask `0x81FFC00783000000`.
- Syntax: `LROT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lrot(3); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LROT_AND.i64

Unit `sfu`, architecture 14. Match `0x01B7C00300000000` under mask `0x81FFC00783000000`.
- Syntax: `LROT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lrot(3); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LROT_AND.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000300000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_AND.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000300000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_AND.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000300000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_AND.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000300000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_OR.i32

Unit `sfu`, architecture 9 to 13. Match `0x00B4000301000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LROT_OR.i32

Unit `sfu`, architecture 14. Match `0x00B4000301000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LROT_OR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00301000000` under mask `0x81FFC00783000000`.
- Syntax: `LROT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LROT_OR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00301000000` under mask `0x81FFC00783000000`.
- Syntax: `LROT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); double_width_instruction[46:2]=3; opcode1[48:4]=LOGIC_SHIFT_I64(7);
  instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LROT_OR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000301000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_OR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000301000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_OR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000301000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_OR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000301000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_XOR.i32

Unit `sfu`, architecture 9 to 13. Match `0x00B4000302000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LROT_XOR.i32

Unit `sfu`, architecture 14. Match `0x00B4000302000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LROT_XOR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00302000000` under mask `0x81FFC00783000000`.
- Syntax: `LROT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lrot(3); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LROT_XOR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00302000000` under mask `0x81FFC00783000000`.
- Syntax: `LROT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lrot(3); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LROT_XOR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000302000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_XOR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000302000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_XOR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000302000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lrot(3); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LROT_XOR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000302000000` under mask `0x81FF000783000000`.
- Syntax: `LROT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lrot(3); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT.i32 (alias of LSHIFT_OR.i32)

Unit `sfu`, architecture 9 to 10. Match `0x00B4000101C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT.i32 (alias of LSHIFT_OR.i32)

Unit `cvt`, architecture 11 to 13. Match `0x00B4000101C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT.i32 (alias of LSHIFT_OR.i32)

Unit `cvt`, architecture 14. Match `0x00B4000101C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT.i64 (alias of LSHIFT_OR.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00101C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `LSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LSHIFT.i64 (alias of LSHIFT_OR.i64)

Unit `sfu`, architecture 14. Match `0x01B7C00101C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `LSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LSHIFT.v2i16 (alias of LSHIFT_OR.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B5000101C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT.v2i16 (alias of LSHIFT_OR.v2i16)

Unit `sfu`, architecture 14. Match `0x00B5000101C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT.v4i8 (alias of LSHIFT_OR.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B6000101C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT.v4i8 (alias of LSHIFT_OR.v4i8)

Unit `sfu`, architecture 14. Match `0x00B6000101C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `LSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_AND.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000100000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_AND.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000100000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_AND.i32

Unit `cvt`, architecture 14. Match `0x00B4000100000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_AND.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00100000000` under mask `0x81FFC00783000000`.
- Syntax: `LSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LSHIFT_AND.i64

Unit `sfu`, architecture 14. Match `0x01B7C00100000000` under mask `0x81FFC00783000000`.
- Syntax: `LSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LSHIFT_AND.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000100000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_AND.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000100000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_AND.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000100000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_AND.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000100000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_OR.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000101000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_OR.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000101000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_OR.i32

Unit `cvt`, architecture 14. Match `0x00B4000101000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_OR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00101000000` under mask `0x81FFC00783000000`.
- Syntax: `LSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LSHIFT_OR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00101000000` under mask `0x81FFC00783000000`.
- Syntax: `LSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LSHIFT_OR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000101000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_OR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000101000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_OR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000101000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_OR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000101000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_XOR.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000102000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_XOR.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000102000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_XOR.i32

Unit `cvt`, architecture 14. Match `0x00B4000102000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### LSHIFT_XOR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00102000000` under mask `0x81FFC00783000000`.
- Syntax: `LSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LSHIFT_XOR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00102000000` under mask `0x81FFC00783000000`.
- Syntax: `LSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### LSHIFT_XOR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000102000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_XOR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000102000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_XOR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000102000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### LSHIFT_XOR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000102000000` under mask `0x81FF000783000000`.
- Syntax: `LSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### MKVEC.v2i16

Unit `cvt`, architecture 9 to 14. Match `0x00A1000000050000` under mask `0x81FF00FFEBFF0000`.
- Syntax: `MKVEC.v2i16 {.flow} : dest{.dest_width}, src0{.lane0}, src1{.lane1}`
- Fixed: opcode2[16:4]=MKVEC(5); datatype[48:4]=v2u16(1); instruction_class[52:5]=R2(10)
- Must be zero: [20:6], [27:1], [29:11], [63:1]
- Fields: src0[0:8] SourceEncoding; lane1[26:1] lane16_m, default h0; lane0[28:1] lane16_m, default h0; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### MKVEC.v2i8

Unit `cvt`, architecture 9 to 14. Match `0x00BD000000000000` under mask `0x81FF000FFF000000`.
- Syntax: `MKVEC.v2i8 {.flow} : dest{.dest_width}, src0{.lane0}, src1{.lane1}, src2{.lanes2}`
- Fixed: lanes2 (virtual)=b01(4); opcode1[48:4]=MKVEC_V2I8(13); instruction_class[52:5]=R3(11)
- Must be zero: [24:12], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lane1[36:2] lane8_m, default b0; lane0[38:2] lane8_m, default b0;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### MMUL.f16

Unit `fma`, architecture 14. Match `0x0104C00008000000` under mask `0x87FFC0FFCF000000`.
- Syntax: `MMUL.f16 {.flow} : dest{.dest_width}, src0{.sub0}, src1, src2`
- Fixed: sub1[26:2]=none(2); dest_width[46:2]=none(3); opcode1[48:4]=MMUL_F16(4); instruction_class[52:5]=M3(16); fau_page_index[57:2]=0
- Must be zero: [24:2], [30:10], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; sub0[28:2] submatrix_sel_m, only f0/f1; dest_register_index[40:6] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### MMUL.f32

Unit `fma`, architecture 11 to 14. Match `0x0102C00000000000` under mask `0x87FFC0FFFF000000`.
- Syntax: `MMUL.f32 {.flow} : dest{.dest_width}, src0, src1, src2`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=MMUL_F32(2); instruction_class[52:5]=M3(16); fau_page_index[57:2]=0
- Must be zero: [24:16], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; dest_register_index[40:6] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### MMUL.v2f16

Unit `fma`, architecture 11 to 14. Match `0x0103C00000000000` under mask `0x87FFC0FFC3000000`.
- Syntax: `MMUL.v2f16 {.flow} : dest{.dest_width}, src0{.sub0}, src1{.sub1}, src2`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=MMUL_V2F16(3); instruction_class[52:5]=M3(16); fau_page_index[57:2]=0
- Must be zero: [24:2], [30:10], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; sub1[26:2] submatrix_sel_m, only f0/f1; sub0[28:2] submatrix_sel_m, only
  f0/f1; dest_register_index[40:6] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### MMUL.v4s8

Unit `fma`, architecture 11 to 13. Match `0x0100C00000000000` under mask `0x87FFC0FFFF000000`.
- Syntax: `MMUL.v4s8 {.flow} : dest{.dest_width}, src0, src1, src2`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=MMUL_V4S8(0); instruction_class[52:5]=M3(16); fau_page_index[57:2]=0
- Must be zero: [24:16], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; dest_register_index[40:6] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### MMUL.v4s8

Unit `fma`, architecture 14. Match `0x0100C00000000000` under mask `0x87FFC0FFF3000000`.
- Syntax: `MMUL.v4s8 {.flow} : dest{.dest_width}, src0{.unsigned0}, src1{.unsigned1}, src2`
- Fixed: saturate[30:1]=none(0); dest_width[46:2]=none(3); opcode1[48:4]=MMUL_V4S8(0); instruction_class[52:5]=M3(16);
  fau_page_index[57:2]=0
- Must be zero: [24:2], [28:2], [31:9], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; unsigned0[26:1] v4u8_m; unsigned1[27:1] v4u8_m; dest_register_index[40:6]
  uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### MMUL.v4u8

Unit `fma`, architecture 11 to 13. Match `0x0101C00000000000` under mask `0x87FFC0FFFF000000`.
- Syntax: `MMUL.v4u8 {.flow} : dest{.dest_width}, src0, src1, src2`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=MMUL_V4U8(1); instruction_class[52:5]=M3(16); fau_page_index[57:2]=0
- Must be zero: [24:16], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; dest_register_index[40:6] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### MMUL.v4u8

Unit `fma`, architecture 14. Match `0x0101C00000000000` under mask `0x87FFC0FFBF000000`.
- Syntax: `MMUL.v4u8 {.flow} {.saturate} : dest{.dest_width}, src0, src1, src2`
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=MMUL_V4U8(1); instruction_class[52:5]=M3(16); fau_page_index[57:2]=0
- Must be zero: [24:6], [31:9], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; saturate[30:1] saturate_m, default none; dest_register_index[40:6] uint;
  flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### MOV.i32

Unit `cvt`, architecture 9 to 14. Match `0x0091000000000000` under mask `0x81FF00FFFFFFFF00`.
- Syntax: `MOV.i32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=MOV(0); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:19], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### MOV_IMM.i32 (alias of IADD_IMM.i32)

Unit `cvt`, architecture 9 to 14. Match `0x01100000000000C0` under mask `0x87FF0000000000FF`.
- Syntax: `MOV_IMM.i32 {.flow} : dest{.dest_width}, #imm1w:uint`
- Fixed: src0[0:8]=192; opcode1[48:4]=ADD_IMM_I32(0); instruction_class[52:5]=R1I(17); fau_page_index[57:2]=0
- Must be zero: [63:1]
- Fields: dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; flow[59:4] flow_control_m; imm1w[8:32] uint

#### MOV_IMM.v2i16 (alias of IADD_IMM.v2i16)

Unit `cvt`, architecture 9 to 14. Match `0x01110000000000C0` under mask `0x87FF0000000000FF`.
- Syntax: `MOV_IMM.v2i16 {.flow} : dest{.dest_width}, #imm1w:uint`
- Fixed: src0[0:8]=192; opcode1[48:4]=ADD_IMM_V2I16(1); instruction_class[52:5]=R1I(17); fau_page_index[57:2]=0
- Must be zero: [63:1]
- Fields: dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; flow[59:4] flow_control_m; imm1w[8:32] V2I16

#### MOV_IMM.v4i8 (alias of IADD_IMM.v4i8)

Unit `cvt`, architecture 9 to 10. Match `0x01120000000000C0` under mask `0x87FF0000000000FF`.
- Syntax: `MOV_IMM.v4i8 {.flow} : dest{.dest_width}, #imm1w:uint`
- Fixed: src0[0:8]=192; opcode1[48:4]=ADD_IMM_V4I8(2); instruction_class[52:5]=R1I(17); fau_page_index[57:2]=0
- Must be zero: [63:1]
- Fields: dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; flow[59:4] flow_control_m; imm1w[8:32] V4I8

#### MUX.i32

Unit `sfu`, architecture 9 to 14. Match `0x00B8000000000000` under mask `0x81FF00FCFF000000`.
- Syntax: `MUX.i32 {.flow} {.muxf} : dest{.dest_width}, src0, src1, src2`
- Fixed: opcode1[48:4]=MUX_I32(8); instruction_class[52:5]=R3(11)
- Must be zero: [24:8], [34:6], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; muxf[32:2] mux_cmpf_m, default int_zero; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### MUX.v2i16

Unit `sfu`, architecture 9 to 14. Match `0x00B9000000000000` under mask `0x81FF00FCC0000000`.
- Syntax: `MUX.v2i16 {.flow} {.muxf} : dest{.dest_width}, src0{.swz0}, src1{.swz1}, src2{.swz2}`
- Fixed: opcode1[48:4]=MUX_V2I16(9); instruction_class[52:5]=R3(11)
- Must be zero: [30:2], [34:6], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; swz2[24:2] swiz_m, default h01; swz1[26:2] swiz_m, default h01; swz0[28:2]
  swiz_m, default h01; muxf[32:2] mux_cmpf_m, default int_zero; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### MUX.v4i8

Unit `sfu`, architecture 9 to 14. Match `0x00BA000000000000` under mask `0x81FF00FCFF000000`.
- Syntax: `MUX.v4i8 {.flow} {.muxf} : dest{.dest_width}, src0, src1, src2`
- Fixed: opcode1[48:4]=MUX_V4I8(10); instruction_class[52:5]=R3(11)
- Must be zero: [24:8], [34:6], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; muxf[32:2] mux_cmpf_m, default int_zero, only neg/int_zero/bit;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### NOP

Unit `cvt`, architecture 9 to 14. Match `0x0000C00000000000` under mask `0x87FFFFFFFFFFFFFF`.
- Syntax: `NOP {.flow} : `
- Fixed: dest_width[46:2]=none(3); opcode1[48:4]=NOP(0); instruction_class[52:5]=N0(0); fau_page_index[57:2]=0
- Must be zero: [0:46], [63:1]
- Fields: flow[59:4] flow_control_m

#### NOT.i32 (alias of LSHIFT_XOR.i32)

Unit `sfu`, architecture 9 to 10. Match `0x00B4000912C0C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `NOT.i32 {.flow} : dest{.dest_width}, src0{.widen0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT.i32 (alias of LSHIFT_XOR.i32)

Unit `cvt`, architecture 11 to 13. Match `0x00B4000912C0C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `NOT.i32 {.flow} : dest{.dest_width}, src0{.widen0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT.i32 (alias of LSHIFT_XOR.i32)

Unit `cvt`, architecture 14. Match `0x00B4000912C0C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `NOT.i32 {.flow} : dest{.dest_width}, src0{.widen0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT.i64 (alias of LSHIFT_XOR.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00912C0C000` under mask `0x81FFC00FFFFFFF00`.
- Syntax: `NOT.i64 {.flow} : dest, src0{.widen0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); double_width_instruction[46:2]=3; opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint,
  encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT.i64 (alias of LSHIFT_XOR.i64)

Unit `sfu`, architecture 14. Match `0x01B7C00912C0C000` under mask `0x81FFC00FFFFFFF00`.
- Syntax: `NOT.i64 {.flow} : dest, src0{.widen0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); double_width_instruction[46:2]=3; opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint,
  encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT.v2i16 (alias of LSHIFT_XOR.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B5000902C0C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `NOT.v2i16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b02(0); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); opcode1[48:4]=SHIFT_BITWISE_V2I16(5); instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT.v2i16 (alias of LSHIFT_XOR.v2i16)

Unit `sfu`, architecture 14. Match `0x00B5000902C0C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `NOT.v2i16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b02(0); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT.v4i8 (alias of LSHIFT_XOR.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B6000902C0C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `NOT.v4i8 {.flow} : dest{.dest_width}, src0{.lanes0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0123(0); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); opcode1[48:4]=SHIFT_BITWISE_V4I8(6); instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT.v4i8 (alias of LSHIFT_XOR.v4i8)

Unit `sfu`, architecture 14. Match `0x00B6000902C0C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `NOT.v4i8 {.flow} : dest{.dest_width}, src0{.lanes0}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0123(0); not_result[30:1]=none(0); shift_operation[32:3]=lshift(1);
  not2[35:1]=not(1); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### NOT_OLD.i32

Unit `sfu`, architecture 9 to 13. Match `0x00910000000E0000` under mask `0x81FF00FFFFFFFF00`.
- Syntax: `NOT_OLD.i32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=NOT_OLD(14); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:19], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### NOT_OLD.i64

Unit `sfu`, architecture 9 to 13. Match `0x0191C000000E0000` under mask `0x81FFC0FFFFFFFF00`.
- Syntax: `NOT_OLD.i64 {.flow} : dest, src0`
- Fixed: opcode2[16:5]=NOT_OLD(14); double_width_instruction[46:2]=3; opcode1[48:4]=MOV(1); instruction_class[52:5]=D1(25)
- Must be zero: [21:19], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding64; dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### OR.i32 (alias of LSHIFT_OR.i32)

Unit `sfu`, architecture 9 to 10. Match `0x00B400011100C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### OR.i32 (alias of LSHIFT_OR.i32)

Unit `cvt`, architecture 11 to 13. Match `0x00B400011100C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### OR.i32 (alias of LSHIFT_OR.i32)

Unit `cvt`, architecture 14. Match `0x00B400011100C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### OR.i64 (alias of LSHIFT_OR.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C0011100C000` under mask `0x81FFC007BF00FF00`.
- Syntax: `OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### OR.i64 (alias of LSHIFT_OR.i64)

Unit `sfu`, architecture 14. Match `0x01B7C0011100C000` under mask `0x81FFC007BF00FF00`.
- Syntax: `OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### OR.v2i16 (alias of LSHIFT_OR.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B500010100C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b02(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### OR.v2i16 (alias of LSHIFT_OR.v2i16)

Unit `sfu`, architecture 14. Match `0x00B500010100C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b02(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### OR.v4i8 (alias of LSHIFT_OR.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B600010100C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b0123(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### OR.v4i8 (alias of LSHIFT_OR.v4i8)

Unit `sfu`, architecture 14. Match `0x00B600010100C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); lanes1[26:4]=b0123(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### OR_IMM.i32

Unit `cvt`, architecture 11 to 14. Match `0x0119000000000000` under mask `0x81FF000000000000`.
- Syntax: `OR_IMM.i32 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: opcode1[48:4]=OR_IMM_I32(9); instruction_class[52:5]=R1I(17)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; imm1w[8:32] uint

#### POPCOUNT.i32

Unit `sfu`, architecture 9 to 14. Match `0x00910000000C0000` under mask `0x81FF00FFFFFFFF00`.
- Syntax: `POPCOUNT.i32 {.flow} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=POPCOUNT(12); opcode1[48:4]=MOV(1); instruction_class[52:5]=R1(9)
- Must be zero: [21:19], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### RROT.i32 (alias of RROT_OR.i32)

Unit `sfu`, architecture 9 to 13. Match `0x00B4000201C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RROT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT.i32 (alias of RROT_OR.i32)

Unit `sfu`, architecture 14. Match `0x00B4000201C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RROT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT.i64 (alias of RROT_OR.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00201C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `RROT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RROT.i64 (alias of RROT_OR.i64)

Unit `sfu`, architecture 14. Match `0x01B7C00201C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `RROT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RROT.v2i16 (alias of RROT_OR.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B5000201C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RROT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### RROT.v2i16 (alias of RROT_OR.v2i16)

Unit `sfu`, architecture 14. Match `0x00B5000201C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RROT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### RROT.v4i8 (alias of RROT_OR.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B6000201C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RROT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### RROT.v4i8 (alias of RROT_OR.v4i8)

Unit `sfu`, architecture 14. Match `0x00B6000201C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RROT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### RROT_AND.i32

Unit `sfu`, architecture 9 to 13. Match `0x00B4000200000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RROT_AND.i32

Unit `sfu`, architecture 14. Match `0x00B4000200000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RROT_AND.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00200000000` under mask `0x81FFC00783000000`.
- Syntax: `RROT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rrot(2); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RROT_AND.i64

Unit `sfu`, architecture 14. Match `0x01B7C00200000000` under mask `0x81FFC00783000000`.
- Syntax: `RROT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rrot(2); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RROT_AND.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000200000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_AND.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000200000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_AND.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000200000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_AND.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000200000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_OR.i32

Unit `sfu`, architecture 9 to 13. Match `0x00B4000201000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RROT_OR.i32

Unit `sfu`, architecture 14. Match `0x00B4000201000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RROT_OR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00201000000` under mask `0x81FFC00783000000`.
- Syntax: `RROT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RROT_OR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00201000000` under mask `0x81FFC00783000000`.
- Syntax: `RROT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); double_width_instruction[46:2]=3; opcode1[48:4]=LOGIC_SHIFT_I64(7);
  instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RROT_OR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000201000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_OR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000201000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_OR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000201000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_OR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000201000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_XOR.i32

Unit `sfu`, architecture 9 to 13. Match `0x00B4000202000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RROT_XOR.i32

Unit `sfu`, architecture 14. Match `0x00B4000202000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RROT_XOR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00202000000` under mask `0x81FFC00783000000`.
- Syntax: `RROT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rrot(2); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RROT_XOR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00202000000` under mask `0x81FFC00783000000`.
- Syntax: `RROT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rrot(2); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RROT_XOR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000202000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_XOR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000202000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_XOR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000202000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rrot(2); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RROT_XOR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000202000000` under mask `0x81FF000783000000`.
- Syntax: `RROT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rrot(2); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT.i32 (alias of RSHIFT_OR.i32)

Unit `sfu`, architecture 9 to 10. Match `0x00B4000001C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT.i32 (alias of RSHIFT_OR.i32)

Unit `cvt`, architecture 11 to 13. Match `0x00B4000001C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT.i32 (alias of RSHIFT_OR.i32)

Unit `cvt`, architecture 14. Match `0x00B4000001C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RSHIFT.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none; widen0[36:4]
  widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT.i64 (alias of RSHIFT_OR.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00001C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `RSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RSHIFT.i64 (alias of RSHIFT_OR.i64)

Unit `sfu`, architecture 14. Match `0x01B7C00001C00000` under mask `0x81FFC00F83FF0000`.
- Syntax: `RSHIFT.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  double_width_instruction[46:2]=3; opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RSHIFT.v2i16 (alias of RSHIFT_OR.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B5000001C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT.v2i16 (alias of RSHIFT_OR.v2i16)

Unit `sfu`, architecture 14. Match `0x00B5000001C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RSHIFT.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V2I16(5); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1] not_m, default none; swz0[36:4]
  swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT.v4i8 (alias of RSHIFT_OR.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B6000001C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  opcode1[48:4]=SHIFT_BITWISE_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT.v4i8 (alias of RSHIFT_OR.v4i8)

Unit `sfu`, architecture 14. Match `0x00B6000001C00000` under mask `0x81FF000F83FF0000`.
- Syntax: `RSHIFT.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}`
- Fixed: src2[16:8]=192; bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); not2[35:1]=none(0);
  opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default none; lanes0[36:4]
  lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_AND.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000000000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_AND.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000000000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_AND.i32

Unit `cvt`, architecture 14. Match `0x00B4000000000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_AND.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_AND.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00000000000` under mask `0x81FFC00783000000`.
- Syntax: `RSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RSHIFT_AND.i64

Unit `sfu`, architecture 14. Match `0x01B7C00000000000` under mask `0x81FFC00783000000`.
- Syntax: `RSHIFT_AND.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RSHIFT_AND.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000000000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_AND.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000000000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_AND.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_AND.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000000000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_AND.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000000000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_AND.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=and(0); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_OR.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000001000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_OR.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000001000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_OR.i32

Unit `cvt`, architecture 14. Match `0x00B4000001000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_OR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_OR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00001000000` under mask `0x81FFC00783000000`.
- Syntax: `RSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RSHIFT_OR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00001000000` under mask `0x81FFC00783000000`.
- Syntax: `RSHIFT_OR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RSHIFT_OR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000001000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_OR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000001000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_OR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_OR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000001000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_OR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000001000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_OR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=or(1); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_V4I8(6); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_XOR.i32

Unit `sfu`, architecture 9 to 10. Match `0x00B4000002000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_XOR.i32

Unit `cvt`, architecture 11 to 13. Match `0x00B4000002000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_XOR.i32

Unit `cvt`, architecture 14. Match `0x00B4000002000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_I32(4); instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1] not_m,
  default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8]
  SourceEncoding

#### RSHIFT_XOR.i64

Unit `sfu`, architecture 9 to 13. Match `0x01B7C00002000000` under mask `0x81FFC00783000000`.
- Syntax: `RSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RSHIFT_XOR.i64

Unit `sfu`, architecture 14. Match `0x01B7C00002000000` under mask `0x81FFC00783000000`.
- Syntax: `RSHIFT_XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; lanes1[26:4] shift_bitwise_i32_lanes_m, default b0; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### RSHIFT_XOR.v2i16

Unit `sfu`, architecture 9 to 13. Match `0x00B5000002000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_XOR.v2i16

Unit `sfu`, architecture 14. Match `0x00B5000002000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] shift_bitwise_i16_lanes_m, default b02; not_result[30:1]
  not_m, default none; not2[35:1] not_m, default none; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_XOR.v4i8

Unit `sfu`, architecture 9 to 13. Match `0x00B6000002000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### RSHIFT_XOR.v4i8

Unit `sfu`, architecture 14. Match `0x00B6000002000000` under mask `0x81FF000783000000`.
- Syntax: `RSHIFT_XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src1{.lanes1}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); shift_operation[32:3]=rshift(0); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11)
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; lanes1[26:4] lanes_int_m, default b0123; not_result[30:1] not_m, default
  none; not2[35:1] not_m, default none; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### S16_TO_F32

Unit `cvt`, architecture 9 to 10. Match `0x0090000000050000` under mask `0x81FF00FFEFFFFF00`.
- Syntax: `S16_TO_F32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=S16_TO_F32(5); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:11], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### S16_TO_S32

Unit `cvt`, architecture 9 to 13. Match `0x0090000000040000` under mask `0x81FF00FFEFFFFF00`.
- Syntax: `S16_TO_S32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=S16_TO_S32(4); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:11], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### S16_TO_S32

Unit `cvt`, architecture 14. Match `0x0090000000040000` under mask `0x81FF00FFEFFFFF00`.
- Syntax: `S16_TO_S32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:4]=I16_TO_I32(4); signedness[20:1]=op_signed(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:11], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### S32_TO_F32

Unit `cvt`, architecture 9 to 10. Match `0x0090000000090000` under mask `0x81FF00F23FFFFF00`.
- Syntax: `S32_TO_F32 {.flow} {.round} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=S32_TO_F32(9); widen0[36:4]=none(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_extended_m, default none; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### S32_TO_F32

Unit `cvt`, architecture 11 to 13. Match `0x0090000000090000` under mask `0x81FF00023FFFFF00`.
- Syntax: `S32_TO_F32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=S32_TO_F32(9); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_extended_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### S32_TO_F32

Unit `cvt`, architecture 14. Match `0x0090000000090000` under mask `0x81FF00023FFFFF00`.
- Syntax: `S32_TO_F32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:4]=I32_TO_F32(9); signedness[20:1]=op_signed(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_extended_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### S8_TO_F32

Unit `cvt`, architecture 9 to 10. Match `0x0090000000010000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `S8_TO_F32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=S8_TO_F32(1); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:2] lane8_m, default b0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### S8_TO_S32

Unit `cvt`, architecture 9 to 13. Match `0x0090000000000000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `S8_TO_S32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=S8_TO_S32(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:2] lane8_m, default b0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### S8_TO_S32

Unit `cvt`, architecture 14. Match `0x0090000000000000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `S8_TO_S32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:4]=I8_TO_I32(0); signedness[20:1]=op_signed(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:2] lane8_m, default b0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### SEG_ADD.u64

Unit `cvt`, architecture 9 to 14. Match `0x01A3C00000060000` under mask `0x81FFC07FC3FF0000`.
- Syntax: `SEG_ADD.u64 {.flow} {.preserve_null} : dest, src0, src1{.widen1}`
- Fixed: opcode2[16:4]=SEG_ADD(6); neg[38:1]=none(0); double_width_instruction[46:2]=3; datatype[48:4]=u64(3);
  instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [30:8], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; preserve_null[39:1] segadd_preserve_null_m, default none;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### SEG_SUB.u64

Unit `cvt`, architecture 9 to 14. Match `0x01A3C04000060000` under mask `0x81FFC07FC3FF0000`.
- Syntax: `SEG_SUB.u64 {.flow} {.preserve_null} : dest, src0, src1{.widen1}`
- Fixed: opcode2[16:4]=SEG_ADD(6); neg[38:1]=neg(1); double_width_instruction[46:2]=3; datatype[48:4]=u64(3);
  instruction_class[52:5]=D2(26)
- Must be zero: [20:6], [30:8], [63:1]
- Fields: src0[0:8] SourceEncoding64; widen1[26:4] widen_int_m, default none; preserve_null[39:1] segadd_preserve_null_m, default none;
  dest_register_index[40:6] uint, encoded align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### SHADD.s64

Unit `cvt`, architecture 9 to 14. Match `0x01ABC00000070000` under mask `0x81FFC0FFC38F0000`.
- Syntax: `SHADD.s64 {.flow} : dest, src0, src1{.widen1}, #shift:uint`
- Fixed: opcode2[16:4]=SHADD(7); double_width_instruction[46:2]=3; datatype[48:4]=s64(11); instruction_class[52:5]=D2(26)
- Must be zero: [23:3], [30:10], [63:1]
- Fields: src0[0:8] SourceEncoding64; shift[20:3] uint; widen1[26:4] widen_int_m, default none; dest_register_index[40:6] uint, encoded
  align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### SHADD.u64

Unit `cvt`, architecture 9 to 14. Match `0x01A3C00000070000` under mask `0x81FFC0FFC38F0000`.
- Syntax: `SHADD.u64 {.flow} : dest, src0, src1{.widen1}, #shift:uint`
- Fixed: opcode2[16:4]=SHADD(7); double_width_instruction[46:2]=3; datatype[48:4]=u64(3); instruction_class[52:5]=D2(26)
- Must be zero: [23:3], [30:10], [63:1]
- Fields: src0[0:8] SourceEncoding64; shift[20:3] uint; widen1[26:4] widen_int_m, default none; dest_register_index[40:6] uint, encoded
  align(2); fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding64

#### STORE.i128

Unit `msg`, architecture 9 to 14. Match `0x0061400838000000` under mask `0x81FFC0FE38000000`.
- Syntax: `STORE.i128 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: memory_width[27:3]=i128(7); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=read(1); opcode1[48:4]=STORE(1);
  instruction_class[52:5]=S2(6)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### STORE.i16

Unit `msg`, architecture 9 to 14. Match `0x0061400208000000` under mask `0x81FFC0EE38000000`.
- Syntax: `STORE.i16 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:int`
- Fixed: memory_width[27:3]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1); opcode1[48:4]=STORE(1);
  instruction_class[52:5]=S2(6)
- Must be zero: [37:3], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; lane[36:1] lane16_m, default h0; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; offset[8:16] int

#### STORE.i24

Unit `msg`, architecture 9 to 14. Match `0x0061400210000000` under mask `0x81FFC0FE38000000`.
- Syntax: `STORE.i24 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: memory_width[27:3]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1); opcode1[48:4]=STORE(1);
  instruction_class[52:5]=S2(6)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### STORE.i32

Unit `msg`, architecture 9 to 14. Match `0x0061400218000000` under mask `0x81FFC0FE38000000`.
- Syntax: `STORE.i32 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: memory_width[27:3]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1); opcode1[48:4]=STORE(1);
  instruction_class[52:5]=S2(6)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### STORE.i48

Unit `msg`, architecture 9 to 14. Match `0x0061400420000000` under mask `0x81FFC0FE38000000`.
- Syntax: `STORE.i48 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: memory_width[27:3]=i48(4); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1); opcode1[48:4]=STORE(1);
  instruction_class[52:5]=S2(6)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### STORE.i64

Unit `msg`, architecture 9 to 14. Match `0x0061400428000000` under mask `0x81FFC0FE38000000`.
- Syntax: `STORE.i64 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: memory_width[27:3]=i64(5); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1); opcode1[48:4]=STORE(1);
  instruction_class[52:5]=S2(6)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### STORE.i8

Unit `msg`, architecture 9 to 14. Match `0x0061400200000000` under mask `0x81FFC0CE38000000`.
- Syntax: `STORE.i8 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:int`
- Fixed: memory_width[27:3]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1); opcode1[48:4]=STORE(1);
  instruction_class[52:5]=S2(6)
- Must be zero: [38:2], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; lane[36:2] lane8_m, default b0; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; offset[8:16] int

#### STORE.i96

Unit `msg`, architecture 9 to 14. Match `0x0061400630000000` under mask `0x81FFC0FE38000000`.
- Syntax: `STORE.i96 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: memory_width[27:3]=i96(6); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=read(1); opcode1[48:4]=STORE(1);
  instruction_class[52:5]=S2(6)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:16] int

#### ST_CHECKED.i128

Unit `msg`, architecture 12 to 13. Match `0x0173400838000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i128 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width[27:3]=i128(7); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED(3);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding
