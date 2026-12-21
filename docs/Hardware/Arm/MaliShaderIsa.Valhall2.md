# Arm Mali Valhall and fifth generation (v9 to v14) instruction encodings, part 2 of 2 (ST_CHECKED.i128 to ZS_EMIT)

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

#### ST_CHECKED.i128

Unit `msg`, architecture 14. Match `0x0173400818000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i128 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width_large[27:2]=i128(3); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [29:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i16

Unit `msg`, architecture 12 to 13. Match `0x0173400208000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i16 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, src1, src2`
- Fixed: lane (virtual)=h0(0); memory_width[27:3]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i16

Unit `msg`, architecture 14. Match `0x0173400208000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i16 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, src1, src2`
- Fixed: lane (virtual)=h0(0); memory_width_small[27:2]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [29:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i24

Unit `msg`, architecture 12 to 13. Match `0x0173400210000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i24 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width[27:3]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED(3);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i24

Unit `msg`, architecture 14. Match `0x0173400210000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i24 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width_small[27:2]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [29:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i32

Unit `msg`, architecture 12 to 13. Match `0x0173400218000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i32 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width[27:3]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED(3);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i32

Unit `msg`, architecture 14. Match `0x0173400218000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i32 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width_small[27:2]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [29:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i48

Unit `msg`, architecture 12 to 13. Match `0x0173400420000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i48 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width[27:3]=i48(4); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED(3);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i48

Unit `msg`, architecture 14. Match `0x0173400400000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i48 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width_large[27:2]=i48(0); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [29:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i64

Unit `msg`, architecture 12 to 13. Match `0x0173400428000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i64 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width[27:3]=i64(5); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED(3);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i64

Unit `msg`, architecture 14. Match `0x0173400408000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i64 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width_large[27:2]=i64(1); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [29:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i8

Unit `msg`, architecture 12 to 13. Match `0x0173400200000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i8 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, src1, src2`
- Fixed: lane (virtual)=b0(0); memory_width[27:3]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i8

Unit `msg`, architecture 14. Match `0x0173400200000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i8 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, src1, src2`
- Fixed: lane (virtual)=b0(0); memory_width_small[27:2]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [29:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i96

Unit `msg`, architecture 12 to 13. Match `0x0173400630000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i96 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width[27:3]=i96(6); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED(3);
  instruction_class[52:5]=S4(23)
- Must be zero: [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED.i96

Unit `msg`, architecture 14. Match `0x0173400610000000` under mask `0x81FFC0FE38000000`.
- Syntax: `ST_CHECKED.i96 {.message_slot_index} {.flow} {.access} : sr(in), src0, src1, src2`
- Fixed: memory_width_large[27:2]=i96(2); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED(3); instruction_class[52:5]=S4(23)
- Must be zero: [29:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  src1[8:8] SourceEncoding

#### ST_CHECKED_IMM.i128

Unit `msg`, architecture 12 to 13. Match `0x0073400838000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i128 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i128(7); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED_IMM(3);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i128

Unit `msg`, architecture 14. Match `0x0073400818000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i128 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width_large[27:2]=i128(3); sr_count[33:3]=count4(4); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [29:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i16

Unit `msg`, architecture 12 to 13. Match `0x0073400208000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i16 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:uint, src2`
- Fixed: lane (virtual)=h0(0); memory_width[27:3]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i16

Unit `msg`, architecture 14. Match `0x0073400208000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i16 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:uint, src2`
- Fixed: lane (virtual)=h0(0); memory_width_small[27:2]=i16(1); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [29:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i24

Unit `msg`, architecture 12 to 13. Match `0x0073400210000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i24 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED_IMM(3);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i24

Unit `msg`, architecture 14. Match `0x0073400210000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i24 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width_small[27:2]=i24(2); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [29:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i32

Unit `msg`, architecture 12 to 13. Match `0x0073400218000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i32 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED_IMM(3);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i32

Unit `msg`, architecture 14. Match `0x0073400218000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i32 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width_small[27:2]=i32(3); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [29:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i48

Unit `msg`, architecture 12 to 13. Match `0x0073400420000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i48 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i48(4); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED_IMM(3);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i48

Unit `msg`, architecture 14. Match `0x0073400400000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i48 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width_large[27:2]=i48(0); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [29:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i64

Unit `msg`, architecture 12 to 13. Match `0x0073400428000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i64 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i64(5); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED_IMM(3);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i64

Unit `msg`, architecture 14. Match `0x0073400408000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i64 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width_large[27:2]=i64(1); sr_count[33:3]=count2(2); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [29:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i8

Unit `msg`, architecture 12 to 13. Match `0x0073400200000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i8 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:uint, src2`
- Fixed: lane (virtual)=b0(0); memory_width[27:3]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i8

Unit `msg`, architecture 14. Match `0x0073400200000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i8 {.message_slot_index} {.flow} {.access} {.lane} : sr(in), src0, #offset:uint, src2`
- Fixed: lane (virtual)=b0(0); memory_width_small[27:2]=i8(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [29:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i96

Unit `msg`, architecture 12 to 13. Match `0x0073400630000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i96 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width[27:3]=i96(6); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CHECKED_IMM(3);
  instruction_class[52:5]=S3(7)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CHECKED_IMM.i96

Unit `msg`, architecture 14. Match `0x0073400610000000` under mask `0x81FFC00E38000000`.
- Syntax: `ST_CHECKED_IMM.i96 {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:uint, src2`
- Fixed: memory_width_large[27:2]=i96(2); sr_count[33:3]=count3(3); staging_register_control_32[46:2]=read(1);
  opcode1[48:4]=ST_CHECKED_IMM(3); instruction_class[52:5]=S3(7)
- Must be zero: [29:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; access[24:3] access_store_m, default none; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: offset (virtual) = offset_lo | (offset_hi << 8) (uint); offset_hi[36:4] = offset >> 8; offset_lo[8:8] = offset & 255

#### ST_CVT

Unit `msg`, architecture 9 to 14. Match `0x0071400000000000` under mask `0x81FFC01008000000`.
- Syntax: `ST_CVT {.message_slot_index} {.flow} {.access} {.vecsize} {.register_format} : sr(in), src0, #offset:uint, src2`
- Fixed: staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_CVT(1); instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [36:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; access[37:3] access_store_m,
  default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; offset[8:8] uint
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### ST_MULTI

Unit `msg`, architecture 14. Match `0x0063400000000000` under mask `0x81FFC08038000000`.
- Syntax: `ST_MULTI {.sr_count} {.message_slot_index} {.flow} {.access} : sr(in), src0, #offset:int`
- Fixed: staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_MULTI(3); instruction_class[52:5]=S2(6)
- Must be zero: [27:3], [39:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; access[24:3] access_store_m, default none; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; sr_count[33:6] ls_multi_sr_count_m; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; offset[8:16] int

#### ST_TILE

Unit `msg`, architecture 9 to 14. Match `0x0079400000000000` under mask `0x81FFC0F008000000`.
- Syntax: `ST_TILE {.message_slot_index} {.flow} {.vecsize} {.register_format} : sr(in), src0, src1, src2`
- Fixed: staging_register_control_32[46:2]=read(1); opcode1[48:4]=ST_TILE(9); instruction_class[52:5]=S3(7)
- Must be zero: [27:1], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; register_format[24:3] register_file_format_general_m; vecsize[28:2]
  vecsize_varying_m, default none; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
- Computed: sr_count[33:3] = (vecsize >> (register_format & 1)) + 1 (sr_count_t, only count1/count2/count3/count4)

#### SWZ.v2i16 (alias of IADD.v2u16)

Unit `cvt`, architecture 9 to 14. Match `0x00A100000800C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `SWZ.v2i16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:4]=ADD(0); swz1[26:4]=h01(2); saturate[30:1]=none(0); datatype[48:4]=v2u16(1); instruction_class[52:5]=R2(10);
  src1[8:8]=192
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### SWZ.v4i8 (alias of IADD.v4u8)

Unit `cvt`, architecture 9 to 10. Match `0x00A200000000C000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `SWZ.v4i8 {.flow} : dest{.dest_width}, src0{.lanes0}`
- Fixed: opcode2[16:4]=ADD(0); lanes1[26:4]=b0123(0); saturate[30:1]=none(0); datatype[48:4]=v4u8(2); instruction_class[52:5]=R2(10);
  src1[8:8]=192
- Must be zero: [20:6], [31:5], [63:1]
- Fields: src0[0:8] SourceEncoding; lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### TEX_DUAL

Unit `msg`, architecture 9. Match `0x012F000000000000` under mask `0x81FF000000000300`.
- Syntax: `TEX_DUAL {.message_slot_index} {.flow} {.skip} {.dimensionality} {.primary_width} {.primary_write_mask} {.secondary_width}
  {.secondary_write_mask} {.array_enable} {.texel_offset} {.compare_enable} {.lod_mode} : sw(out), sr(in), src0`
- Fixed: opcode1[48:4]=TEX_DUAL(15); instruction_class[52:5]=S2RW(18); wide_indices[8:1]=none(0)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_dual_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m,
  default none; compare_enable[12:1] tex_compare_enable_m, default none; lod_mode[13:3] tex_dual_lod_mode_m;
  staging_register_write_index[16:6] uint; primary_write_mask[22:4] tex_dual_primary_write_mask_m, default primary_rgba;
  dimensionality[28:2] tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m,
  default none; staging_register_index[40:6] uint; primary_width[46:1] tex_dual_primary_width_m; secondary_width[47:1]
  tex_dual_secondary_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: secondary_write_mask (virtual) = ones((sr_write_count - ((popcount(primary_write_mask) - 1) >> (primary_width ^ 1))) <<
  (secondary_width ^ 1)) (tex_dual_secondary_write_mask_m, default secondary_rgba); sr_count[33:3] = (2 if (dimensionality == tex2d); else
  dimensionality ^ 1) + array_enable + texel_offset + compare_enable + (2 if (lod_mode == grdesc); 1 if lod_mode in {explicit,
  computed_bias}; else 0) (sr_count_tex_t, only count1/count2/count3/count4/count5/count6/count7); sr_write_count[36:3] =
  ((popcount(primary_write_mask) - 1) >> (primary_width ^ 1)) + ((popcount(secondary_write_mask) - 1) >> (secondary_width ^ 1)) + 1
  (sr_write_count_t, only write2/write3/write4/write5/write6/write7/write8)

#### TEX_DUAL

Unit `msg`, architecture 10. Match `0x012F000000000000` under mask `0x81FF000000000300`.
- Syntax: `TEX_DUAL {.message_slot_index} {.flow} {.skip} {.dimensionality} {.primary_width} {.primary_write_mask} {.secondary_width}
  {.secondary_write_mask} {.array_enable} {.texel_offset} {.compare_enable} {.lod_mode} : sw(out), sr(in), src0`
- Fixed: opcode1[48:4]=TEX_DUAL(15); instruction_class[52:5]=S2RW(18); wide_indices[8:1]=none(0)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_dual_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m,
  default none; compare_enable[12:1] tex_compare_enable_m, default none; lod_mode[13:3] tex_dual_lod_mode_m;
  staging_register_write_index[16:6] uint; primary_write_mask[22:4] tex_dual_primary_write_mask_m, default primary_rgba;
  dimensionality[28:2] tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m,
  default none; staging_register_index[40:6] uint; primary_width[46:1] tex_dual_primary_width_m; secondary_width[47:1]
  tex_dual_secondary_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: secondary_write_mask (virtual) = ones((sr_write_count - ((popcount(primary_write_mask) - 1) >> (primary_width ^ 1))) <<
  (secondary_width ^ 1)) (tex_dual_secondary_write_mask_m, default secondary_rgba); sr_count[33:3] = (2 if (dimensionality == tex2d); else
  dimensionality ^ 1) + array_enable + texel_offset + compare_enable + (2 if (lod_mode == grdesc); 1 if lod_mode in {explicit,
  computed_bias, computed_bias_force_delta}; else 0) (sr_count_tex_t, only count1/count2/count3/count4/count5/count6/count7);
  sr_write_count[36:3] = ((popcount(primary_write_mask) - 1) >> (primary_width ^ 1)) + ((popcount(secondary_write_mask) - 1) >>
  (secondary_width ^ 1)) + 1 (sr_write_count_t, only write2/write3/write4/write5/write6/write7/write8)

#### TEX_DUAL

Unit `msg`, architecture 11 to 14. Match `0x012F000000000000` under mask `0x81FF000000000100`.
- Syntax: `TEX_DUAL {.message_slot_index} {.flow} {.skip} {.dimensionality} {.projection_enable} {.primary_width} {.primary_write_mask}
  {.secondary_width} {.secondary_write_mask} {.array_enable} {.texel_offset} {.compare_enable} {.lod_mode} : sw(out), sr(in), src0`
- Fixed: opcode1[48:4]=TEX_DUAL(15); instruction_class[52:5]=S2RW(18); wide_indices[8:1]=none(0)
- Must be zero: [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_dual_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m,
  default none; compare_enable[12:1] tex_compare_enable_m, default none; lod_mode[13:3] tex_dual_lod_mode_m;
  staging_register_write_index[16:6] uint; primary_write_mask[22:4] tex_dual_primary_write_mask_m, default primary_rgba;
  dimensionality[28:2] tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m,
  default none; staging_register_index[40:6] uint; primary_width[46:1] tex_dual_primary_width_m; secondary_width[47:1]
  tex_dual_secondary_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; projection_enable[9:1] tex_projection_enable_m,
  default none
- Computed: secondary_write_mask (virtual) = ones((sr_write_count - ((popcount(primary_write_mask) - 1) >> (primary_width ^ 1))) <<
  (secondary_width ^ 1)) (tex_dual_secondary_write_mask_m, default secondary_rgba); sr_count[33:3] = ((2 if (dimensionality == tex2d);
  else dimensionality ^ 1) + projection_enable + array_enable + texel_offset + compare_enable + (2 if (lod_mode == grdesc); 1 if lod_mode
  in {explicit, computed_bias, computed_bias_force_delta}; else 0)) & 7 (sr_count_tex_t); sr_write_count[36:3] =
  ((popcount(primary_write_mask) - 1) >> (primary_width ^ 1)) + ((popcount(secondary_write_mask) - 1) >> (secondary_width ^ 1)) + 1
  (sr_write_count_t, only write2/write3/write4/write5/write6/write7/write8)

#### TEX_FETCH

Unit `msg`, architecture 9 to 10. Match `0x0125000000000000` under mask `0x81FF80000000F200`.
- Syntax: `TEX_FETCH {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.array_enable} {.texel_offset} : sw(out), sr(in), src0`
- Fixed: secondary_width[47:1]=0; opcode1[48:4]=TEX_FETCH(5); instruction_class[52:5]=S2RW(18)
- Must be zero: [12:4], [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_si_m,
  default none; staging_register_write_index[16:6] uint; write_mask[22:4] tex_write_mask_m, default rgba; dimensionality[28:2]
  tex_dimensionality_m, only tex1d/tex2d/tex3d; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1]
  tex_skip_m, default none; staging_register_index[40:6] uint; register_width[46:1] tex_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: sr_count[33:3] = (2 if (dimensionality == tex2d); else dimensionality ^ 1) + array_enable + texel_offset (sr_count_tex_t, only
  count1/count2/count3/count4); sr_write_count[36:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only
  write1/write2/write3/write4)

#### TEX_FETCH

Unit `msg`, architecture 11 to 14. Match `0x0125000000000000` under mask `0x81FF80000000F200`.
- Syntax: `TEX_FETCH {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.array_enable} {.texel_offset} : sw(out), sr(in), src0`
- Fixed: opcode1[48:4]=TEX_FETCH(5); instruction_class[52:5]=S2RW(18)
- Must be zero: [12:4], [47:1], [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_si_m,
  default none; staging_register_write_index[16:6] uint; write_mask[22:4] tex_write_mask_m, default rgba; dimensionality[28:2]
  tex_dimensionality_m, only tex1d/tex2d/tex3d; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1]
  tex_skip_m, default none; staging_register_index[40:6] uint; register_width[46:1] tex_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: sr_count[33:3] = (2 if (dimensionality == tex2d); else dimensionality ^ 1) + array_enable + texel_offset (sr_count_tex_t, only
  count1/count2/count3/count4); sr_write_count[36:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only
  write1/write2/write3/write4)

#### TEX_GATHER

Unit `msg`, architecture 9 to 10. Match `0x0129000000000000` under mask `0x81FF800000000200`.
- Syntax: `TEX_GATHER {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.array_enable} {.texel_offset} {.compare_enable} {.coordinate_mode} {.gather_component} : sw(out), sr(in), src0`
- Fixed: secondary_width[47:1]=0; opcode1[48:4]=TEX_GATHER(9); instruction_class[52:5]=S2RW(18)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default
  none; compare_enable[12:1] tex_compare_enable_m, default none; coordinate_mode[13:1] tex_coordinate_mode_m, default float_coordinates;
  gather_component[14:2] tex_gather_component_m; staging_register_write_index[16:6] uint; write_mask[22:4] tex_write_mask_m, default rgba;
  dimensionality[28:2] tex_dimensionality_m, only tex2d/cube; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint; register_width[46:1] tex_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: sr_count[33:3] = 2 + array_enable + compare_enable + texel_offset (sr_count_tex_t, only count2/count3/count4/count5);
  sr_write_count[36:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### TEX_GATHER

Unit `msg`, architecture 11 to 14. Match `0x0129000000000000` under mask `0x81FF800000000000`.
- Syntax: `TEX_GATHER {.message_slot_index} {.flow} {.skip} {.dimensionality} {.projection_enable} {.register_width} {.write_mask}
  {.wide_indices} {.array_enable} {.texel_offset} {.compare_enable} {.coordinate_mode} {.gather_component} : sw(out), sr(in), src0`
- Fixed: opcode1[48:4]=TEX_GATHER(9); instruction_class[52:5]=S2RW(18)
- Must be zero: [47:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default
  none; compare_enable[12:1] tex_compare_enable_m, default none; coordinate_mode[13:1] tex_coordinate_mode_m, default float_coordinates;
  gather_component[14:2] tex_gather_component_m; staging_register_write_index[16:6] uint; write_mask[22:4] tex_write_mask_m, default rgba;
  dimensionality[28:2] tex_dimensionality_m, only tex2d/cube; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2;
  skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint; register_width[46:1] tex_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1] tex_projection_enable_m,
  default none
- Computed: sr_count[33:3] = 2 + projection_enable + array_enable + compare_enable + texel_offset (sr_count_tex_t, only
  count2/count3/count4/count5/count6); sr_write_count[36:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only
  write1/write2/write3/write4)

#### TEX_GRADIENT

Unit `msg`, architecture 9. Match `0x012A000000000000` under mask `0x81FF800000001E00`.
- Syntax: `TEX_GRADIENT {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.coordinate_or_derivative} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), sr(in), src0`
- Fixed: secondary_width[47:1]=0; opcode1[48:4]=TEX_GRADIENT(10); instruction_class[52:5]=S2RW(18)
- Must be zero: [63:1], [9:4]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m;
  staging_register_write_index[16:6] uint; write_mask[22:4] tex_gradient_write_mask_m, default rgba; dimensionality[28:2]
  tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default
  none; staging_register_index[40:6] uint; register_width[46:1] tex_gradient_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: coordinate_or_derivative (virtual) = derivative_enable << 1 (tex_coordinate_or_derivative_m); derivative_enable[15:1] =
  coordinate_or_derivative >> 1 (tex_derivative_enable_m); sr_count[33:3] = (2 if (dimensionality == tex2d); else dimensionality ^ 1) <<
  (coordinate_or_derivative >> 1) (sr_count_tex_t, only count1/count2/count3/count4/count6); sr_write_count[36:3] = (popcount(write_mask)
  - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### TEX_GRADIENT

Unit `msg`, architecture 10. Match `0x012A000000000000` under mask `0x81FF800000000E00`.
- Syntax: `TEX_GRADIENT {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.coordinate_or_derivative} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), sr(in), src0`
- Fixed: secondary_width[47:1]=0; opcode1[48:4]=TEX_GRADIENT(10); instruction_class[52:5]=S2RW(18)
- Must be zero: [63:1], [9:3]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m;
  staging_register_write_index[16:6] uint; write_mask[22:4] tex_gradient_write_mask_m, default rgba; dimensionality[28:2]
  tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default
  none; staging_register_index[40:6] uint; register_width[46:1] tex_gradient_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: coordinate_or_derivative (virtual) = force_delta_enable | (derivative_enable << 1) (tex_coordinate_or_derivative_m);
  force_delta_enable[12:1] = coordinate_or_derivative & 1 (tex_force_delta_enable_m); derivative_enable[15:1] = coordinate_or_derivative
  >> 1 (tex_derivative_enable_m); sr_count[33:3] = (2 if (dimensionality == tex2d); else dimensionality ^ 1) << (coordinate_or_derivative
  >> 1) (sr_count_tex_t, only count1/count2/count3/count4/count6); sr_write_count[36:3] = (popcount(write_mask) - 1) >> (register_width ^
  1) (sr_write_count_t, only write1/write2/write3/write4)

#### TEX_GRADIENT

Unit `msg`, architecture 11 to 14. Match `0x012A000000000000` under mask `0x81FF800000000C00`.
- Syntax: `TEX_GRADIENT {.message_slot_index} {.flow} {.skip} {.dimensionality} {.projection_enable} {.register_width} {.write_mask}
  {.wide_indices} {.coordinate_or_derivative} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), sr(in), src0`
- Fixed: opcode1[48:4]=TEX_GRADIENT(10); instruction_class[52:5]=S2RW(18)
- Must be zero: [10:2], [47:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m;
  staging_register_write_index[16:6] uint; write_mask[22:4] tex_gradient_write_mask_m, default rgba; dimensionality[28:2]
  tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default
  none; staging_register_index[40:6] uint; register_width[46:1] tex_gradient_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1] tex_projection_enable_m, default none
- Computed: coordinate_or_derivative (virtual) = force_delta_enable | (derivative_enable << 1) (tex_coordinate_or_derivative_m);
  force_delta_enable[12:1] = coordinate_or_derivative & 1 (tex_force_delta_enable_m); derivative_enable[15:1] = coordinate_or_derivative
  >> 1 (tex_derivative_enable_m); sr_count[33:3] = ((2 if (dimensionality == tex2d); else dimensionality ^ 1) << (coordinate_or_derivative
  >> 1)) + projection_enable (sr_count_tex_t, only count1/count2/count3/count4/count6); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### TEX_SINGLE

Unit `msg`, architecture 9. Match `0x0128000000000000` under mask `0x81FF800000000200`.
- Syntax: `TEX_SINGLE {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.array_enable} {.texel_offset} {.compare_enable} {.lod_mode} : sw(out), sr(in), src0`
- Fixed: secondary_width[47:1]=0; opcode1[48:4]=TEX_SINGLE(8); instruction_class[52:5]=S2RW(18)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default
  none; compare_enable[12:1] tex_compare_enable_m, default none; lod_mode[13:3] tex_lod_mode_m; staging_register_write_index[16:6] uint;
  write_mask[22:4] tex_write_mask_m, default rgba; dimensionality[28:2] tex_dimensionality_m; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint;
  register_width[46:1] tex_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none
- Computed: sr_count[33:3] = (2 if (dimensionality == tex2d); else dimensionality ^ 1) + array_enable + texel_offset + compare_enable + (2
  if (lod_mode == grdesc); 1 if lod_mode in {explicit, computed_bias}; else 0) (sr_count_tex_t, only
  count1/count2/count3/count4/count5/count6/count7); sr_write_count[36:3] = (popcount(write_mask) - 1) >> (register_width ^ 1)
  (sr_write_count_t, only write1/write2/write3/write4)

#### TEX_SINGLE

Unit `msg`, architecture 10. Match `0x0128000000000000` under mask `0x81FF800000000200`.
- Syntax: `TEX_SINGLE {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.array_enable} {.texel_offset} {.compare_enable} {.lod_mode} : sw(out), sr(in), src0`
- Fixed: secondary_width[47:1]=0; opcode1[48:4]=TEX_SINGLE(8); instruction_class[52:5]=S2RW(18)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default
  none; compare_enable[12:1] tex_compare_enable_m, default none; lod_mode[13:3] tex_lod_mode_m; staging_register_write_index[16:6] uint;
  write_mask[22:4] tex_write_mask_m, default rgba; dimensionality[28:2] tex_dimensionality_m; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint;
  register_width[46:1] tex_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none
- Computed: sr_count[33:3] = (2 if (dimensionality == tex2d); else dimensionality ^ 1) + array_enable + texel_offset + compare_enable + (2
  if (lod_mode == grdesc); 1 if lod_mode in {explicit, computed_bias, computed_bias_force_delta}; else 0) (sr_count_tex_t, only
  count1/count2/count3/count4/count5/count6/count7); sr_write_count[36:3] = (popcount(write_mask) - 1) >> (register_width ^ 1)
  (sr_write_count_t, only write1/write2/write3/write4)

#### TEX_SINGLE

Unit `msg`, architecture 11 to 14. Match `0x0128000000000000` under mask `0x81FF800000000000`.
- Syntax: `TEX_SINGLE {.message_slot_index} {.flow} {.skip} {.dimensionality} {.projection_enable} {.register_width} {.write_mask}
  {.wide_indices} {.array_enable} {.texel_offset} {.compare_enable} {.lod_mode} : sw(out), sr(in), src0`
- Fixed: opcode1[48:4]=TEX_SINGLE(8); instruction_class[52:5]=S2RW(18)
- Must be zero: [47:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default
  none; compare_enable[12:1] tex_compare_enable_m, default none; lod_mode[13:3] tex_lod_mode_m; staging_register_write_index[16:6] uint;
  write_mask[22:4] tex_write_mask_m, default rgba; dimensionality[28:2] tex_dimensionality_m; message_slot_index[30:3]
  message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint;
  register_width[46:1] tex_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none; projection_enable[9:1] tex_projection_enable_m, default none
- Computed: sr_count[33:3] = ((2 if (dimensionality == tex2d); else dimensionality ^ 1) + projection_enable + array_enable + texel_offset
  + compare_enable + (2 if (lod_mode == grdesc); 1 if lod_mode in {explicit, computed_bias, computed_bias_force_delta}; else 0)) & 7
  (sr_count_tex_t); sr_write_count[36:3] = (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only
  write1/write2/write3/write4)

#### TEX_WEIGHTS

Unit `msg`, architecture 9. Match `0x0126000010000000` under mask `0x81FF80003000D200`.
- Syntax: `TEX_WEIGHTS {.message_slot_index} {.flow} {.skip} {.dimensionality} {.register_width} {.write_mask} {.wide_indices}
  {.array_enable} {.texel_offset} {.coordinate_mode} {.footprint} : sw(out), sr(in), src0`
- Fixed: footprint[14:2]=footprint_2x2(0); dimensionality[28:2]=tex2d(1); secondary_width[47:1]=0; opcode1[48:4]=TEX_WEIGHTS(6);
  instruction_class[52:5]=S2RW(18)
- Must be zero: [12:1], [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] tex_array_enable_m, default none; texel_offset[11:1] tex_texel_offset_m, default
  none; coordinate_mode[13:1] tex_coordinate_mode_m, default float_coordinates; staging_register_write_index[16:6] uint; write_mask[22:4]
  tex_write_mask_m, default rgba; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default
  none; staging_register_index[40:6] uint; register_width[46:1] tex_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m;
  wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: sr_count[33:3] = 4 + array_enable + texel_offset (sr_count_tex_t, only count4/count5/count6); sr_write_count[36:3] =
  (popcount(write_mask) - 1) >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### U16_TO_F32

Unit `cvt`, architecture 9 to 10. Match `0x0090000000150000` under mask `0x81FF00FFEFFFFF00`.
- Syntax: `U16_TO_F32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=U16_TO_F32(21); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:11], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### U16_TO_U32

Unit `cvt`, architecture 9 to 13. Match `0x0090000000140000` under mask `0x81FF00FFEFFFFF00`.
- Syntax: `U16_TO_U32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=U16_TO_U32(20); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:11], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### U16_TO_U32

Unit `cvt`, architecture 14. Match `0x0090000000140000` under mask `0x81FF00FFEFFFFF00`.
- Syntax: `U16_TO_U32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:4]=I16_TO_I32(4); signedness[20:1]=op_unsigned(1); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [29:11], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:1] lane16_m, default h0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### U32_TO_F32

Unit `cvt`, architecture 9 to 10. Match `0x0090000000190000` under mask `0x81FF00F23FFFFF00`.
- Syntax: `U32_TO_F32 {.flow} {.round} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=U32_TO_F32(25); widen0[36:4]=none(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_extended_m, default none; dest_register_index[40:6] uint; dest_width[46:2]
  dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### U32_TO_F32

Unit `cvt`, architecture 11 to 13. Match `0x0090000000190000` under mask `0x81FF00023FFFFF00`.
- Syntax: `U32_TO_F32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:5]=U32_TO_F32(25); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_extended_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### U32_TO_F32

Unit `cvt`, architecture 14. Match `0x0090000000190000` under mask `0x81FF00023FFFFF00`.
- Syntax: `U32_TO_F32 {.flow} {.round} : dest{.dest_width}, src0{.widen0}`
- Fixed: opcode2[16:4]=I32_TO_F32(9); signedness[20:1]=op_unsigned(1); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_extended_m, default none; widen0[36:4] widen_int_m, default none, only
  none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### U8_TO_F32

Unit `cvt`, architecture 9 to 10. Match `0x0090000000110000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `U8_TO_F32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=U8_TO_F32(17); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:2] lane8_m, default b0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### U8_TO_U32

Unit `cvt`, architecture 9 to 13. Match `0x0090000000100000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `U8_TO_U32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:5]=U8_TO_U32(16); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:2] lane8_m, default b0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### U8_TO_U32

Unit `cvt`, architecture 14. Match `0x0090000000100000` under mask `0x81FF00FFCFFFFF00`.
- Syntax: `U8_TO_U32 {.flow} : dest{.dest_width}, src0{.lane0}`
- Fixed: opcode2[16:4]=I8_TO_I32(0); signedness[20:1]=op_unsigned(1); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [30:10], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; lane0[28:2] lane8_m, default b0; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### V2F16_TO_V2S16

Unit `cvt`, architecture 9 to 10. Match `0x00900000000E0000` under mask `0x81FF00320FFFFF00`.
- Syntax: `V2F16_TO_V2S16 {.flow} {.round} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=V2F16_TO_V2S16(14); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; swz0[28:2] swiz_m, default h01; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### V2F16_TO_V2U16

Unit `cvt`, architecture 9 to 10. Match `0x00900000001E0000` under mask `0x81FF00320FFFFF00`.
- Syntax: `V2F16_TO_V2U16 {.flow} {.round} : dest{.dest_width}, src0{.swz0}{.abs0}{.neg0}`
- Fixed: opcode2[16:5]=V2F16_TO_V2U16(30); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:7], [33:1], [36:2], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; swz0[28:2] swiz_m, default h01; round[30:3] round_integer_m, default none; neg0[38:1] neg_m, default
  none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### V2F32_TO_V2F16

Unit `cvt`, architecture 9 to 10. Match `0x00A5000000040000` under mask `0x81FF00003FFF0000`.
- Syntax: `V2F32_TO_V2F16 {.flow} {.round} {.clamp} : dest{.dest_width}, src0{.abs0}{.neg0}, src1{.abs1}{.neg1}`
- Fixed: opcode2[16:4]=CONVERT(4); datatype[48:4]=v2f16(5); instruction_class[52:5]=R2(10)
- Must be zero: [20:10], [63:1]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:2] round_m, default none; clamp[32:2] clamp_m, default none; neg1[36:1] neg_m, default none;
  abs1[37:1] abs_m, default none; neg0[38:1] neg_m, default none; abs0[39:1] abs_m, default none; dest_register_index[40:6] uint;
  dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding

#### V2S16_TO_V2F16

Unit `cvt`, architecture 9 to 10. Match `0x0090000000070000` under mask `0x81FF00023FFFFF00`.
- Syntax: `V2S16_TO_V2F16 {.flow} {.round} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=V2S16_TO_V2F16(7); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_extended_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### V2S8_TO_V2F16

Unit `cvt`, architecture 9 to 10. Match `0x0090000000030000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `V2S8_TO_V2F16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=V2S8_TO_V2F16(3); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz8_2_full_m, default b02; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### V2S8_TO_V2S16

Unit `cvt`, architecture 9 to 13. Match `0x0090000000020000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `V2S8_TO_V2S16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=V2S8_TO_V2S16(2); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz8_2_full_m, default b02; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### V2S8_TO_V2S16

Unit `cvt`, architecture 14. Match `0x0090000000020000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `V2S8_TO_V2S16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:4]=V2I8_TO_V2I16(2); signedness[20:1]=op_signed(0); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz8_2_full_m, default b02; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### V2U16_TO_V2F16

Unit `cvt`, architecture 9 to 10. Match `0x0090000000170000` under mask `0x81FF00023FFFFF00`.
- Syntax: `V2U16_TO_V2F16 {.flow} {.round} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=V2U16_TO_V2F16(23); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:9], [33:1], [63:1], [8:8]
- Ignored: [34:2]
- Fields: src0[0:8] SourceEncoding; round[30:3] round_extended_m, default none; swz0[36:4] swiz_int_m, default h01;
  dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### V2U8_TO_V2F16

Unit `cvt`, architecture 9 to 10. Match `0x0090000000130000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `V2U8_TO_V2F16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=V2U8_TO_V2F16(19); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz8_2_full_m, default b02; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### V2U8_TO_V2U16

Unit `cvt`, architecture 9 to 13. Match `0x0090000000120000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `V2U8_TO_V2U16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:5]=V2U8_TO_V2U16(18); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz8_2_full_m, default b02; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### V2U8_TO_V2U16

Unit `cvt`, architecture 14. Match `0x0090000000120000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `V2U8_TO_V2U16 {.flow} : dest{.dest_width}, src0{.swz0}`
- Fixed: opcode2[16:4]=V2I8_TO_V2I16(2); signedness[20:1]=op_unsigned(1); opcode1[48:4]=CONVERT(0); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; swz0[36:4] swiz8_2_full_m, default b02; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### VAR_TEX_BUF_DUAL

Unit `msg`, architecture 9. Match `0x0137800000000000` under mask `0x81FFC00000000B00`.
- Syntax: `VAR_TEX_BUF_DUAL {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.primary_width} {.primary_write_mask} {.secondary_width} {.secondary_write_mask} {.array_enable} {.compare_enable} {.lod_mode} :
  sw(out), src0, src2`
- Fixed: primary_write_mask (virtual)=primary_rgba(15); source_format[11:1]=src_f32(0); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=VAR_TEX_BUF_DUAL(7); instruction_class[52:5]=S3A(19); wide_indices[8:1]=none(0)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_dual_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; lod_mode[13:3] var_tex_dual_lod_mode_m; src2[16:8] SourceEncoding; primary_width[24:1]
  tex_dual_primary_width_m; secondary_width[25:1] tex_dual_secondary_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); secondary_write_mask (virtual) = ones((sr_write_count - ((primary_width << 1) + 1)) << (secondary_width ^ 1))
  (tex_dual_secondary_write_mask_m, default secondary_rgba); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve);
  clobber if (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); encoded_sample_and_update[33:3] = (retrieve if
  (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] =
  (2 if (primary_width == primary_dst16); else 4) + ((popcount(secondary_write_mask) - 1) >> (secondary_width ^ 1)) (sr_write_count_t,
  only write3/write4/write5/write6/write7/write8)

#### VAR_TEX_BUF_DUAL

Unit `msg`, architecture 10. Match `0x0137800000000000` under mask `0x81FFC00000000300`.
- Syntax: `VAR_TEX_BUF_DUAL {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.primary_width} {.primary_write_mask} {.secondary_width} {.secondary_write_mask} {.array_enable} {.compare_enable} {.lod_mode} :
  sw(out), src0, src2`
- Fixed: primary_write_mask (virtual)=primary_rgba(15); staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_BUF_DUAL(7);
  instruction_class[52:5]=S3A(19); wide_indices[8:1]=none(0)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_dual_array_enable_m, default none; source_format[11:1]
  var_tex_buf_source_format_m, default src_f32; compare_enable[12:1] var_tex_compare_enable_m, default none; lod_mode[13:3]
  var_tex_dual_lod_mode_m; src2[16:8] SourceEncoding; primary_width[24:1] tex_dual_primary_width_m; secondary_width[25:1]
  tex_dual_secondary_width_m; dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); secondary_write_mask (virtual) = ones((sr_write_count - ((primary_width << 1) + 1)) << (secondary_width ^ 1))
  (tex_dual_secondary_write_mask_m, default secondary_rgba); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve);
  clobber if (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); encoded_sample_and_update[33:3] = (retrieve if
  (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] =
  (2 if (primary_width == primary_dst16); else 4) + ((popcount(secondary_write_mask) - 1) >> (secondary_width ^ 1)) (sr_write_count_t,
  only write3/write4/write5/write6/write7/write8)

#### VAR_TEX_BUF_DUAL

Unit `msg`, architecture 11 to 14. Match `0x0137800000000000` under mask `0x81FFC00000000100`.
- Syntax: `VAR_TEX_BUF_DUAL {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.projection_enable} {.primary_width} {.primary_write_mask} {.secondary_width} {.secondary_write_mask} {.array_enable} {.compare_enable}
  {.lod_mode} : sw(out), src0, src2`
- Fixed: primary_write_mask (virtual)=primary_rgba(15); staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_BUF_DUAL(7);
  instruction_class[52:5]=S3A(19); wide_indices[8:1]=none(0)
- Must be zero: [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_dual_array_enable_m, default none; source_format[11:1]
  var_tex_buf_source_format_m, default src_f32; compare_enable[12:1] var_tex_compare_enable_m, default none; lod_mode[13:3]
  var_tex_dual_lod_mode_m; src2[16:8] SourceEncoding; primary_width[24:1] tex_dual_primary_width_m; secondary_width[25:1]
  tex_dual_secondary_width_m; dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); secondary_write_mask (virtual) = ones((sr_write_count - ((primary_width << 1) + 1)) << (secondary_width ^ 1))
  (tex_dual_secondary_write_mask_m, default secondary_rgba); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve);
  clobber if (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); encoded_sample_and_update[33:3] = (retrieve if
  (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] =
  (2 if (primary_width == primary_dst16); else 4) + ((popcount(secondary_write_mask) - 1) >> (secondary_width ^ 1)) (sr_write_count_t,
  only write3/write4/write5/write6/write7/write8)

#### VAR_TEX_BUF_GATHER

Unit `msg`, architecture 9. Match `0x0131800010000000` under mask `0x81FFC00032002A00`.
- Syntax: `VAR_TEX_BUF_GATHER {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.gather_component} : sw(out), src0, src2`
- Fixed: source_format[11:1]=src_f32(0); coordinate_mode[13:1]=float_coordinates(0); secondary_width[25:1]=0;
  dimensionality[28:2]=tex2d(1); staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_BUF_GATHER(1);
  instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; gather_component[14:2] tex_gather_component_m; src2[16:8] SourceEncoding; register_width[24:1]
  tex_width_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_BUF_GATHER

Unit `msg`, architecture 10. Match `0x0131800010000000` under mask `0x81FFC00032002200`.
- Syntax: `VAR_TEX_BUF_GATHER {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.gather_component} : sw(out), src0, src2`
- Fixed: coordinate_mode[13:1]=float_coordinates(0); secondary_width[25:1]=0; dimensionality[28:2]=tex2d(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_BUF_GATHER(1); instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; source_format[11:1]
  var_tex_buf_source_format_m, default src_f32; compare_enable[12:1] var_tex_compare_enable_m, default none; gather_component[14:2]
  tex_gather_component_m; src2[16:8] SourceEncoding; register_width[24:1] tex_width_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_BUF_GATHER

Unit `msg`, architecture 11 to 14. Match `0x0131800010000000` under mask `0x81FFC00032002000`.
- Syntax: `VAR_TEX_BUF_GATHER {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.projection_enable} {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.gather_component} : sw(out),
  src0, src2`
- Fixed: coordinate_mode[13:1]=float_coordinates(0); dimensionality[28:2]=tex2d(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=VAR_TEX_BUF_GATHER(1); instruction_class[52:5]=S3A(19)
- Must be zero: [25:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; source_format[11:1]
  var_tex_buf_source_format_m, default src_f32; compare_enable[12:1] var_tex_compare_enable_m, default none; gather_component[14:2]
  tex_gather_component_m; src2[16:8] SourceEncoding; register_width[24:1] tex_width_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1] var_tex_projection_enable_m, default
  none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_BUF_GRADIENT

Unit `msg`, architecture 9. Match `0x0132800000000000` under mask `0x81FFC00002009E00`.
- Syntax: `VAR_TEX_BUF_GRADIENT {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.register_width} {.write_mask} {.wide_indices} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), src0, src2`
- Fixed: source_format[11:1]=src_f32(0); derivative_enable[15:1]=none(0); secondary_width[25:1]=0;
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_BUF_GRADIENT(2); instruction_class[52:5]=S3A(19)
- Must be zero: [12:1], [63:1], [9:2]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m;
  src2[16:8] SourceEncoding; register_width[24:1] tex_gradient_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default none;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_gradient_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_BUF_GRADIENT

Unit `msg`, architecture 10. Match `0x0132800000000000` under mask `0x81FFC00002009600`.
- Syntax: `VAR_TEX_BUF_GRADIENT {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.register_width} {.write_mask} {.wide_indices} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), src0, src2`
- Fixed: force_delta_enable[12:1]=none(0); derivative_enable[15:1]=none(0); secondary_width[25:1]=0;
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_BUF_GRADIENT(2); instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:2]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; source_format[11:1] var_tex_buf_source_format_m, default src_f32; lod_bias_disable[13:1]
  tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m; src2[16:8] SourceEncoding; register_width[24:1]
  tex_gradient_width_m; dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_gradient_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_BUF_GRADIENT

Unit `msg`, architecture 11 to 14. Match `0x0132800000000000` under mask `0x81FFC00002009400`.
- Syntax: `VAR_TEX_BUF_GRADIENT {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.projection_enable} {.register_width} {.write_mask} {.wide_indices} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), src0, src2`
- Fixed: force_delta_enable[12:1]=none(0); derivative_enable[15:1]=none(0); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=VAR_TEX_BUF_GRADIENT(2); instruction_class[52:5]=S3A(19)
- Must be zero: [10:1], [25:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; source_format[11:1] var_tex_buf_source_format_m, default src_f32; lod_bias_disable[13:1]
  tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m; src2[16:8] SourceEncoding; register_width[24:1]
  tex_gradient_width_m; dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only
  slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none; projection_enable[9:1]
  var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_gradient_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_BUF_SINGLE

Unit `msg`, architecture 9. Match `0x0130800000000000` under mask `0x81FFC00002000A00`.
- Syntax: `VAR_TEX_BUF_SINGLE {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.lod_mode} : sw(out), src0, src2`
- Fixed: source_format[11:1]=src_f32(0); secondary_width[25:1]=0; staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=VAR_TEX_BUF_SINGLE(0); instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; lod_mode[13:3] var_tex_lod_mode_m; src2[16:8] SourceEncoding; register_width[24:1] tex_width_m;
  dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1]
  tex_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1]
  tex_wide_indices_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_BUF_SINGLE

Unit `msg`, architecture 10. Match `0x0130800000000000` under mask `0x81FFC00002000200`.
- Syntax: `VAR_TEX_BUF_SINGLE {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.lod_mode} : sw(out), src0, src2`
- Fixed: secondary_width[25:1]=0; staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_BUF_SINGLE(0);
  instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; source_format[11:1]
  var_tex_buf_source_format_m, default src_f32; compare_enable[12:1] var_tex_compare_enable_m, default none; lod_mode[13:3]
  var_tex_lod_mode_m; src2[16:8] SourceEncoding; register_width[24:1] tex_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_BUF_SINGLE

Unit `msg`, architecture 11 to 14. Match `0x0130800000000000` under mask `0x81FFC00002000000`.
- Syntax: `VAR_TEX_BUF_SINGLE {.message_slot_index} {.flow} {.skip} {.source_format} {.sample_position} {.update} {.dimensionality}
  {.projection_enable} {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.lod_mode} : sw(out), src0,
  src2`
- Fixed: staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_BUF_SINGLE(0); instruction_class[52:5]=S3A(19)
- Must be zero: [25:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; source_format[11:1]
  var_tex_buf_source_format_m, default src_f32; compare_enable[12:1] var_tex_compare_enable_m, default none; lod_mode[13:3]
  var_tex_lod_mode_m; src2[16:8] SourceEncoding; register_width[24:1] tex_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m, default none;
  projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_DUAL

Unit `msg`, architecture 9 to 10. Match `0x013F800000000000` under mask `0x81FFC00000000B00`.
- Syntax: `VAR_TEX_DUAL {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.primary_width}
  {.primary_write_mask} {.secondary_width} {.secondary_write_mask} {.array_enable} {.compare_enable} {.lod_mode} : sw(out), src0, src2`
- Fixed: primary_write_mask (virtual)=primary_rgba(15); texel_offset[11:1]=none(0); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=VAR_TEX_DUAL(15); instruction_class[52:5]=S3A(19); wide_indices[8:1]=none(0)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_dual_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; lod_mode[13:3] var_tex_dual_lod_mode_m; src2[16:8] SourceEncoding; primary_width[24:1]
  tex_dual_primary_width_m; secondary_width[25:1] tex_dual_secondary_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); secondary_write_mask (virtual) = ones((sr_write_count - ((primary_width << 1) + 1)) << (secondary_width ^ 1))
  (tex_dual_secondary_write_mask_m, default secondary_rgba); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve);
  clobber if (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); encoded_sample_and_update[33:3] = (retrieve if
  (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] =
  (2 if (primary_width == primary_dst16); else 4) + ((popcount(secondary_write_mask) - 1) >> (secondary_width ^ 1)) (sr_write_count_t,
  only write3/write4/write5/write6/write7/write8)

#### VAR_TEX_DUAL

Unit `msg`, architecture 11 to 14. Match `0x013F800000000000` under mask `0x81FFC00000000900`.
- Syntax: `VAR_TEX_DUAL {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.projection_enable}
  {.primary_width} {.primary_write_mask} {.secondary_width} {.secondary_write_mask} {.array_enable} {.compare_enable} {.lod_mode} :
  sw(out), src0, src2`
- Fixed: primary_write_mask (virtual)=primary_rgba(15); texel_offset[11:1]=none(0); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=VAR_TEX_DUAL(15); instruction_class[52:5]=S3A(19); wide_indices[8:1]=none(0)
- Must be zero: [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_dual_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; lod_mode[13:3] var_tex_dual_lod_mode_m; src2[16:8] SourceEncoding; primary_width[24:1]
  tex_dual_primary_width_m; secondary_width[25:1] tex_dual_secondary_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none; staging_register_index[40:6]
  uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); secondary_write_mask (virtual) = ones((sr_write_count - ((primary_width << 1) + 1)) << (secondary_width ^ 1))
  (tex_dual_secondary_write_mask_m, default secondary_rgba); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve);
  clobber if (encoded_sample_and_update >= center_clobber); else store) (update_mode_m); encoded_sample_and_update[33:3] = (retrieve if
  (update == retrieve); else sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] =
  (2 if (primary_width == primary_dst16); else 4) + ((popcount(secondary_write_mask) - 1) >> (secondary_width ^ 1)) (sr_write_count_t,
  only write3/write4/write5/write6/write7/write8)

#### VAR_TEX_GATHER

Unit `msg`, architecture 9 to 10. Match `0x0139800010000000` under mask `0x81FFC00032002A00`.
- Syntax: `VAR_TEX_GATHER {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.register_width}
  {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.gather_component} : sw(out), src0, src2`
- Fixed: texel_offset[11:1]=none(0); coordinate_mode[13:1]=float_coordinates(0); secondary_width[25:1]=0; dimensionality[28:2]=tex2d(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_GATHER(9); instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; gather_component[14:2] tex_gather_component_m; src2[16:8] SourceEncoding; register_width[24:1]
  tex_width_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_GATHER

Unit `msg`, architecture 11 to 14. Match `0x0139800010000000` under mask `0x81FFC00032002800`.
- Syntax: `VAR_TEX_GATHER {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.projection_enable}
  {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.gather_component} : sw(out), src0, src2`
- Fixed: texel_offset[11:1]=none(0); coordinate_mode[13:1]=float_coordinates(0); dimensionality[28:2]=tex2d(1);
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_GATHER(9); instruction_class[52:5]=S3A(19)
- Must be zero: [25:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; gather_component[14:2] tex_gather_component_m; src2[16:8] SourceEncoding; register_width[24:1]
  tex_width_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_skip_m, default none;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none; projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_GRADIENT

Unit `msg`, architecture 9. Match `0x013A800000000000` under mask `0x81FFC00002009E00`.
- Syntax: `VAR_TEX_GRADIENT {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.register_width}
  {.write_mask} {.wide_indices} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), src0, src2`
- Fixed: derivative_enable[15:1]=none(0); secondary_width[25:1]=0; staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=VAR_TEX_GRADIENT(10); instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:4]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m;
  src2[16:8] SourceEncoding; register_width[24:1] tex_gradient_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default none;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_gradient_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_GRADIENT

Unit `msg`, architecture 10. Match `0x013A800000000000` under mask `0x81FFC00002009E00`.
- Syntax: `VAR_TEX_GRADIENT {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.register_width}
  {.write_mask} {.wide_indices} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), src0, src2`
- Fixed: force_delta_enable[12:1]=none(0); derivative_enable[15:1]=none(0); secondary_width[25:1]=0;
  staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_GRADIENT(10); instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:3]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m;
  src2[16:8] SourceEncoding; register_width[24:1] tex_gradient_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default none;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_gradient_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_GRADIENT

Unit `msg`, architecture 11 to 14. Match `0x013A800000000000` under mask `0x81FFC00002009C00`.
- Syntax: `VAR_TEX_GRADIENT {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.projection_enable}
  {.register_width} {.write_mask} {.wide_indices} {.lod_bias_disable} {.lod_clamp_disable} : sw(out), src0, src2`
- Fixed: force_delta_enable[12:1]=none(0); derivative_enable[15:1]=none(0); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=VAR_TEX_GRADIENT(10); instruction_class[52:5]=S3A(19)
- Must be zero: [10:2], [25:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; lod_bias_disable[13:1] tex_lod_bias_disable_m; lod_clamp_disable[14:1] tex_lod_clamp_disable_m;
  src2[16:8] SourceEncoding; register_width[24:1] tex_gradient_width_m; dimensionality[28:2] var_tex_dimensionality_m;
  message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1] tex_gradient_skip_m, default none;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1] tex_wide_indices_enable_m,
  default none; projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_gradient_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_SINGLE

Unit `msg`, architecture 9 to 10. Match `0x0138800000000000` under mask `0x81FFC00002000A00`.
- Syntax: `VAR_TEX_SINGLE {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.register_width}
  {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.lod_mode} : sw(out), src0, src2`
- Fixed: texel_offset[11:1]=none(0); secondary_width[25:1]=0; staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_SINGLE(8);
  instruction_class[52:5]=S3A(19)
- Must be zero: [63:1], [9:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; lod_mode[13:3] var_tex_lod_mode_m; src2[16:8] SourceEncoding; register_width[24:1] tex_width_m;
  dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1]
  tex_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1]
  tex_wide_indices_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### VAR_TEX_SINGLE

Unit `msg`, architecture 11 to 14. Match `0x0138800000000000` under mask `0x81FFC00002000800`.
- Syntax: `VAR_TEX_SINGLE {.message_slot_index} {.flow} {.skip} {.sample_position} {.update} {.dimensionality} {.projection_enable}
  {.register_width} {.write_mask} {.wide_indices} {.array_enable} {.compare_enable} {.lod_mode} : sw(out), src0, src2`
- Fixed: texel_offset[11:1]=none(0); staging_register_control_32[46:2]=write(2); opcode1[48:4]=VAR_TEX_SINGLE(8);
  instruction_class[52:5]=S3A(19)
- Must be zero: [25:1], [63:1]
- Ignored: [26:2]
- Fields: src0[0:8] SourceEncoding64; array_enable[10:1] var_tex_array_enable_m, default none; compare_enable[12:1]
  var_tex_compare_enable_m, default none; lod_mode[13:3] var_tex_lod_mode_m; src2[16:8] SourceEncoding; register_width[24:1] tex_width_m;
  dimensionality[28:2] var_tex_dimensionality_m; message_slot_index[30:3] message_slot_index_m, only slot0/slot1/slot2; skip[39:1]
  tex_skip_m, default none; staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; wide_indices[8:1]
  tex_wide_indices_enable_m, default none; projection_enable[9:1] var_tex_projection_enable_m, default none
- Computed: sample_position (virtual) = (none if (encoded_sample_and_update == retrieve); else encoded_sample_and_update & 3)
  (sample_position_none_m); update (virtual) = (retrieve if (encoded_sample_and_update == retrieve); clobber if (encoded_sample_and_update
  >= center_clobber); else store) (update_mode_m); write_mask (virtual) = ones((sr_write_count + 1) << (register_width ^ 1))
  (tex_write_mask_m, default rgba, only r/rg/rgb/rgba); encoded_sample_and_update[33:3] = (retrieve if (update == retrieve); else
  sample_position | (4 if (update == clobber); else 0)) (encoded_sample_and_update_m); sr_write_count[36:3] = (popcount(write_mask) - 1)
  >> (register_width ^ 1) (sr_write_count_t, only write1/write2/write3/write4)

#### WMASK

Unit `cvt`, architecture 9 to 14. Match `0x0095000000000000` under mask `0x81FF000FFFFFFF00`.
- Syntax: `WMASK {.flow} {.subgroup} : dest{.dest_width}, src0`
- Fixed: opcode2[16:5]=WMASK(0); opcode1[48:4]=WMASK(5); instruction_class[52:5]=R1(9)
- Must be zero: [21:15], [63:1], [8:8]
- Fields: src0[0:8] SourceEncoding; subgroup[36:4] clper_subgroup_size_m; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### XOR.i32 (alias of LSHIFT_XOR.i32)

Unit `sfu`, architecture 9 to 10. Match `0x00B400011200C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### XOR.i32 (alias of LSHIFT_XOR.i32)

Unit `cvt`, architecture 11 to 13. Match `0x00B400011200C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### XOR.i32 (alias of LSHIFT_XOR.i32)

Unit `cvt`, architecture 14. Match `0x00B400011200C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `XOR.i32 {.flow} {.not_result} : dest{.dest_width}, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_I32(4);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m;
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### XOR.i64 (alias of LSHIFT_XOR.i64)

Unit `sfu`, architecture 9 to 13. Match `0x01B7C0011200C000` under mask `0x81FFC007BF00FF00`.
- Syntax: `XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=SHIFT_BITWISE_I64(7); instruction_class[52:5]=D3(27); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### XOR.i64 (alias of LSHIFT_XOR.i64)

Unit `sfu`, architecture 14. Match `0x01B7C0011200C000` under mask `0x81FFC007BF00FF00`.
- Syntax: `XOR.i64 {.flow} {.not_result} : dest, src0{.widen0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0(4); shift_operation[32:3]=lshift(1); double_width_instruction[46:2]=3;
  opcode1[48:4]=LOGIC_SHIFT_I64(7); instruction_class[52:5]=D3(27); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding64; src2[16:8] SourceEncoding64; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  widen0[36:4] widen_int_m, default none, only none/h0/h1/b0/b1/b2/b3; dest_register_index[40:6] uint, encoded align(2);
  fau_page_index[57:2] uint; flow[59:4] flow_control_m

#### XOR.v2i16 (alias of LSHIFT_XOR.v2i16)

Unit `sfu`, architecture 9 to 13. Match `0x00B500010200C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b02(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V2I16(5);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### XOR.v2i16 (alias of LSHIFT_XOR.v2i16)

Unit `sfu`, architecture 14. Match `0x00B500010200C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `XOR.v2i16 {.flow} {.not_result} : dest{.dest_width}, src0{.swz0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b02(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V2I16(5);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  swz0[36:4] swiz_int_m, default h01; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m

#### XOR.v4i8 (alias of LSHIFT_XOR.v4i8)

Unit `sfu`, architecture 9 to 13. Match `0x00B600010200C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0123(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=SHIFT_BITWISE_V4I8(6);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### XOR.v4i8 (alias of LSHIFT_XOR.v4i8)

Unit `sfu`, architecture 14. Match `0x00B600010200C000` under mask `0x81FF0007BF00FF00`.
- Syntax: `XOR.v4i8 {.flow} {.not_result} : dest{.dest_width}, src0{.lanes0}, src2{.not2}`
- Fixed: bitwise_operation[24:2]=xor(2); lanes1[26:4]=b0123(0); shift_operation[32:3]=lshift(1); opcode1[48:4]=LOGIC_SHIFT_V4I8(6);
  instruction_class[52:5]=R3(11); src1[8:8]=192
- Must be zero: [31:1], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; not_result[30:1] not_m, default none; not2[35:1] not_m, default none;
  lanes0[36:4] lanes_int_m, default b0123; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint;
  flow[59:4] flow_control_m

#### XOR_IMM.i32

Unit `cvt`, architecture 11 to 14. Match `0x011A000000000000` under mask `0x81FF000000000000`.
- Syntax: `XOR_IMM.i32 {.flow} : dest{.dest_width}, src0, #imm1w:uint`
- Fixed: opcode1[48:4]=XOR_IMM_I32(10); instruction_class[52:5]=R1I(17)
- Must be zero: [63:1]
- Fields: src0[0:8] SourceEncoding; dest_register_index[40:6] uint; dest_width[46:2] dest_width_m; fau_page_index[57:2] uint; flow[59:4]
  flow_control_m; imm1w[8:32] uint

#### ZS_EMIT

Unit `msg`, architecture 9 to 14. Match `0x007E800200000000` under mask `0x81FFC0FFFC000000`.
- Syntax: `ZS_EMIT {.message_slot_index} {.flow} {.z} {.stencil} : sw(out), src0, src1, src2`
- Fixed: message_slot_index[30:3]=slot0(0); sr_count[33:3]=count1(1); staging_register_control_32[46:2]=write(2);
  opcode1[48:4]=ZS_EMIT(14); instruction_class[52:5]=S3(7)
- Must be zero: [26:4], [36:4], [63:1]
- Fields: src0[0:8] SourceEncoding; src2[16:8] SourceEncoding; stencil[24:1] stencil_m, default none; z[25:1] z_m, default none;
  staging_register_index[40:6] uint; fau_page_index[57:2] uint; flow[59:4] flow_control_m; src1[8:8] SourceEncoding
