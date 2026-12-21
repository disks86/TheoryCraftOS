# Arm Mali Bifrost (v6, v7) instruction encodings

Companion to [MaliShaderIsa.md](MaliShaderIsa.md). Generated from Arm's machine-readable instruction description
(`isa-v6-v7.xml`, Mesa commit 3a97c266) by a script; the main document explains the notation.

Notation: the syntax line lists the mnemonic, its optional modifiers in braces, a colon, then the operands.
`name[pos:width]` is a bit field (bit 0 is the least significant bit of the instruction). "Match" and
"mask" give the bits fixed by the opcode and by must-be-zero fields: an instruction word `w` is this instruction
when `(w & mask) == match`. Enumerated values are written `name(value)`. "Computed" fields are derived from the
syntax modifiers by the expression shown: `a[h:l]` is bits h..l of a, `ones(n)` is `(1 << n) - 1`, `popcount` counts
set bits, `(x if c; ...; else y)` picks the first true condition, and `first of [v if c; ...]` likewise yields the
value v of the first true condition. "States" are named conditions; fields marked "when S" exist only in state S.

Enumerations used by the fields are in [MaliShaderIsa.BifrostEnums.md](MaliShaderIsa.BifrostEnums.md).

## Instructions

#### ACMPSTORE.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x648C0` under mask `0xFFDC0`.
- Syntax: `ACMPSTORE.i32 {.seg} : sr(out), src0, src1`
- Fixed: opcode[10:10]=402; opcode2[6:3]=3
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[9:1] atomic_mem_segment_m, default none

#### ACMPSTORE.i64

Unit `add.32`, architecture 6.1 to 7.4. Match `0x64900` under mask `0xFFDC0`.
- Syntax: `ACMPSTORE.i64 {.seg} : sr(out), src0, src1`
- Fixed: opcode[10:10]=402; opcode2[6:3]=4
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[9:1] atomic_mem_segment_m, default none

#### ACMPXCHG.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x644C0` under mask `0xFFDC0`.
- Syntax: `ACMPXCHG.i32 {.seg} : sr(out), src0, src1`
- Fixed: opcode[10:10]=401; opcode2[6:3]=3
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[9:1] atomic_mem_segment_m, default none

#### ACMPXCHG.i64

Unit `add.32`, architecture 6.1 to 7.4. Match `0x64500` under mask `0xFFDC0`.
- Syntax: `ACMPXCHG.i64 {.seg} : sr(out), src0, src1`
- Fixed: opcode[10:10]=401; opcode2[6:3]=4
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[9:1] atomic_mem_segment_m, default none

#### AND.i32 (alias of LSHIFT_AND)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x3110C0` under mask `0x7F3FC0`.
- Syntax: `AND.i32 {.not_result} : src0, src1{.not1}`
- Fixed: opcode3[11:2]=2; operation[13:1]=0; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12; src2[6:3]=3; lane[9:2]=0
- Fields: src0[0:3] regblock_fma_01_t; not1[14:1] not_m, default none; not_result[15:1] not_result_enc10_m, default none; src1[3:3]
  regblock_fma_01_t

#### ARSHIFT.i32 (alias of ARSHIFT_ADD)

Unit `fma.32`, architecture 6.1. Match `0x335018` under mask `0x7FF838`.
- Syntax: `ARSHIFT.i32 : src0, src2{.lane}`
- Fixed: opcode3[11:2]=2; opcode2[13:5]=26; opcode[18:5]=12; src1[3:3]=3
- Fields: src0[0:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### ARSHIFT.i32

Unit `add.32`, architecture 6.1. Match `0xEED00` under mask `0xFFF00`.
- Syntax: `ARSHIFT.i32 : src0, src1{.lane}`
- Fixed: opcode[16:4]=14; opcode2[8:8]=237
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; lane[6:2] lane8_m, default b0

#### ARSHIFT.i32

Unit `fma.32`, architecture 6.2 to 7.4. Match `0x335018` under mask `0x7FF838`.
- Syntax: `ARSHIFT.i32 : src0, src2{.lane}`
- Fixed: opcode3[11:2]=2; opcode2[13:5]=26; opcode[18:5]=12; src1[3:3]=3
- Fields: src0[0:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### ARSHIFT.v2i16 (alias of ARSHIFT_ADD)

Unit `fma.32`, architecture 6.1. Match `0x334018` under mask `0x7FE038`.
- Syntax: `ARSHIFT.v2i16 : src0, src2{.lanes}`
- Fixed: opcode2[13:5]=26; opcode[18:5]=12; src1[3:3]=3
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### ARSHIFT.v2i16

Unit `add.32`, architecture 6.1. Match `0xEF400` under mask `0xFFE00`.
- Syntax: `ARSHIFT.v2i16 : src0, src1{.lanes}`
- Fixed: opcode[16:4]=14; opcode2[9:7]=122
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t
- Computed: shift_lane_not_replicated[6:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[6:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[8:1]=1 when shift_not_replicated; opcode3_replicated[8:1]=0 when shift_replicated

#### ARSHIFT.v2i16

Unit `fma.32`, architecture 6.2 to 7.4. Match `0x334018` under mask `0x7FE038`.
- Syntax: `ARSHIFT.v2i16 : src0, src2{.lanes}`
- Fixed: opcode2[13:5]=26; opcode[18:5]=12; src1[3:3]=3
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### ARSHIFT.v4i8 (alias of ARSHIFT_ADD)

Unit `fma.32`, architecture 6.1. Match `0x334018` under mask `0x7FE038`.
- Syntax: `ARSHIFT.v4i8 : src0, src2{.lanes}`
- Fixed: opcode2[13:5]=26; opcode[18:5]=12; src1[3:3]=3
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### ARSHIFT.v4i8

Unit `add.32`, architecture 6.1. Match `0xEFC00` under mask `0xFFE00`.
- Syntax: `ARSHIFT.v4i8 : src0, src1{.lanes}`
- Fixed: opcode[16:4]=14; opcode2[9:7]=126
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t
- Computed: shift_lane[6:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_not_replicated[6:3]=4 when shift_not_replicated; opcode3_replicated[8:1]=0 when shift_replicated

#### ARSHIFT.v4i8

Unit `fma.32`, architecture 6.2 to 7.4. Match `0x334018` under mask `0x7FE038`.
- Syntax: `ARSHIFT.v4i8 : src0, src2{.lanes}`
- Fixed: opcode2[13:5]=26; opcode[18:5]=12; src1[3:3]=3
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### ARSHIFT_ADD.i32

Unit `fma.32`, architecture 6.1. Match `0x335000` under mask `0x7FF800`.
- Syntax: `ARSHIFT_ADD.i32 : src0, src1, src2{.lane}`
- Fixed: opcode3[11:2]=2; opcode2[13:5]=26; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### ARSHIFT_ADD.i32

Unit `add.32`, architecture 6.1. Match `0xED000` under mask `0xFF800`.
- Syntax: `ARSHIFT_ADD.i32 : src0, src1, src2{.lane}`
- Fixed: opcode2[11:5]=26; opcode[16:4]=14
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t; lane[9:2] lane8_m, default b0

#### ARSHIFT_ADD.v2i16

Unit `fma.32`, architecture 6.1. Match `0x334000` under mask `0x7FE000`.
- Syntax: `ARSHIFT_ADD.v2i16 : src0, src1, src2{.lanes}`
- Fixed: opcode2[13:5]=26; opcode[18:5]=12
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### ARSHIFT_ADD.v4i8

Unit `fma.32`, architecture 6.1. Match `0x334000` under mask `0x7FE000`.
- Syntax: `ARSHIFT_ADD.v4i8 : src0, src1, src2{.lanes}`
- Fixed: opcode2[13:5]=26; opcode[18:5]=12
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### ARSHIFT_DOUBLE.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33E000` under mask `0x7FF000`.
- Syntax: `ARSHIFT_DOUBLE.i32 {.result_word} : src0, src1, src2{.lane}{.bytes}`
- Fixed: opcode2[12:6]=62; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; result_word[11:1] lane32_m, default w0; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### ATEST

Unit `add.32`, architecture 6.1 to 7.4. Match `0xC8F00` under mask `0xFFF00`.
- Syntax: `ATEST : sr(out), src0, src1{.widen}, src2`
- Fixed: opcode[8:12]=3215
- Fields: src0[0:3] regblock_tbl_t; src1[3:3] regblock_tbl_t; widen[6:2] widen_f_enc123_m, default none

#### ATOM_C.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2F4000` under mask `0x7FE000`.
- Syntax: `ATOM_C.i32 {.atom_opc} : src0, src1, src2`
- Fixed: atom_return[13:1]=0; width[14:2]=1; opcode[16:7]=47
- Fields: src0[0:3] regblock_fma_01_nozero_t; src1[3:3] regblock_fma_01_nozero_t; src2[6:3] regblock_fma_23_nozero_t; atom_opc[9:4]
  atomc_operation_i32_m

#### ATOM_C.i64

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2F0000` under mask `0x7FE000`.
- Syntax: `ATOM_C.i64 {.atom_opc} : src0, src1, src2`
- Fixed: atom_return[13:1]=0; width[14:2]=0; opcode[16:7]=47
- Fields: src0[0:3] regblock_fma_01_nozero_t; src1[3:3] regblock_fma_01_nozero_t; src2[6:3] regblock_fma_23_nozero_t; atom_opc[9:4]
  atomc_operation_i64_m

#### ATOM_C1.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2F5E00` under mask `0x7FFE00`.
- Syntax: `ATOM_C1.i32 {.atom_opc} : src0, src1`
- Fixed: atom_return[13:1]=0; width[14:2]=1; opcode[16:7]=47; opcode2[9:4]=15
- Fields: src0[0:3] regblock_fma_01_nozero_t; src1[3:3] regblock_fma_01_nozero_t; atom_opc[6:3] atomc_mux_operation_noreturn_m

#### ATOM_C1.i64

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2F1E00` under mask `0x7FFE00`.
- Syntax: `ATOM_C1.i64 {.atom_opc} : src0, src1`
- Fixed: atom_return[13:1]=0; width[14:2]=0; opcode[16:7]=47; opcode2[9:4]=15
- Fields: src0[0:3] regblock_fma_01_nozero_t; src1[3:3] regblock_fma_01_nozero_t; atom_opc[6:3] atomc_mux_operation_noreturn_m

#### ATOM_C1_RETURN.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2F7E00` under mask `0x7FFE00`.
- Syntax: `ATOM_C1_RETURN.i32 {.atom_opc} : src0, src1`
- Fixed: atom_return[13:1]=1; width[14:2]=1; opcode[16:7]=47; opcode2[9:4]=15
- Fields: src0[0:3] regblock_fma_01_nozero_t; src1[3:3] regblock_fma_01_nozero_t; atom_opc[6:3] atomc_mux_operation_return_m

#### ATOM_C1_RETURN.i64

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2F3E00` under mask `0x7FFE00`.
- Syntax: `ATOM_C1_RETURN.i64 {.atom_opc} : src0, src1`
- Fixed: atom_return[13:1]=1; width[14:2]=0; opcode[16:7]=47; opcode2[9:4]=15
- Fields: src0[0:3] regblock_fma_01_nozero_t; src1[3:3] regblock_fma_01_nozero_t; atom_opc[6:3] atomc_mux_64_operation_return_m

#### ATOM_CX

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD7400` under mask `0xFFE00`.
- Syntax: `ATOM_CX : sr(out), src0, src1, src2`
- Fixed: opcode[9:11]=1722
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t

#### ATOM_C_RETURN.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2F6000` under mask `0x7FE000`.
- Syntax: `ATOM_C_RETURN.i32 {.atom_opc} : src0, src1, src2`
- Fixed: atom_return[13:1]=1; width[14:2]=1; opcode[16:7]=47
- Fields: src0[0:3] regblock_fma_01_nozero_t; src1[3:3] regblock_fma_01_nozero_t; src2[6:3] regblock_fma_23_nozero_t; atom_opc[9:4]
  atomc_operation_i32_m

#### ATOM_C_RETURN.i64

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2F2000` under mask `0x7FE000`.
- Syntax: `ATOM_C_RETURN.i64 {.atom_opc} : src0, src1, src2`
- Fixed: atom_return[13:1]=1; width[14:2]=0; opcode[16:7]=47
- Fields: src0[0:3] regblock_fma_01_nozero_t; src1[3:3] regblock_fma_01_nozero_t; src2[6:3] regblock_fma_23_nozero_t; atom_opc[9:4]
  atomc_operation_i64_m

#### ATOM_POST.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6EE400` under mask `0x7FFC00`.
- Syntax: `ATOM_POST.i32 {.atom_opc} : src0, src1`
- Fixed: width[10:2]=1; opcode[12:11]=1774
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; atom_opc[6:4] atomc_operation_i32_m

#### ATOM_POST.i64

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6EE000` under mask `0x7FFC00`.
- Syntax: `ATOM_POST.i64 {.atom_opc} : src0, src1`
- Fixed: width[10:2]=0; opcode[12:11]=1774
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; atom_opc[6:4] atomc_operation_i64_m

#### ATOM_PRE.i64

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6EC000` under mask `0x7FE000`.
- Syntax: `ATOM_PRE.i64 {.atom_opc} : src0, src1, src2`
- Fixed: opcode[13:10]=886
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; atom_opc[9:4] atomc_operation_i64_m

#### AXCHG.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x640C0` under mask `0xFFDC0`.
- Syntax: `AXCHG.i32 {.seg} : sr(out), src0, src1`
- Fixed: opcode[10:10]=400; opcode2[6:3]=3
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[9:1] atomic_mem_segment_m, default none

#### AXCHG.i64

Unit `add.32`, architecture 6.1 to 7.4. Match `0x64100` under mask `0xFFDC0`.
- Syntax: `AXCHG.i64 {.seg} : sr(out), src0, src1`
- Fixed: opcode[10:10]=400; opcode2[6:3]=4
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[9:1] atomic_mem_segment_m, default none

#### BARRIER

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD7874` under mask `0xFFFFF`.
- Syntax: `BARRIER : `
- Fixed: src0[0:3]=4; opcode[3:17]=110350

#### BITREV.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701FC0` under mask `0x7FFFF8`.
- Syntax: `BITREV.i32 : src0`
- Fixed: opcode[13:10]=896; opcode2[3:10]=1016
- Fields: src0[0:3] regblock_fma_01_t

#### BLEND

Unit `add.32`, architecture 6.1 to 7.4. Match `0xCA800` under mask `0xFFE00`.
- Syntax: `BLEND : sr(out), src0, src1, src2`
- Fixed: opcode[9:11]=1620
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_tbl_t; src2[6:3] regblock_tbl_t

#### BRANCH.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x68000` under mask `0xF8000`.
- Syntax: `BRANCH.f16 {.cmpf} : src0{.widen0}, src1{.widen1}, src2`
- Fixed: opcode[15:5]=13
- Fields: cmpf (virtual) cmpf_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual) widen_f_m, default
  none; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: ordering (virtual) = order(src0, src1) (SrcOrdering); expand[12:3] = first of [1 if ((widen0 == h0) && (widen1 == h0)); 2 if
  ((widen0 == h1) && (widen1 == h1)); 3 if ((widen0 == h1) && (widen1 == h0) && ((cmpf == ne) || (cmpf == ge) || (cmpf == le))); 4 if
  ((widen0 == h1) && (widen1 == h0) && ((cmpf == eq) || (cmpf == gt) || (cmpf == lt)))]; encoded_cmpf[9:3] = first of [5 if ((widen0 ==
  h1) && (widen1 == h0) && ((cmpf == eq) || (cmpf == ne))); 6 if ((widen0 == h1) && (widen1 == h0) && ((cmpf == gt) || (cmpf == ge))); 7
  if ((widen0 == h1) && (widen1 == h0) && ((cmpf == lt) || (cmpf == le))); 5 if ((widen0 == widen1) && (ordering == lt) && (cmpf == eq));
  6 if ((widen0 == widen1) && (ordering == lt) && (cmpf == gt)); 7 if ((widen0 == widen1) && (ordering == lt) && (cmpf == lt)); 5 if
  ((widen0 == widen1) && (ordering != lt) && (cmpf == ne)); 6 if ((widen0 == widen1) && (ordering != lt) && (cmpf == ge)); 7 if ((widen0
  == widen1) && (ordering != lt) && (cmpf == le)); 7 if ((widen0 == widen1) && (ordering == eq) && (cmpf == eq)); 4 if ((widen0 == widen1)
  && (ordering == eq) && ((cmpf == gt) || (cmpf == lt)))]

#### BRANCH.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x68000` under mask `0xF8000`.
- Syntax: `BRANCH.f32 {.cmpf} : src0{.widen0}, src1{.widen1}, src2`
- Fixed: opcode[15:5]=13
- Fields: cmpf (virtual) cmpf_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual) widen_f_m, default
  none; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: ordering (virtual) = order(src0, src1) (SrcOrdering); expand[12:3] = first of [0 if ((widen0 == none) && (widen1 == none)); 5
  if ((widen0 == none) && (widen1 == h0)); 6 if ((widen0 == none) && (widen1 == h1))]; encoded_cmpf[9:3] = first of [1 if ((widen0 ==
  none) && (widen1 != none) && (cmpf == ne)); 2 if ((widen0 == none) && (widen1 != none) && (cmpf == ge)); 3 if ((widen0 == none) &&
  (widen1 != none) && (cmpf == le)); 5 if ((widen0 == none) && (widen1 != none) && (cmpf == eq)); 6 if ((widen0 == none) && (widen1 !=
  none) && (cmpf == gt)); 7 if ((widen0 == none) && (widen1 != none) && (cmpf == lt)); 5 if ((widen0 == none) && (widen1 == none) &&
  (ordering == lt) && (cmpf == eq)); 6 if ((widen0 == none) && (widen1 == none) && (ordering == lt) && (cmpf == gt)); 7 if ((widen0 ==
  none) && (widen1 == none) && (ordering == lt) && (cmpf == lt)); 5 if ((widen0 == none) && (widen1 == none) && (ordering != lt) && (cmpf
  == ne)); 6 if ((widen0 == none) && (widen1 == none) && (ordering != lt) && (cmpf == ge)); 7 if ((widen0 == none) && (widen1 == none) &&
  (ordering != lt) && (cmpf == le)); 7 if ((widen0 == none) && (widen1 == none) && (ordering == eq) && (cmpf == eq)); 4 if ((widen0 ==
  none) && (widen1 == none) && (ordering == eq) && ((cmpf == gt) || (cmpf == lt)))]

#### BRANCH.i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x68000` under mask `0xF8000`.
- Syntax: `BRANCH.i16 {.cmpf} : src0{.widen0}, src1{.widen1}, src2`
- Fixed: opcode[15:5]=13
- Fields: cmpf (virtual) cmpf_eq_ne_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual) widen_f_m,
  default none; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: ordering (virtual) = order(src0, src1) (SrcOrdering); expand[12:3] = first of [1 if ((widen0 == h0) && (widen1 == h0)); 2 if
  ((widen0 == h1) && (widen1 == h1)); 3 if ((widen0 == h1) && (widen1 == h0) && (cmpf == ne)); 4 if ((widen0 == h1) && (widen1 == h0) &&
  (cmpf == eq))]; encoded_cmpf[9:3] = first of [4 if ((widen0 == h1) && (widen1 == h0)); 4 if ((widen0 == widen1) && (ordering == lt) &&
  (cmpf == eq)); 4 if ((widen0 == widen1) && (ordering != lt) && (cmpf == ne)); 1 if ((widen0 == widen1) && (ordering == eq) && (cmpf ==
  eq))]

#### BRANCH.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x68000` under mask `0xF8000`.
- Syntax: `BRANCH.i32 {.cmpf} : src0{.widen0}, src1{.widen1}, src2`
- Fixed: opcode[15:5]=13
- Fields: cmpf (virtual) cmpf_eq_ne_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual) widen_f_m,
  default none; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: ordering (virtual) = order(src0, src1) (SrcOrdering); expand[12:3] = first of [0 if ((widen0 == none) && (widen1 == none))];
  encoded_cmpf[9:3] = first of [4 if ((ordering == lt) && (cmpf == eq)); 4 if ((ordering != lt) && (cmpf == ne)); 1 if ((ordering == eq)
  && (cmpf == eq))]

#### BRANCH.s16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x68000` under mask `0xF8000`.
- Syntax: `BRANCH.s16 {.cmpf} : src0{.widen0}, src1{.widen1}, src2`
- Fixed: opcode[15:5]=13
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual)
  widen_f_m, default none; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: ordering (virtual) = order(src0, src1) (SrcOrdering); expand[12:3] = first of [1 if ((widen0 == h0) && (widen1 == h0)); 2 if
  ((widen0 == h1) && (widen1 == h1)); 4 if ((widen0 == h1) && (widen1 == h0))]; encoded_cmpf[9:3] = first of [0 if ((widen0 == h1) &&
  (widen1 == h0) && (cmpf == lt)); 1 if ((widen0 == h1) && (widen1 == h0) && (cmpf == le)); 2 if ((widen0 == h1) && (widen1 == h0) &&
  (cmpf == ge)); 3 if ((widen0 == h1) && (widen1 == h0) && (cmpf == gt)); 0 if ((widen0 == widen1) && (ordering == lt) && (cmpf == lt)); 1
  if ((widen0 == widen1) && (ordering == lt) && (cmpf == le)); 2 if ((widen0 == widen1) && (ordering == lt) && (cmpf == ge)); 3 if
  ((widen0 == widen1) && (ordering == lt) && (cmpf == gt)); 4 if ((widen0 == widen1) && (ordering == eq) && ((cmpf == lt) || (cmpf ==
  gt))); 1 if ((widen0 == widen1) && (ordering == eq) && ((cmpf == le) || (cmpf == ge)))]

#### BRANCH.s32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x68000` under mask `0xF8000`.
- Syntax: `BRANCH.s32 {.cmpf} : src0{.widen0}, src1{.widen1}, src2`
- Fixed: opcode[15:5]=13
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual)
  widen_f_m, default none; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: ordering (virtual) = order(src0, src1) (SrcOrdering); expand[12:3] = first of [0 if ((widen0 == none) && (widen1 == none))];
  encoded_cmpf[9:3] = first of [0 if ((ordering == lt) && (cmpf == lt)); 1 if ((ordering == lt) && (cmpf == le)); 2 if ((ordering == lt)
  && (cmpf == ge)); 3 if ((ordering == lt) && (cmpf == gt)); 4 if ((ordering == eq) && ((cmpf == lt) || (cmpf == gt))); 1 if ((ordering ==
  eq) && ((cmpf == le) || (cmpf == ge)))]

#### BRANCH.u16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x68000` under mask `0xF8000`.
- Syntax: `BRANCH.u16 {.cmpf} : src0{.widen0}, src1{.widen1}, src2`
- Fixed: opcode[15:5]=13
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual)
  widen_f_m, default none; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: ordering (virtual) = order(src0, src1) (SrcOrdering); expand[12:3] = first of [1 if ((widen0 == h0) && (widen1 == h0)); 2 if
  ((widen0 == h1) && (widen1 == h1)); 3 if ((widen0 == h1) && (widen1 == h0))]; encoded_cmpf[9:3] = first of [0 if ((widen0 == h1) &&
  (widen1 == h0) && (cmpf == lt)); 1 if ((widen0 == h1) && (widen1 == h0) && (cmpf == le)); 2 if ((widen0 == h1) && (widen1 == h0) &&
  (cmpf == ge)); 3 if ((widen0 == h1) && (widen1 == h0) && (cmpf == gt)); 0 if ((widen0 == widen1) && (ordering != lt) && (cmpf == lt)); 1
  if ((widen0 == widen1) && (ordering != lt) && (cmpf == le)); 2 if ((widen0 == widen1) && (ordering != lt) && (cmpf == ge)); 3 if
  ((widen0 == widen1) && (ordering != lt) && (cmpf == gt))]

#### BRANCH.u32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x68000` under mask `0xF8000`.
- Syntax: `BRANCH.u32 {.cmpf} : src0{.widen0}, src1{.widen1}, src2`
- Fixed: opcode[15:5]=13
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual)
  widen_f_m, default none; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: ordering (virtual) = order(src0, src1) (SrcOrdering); expand[12:3] = first of [0 if ((widen0 == none) && (widen1 == none))];
  encoded_cmpf[9:3] = first of [0 if ((ordering != lt) && (cmpf == lt)); 1 if ((ordering != lt) && (cmpf == le)); 2 if ((ordering != lt)
  && (cmpf == ge)); 3 if ((ordering != lt) && (cmpf == gt))]

#### BRANCHC.i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F030` under mask `0xFF830`.
- Syntax: `BRANCHC.i16 {.combine} : src0{.lane}, src2`
- Fixed: opcode[11:9]=222; opcode2[4:2]=3
- Fields: lane (virtual) lane16_m, default h0; src0[0:3] regblock_add_t; combine[10:1] branchc_combine_m; src2[6:3] regblock_tbl_t
- Computed: ol[3:1] = first of [0 if (lane == h1); 1 if (lane == h0)]; oh[9:1] = first of [0 if (lane == h0); 1 if (lane == h1)]

#### BRANCHC.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F238` under mask `0xFFA38`.
- Syntax: `BRANCHC.i32 {.combine} : src0, src2`
- Fixed: opcode[11:9]=222; ol[3:1]=1; opcode2[4:2]=3; oh[9:1]=1
- Fields: src0[0:3] regblock_add_t; combine[10:1] branchc_combine_m; src2[6:3] regblock_tbl_t

#### BRANCHZ.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F000` under mask `0xFF000`.
- Syntax: `BRANCHZ.f16 {.cmpf} : src0{.widen0}, src2`
- Fixed: opcode[12:8]=111
- Fields: cmpf (virtual) cmpf_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; src2[6:3] regblock_tbl_t
- Computed: flip[3:1] = first of [0 if ((cmpf == ne) || (cmpf == ge) || (cmpf == le)); 1 if ((cmpf == eq) || (cmpf == gt) || (cmpf ==
  lt))]; expand[4:2] = first of [0b01 if (widen0 == h1); 0b10 if (widen0 == h0)]; cmpfunc[9:3] = first of [0b101 if ((cmpf == ne) || (cmpf
  == eq)); 0b110 if ((cmpf == ge) || (cmpf == gt)); 0b111 if ((cmpf == le) || (cmpf == lt))]

#### BRANCHZ.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F000` under mask `0xFF030`.
- Syntax: `BRANCHZ.f32 {.cmpf} : src0, src2`
- Fixed: opcode[12:8]=111; expand[4:2]=0
- Fields: cmpf (virtual) cmpf_m; src0[0:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: flip[3:1] = first of [0 if ((cmpf == ne) || (cmpf == ge) || (cmpf == le)); 1 if ((cmpf == eq) || (cmpf == gt) || (cmpf ==
  lt))]; cmpfunc[9:3] = first of [0b101 if ((cmpf == ne) || (cmpf == eq)); 0b110 if ((cmpf == ge) || (cmpf == gt)); 0b111 if ((cmpf == le)
  || (cmpf == lt))]

#### BRANCHZ.i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F800` under mask `0xFFE00`.
- Syntax: `BRANCHZ.i16 {.cmpf} : src0{.widen0}, src2`
- Fixed: opcode[12:8]=111; cmpfunc[9:3]=4
- Fields: cmpf (virtual) cmpf_eq_ne_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; src2[6:3] regblock_tbl_t
- Computed: flip[3:1] = first of [0 if (cmpf == ne); 1 if (cmpf == eq)]; expand[4:2] = first of [0b01 if (widen0 == h1); 0b10 if (widen0
  == h0)]

#### BRANCHZ.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F800` under mask `0xFFE30`.
- Syntax: `BRANCHZ.i32 {.cmpf} : src0, src2`
- Fixed: opcode[12:8]=111; expand[4:2]=0; cmpfunc[9:3]=4
- Fields: cmpf (virtual) cmpf_eq_ne_m; src0[0:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: flip[3:1] = first of [0 if (cmpf == ne); 1 if (cmpf == eq)]

#### BRANCHZ.s16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F008` under mask `0xFF008`.
- Syntax: `BRANCHZ.s16 {.cmpf} : src0{.widen0}, src2`
- Fixed: opcode[12:8]=111; flip[3:1]=1
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; src2[6:3] regblock_tbl_t
- Computed: expand[4:2] = first of [0b01 if (widen0 == h1); 0b10 if (widen0 == h0)]; cmpfunc[9:3] = first of [0b010 if (cmpf == ge); 0b001
  if (cmpf == le); 0b011 if (cmpf == gt); 0b000 if (cmpf == lt)]

#### BRANCHZ.s32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F008` under mask `0xFF038`.
- Syntax: `BRANCHZ.s32 {.cmpf} : src0, src2`
- Fixed: opcode[12:8]=111; flip[3:1]=1; expand[4:2]=0
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: cmpfunc[9:3] = first of [0b010 if (cmpf == ge); 0b001 if (cmpf == le); 0b011 if (cmpf == gt); 0b000 if (cmpf == lt)]

#### BRANCHZ.u16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F000` under mask `0xFF008`.
- Syntax: `BRANCHZ.u16 {.cmpf} : src0{.widen0}, src2`
- Fixed: opcode[12:8]=111; flip[3:1]=0
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; src2[6:3] regblock_tbl_t
- Computed: expand[4:2] = first of [0b01 if (widen0 == h1); 0b10 if (widen0 == h0)]; cmpfunc[9:3] = first of [0b010 if (cmpf == ge); 0b001
  if (cmpf == le); 0b011 if (cmpf == gt); 0b000 if (cmpf == lt)]

#### BRANCHZ.u32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F000` under mask `0xFF038`.
- Syntax: `BRANCHZ.u32 {.cmpf} : src0, src2`
- Fixed: opcode[12:8]=111; flip[3:1]=0; expand[4:2]=0
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; src2[6:3] regblock_tbl_t
- Computed: cmpfunc[9:3] = first of [0b010 if (cmpf == ge); 0b001 if (cmpf == le); 0b011 if (cmpf == gt); 0b000 if (cmpf == lt)]

#### BRANCH_DIVERG

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6F83C` under mask `0xFFE3F`.
- Syntax: `BRANCH_DIVERG : src2`
- Fixed: src0[0:3]=4; opcode[12:8]=111; opcode4[3:1]=1; opcode3[4:2]=3; opcode2[9:3]=4
- Fields: src2[6:3] regblock_tbl_t

#### BRANCH_LOWBITS.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6FA38` under mask `0xFFE38`.
- Syntax: `BRANCH_LOWBITS.f32 : src0, src2`
- Fixed: opcode[12:8]=111; opcode4[3:1]=1; opcode3[4:2]=3; opcode2[9:3]=5
- Fields: src0[0:3] regblock_add_t; src2[6:3] regblock_tbl_t

#### BRANCH_LOWBITS.f64

Unit `add.32`, architecture 6.1. Match `0x6FC30` under mask `0xFFE38`.
- Syntax: `BRANCH_LOWBITS.f64 : src0, src2`
- Fixed: opcode[12:8]=111; opcode4[3:1]=0; opcode3[4:2]=3; opcode2[9:3]=6
- Fields: src0[0:3] regblock_add_t; src2[6:3] regblock_tbl_t

#### BRANCH_NO_DIVERG

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6FA34` under mask `0xFFE3F`.
- Syntax: `BRANCH_NO_DIVERG : src2`
- Fixed: src0[0:3]=4; opcode[12:8]=111; opcode4[3:1]=0; opcode3[4:2]=3; opcode2[9:3]=5
- Fields: src2[6:3] regblock_tbl_t

#### CLPER.i32

Unit `add.32`, architecture 6.2 to 7.0. Match `0x3F0C0` under mask `0xFFFC0`.
- Syntax: `CLPER.i32 : src0, src1`
- Fixed: opcode[12:8]=63; opcode2[6:6]=3
- Fields: src0[0:3] regblock_add_register_t; src1[3:3] regblock_add_t

#### CLPER.i32

Unit `add.32`, architecture 7.2 to 7.4. Match `0x7C000` under mask `0xFC000`.
- Syntax: `CLPER.i32 {.subgroup} {.lane_op} {.inactive_result} : src0, src1`
- Fixed: opcode[14:6]=31
- Fields: src0[0:3] regblock_add_register_t; inactive_result[10:4] clper_inactive_result_m; src1[3:3] regblock_add_t; lane_op[6:2]
  clper_lane_op_m; subgroup[8:2] clper_subgroup_size_m

#### CLZ.u32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701FD0` under mask `0x7FFFF0`.
- Syntax: `CLZ.u32 {.mask} : src0`
- Fixed: opcode[13:10]=896; opcode3[4:5]=29; opcode2[9:4]=15
- Fields: src0[0:3] regblock_fma_01_t; mask[3:1] mask_m, default none

#### CLZ.v2u16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701EC0` under mask `0x7FFFC0`.
- Syntax: `CLZ.v2u16 {.mask} : src0{.swz}`
- Fixed: opcode[13:10]=896; opcode3[6:3]=3; opcode2[9:4]=15
- Fields: src0[0:3] regblock_fma_01_t; mask[3:1] mask_m, default none; swz[4:2] swiz_m, default h01

#### CLZ.v4u8

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701F90` under mask `0x7FFFF0`.
- Syntax: `CLZ.v4u8 {.mask} : src0`
- Fixed: opcode[13:10]=896; opcode3[4:5]=25; opcode2[9:4]=15
- Fields: src0[0:3] regblock_fma_01_t; mask[3:1] mask_m, default none

#### CSEL.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2E0000` under mask `0x7FC000`.
- Syntax: `CSEL.f32 {.cmpf} : src0, src1, src2, src3`
- Fixed: opcode2[14:1]=0; opcode[15:8]=92
- Fields: cmpf (virtual) cmpf_m; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; src3[9:3]
  regblock_fma_23_t
- Computed: encoded_cmpf[12:2] = first of [0b00 if (cmpf == eq); 0b01 if (cmpf == gt); 0b10 if (cmpf == ge)]

#### CSEL.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2E0000` under mask `0x7F8000`.
- Syntax: `CSEL.i32 {.cmpf} : src0, src1, src2, src3`
- Fixed: opcode[15:8]=92
- Fields: cmpf (virtual) cmpf_eq_ne_m; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; src3[9:3]
  regblock_fma_23_t
- Computed: encoded_cmpf[12:3] = first of [0b011 if (cmpf == eq)]

#### CSEL.s32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2E4000` under mask `0x7FE000`.
- Syntax: `CSEL.s32 {.cmpf} : src0, src1, src2, src3`
- Fixed: opcode2[13:2]=2; opcode[15:8]=92
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t;
  src3[9:3] regblock_fma_23_t
- Computed: encoded_cmpf[12:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### CSEL.u32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2E6000` under mask `0x7FE000`.
- Syntax: `CSEL.u32 {.cmpf} : src0, src1, src2, src3`
- Fixed: opcode2[13:2]=3; opcode[15:8]=92
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t;
  src3[9:3] regblock_fma_23_t
- Computed: encoded_cmpf[12:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### CSEL.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6E0000` under mask `0x7FC000`.
- Syntax: `CSEL.v2f16 {.cmpf} : src0, src1, src2, src3`
- Fixed: opcode2[14:1]=0; opcode[15:8]=220
- Fields: cmpf (virtual) cmpf_m; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; src3[9:3]
  regblock_fma_23_t
- Computed: encoded_cmpf[12:2] = first of [0b00 if (cmpf == eq); 0b01 if (cmpf == gt); 0b10 if (cmpf == ge)]

#### CSEL.v2i16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6E0000` under mask `0x7F8000`.
- Syntax: `CSEL.v2i16 {.cmpf} : src0, src1, src2, src3`
- Fixed: opcode[15:8]=220
- Fields: cmpf (virtual) cmpf_eq_ne_m; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; src3[9:3]
  regblock_fma_23_t
- Computed: encoded_cmpf[12:3] = first of [0b011 if (cmpf == eq)]

#### CSEL.v2s16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6E4000` under mask `0x7FE000`.
- Syntax: `CSEL.v2s16 {.cmpf} : src0, src1, src2, src3`
- Fixed: opcode2[13:2]=2; opcode[15:8]=220
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t;
  src3[9:3] regblock_fma_23_t
- Computed: encoded_cmpf[12:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### CSEL.v2u16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6E6000` under mask `0x7FE000`.
- Syntax: `CSEL.v2u16 {.cmpf} : src0, src1, src2, src3`
- Fixed: opcode2[13:2]=3; opcode[15:8]=220
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t;
  src3[9:3] regblock_fma_23_t
- Computed: encoded_cmpf[12:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### CUBEFACE1

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x706800` under mask `0x7FFC00`.
- Syntax: `CUBEFACE1 : src0{.neg0}, src1{.neg1}, src2{.neg2}`
- Fixed: opcode[10:13]=7194
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; neg2 (virtual) negate_m, default none; src0[0:3]
  regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: neg_combined[9:1] = first of [0 if ((neg0 == none) && (neg1 == none) && (neg2 == none)); 1 if ((neg0 == neg) && (neg1 == neg)
  && (neg2 == neg))]

#### CUBEFACE2

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3DE58` under mask `0xFFFF8`.
- Syntax: `CUBEFACE2 : src0`
- Fixed: opcode[13:7]=30; opcode2[3:10]=971
- Fields: src0[0:3] regblock_add_t

#### CUBE_SSEL

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3E000` under mask `0xFFC00`.
- Syntax: `CUBE_SSEL : src0{.neg0}, src1{.neg1}, src2`
- Fixed: opcode[10:10]=248
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; src0[0:3] regblock_add_t; src1[3:3]
  regblock_add_t; src2[6:3] regblock_add_t
- Computed: neg_combined[9:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 1 if ((neg0 == neg) && (neg1 == neg))]

#### CUBE_TSEL

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3E400` under mask `0xFFC00`.
- Syntax: `CUBE_TSEL : src0{.neg0}, src1{.neg1}, src2`
- Fixed: opcode[10:10]=249
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; src0[0:3] regblock_add_t; src1[3:3]
  regblock_add_t; src2[6:3] regblock_add_t
- Computed: neg_combined[9:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 1 if ((neg0 == neg) && (neg1 == neg))]

#### DISCARD.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0xC8800` under mask `0xFF800`.
- Syntax: `DISCARD.f32 {.cmpf} : src0{.widen0}, src1{.widen1}`
- Fixed: opcode[11:9]=401
- Fields: cmpf (virtual) cmpf_m; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual) widen_f_m, default
  none; src1[3:3] regblock_add_t
- Computed: encoded_cmpf[6:2] = first of [0 if (cmpf == eq); 1 if (cmpf == ne); 2 if (cmpf == lt); 3 if (cmpf == le)]; widen[8:3] = first
  of [0b000 if ((widen0 == h0) && (widen1 == h0)); 0b001 if ((widen0 == h1) && (widen1 == h0)); 0b010 if ((widen0 == h0) && (widen1 ==
  h1)); 0b011 if ((widen0 == h1) && (widen1 == h1)); 0b100 if ((widen0 == none) && (widen1 == none))]

#### DOORBELL

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD7860` under mask `0xFFFF8`.
- Syntax: `DOORBELL : src0`
- Fixed: opcode[3:17]=110348
- Fields: src0[0:3] regblock_add_t

#### DTSEL_IMM

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x70F200` under mask `0x7FFE00`.
- Syntax: `DTSEL_IMM : src0, #table:uint`
- Fixed: opcode[9:14]=14457
- Fields: src0[0:3] regblock_fma_01_t; table[3:6] uint, max 63

#### EUREKA

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD7850` under mask `0xFFFF8`.
- Syntax: `EUREKA : src0`
- Fixed: opcode[3:17]=110346
- Fields: src0[0:3] regblock_add_t

#### F16_TO_F32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CD10` under mask `0xFFFF0`.
- Syntax: `F16_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; opcode2[4:9]=209
- Fields: src0[0:3] regblock_add_t; lane0[3:1] lane16_m, default h0

#### F16_TO_F32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700D10` under mask `0x7FFFF0`.
- Syntax: `F16_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; opcode2[4:9]=209
- Fields: src0[0:3] regblock_fma_01_t; lane0[3:1] lane16_m, default h0

#### F16_TO_S32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C000` under mask `0xFE008`.
- Syntax: `F16_TO_S32 {.range} {.exact} {.round} : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: exact[4:1]=none(0) when rtna; lane0[5:1] lane16_m, default h0 when rtna; exact[6:1]=none(0) when not_rtna; range[6:1]=none(1)
  when rtna; lane0[7:1] lane16_m, default h0 when not_rtna; opcode2_rtna[7:6]=24 when rtna; range[8:1]=none(1) when not_rtna;
  opcode2_not_rtna[9:4]=2 when not_rtna

#### F16_TO_S32

Unit `fma.32`, architecture 6.1. Match `0x700000` under mask `0x7FE008`.
- Syntax: `F16_TO_S32 {.range} {.exact} {.round} : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: exact[4:1]=none(0) when rtna; lane0[5:1] lane16_m, default h0 when rtna; exact[6:1]=none(0) when not_rtna; range[6:1]=none(1)
  when rtna; lane0[7:1] lane16_m, default h0 when not_rtna; opcode2_rtna[7:6]=24 when rtna; range[8:1]=none(1) when not_rtna;
  opcode2_not_rtna[9:4]=2 when not_rtna

#### F16_TO_U32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C008` under mask `0xFE008`.
- Syntax: `F16_TO_U32 {.range} {.exact} {.round} : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: exact[4:1]=none(0) when rtna; lane0[5:1] lane16_m, default h0 when rtna; exact[6:1]=none(0) when not_rtna; range[6:1]=none(1)
  when rtna; lane0[7:1] lane16_m, default h0 when not_rtna; opcode2_rtna[7:6]=24 when rtna; range[8:1]=none(1) when not_rtna;
  opcode2_not_rtna[9:4]=2 when not_rtna

#### F16_TO_U32

Unit `fma.32`, architecture 6.1. Match `0x700008` under mask `0x7FE008`.
- Syntax: `F16_TO_U32 {.range} {.exact} {.round} : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: exact[4:1]=none(0) when rtna; lane0[5:1] lane16_m, default h0 when rtna; exact[6:1]=none(0) when not_rtna; range[6:1]=none(1)
  when rtna; lane0[7:1] lane16_m, default h0 when not_rtna; opcode2_rtna[7:6]=24 when rtna; range[8:1]=none(1) when not_rtna;
  opcode2_not_rtna[9:4]=2 when not_rtna

#### F32_TO_S32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C000` under mask `0xFE008`.
- Syntax: `F32_TO_S32 {.range} {.exact} {.round} : src0`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: exact[4:1]=none(0) when rtna; range[5:1]=none(1) when rtna; exact[6:1]=none(0) when not_rtna; opcode2_rtna[6:7]=50 when rtna;
  range[7:1]=none(1) when not_rtna; opcode2_not_rtna[8:5]=9 when not_rtna

#### F32_TO_S32

Unit `fma.32`, architecture 6.1. Match `0x700000` under mask `0x7FE008`.
- Syntax: `F32_TO_S32 {.range} {.exact} {.round} : src0`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: exact[4:1]=none(0) when rtna; range[5:1]=none(1) when rtna; exact[6:1]=none(0) when not_rtna; opcode2_rtna[6:7]=50 when rtna;
  range[7:1]=none(1) when not_rtna; opcode2_not_rtna[8:5]=9 when not_rtna

#### F32_TO_U32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C008` under mask `0xFE008`.
- Syntax: `F32_TO_U32 {.range} {.exact} {.round} : src0`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: exact[4:1]=none(0) when rtna; range[5:1]=none(1) when rtna; exact[6:1]=none(0) when not_rtna; opcode2_rtna[6:7]=50 when rtna;
  range[7:1]=none(1) when not_rtna; opcode2_not_rtna[8:5]=9 when not_rtna

#### F32_TO_U32

Unit `fma.32`, architecture 6.1. Match `0x700008` under mask `0x7FE008`.
- Syntax: `F32_TO_U32 {.range} {.exact} {.round} : src0`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: exact[4:1]=none(0) when rtna; range[5:1]=none(1) when rtna; exact[6:1]=none(0) when not_rtna; opcode2_rtna[6:7]=50 when rtna;
  range[7:1]=none(1) when not_rtna; opcode2_not_rtna[8:5]=9 when not_rtna

#### FABS.f32 (alias of FADD)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2C1018` under mask `0x7E7FF8`.
- Syntax: `FABS.f32 {.clamp} : src0`
- Fixed: abs0[12:1]=1; round[13:2]=0; opcode[17:6]=22; src1[3:3]=3; abs1[6:1]=0; neg0[7:1]=0; neg1[8:1]=0; widen[9:3]=0
- Fields: src0[0:3] regblock_fma_01_t; clamp[15:2] clamp_m, default none

#### FABS.f32 (alias of FMAX)

Unit `add.32`, architecture 6.1 to 7.4. Match `0x08000` under mask `0xFE7C0`.
- Syntax: `FABS.f32 {.clamp} : src0`
- Fixed: sem[13:2]=0; abs0[15:1]=1; opcode[16:4]=0; abs1[6:1]=0; neg0[7:1]=0; neg1[8:1]=0; opcode2[9:2]=0
- Fields: src0[0:3] regblock_add_t; clamp[11:2] clamp_fabs_m, default none; src1[3:3] regblock_add_t

#### FABS.v2f16 (alias of FADD)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6C1058` under mask `0x7E79F8`.
- Syntax: `FABS.v2f16 {.clamp} : src0{.swz0}`
- Fixed: swz1[11:2]=2; round[13:2]=0; opcode[17:6]=54; src1[3:3]=3; absX[6:1]=1; neg0[7:1]=0; neg1[8:1]=0
- Fields: src0[0:3] regblock_fma_01_t; clamp[15:2] clamp_m, default none; swz0[9:2] swiz_m, default h01

#### FABS.v2f16 (alias of FMAX)

Unit `add.32`, architecture 6.1 to 7.4. Match `0x80040` under mask `0xFE1C0`.
- Syntax: `FABS.v2f16 : src0{.swz}`
- Fixed: sem[13:2]=0; opcode[15:5]=16; absX[6:1]=1; neg0[7:1]=0; neg1[8:1]=0
- Fields: src0[0:3] regblock_add_t; swz (virtual) swiz_m, default h01; src1[3:3] regblock_add_t
- Computed: swz1[11:2] = first of [0 if (swz == h00); 1 if (swz == h10); 2 if (swz == h01); 3 if (swz == h11)]; swz0[9:2] = first of [0 if
  (swz == h00); 1 if (swz == h10); 2 if (swz == h01); 3 if (swz == h11)]

#### FADD.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x00000` under mask `0x00000`.
- Syntax: `FADD.f32 {.round} {.clamp} : src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fields: round (virtual) round_with_odd_m, default none; src0[0:3] regblock_add_t; widen0 (virtual) widen_f_m, default none; widen1
  (virtual) widen_f_m, default none; src1[3:3] regblock_add_t
- Computed: encoded_round[13:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rto; widen[9:2] = first of [0b00 if ((widen0 == none) && (widen1 == none)); 0b01 if ((widen0 == none) && (widen1
  == h0)); 0b10 if ((widen0 == none) && (widen1 == h1)); 0b11 if ((widen0 == h0) && (widen1 == h0))] when not_rto
- States: not_rto: round != round_odd; rto: (round == round_odd) && (widen0 == none) && (widen1 == none) && (abs0 == none) && (abs1 ==
  none) && (neg0 == none) && (neg1 == none) && (clamp == none)
- Per state: clamp[11:2] clamp_m, default none when not_rto; abs0[15:1] abs_m, default none when not_rto; opcode_not_rto[16:4]=2 when
  not_rto; abs1[6:1] abs_m, default none when not_rto; opcode_rto[6:14]=7496 when rto; neg0[7:1] negate_m, default none when not_rto;
  neg1[8:1] negate_m, default none when not_rto

#### FADD.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2C0000` under mask `0x7E0000`.
- Syntax: `FADD.f32 {.round} {.clamp} : src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode[17:6]=22
- Fields: src0[0:3] regblock_fma_01_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual) widen_f_m, default none; abs0[12:1]
  abs_m, default none; round[13:2] round_m, default none; clamp[15:2] clamp_m, default none; src1[3:3] regblock_fma_01_t; abs1[6:1] abs_m,
  default none; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default none
- Computed: widen[9:3] = first of [0b000 if ((widen0 == none) && (widen1 == none)); 0b001 if ((widen0 == none) && (widen1 == h0)); 0b010
  if ((widen0 == none) && (widen1 == h1)); 0b011 if ((widen0 == h0) && (widen1 == h0)); 0b100 if ((widen0 == h0) && (widen1 == h1)); 0b101
  if ((widen0 == h1) && (widen1 == h1)); 0b110 if ((widen0 == h0) && (widen1 == none)); 0b111 if ((widen0 == h1) && (widen1 == none))]

#### FADD.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xA0000` under mask `0xF0000`.
- Syntax: `FADD.v2f16 {.round} : src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode[16:4]=10
- Fields: src0[0:3] regblock_add_t; swz1[11:2] swiz_m, default h01; round[13:2] round_m, default none; abs0[15:1] abs_m, default none;
  src1[3:3] regblock_add_t; abs1[6:1] abs_m, default none; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default none; swz0[9:2]
  swiz_m, default h01

#### FADD.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6C0000` under mask `0x7E0000`.
- Syntax: `FADD.v2f16 {.round} {.clamp} : src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode[17:6]=54
- Fields: abs0 (virtual) abs_m, default none; abs1 (virtual) abs_m, default none; src0[0:3] regblock_fma_01_t; swz1[11:2] swiz_m, default
  h01; round[13:2] round_m, default none; clamp[15:2] clamp_m, default none; src1[3:3] regblock_fma_01_t; neg0[7:1] negate_m, default
  none; neg1[8:1] negate_m, default none; swz0[9:2] swiz_m, default h01
- Computed: src_ordering (virtual) = order(src0, src1) (SrcOrdering); absX[6:1] = first of [0 if ((abs0 == abs) && (abs1 == none) &&
  (src_ordering == gt)); 1 if ((abs0 == abs) && (abs1 == abs) && (src_ordering == gt)); 0 if ((abs0 == none) && (abs1 == none) &&
  (src_ordering != gt)); 1 if ((abs0 == abs) && (abs1 == none) && (src_ordering != gt))]

#### FADD_LSCALE.f32

Unit `fma.32`, architecture 6.2 to 7.4. Match `0x70F400` under mask `0x7FFC00`.
- Syntax: `FADD_LSCALE.f32 : src0{.abs0}{.neg0}, src1{.abs1}{.neg1}`
- Fixed: opcode[10:13]=7229
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; abs0[6:1] abs_m, default none; neg0[7:1] negate_m, default none;
  abs1[8:1] abs_m, default none; neg1[9:1] negate_m, default none

#### FADD_RSCALE.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x88000` under mask `0xE8000`.
- Syntax: `FADD_RSCALE.f32 {.special} {.round} {.clamp} : src0{.abs0}{.neg0}, src1{.abs1}{.neg1}, src2`
- Fixed: opcode2[15:1]=1; opcode[17:3]=4
- Fields: clamp (virtual) fadd_rscale_clamp_m, default none; round (virtual) fadd_rscale_round_m, default none; special (virtual)
  fadd_rscale_special_m, default none; src0[0:3] regblock_add_t; abs1[12:1] abs_m, default none; neg0[13:1] negate_m, default none;
  neg1[14:1] negate_m, default none; abs0[16:1] abs_m, default none; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t
- Computed: scmod[9:3] = first of [0 if ((clamp == none) && (special == none) && (round == none)); 2 if ((clamp == clamp_0_1) && (special
  == none) && (round == none)); 3 if ((clamp == none) && (special == n) && (round == round_na)); 4 if ((clamp == none) && (special == n)
  && (round == none)); 5 if ((clamp == none) && (special == n) && (round == round_up)); 6 if ((clamp == none) && (special == n) && (round
  == round_down)); 7 if ((clamp == none) && (special == n) && (round == round_zero))]

#### FATAN_ASSIST.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67800` under mask `0xFFF00`.
- Syntax: `FATAN_ASSIST.f16 : src0{.lane0}, src1{.lane1}`
- Fixed: opcode[12:8]=103; opcode2[8:4]=8
- Fields: src0[0:3] regblock_tbl_t; src1[3:3] regblock_tbl_t; lane1[6:1] lane16_m, default h0; lane0[7:1] lane16_m, default h0

#### FATAN_ASSIST.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67A00` under mask `0xFFFC0`.
- Syntax: `FATAN_ASSIST.f32 : src0, src1`
- Fixed: opcode[12:8]=103; opcode2[6:6]=40
- Fields: src0[0:3] regblock_tbl_t; src1[3:3] regblock_tbl_t

#### FATAN_TABLE.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67900` under mask `0xFFF00`.
- Syntax: `FATAN_TABLE.f16 : src0{.lane0}, src1{.lane1}`
- Fixed: opcode[12:8]=103; opcode2[8:4]=9
- Fields: src0[0:3] regblock_tbl_t; src1[3:3] regblock_tbl_t; lane1[6:1] lane16_m, default h0; lane0[7:1] lane16_m, default h0

#### FATAN_TABLE.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67A40` under mask `0xFFFC0`.
- Syntax: `FATAN_TABLE.f32 : src0, src1`
- Fixed: opcode[12:8]=103; opcode2[6:6]=41
- Fields: src0[0:3] regblock_tbl_t; src1[3:3] regblock_tbl_t

#### FCMP.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x30000` under mask `0xF0000`.
- Syntax: `FCMP.f32 {.result_type} {.cmpf} : src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode[16:4]=3
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; src0[0:3] regblock_add_t; widen0 (virtual)
  widen_f_m, default none; widen1 (virtual) widen_f_m, default none; abs0[11:1] abs_m, default none; abs1[12:1] abs_m, default none;
  result_type[14:2] cmp_result_m, default i1; src1[3:3] regblock_add_t; cmpf[6:3] fcmpf_full_m
- Computed: encoded_neg[13:1] = first of [0b0 if ((neg0 == none) && (neg1 == none)); 0b1 if ((neg0 == neg) && (neg1 == none))]; widen[9:2]
  = first of [0b00 if ((widen0 == none) && (widen1 == none)); 0b01 if ((widen0 == none) && (widen1 == h0)); 0b10 if ((widen0 == none) &&
  (widen1 == h1)); 0b11 if ((widen0 == h0) && (widen1 == h0))]

#### FCMP.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x240000` under mask `0x7C0000`.
- Syntax: `FCMP.f32 {.result_type} {.cmpf} : src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: opcode[18:5]=9
- Fields: src0[0:3] regblock_fma_01_t; widen0 (virtual) widen_f_m, default none; widen1 (virtual) widen_f_m, default none; abs0[12:1]
  abs_m, default none; cmpf[13:3] fcmpf_full_m; result_type[16:2] cmp_result_m, default i1; src1[3:3] regblock_fma_01_t; abs1[6:1] abs_m,
  default none; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default none
- Computed: widen[9:3] = first of [0b000 if ((widen0 == none) && (widen1 == none)); 0b001 if ((widen0 == none) && (widen1 == h0)); 0b010
  if ((widen0 == none) && (widen1 == h1)); 0b011 if ((widen0 == h0) && (widen1 == h0)); 0b100 if ((widen0 == h0) && (widen1 == h1)); 0b101
  if ((widen0 == h1) && (widen1 == h1)); 0b110 if ((widen0 == h0) && (widen1 == none)); 0b111 if ((widen0 == h1) && (widen1 == none))]

#### FCMP.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xB0000` under mask `0xF0000`.
- Syntax: `FCMP.v2f16 {.result_type} {.cmpf} : src0{.swz0}{.neg0}, src1{.swz1}{.neg1}`
- Fixed: opcode[16:4]=11
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; src0[0:3] regblock_add_t; swz1[11:2] swiz_m,
  default h01; result_type[14:2] cmp_result_m, default i1; src1[3:3] regblock_add_t; cmpf[6:3] fcmpf_full_m; swz0[9:2] swiz_m, default h01
- Computed: encoded_neg[13:1] = first of [0b0 if ((neg0 == none) && (neg1 == none)); 0b1 if ((neg0 == neg) && (neg1 == none))]

#### FCMP.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x640000` under mask `0x7C0000`.
- Syntax: `FCMP.v2f16 {.result_type} {.cmpf} : src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode[18:5]=25
- Fields: abs0 (virtual) abs_m, default none; abs1 (virtual) abs_m, default none; cmpf (virtual) fcmpf_full_m; src0[0:3]
  regblock_fma_01_t; swz1[11:2] swiz_m, default h01; result_type[16:2] cmp_result_m, default i1; src1[3:3] regblock_fma_01_t; neg0[7:1]
  negate_m, default none; neg1[8:1] negate_m, default none; swz0[9:2] swiz_m, default h01
- Computed: src_ordering (virtual) = order(src0, src1) (SrcOrdering); cmpf_with_abs_check[13:3] = first of [0 if (cmpf == eq); 1 if (cmpf
  == gt); 2 if (cmpf == ge); 3 if (cmpf == ne); 4 if (cmpf == lt); 5 if (cmpf == le); 6 if (cmpf == gtlt); 7 if ((cmpf == total) && (abs0
  == none) && (abs1 == none))]; absX[6:1] = first of [0 if ((abs0 == abs) && (abs1 == none) && (src_ordering == gt)); 1 if ((abs0 == abs)
  && (abs1 == abs) && (src_ordering == gt)); 0 if ((abs0 == none) && (abs1 == none) && (src_ordering != gt)); 1 if ((abs0 == abs) && (abs1
  == none) && (src_ordering != gt))]

#### FCOS_TABLE.u6

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67A88` under mask `0xFFFE8`.
- Syntax: `FCOS_TABLE.u6 {.offset} : src0`
- Fixed: opcode[12:8]=103; opcode3[3:1]=1; opcode2[5:7]=84
- Fields: src0[0:3] regblock_tbl_t; offset[4:1] table_offset_m, default none

#### FEXP.f32

Unit `add.32`, architecture 6.2 to 7.4. Match `0x66AC0` under mask `0xFFFC0`.
- Syntax: `FEXP.f32 : src0, src1`
- Fixed: opcode[12:8]=102; opcode2[6:6]=43
- Fields: src0[0:3] regblock_tbl_t; src1[3:3] regblock_tbl_t

#### FEXP_TABLE.u4

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67AC0` under mask `0xFFFE0`.
- Syntax: `FEXP_TABLE.u4 {.adj} : src0`
- Fixed: opcode[12:8]=103; opcode2[5:7]=86
- Fields: src0[0:3] regblock_tbl_t; adj[3:2] fexp_adj_m, default none

#### FLOGD.f32

Unit `add.32`, architecture 6.2 to 7.4. Match `0x66340` under mask `0xFFFF8`.
- Syntax: `FLOGD.f32 : src0`
- Fixed: opcode[12:8]=102; opcode2[3:9]=104
- Fields: src0[0:3] regblock_tbl_t

#### FLOG_TABLE.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67000` under mask `0xFF000`.
- Syntax: `FLOG_TABLE.f32 {.divzero} {.mode} {.precision} : src0{.abs}{.negate}{.widen}`
- Fixed: opcode[12:8]=103
- Fields: mode (virtual) table_flog_mode_m; precision (virtual) table_flog_precision_m; src0[0:3] regblock_tbl_t; widen (virtual)
  widen_f_m, default none
- Computed: mode_high_precision[3:1] = first of [0 if (mode == natural); 1 if (mode == base2)] when high_prec_widen_none;
  encoded_precision[4:1] = first of [0 if (precision == high); 1 if (precision == low)] when high_prec_widen_none; mode_normal[5:1] =
  first of [0 if (mode == base2); 1 if (mode == natural)] when normal_widen_none normal_widen_16; lane[7:1] = first of [0 if (widen ==
  h0); 1 if (widen == h1)] when red_widen_16 normal_widen_16
- States: high_prec_widen_none: (mode != red) && (widen == none) && (precision != none) && (divzero == none) && (abs == none) && (negate
  == none); normal_widen_16: (mode != red) && (widen != none) && (precision == none) && (divzero == none); normal_widen_none: (mode !=
  red) && (widen == none) && (precision == none) && (divzero == none); red_widen_16: (mode == red) && (widen != none) && (precision ==
  none); red_widen_none: (mode == red) && (widen == none) && (precision == none)
- Per state: negate[3:1] negate_m, default none when red_widen_none red_widen_16 normal_widen_none normal_widen_16; abs[4:1] abs_m,
  default none when red_widen_none red_widen_16 normal_widen_none normal_widen_16; divzero[5:1] table_divzero_m, default none when
  red_widen_none red_widen_16; opcode2_high_prec[5:7]=87 when high_prec_widen_none; halflane_widen_16[6:1]=1 when red_widen_16
  normal_widen_16; halflane_widen_none[6:1]=0 when red_widen_none normal_widen_none; opcode3[7:1]=0 when red_widen_none normal_widen_none;
  opcode2_normal[8:4]=11 when normal_widen_none normal_widen_16; opcode2_red[8:4]=3 when red_widen_none red_widen_16

#### FLSHIFT_DOUBLE.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33F800` under mask `0x7FF800`.
- Syntax: `FLSHIFT_DOUBLE.i32 : src0, src1, src2{.lane}{.bytes}`
- Fixed: opcode2[11:7]=127; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### FMA.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x000000` under mask `0x600000`.
- Syntax: `FMA.f32 {.round} {.clamp} : src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}, src2{.abs2}{.neg2}`
- Fixed: opcode[21:2]=0
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; src0[0:3] regblock_fma_01_t; widen0 (virtual)
  widen_f_m, default none; widen1 (virtual) widen_f_m, default none; abs0[12:1] abs_m, default none; round[13:2] round_m, default none;
  clamp[15:2] clamp_m, default none; neg2[18:1] negate_m, default none; abs1[19:1] abs_m, default none; abs2[20:1] abs_m, default none;
  src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: negX[17:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 0 if ((neg0 == neg) && (neg1 == neg)); 1 if ((neg0 == none) &&
  (neg1 == neg)); 1 if ((neg0 == neg) && (neg1 == none))]; widen[9:3] = first of [0b000 if ((widen0 == none) && (widen1 == none)); 0b001
  if ((widen0 == none) && (widen1 == h0)); 0b010 if ((widen0 == none) && (widen1 == h1)); 0b011 if ((widen0 == h0) && (widen1 == h0));
  0b100 if ((widen0 == h0) && (widen1 == h1)); 0b101 if ((widen0 == h1) && (widen1 == h1)); 0b110 if ((widen0 == h0) && (widen1 == none));
  0b111 if ((widen0 == h1) && (widen1 == none))]

#### FMA.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x400000` under mask `0x600000`.
- Syntax: `FMA.v2f16 {.round} {.clamp} : src0{.swz0}{.neg0}, src1{.swz1}{.neg1}, src2{.swz2}{.neg2}`
- Fixed: opcode[21:2]=2
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; src0[0:3] regblock_fma_01_t; swz1[11:2] swiz_m,
  default h01; round[13:2] round_m, default none; clamp[15:2] clamp_m, default none; neg2[18:1] negate_m, default none; swz2[19:2] swiz_m,
  default h01; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; swz0[9:2] swiz_m, default h01
- Computed: negX[17:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 0 if ((neg0 == neg) && (neg1 == neg)); 1 if ((neg0 == none) &&
  (neg1 == neg)); 1 if ((neg0 == neg) && (neg1 == none))]

#### FMAX.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x00000` under mask `0xF0600`.
- Syntax: `FMAX.f32 {.sem} {.clamp} : src0{.abs0}{.neg0}, src1{.abs1}{.neg1}`
- Fixed: opcode[16:4]=0; opcode2[9:2]=0
- Fields: src0[0:3] regblock_add_t; clamp[11:2] clamp_m, default none; sem[13:2] sem_m, default nan_suppress; abs0[15:1] abs_m, default
  none; src1[3:3] regblock_add_t; abs1[6:1] abs_m, default none; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default none

#### FMAX.f32

Unit `fma.32`, architecture 6.1. Match `0x200000` under mask `0x7E0E00`.
- Syntax: `FMAX.f32 {.sem} {.clamp} : src0{.abs0}{.neg0}, src1{.abs1}{.neg1}`
- Fixed: opcode[17:6]=16; opcode2[9:3]=0
- Fields: src0[0:3] regblock_fma_01_t; abs0[12:1] abs_m, default none; sem[13:2] sem_m, default nan_suppress; clamp[15:2] clamp_m, default
  none; src1[3:3] regblock_fma_01_t; abs1[6:1] abs_m, default none; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default none

#### FMAX.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x80000` under mask `0xF8000`.
- Syntax: `FMAX.v2f16 {.sem} : src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode[15:5]=16
- Fields: abs0 (virtual) abs_m, default none; abs1 (virtual) abs_m, default none; src0[0:3] regblock_add_t; swz1[11:2] swiz_m, default
  h01; sem[13:2] sem_m, default nan_suppress; src1[3:3] regblock_add_t; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default
  none; swz0[9:2] swiz_m, default h01
- Computed: src_ordering (virtual) = order(src0, src1) (SrcOrdering); absX[6:1] = first of [0 if ((abs0 == abs) && (abs1 == none) &&
  (src_ordering == gt)); 1 if ((abs0 == abs) && (abs1 == abs) && (src_ordering == gt)); 0 if ((abs0 == none) && (abs1 == none) &&
  (src_ordering != gt)); 1 if ((abs0 == abs) && (abs1 == none) && (src_ordering != gt))]

#### FMAX.v2f16

Unit `fma.32`, architecture 6.1. Match `0x600000` under mask `0x7E0000`.
- Syntax: `FMAX.v2f16 {.sem} {.clamp} : src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode[17:6]=48
- Fields: abs0 (virtual) abs_m, default none; abs1 (virtual) abs_m, default none; src0[0:3] regblock_fma_01_t; swz1[11:2] swiz_m, default
  h01; sem[13:2] sem_m, default nan_suppress; clamp[15:2] clamp_m, default none; src1[3:3] regblock_fma_01_t; neg0[7:1] negate_m, default
  none; neg1[8:1] negate_m, default none; swz0[9:2] swiz_m, default h01
- Computed: src_ordering (virtual) = order(src0, src1) (SrcOrdering); absX[6:1] = first of [0 if ((abs0 == abs) && (abs1 == none) &&
  (src_ordering == gt)); 1 if ((abs0 == abs) && (abs1 == abs) && (src_ordering == gt)); 0 if ((abs0 == none) && (abs1 == none) &&
  (src_ordering != gt)); 1 if ((abs0 == abs) && (abs1 == none) && (src_ordering != gt))]

#### FMA_RSCALE.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x280000` under mask `0x7C0000`.
- Syntax: `FMA_RSCALE.f32 {.special} {.round} {.clamp} : src0{.abs0}{.neg0}, src1{.neg1}, src2{.neg2}, src3`
- Fixed: opcode[18:5]=10
- Fields: clamp (virtual) fma_rscale_clamp_m; neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; round
  (virtual) fma_rscale_round_m; special (virtual) fma_rscale_special_32_m; src0[0:3] regblock_fma_01_t; abs0[15:1] abs_m, default none;
  neg2[17:1] negate_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; src3[9:3] regblock_fma_23_t
- Computed: scmod[12:3] = first of [0 if ((clamp == none) && (special == none) && (round == none)); 1 if ((clamp == clamp_0_inf) &&
  (special == none) && (round == none)); 2 if ((clamp == clamp_m1_1) && (special == none) && (round == none)); 3 if ((clamp == clamp_0_1)
  && (special == none) && (round == none)); 4 if ((clamp == none) && (special == n) && (round == none)); 5 if ((clamp == none) && (special
  == n) && (round == round_zero)); 6 if ((clamp == none) && (special == scale16) && (round == none)); 7 if ((clamp == none) && (special ==
  left) && (round == none))]; negX[16:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 0 if ((neg0 == neg) && (neg1 == neg)); 1 if
  ((neg0 == none) && (neg1 == neg)); 1 if ((neg0 == neg) && (neg1 == none))]

#### FMA_RSCALE.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x680000` under mask `0x7C0000`.
- Syntax: `FMA_RSCALE.v2f16 {.special} {.round} {.clamp} : src0{.abs0}{.neg0}, src1{.neg1}, src2{.neg2}, src3`
- Fixed: opcode[18:5]=26
- Fields: clamp (virtual) fma_rscale_clamp_m; neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; round
  (virtual) fma_rscale_round_m; special (virtual) fma_rscale_special_m; src0[0:3] regblock_fma_01_t; abs0[15:1] abs_m, default none;
  neg2[17:1] negate_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; src3[9:3] regblock_fma_23_t
- Computed: scmod[12:3] = first of [0 if ((clamp == none) && (special == none) && (round == none)); 1 if ((clamp == clamp_0_inf) &&
  (special == none) && (round == none)); 2 if ((clamp == clamp_m1_1) && (special == none) && (round == none)); 3 if ((clamp == clamp_0_1)
  && (special == none) && (round == none)); 4 if ((clamp == none) && (special == n) && (round == none)); 5 if ((clamp == none) && (special
  == n) && (round == round_zero)); 7 if ((clamp == none) && (special == left) && (round == none))]; negX[16:1] = first of [0 if ((neg0 ==
  none) && (neg1 == none)); 0 if ((neg0 == neg) && (neg1 == neg)); 1 if ((neg0 == none) && (neg1 == neg)); 1 if ((neg0 == neg) && (neg1 ==
  none))]

#### FMIN.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x10000` under mask `0xF0600`.
- Syntax: `FMIN.f32 {.sem} {.clamp} : src0{.abs0}{.neg0}, src1{.abs1}{.neg1}`
- Fixed: opcode[16:4]=1; opcode2[9:2]=0
- Fields: src0[0:3] regblock_add_t; clamp[11:2] clamp_m, default none; sem[13:2] sem_m, default nan_suppress; abs0[15:1] abs_m, default
  none; src1[3:3] regblock_add_t; abs1[6:1] abs_m, default none; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default none

#### FMIN.f32

Unit `fma.32`, architecture 6.1. Match `0x220000` under mask `0x7E0E00`.
- Syntax: `FMIN.f32 {.sem} {.clamp} : src0{.abs0}{.neg0}, src1{.abs1}{.neg1}`
- Fixed: opcode[17:6]=17; opcode2[9:3]=0
- Fields: src0[0:3] regblock_fma_01_t; abs0[12:1] abs_m, default none; sem[13:2] sem_m, default nan_suppress; clamp[15:2] clamp_m, default
  none; src1[3:3] regblock_fma_01_t; abs1[6:1] abs_m, default none; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default none

#### FMIN.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x90000` under mask `0xF8000`.
- Syntax: `FMIN.v2f16 {.sem} : src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode[15:5]=18
- Fields: abs0 (virtual) abs_m, default none; abs1 (virtual) abs_m, default none; src0[0:3] regblock_add_t; swz1[11:2] swiz_m, default
  h01; sem[13:2] sem_m, default nan_suppress; src1[3:3] regblock_add_t; neg0[7:1] negate_m, default none; neg1[8:1] negate_m, default
  none; swz0[9:2] swiz_m, default h01
- Computed: src_ordering (virtual) = order(src0, src1) (SrcOrdering); absX[6:1] = first of [0 if ((abs0 == abs) && (abs1 == none) &&
  (src_ordering == gt)); 1 if ((abs0 == abs) && (abs1 == abs) && (src_ordering == gt)); 0 if ((abs0 == none) && (abs1 == none) &&
  (src_ordering != gt)); 1 if ((abs0 == abs) && (abs1 == none) && (src_ordering != gt))]

#### FMIN.v2f16

Unit `fma.32`, architecture 6.1. Match `0x620000` under mask `0x7E0000`.
- Syntax: `FMIN.v2f16 {.sem} {.clamp} : src0{.swz0}{.abs0}{.neg0}, src1{.swz1}{.abs1}{.neg1}`
- Fixed: opcode[17:6]=49
- Fields: abs0 (virtual) abs_m, default none; abs1 (virtual) abs_m, default none; src0[0:3] regblock_fma_01_t; swz1[11:2] swiz_m, default
  h01; sem[13:2] sem_m, default nan_suppress; clamp[15:2] clamp_m, default none; src1[3:3] regblock_fma_01_t; neg0[7:1] negate_m, default
  none; neg1[8:1] negate_m, default none; swz0[9:2] swiz_m, default h01
- Computed: src_ordering (virtual) = order(src0, src1) (SrcOrdering); absX[6:1] = first of [0 if ((abs0 == abs) && (abs1 == none) &&
  (src_ordering == gt)); 1 if ((abs0 == abs) && (abs1 == abs) && (src_ordering == gt)); 0 if ((abs0 == none) && (abs1 == none) &&
  (src_ordering != gt)); 1 if ((abs0 == abs) && (abs1 == none) && (src_ordering != gt))]

#### FMUL.f32 (alias of FMA)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x0000C0` under mask `0x7001C0`.
- Syntax: `FMUL.f32 {.round} {.clamp} : src0{.widen0}{.abs0}{.neg0}, src1{.widen1}{.abs1}{.neg1}`
- Fixed: abs2[20:1]=0; opcode[21:2]=0; src2[6:3]=3
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; src0[0:3] regblock_fma_01_t; widen0 (virtual)
  widen_f_m, default none; widen1 (virtual) widen_f_m, default none; abs0[12:1] abs_m, default none; round[13:2] round_m, default none;
  clamp[15:2] clamp_m, default none; abs1[19:1] abs_m, default none; src1[3:3] regblock_fma_01_t
- Computed: negX[17:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 0 if ((neg0 == neg) && (neg1 == neg)); 1 if ((neg0 == none) &&
  (neg1 == neg)); 1 if ((neg0 == neg) && (neg1 == none))]; neg2[18:1] = first of [0 if (round == round_down); 1 if (round != round_down)];
  widen[9:3] = first of [0b000 if ((widen0 == none) && (widen1 == none)); 0b001 if ((widen0 == none) && (widen1 == h0)); 0b010 if ((widen0
  == none) && (widen1 == h1)); 0b011 if ((widen0 == h0) && (widen1 == h0)); 0b100 if ((widen0 == h0) && (widen1 == h1)); 0b101 if ((widen0
  == h1) && (widen1 == h1)); 0b110 if ((widen0 == h0) && (widen1 == none)); 0b111 if ((widen0 == h1) && (widen1 == none))]

#### FMUL.v2f16 (alias of FMA)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x5000C0` under mask `0x7801C0`.
- Syntax: `FMUL.v2f16 {.round} {.clamp} : src0{.swz0}{.neg0}, src1{.swz1}{.neg1}`
- Fixed: swz2[19:2]=2; opcode[21:2]=2; src2[6:3]=3
- Fields: neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; src0[0:3] regblock_fma_01_t; swz1[11:2] swiz_m,
  default h01; round[13:2] round_m, default none; clamp[15:2] clamp_m, default none; src1[3:3] regblock_fma_01_t; swz0[9:2] swiz_m,
  default h01
- Computed: negX[17:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 0 if ((neg0 == neg) && (neg1 == neg)); 1 if ((neg0 == none) &&
  (neg1 == neg)); 1 if ((neg0 == neg) && (neg1 == none))]; neg2[18:1] = first of [0 if (round == round_down); 1 if (round != round_down)]

#### FMUL_CSLICE

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x70D000` under mask `0x7FFE00`.
- Syntax: `FMUL_CSLICE : src0{.lane0}{.abs0}{.neg0}, src1`
- Fixed: opcode[9:14]=14440
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; lane0[6:1] lane16_m, default h0; abs0[7:1] abs_m, default none;
  neg0[8:1] negate_m, default none

#### FMUL_RSCALE.f32 (alias of FMA_RSCALE)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2A00C0` under mask `0x7E01C0`.
- Syntax: `FMUL_RSCALE.f32 {.clamp} {.special} {.round} : src0{.abs0}{.neg0}, src1{.neg1}, src3`
- Fixed: neg2[17:1]=1; opcode[18:5]=10; src2[6:3]=3
- Fields: clamp (virtual) fma_rscale_clamp_m; neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; round
  (virtual) fma_rscale_round_m; special (virtual) fma_rscale_special_32_m; src0[0:3] regblock_fma_01_t; abs0[15:1] abs_m, default none;
  src1[3:3] regblock_fma_01_t; src3[9:3] regblock_fma_23_t
- Computed: scmod[12:3] = first of [0 if ((clamp == none) && (special == none) && (round == none)); 1 if ((clamp == clamp_0_inf) &&
  (special == none) && (round == none)); 2 if ((clamp == clamp_m1_1) && (special == none) && (round == none)); 3 if ((clamp == clamp_0_1)
  && (special == none) && (round == none)); 4 if ((clamp == none) && (special == n) && (round == none)); 5 if ((clamp == none) && (special
  == n) && (round == round_zero)); 6 if ((clamp == none) && (special == scale16) && (round == none)); 7 if ((clamp == none) && (special ==
  left) && (round == none))]; negX[16:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 0 if ((neg0 == neg) && (neg1 == neg)); 1 if
  ((neg0 == none) && (neg1 == neg)); 1 if ((neg0 == neg) && (neg1 == none))]

#### FMUL_RSCALE.v2f16 (alias of FMA_RSCALE)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6A00C0` under mask `0x7E01C0`.
- Syntax: `FMUL_RSCALE.v2f16 {.clamp} {.special} {.round} : src0{.abs0}{.neg0}, src1{.neg1}, src3`
- Fixed: neg2[17:1]=1; opcode[18:5]=26; src2[6:3]=3
- Fields: clamp (virtual) fma_rscale_clamp_m; neg0 (virtual) negate_m, default none; neg1 (virtual) negate_m, default none; round
  (virtual) fma_rscale_round_m; special (virtual) fma_rscale_special_m; src0[0:3] regblock_fma_01_t; abs0[15:1] abs_m, default none;
  src1[3:3] regblock_fma_01_t; src3[9:3] regblock_fma_23_t
- Computed: scmod[12:3] = first of [0 if ((clamp == none) && (special == none) && (round == none)); 1 if ((clamp == clamp_0_inf) &&
  (special == none) && (round == none)); 2 if ((clamp == clamp_m1_1) && (special == none) && (round == none)); 3 if ((clamp == clamp_0_1)
  && (special == none) && (round == none)); 4 if ((clamp == none) && (special == n) && (round == none)); 5 if ((clamp == none) && (special
  == n) && (round == round_zero)); 7 if ((clamp == none) && (special == left) && (round == none))]; negX[16:1] = first of [0 if ((neg0 ==
  none) && (neg1 == none)); 0 if ((neg0 == neg) && (neg1 == neg)); 1 if ((neg0 == none) && (neg1 == neg)); 1 if ((neg0 == neg) && (neg1 ==
  none))]

#### FMUL_SLICE.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x70CB40` under mask `0x7FFFC0`.
- Syntax: `FMUL_SLICE.f32 : src0, src1`
- Fixed: opcode[6:17]=115501
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t

#### FNEG.f32 (alias of FADD)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2C0183` under mask `0x7E7FC7`.
- Syntax: `FNEG.f32 {.clamp} : src1`
- Fixed: src0[0:3]=3; abs0[12:1]=0; round[13:2]=0; opcode[17:6]=22; abs1[6:1]=0; neg0[7:1]=1; neg1[8:1]=1; widen[9:3]=0
- Fields: clamp[15:2] clamp_m, default none; src1[3:3] regblock_fma_01_t

#### FNEG.f32 (alias of FMAX)

Unit `add.32`, architecture 6.1 to 7.4. Match `0x00180` under mask `0xFE7C0`.
- Syntax: `FNEG.f32 {.clamp} : src1`
- Fixed: sem[13:2]=0; abs0[15:1]=0; opcode[16:4]=0; abs1[6:1]=0; neg0[7:1]=1; neg1[8:1]=1; opcode2[9:2]=0
- Fields: src0[0:3] regblock_add_t; clamp[11:2] clamp_m, default none; src1[3:3] regblock_add_t

#### FNEG.v2f16 (alias of FADD)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6C0583` under mask `0x7E67C7`.
- Syntax: `FNEG.v2f16 {.clamp} : src1{.swz1}`
- Fixed: src0[0:3]=3; round[13:2]=0; opcode[17:6]=54; absX[6:1]=0; neg0[7:1]=1; neg1[8:1]=1; swz0[9:2]=2
- Fields: swz1[11:2] swiz_m, default h01; clamp[15:2] clamp_m, default none; src1[3:3] regblock_fma_01_t

#### FNEG.v2f16 (alias of FMAX)

Unit `add.32`, architecture 6.1 to 7.4. Match `0x80180` under mask `0xFE1C0`.
- Syntax: `FNEG.v2f16 : src1{.swz}`
- Fixed: sem[13:2]=0; opcode[15:5]=16; absX[6:1]=0; neg0[7:1]=1; neg1[8:1]=1
- Fields: src0[0:3] regblock_add_t; swz (virtual) swiz_m, default h01; src1[3:3] regblock_add_t
- Computed: swz1[11:2] = first of [0 if (swz == h00); 1 if (swz == h10); 2 if (swz == h01); 3 if (swz == h11)]; swz0[9:2] = first of [0 if
  (swz == h00); 1 if (swz == h10); 2 if (swz == h01); 3 if (swz == h11)]

#### FPCLASS.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67C40` under mask `0xFFFF0`.
- Syntax: `FPCLASS.f16 : src0{.lane0}`
- Fixed: opcode[12:8]=103; opcode2[4:8]=196
- Fields: src0[0:3] regblock_tbl_t; lane0[3:1] lane16_m, default h0

#### FPCLASS.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67C50` under mask `0xFFFF8`.
- Syntax: `FPCLASS.f32 : src0`
- Fixed: opcode[12:8]=103; opcode2[3:9]=394
- Fields: src0[0:3] regblock_tbl_t

#### FPCLASS.f64

Unit `add.32`, architecture 6.1. Match `0x67C00` under mask `0xFFFC0`.
- Syntax: `FPCLASS.f64 : src0, src1`
- Fixed: opcode[12:8]=103; opcode2[6:6]=48
- Fields: src0[0:3] regblock_tbl_t; src1[3:3] regblock_tbl_t

#### FPOW_SC_APPLY

Unit `add.32`, architecture 6.1 to 7.4. Match `0x75080` under mask `0xFFFC0`.
- Syntax: `FPOW_SC_APPLY : src0, src1`
- Fixed: opcode[6:14]=7490
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t

#### FPOW_SC_DET.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67400` under mask `0xFFC00`.
- Syntax: `FPOW_SC_DET.f16 {.func} : src0{.lane0}, src1{.lane1}`
- Fixed: opcode2[10:2]=1; opcode[12:8]=103
- Fields: func (virtual) fpow_cs_det_function_m; lane1 (virtual) lane16_fpow_sc_det_m, default none; src0[0:3] regblock_tbl_t; src1[3:3]
  regblock_tbl_t; lane0[7:1] lane16_m, default h0
- Computed: lane1_float[6:1] = first of [0 if (lane1 == none); 0 if (lane1 == h0); 1 if (lane1 == h1)] when src1_float; func_float_lo[8:1]
  = first of [0 if (func == pow); 1 if (func == powr)] when src1_float; func_int_lo[8:1] = first of [0 if (func == pown); 1 if (func ==
  rootn)] when src1_int
- States: src1_float: (func == pow) || (func == powr); src1_int: (lane1 == none) && ((func == pown) || (func == rootn))
- Per state: opcode3[6:1]=0 when src1_int; func_float_hi[9:1]=0 when src1_float; func_int_hi[9:1]=1 when src1_int

#### FPOW_SC_DET.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67640` under mask `0xFFE40`.
- Syntax: `FPOW_SC_DET.f32 {.func} : src0, src1`
- Fixed: opcode[12:8]=103; opcode3[6:1]=1; opcode2[9:3]=3
- Fields: src0[0:3] regblock_tbl_t; src1[3:3] regblock_tbl_t; func[7:2] fpow_cs_det_function_m

#### FRCBRT_APPROX_A.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67200` under mask `0xFFF00`.
- Syntax: `FRCBRT_APPROX_A.f32 {.divzero} : src0{.abs}{.negate}{.widen}`
- Fixed: opcode[12:8]=103; opcode2[8:4]=2
- Fields: src0[0:3] regblock_tbl_t; widen (virtual) widen_f_m, default none; negate[3:1] negate_m, default none; abs[4:1] abs_m, default
  none; divzero[5:1] table_divzero_m
- Computed: lane[7:1] = first of [0 if (widen == h0); 1 if (widen == h1)] when widen_16
- States: widen_16: widen != none; widen_none: widen == none
- Per state: halflane_widen_16[6:1]=1 when widen_16; halflane_widen_none[6:1]=0 when widen_none; opcode3[7:1]=0 when widen_none

#### FRCBRT_APPROX_B.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67AB0` under mask `0xFFFF8`.
- Syntax: `FRCBRT_APPROX_B.f32 : src0`
- Fixed: opcode[12:8]=103; opcode2[3:9]=342
- Fields: src0[0:3] regblock_tbl_t

#### FRCBRT_APPROX_C.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67AB8` under mask `0xFFFF8`.
- Syntax: `FRCBRT_APPROX_C.f32 : src0`
- Fixed: opcode[12:8]=103; opcode2[3:9]=343
- Fields: src0[0:3] regblock_tbl_t

#### FRCP.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67080` under mask `0xFFEC0`.
- Syntax: `FRCP.f16 {.divzero} : src0{.abs}{.negate}{.lane0}`
- Fixed: opcode[12:8]=103; opcode3[6:2]=2; opcode2[9:3]=0
- Fields: src0[0:3] regblock_tbl_t; negate[3:1] negate_m, default none; abs[4:1] abs_m, default none; divzero[5:1] table_divzero_m;
  lane0[8:1] lane16_m, default h0

#### FRCP.f32

Unit `add.32`, architecture 6.2 to 7.4. Match `0x66000` under mask `0xFFFA0`.
- Syntax: `FRCP.f32 {.divzero} : src0{.abs}{.negate}{.widen}`
- Fixed: widen (virtual)=none(0); opcode[12:8]=102; divzero[5:1]=none(0); opcode3[7:1]=0; opcode2[8:4]=0
- Fields: src0[0:3] regblock_tbl_t; negate[3:1] negate_m, default none; abs[4:1] abs_m, default none
- Computed: halflane_widen_none[6:1] = first of [0 if (widen == none)]

#### FRCP_APPROX.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67000` under mask `0xFFF00`.
- Syntax: `FRCP_APPROX.f32 {.divzero} : src0{.abs}{.negate}{.widen}`
- Fixed: opcode[12:8]=103; opcode2[8:4]=0
- Fields: src0[0:3] regblock_tbl_t; widen (virtual) widen_f_m, default none; negate[3:1] negate_m, default none; abs[4:1] abs_m, default
  none; divzero[5:1] table_divzero_m
- Computed: lane[7:1] = first of [0 if (widen == h0); 1 if (widen == h1)] when widen_16
- States: widen_16: widen != none; widen_none: widen == none
- Per state: halflane_widen_16[6:1]=1 when widen_16; halflane_widen_none[6:1]=0 when widen_none; opcode3[7:1]=0 when widen_none

#### FREXPE.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C020` under mask `0xFE020`.
- Syntax: `FREXPE.f32 {.sqrt} {.log} {.neg} : src0{.widen}`
- Fixed: opcode[13:7]=30; opcode3[5:1]=1
- Fields: log (virtual) log_m, default none; src0[0:3] regblock_add_t; widen[3:2] widen_f_enc123_m, default none
- States: operation_log: (log == log) && (sqrt == none) && (neg == none); operation_not_log: log == none
- Per state: neg[6:1] negate_m, default none when operation_not_log; opcode2_log[6:7]=120 when operation_log; abs[7:1]=0 when
  operation_not_log; sqrt[8:1] sqrt_m, default none when operation_not_log; opcode2_not_log[9:4]=14 when operation_not_log

#### FREXPE.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700020` under mask `0x7FE020`.
- Syntax: `FREXPE.f32 {.sqrt} {.log} {.neg} : src0{.widen}`
- Fixed: opcode[13:10]=896; opcode3[5:1]=1
- Fields: log (virtual) log_m, default none; src0[0:3] regblock_fma_01_t; widen[3:2] widen_f_enc123_m, default none
- States: operation_log: (log == log) && (sqrt == none) && (neg == none); operation_not_log: log == none
- Per state: neg[6:1] negate_m, default none when operation_not_log; opcode2_log[6:7]=120 when operation_log; abs[7:1]=0 when
  operation_not_log; sqrt[8:1] sqrt_m, default none when operation_not_log; opcode2_not_log[9:4]=14 when operation_not_log

#### FREXPE.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C000` under mask `0xFE020`.
- Syntax: `FREXPE.v2f16 {.sqrt} {.log} {.neg} : src0{.swz}`
- Fixed: opcode[13:7]=30; opcode3[5:1]=0
- Fields: log (virtual) log_m, default none; src0[0:3] regblock_add_t; swz[3:2] swiz_m, default h01
- States: operation_log: (log == log) && (sqrt == none) && (neg == none); operation_not_log: log == none
- Per state: neg[6:1] negate_m, default none when operation_not_log; opcode2_log[6:7]=120 when operation_log; abs[7:1]=0 when
  operation_not_log; sqrt[8:1] sqrt_m, default none when operation_not_log; opcode2_not_log[9:4]=14 when operation_not_log

#### FREXPE.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700000` under mask `0x7FE020`.
- Syntax: `FREXPE.v2f16 {.sqrt} {.log} {.neg} : src0{.swz}`
- Fixed: opcode[13:10]=896; opcode3[5:1]=0
- Fields: log (virtual) log_m, default none; src0[0:3] regblock_fma_01_t; swz[3:2] swiz_m, default h01
- States: operation_log: (log == log) && (sqrt == none) && (neg == none); operation_not_log: log == none
- Per state: neg[6:1] negate_m, default none when operation_not_log; opcode2_log[6:7]=120 when operation_log; abs[7:1]=0 when
  operation_not_log; sqrt[8:1] sqrt_m, default none when operation_not_log; opcode2_not_log[9:4]=14 when operation_not_log

#### FREXPM.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C020` under mask `0xFE020`.
- Syntax: `FREXPM.f32 {.sqrt} {.log} : src0{.widen}{.abs}{.neg}`
- Fixed: opcode[13:7]=30; opcode3[5:1]=1
- Fields: log (virtual) log_m, default none; src0[0:3] regblock_add_t; widen[3:2] widen_f_enc123_m, default none; abs[6:1] abs_m, default
  none
- States: operation_log: (log == log) && (sqrt == none); operation_not_log: (log == none) && (neg == none)
- Per state: neg[7:1] negate_m, default none when operation_log; sqrt[7:1] sqrt_m, default none when operation_not_log;
  opcode2_log[8:5]=26 when operation_log; opcode2_not_log[8:5]=27 when operation_not_log

#### FREXPM.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700020` under mask `0x7FE020`.
- Syntax: `FREXPM.f32 {.sqrt} {.log} : src0{.widen}{.abs}{.neg}`
- Fixed: opcode[13:10]=896; opcode3[5:1]=1
- Fields: log (virtual) log_m, default none; src0[0:3] regblock_fma_01_t; widen[3:2] widen_f_enc123_m, default none; abs[6:1] abs_m,
  default none
- States: operation_log: (log == log) && (sqrt == none); operation_not_log: (log == none) && (neg == none)
- Per state: neg[7:1] negate_m, default none when operation_log; sqrt[7:1] sqrt_m, default none when operation_not_log;
  opcode2_log[8:5]=26 when operation_log; opcode2_not_log[8:5]=27 when operation_not_log

#### FREXPM.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C000` under mask `0xFE020`.
- Syntax: `FREXPM.v2f16 {.sqrt} {.log} : src0{.swz}{.abs}{.neg}`
- Fixed: opcode[13:7]=30; opcode3[5:1]=0
- Fields: log (virtual) log_m, default none; src0[0:3] regblock_add_t; swz[3:2] swiz_m, default h01; abs[6:1] abs_m, default none
- States: operation_log: (log == log) && (sqrt == none); operation_not_log: (log == none) && (neg == none)
- Per state: neg[7:1] negate_m, default none when operation_log; sqrt[7:1] sqrt_m, default none when operation_not_log;
  opcode2_log[8:5]=26 when operation_log; opcode2_not_log[8:5]=27 when operation_not_log

#### FREXPM.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700000` under mask `0x7FE020`.
- Syntax: `FREXPM.v2f16 {.sqrt} {.log} : src0{.swz}{.abs}{.neg}`
- Fixed: opcode[13:10]=896; opcode3[5:1]=0
- Fields: log (virtual) log_m, default none; src0[0:3] regblock_fma_01_t; swz[3:2] swiz_m, default h01; abs[6:1] abs_m, default none
- States: operation_log: (log == log) && (sqrt == none); operation_not_log: (log == none) && (neg == none)
- Per state: neg[7:1] negate_m, default none when operation_log; sqrt[7:1] sqrt_m, default none when operation_not_log;
  opcode2_log[8:5]=26 when operation_log; opcode2_not_log[8:5]=27 when operation_not_log

#### FROUND.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3E820` under mask `0xFF860`.
- Syntax: `FROUND.f32 {.exact} {.round} : src0{.abs}{.neg}{.widen}`
- Fixed: opcode[11:9]=125; opcode2[5:1]=1; exact[6:1]=none(0)
- Fields: src0[0:3] regblock_add_t; widen[3:2] widen_f_enc123_m, default none; abs[7:1] abs_m, default none; neg[8:1] negate_m, default
  none; round[9:2] round_m, default none

#### FROUND.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x000020` under mask `0x000060`.
- Syntax: `FROUND.f32 {.exact} {.round} : src0{.abs}{.neg}{.widen}`
- Fixed: opcode2[5:1]=1; exact[6:1]=none(0)
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t; widen[3:2] widen_f_enc123_m, default none; abs[7:1]
  abs_m, default none; neg[8:1] negate_m, default none
- Computed: encoded_round[9:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode_not_rtna[11:12]=3608 when not_rtna; opcode_rtna[9:14]=14395 when rtna

#### FROUND.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3E800` under mask `0xFF860`.
- Syntax: `FROUND.v2f16 {.exact} {.round} : src0{.abs}{.neg}{.swz}`
- Fixed: opcode[11:9]=125; opcode2[5:1]=0; exact[6:1]=none(0)
- Fields: src0[0:3] regblock_add_t; swz[3:2] swiz_m, default h01; abs[7:1] abs_m, default none; neg[8:1] negate_m, default none;
  round[9:2] round_m, default none

#### FROUND.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x000000` under mask `0x000060`.
- Syntax: `FROUND.v2f16 {.exact} {.round} : src0{.abs}{.neg}{.swz}`
- Fixed: opcode2[5:1]=0; exact[6:1]=none(0)
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t; swz[3:2] swiz_m, default h01; abs[7:1] abs_m,
  default none; neg[8:1] negate_m, default none
- Computed: encoded_round[9:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode_not_rtna[11:12]=3608 when not_rtna; opcode_rtna[9:14]=14395 when rtna

#### FRSHIFT_DOUBLE.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33F000` under mask `0x7FF800`.
- Syntax: `FRSHIFT_DOUBLE.i32 : src0, src1, src2{.lane}{.bytes}`
- Fixed: opcode2[11:7]=126; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### FRSQ.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67280` under mask `0xFFEC0`.
- Syntax: `FRSQ.f16 {.divzero} : src0{.abs}{.negate}{.lane0}`
- Fixed: opcode[12:8]=103; opcode3[6:2]=2; opcode2[9:3]=1
- Fields: src0[0:3] regblock_tbl_t; negate[3:1] negate_m, default none; abs[4:1] abs_m, default none; divzero[5:1] table_divzero_m;
  lane0[8:1] lane16_m, default h0

#### FRSQ.f32

Unit `add.32`, architecture 6.2 to 7.4. Match `0x66100` under mask `0xFFFA0`.
- Syntax: `FRSQ.f32 {.divzero} : src0{.abs}{.negate}{.widen}`
- Fixed: widen (virtual)=none(0); opcode[12:8]=102; divzero[5:1]=none(0); opcode3[7:1]=0; opcode2_widen_16[8:4]=1
- Fields: src0[0:3] regblock_tbl_t; negate[3:1] negate_m, default none; abs[4:1] abs_m, default none
- Computed: halflane_widen_none[6:1] = first of [0 if (widen == none)]

#### FRSQ_APPROX.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67100` under mask `0xFFF00`.
- Syntax: `FRSQ_APPROX.f32 {.divzero} : src0{.abs}{.negate}{.widen}`
- Fixed: opcode[12:8]=103; opcode2_widen_16[8:4]=1
- Fields: src0[0:3] regblock_tbl_t; widen (virtual) widen_f_m, default none; negate[3:1] negate_m, default none; abs[4:1] abs_m, default
  none; divzero[5:1] table_divzero_m
- Computed: lane[7:1] = first of [0 if (widen == h0); 1 if (widen == h1)] when widen_16
- States: widen_16: widen != none; widen_none: widen == none
- Per state: halflane_widen_16[6:1]=1 when widen_16; halflane_widen_none[6:1]=0 when widen_none; opcode3[7:1]=0 when widen_none

#### FSINCOS_OFFSET.u6

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67AA0` under mask `0xFFFF0`.
- Syntax: `FSINCOS_OFFSET.u6 {.scale} : src0`
- Fixed: opcode[12:8]=103; opcode2[4:8]=170
- Fields: src0[0:3] regblock_tbl_t; scale[3:1] table_scale_m

#### FSIN_TABLE.u6

Unit `add.32`, architecture 6.1 to 7.4. Match `0x67A80` under mask `0xFFFE8`.
- Syntax: `FSIN_TABLE.u6 {.offset} : src0`
- Fixed: opcode[12:8]=103; opcode3[3:1]=0; opcode2[5:7]=84
- Fields: src0[0:3] regblock_tbl_t; offset[4:1] table_offset_m, default none

#### HADD.s32

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC640` under mask `0xFEFC0`.
- Syntax: `HADD.s32 {.round} : src0, src1`
- Fixed: opcode2[13:1]=0; opcode[14:6]=47; opcode4[6:1]=1; unsigned[7:1]=0; opcode3[8:1]=0; mode[9:3]=3
- Fields: src0[0:3] regblock_add_t; round[12:1] hadd_round_m, default round_down; src1[3:3] regblock_add_t

#### HADD.s32

Unit `fma.32`, architecture 6.1. Match `0x67C640` under mask `0x7FEFC0`.
- Syntax: `HADD.s32 {.round} : src0, src1`
- Fixed: opcode2[13:1]=0; opcode[14:9]=415; opcode4[6:1]=1; unsigned[7:1]=0; opcode3[8:1]=0; mode[9:3]=3
- Fields: src0[0:3] regblock_fma_01_t; round[12:1] hadd_round_m, default round_down; src1[3:3] regblock_fma_01_t

#### HADD.u32

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC6C0` under mask `0xFEFC0`.
- Syntax: `HADD.u32 {.round} : src0, src1`
- Fixed: opcode2[13:1]=0; opcode[14:6]=47; opcode4[6:1]=1; unsigned[7:1]=1; opcode3[8:1]=0; mode[9:3]=3
- Fields: src0[0:3] regblock_add_t; round[12:1] hadd_round_m, default round_down; src1[3:3] regblock_add_t

#### HADD.u32

Unit `fma.32`, architecture 6.1. Match `0x67C6C0` under mask `0x7FEFC0`.
- Syntax: `HADD.u32 {.round} : src0, src1`
- Fixed: opcode2[13:1]=0; opcode[14:9]=415; opcode4[6:1]=1; unsigned[7:1]=1; opcode3[8:1]=0; mode[9:3]=3
- Fields: src0[0:3] regblock_fma_01_t; round[12:1] hadd_round_m, default round_down; src1[3:3] regblock_fma_01_t

#### HADD.v2s16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC840` under mask `0xFE9C0`.
- Syntax: `HADD.v2s16 {.round} : src0{.swap0}, src1{.swap1}`
- Fixed: mode[11:1]=1; opcode2[13:1]=0; opcode[14:6]=47; opcode4[6:1]=1; unsigned[7:1]=0; opcode3[8:1]=0
- Fields: src0[0:3] regblock_add_t; swap0[10:1] swap_m, default h01; round[12:1] hadd_round_m, default round_down; src1[3:3]
  regblock_add_t; swap1[9:1] swap_m, default h01

#### HADD.v2s16

Unit `fma.32`, architecture 6.1. Match `0x67C840` under mask `0x7FE9C0`.
- Syntax: `HADD.v2s16 {.round} : src0{.swap0}, src1{.swap1}`
- Fixed: mode[11:1]=1; opcode2[13:1]=0; opcode[14:9]=415; opcode4[6:1]=1; unsigned[7:1]=0; opcode3[8:1]=0
- Fields: src0[0:3] regblock_fma_01_t; swap0[10:1] swap_m, default h01; round[12:1] hadd_round_m, default round_down; src1[3:3]
  regblock_fma_01_t; swap1[9:1] swap_m, default h01

#### HADD.v2u16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC8C0` under mask `0xFE9C0`.
- Syntax: `HADD.v2u16 {.round} : src0{.swap0}, src1{.swap1}`
- Fixed: mode[11:1]=1; opcode2[13:1]=0; opcode[14:6]=47; opcode4[6:1]=1; unsigned[7:1]=1; opcode3[8:1]=0
- Fields: src0[0:3] regblock_add_t; swap0[10:1] swap_m, default h01; round[12:1] hadd_round_m, default round_down; src1[3:3]
  regblock_add_t; swap1[9:1] swap_m, default h01

#### HADD.v2u16

Unit `fma.32`, architecture 6.1. Match `0x67C8C0` under mask `0x7FE9C0`.
- Syntax: `HADD.v2u16 {.round} : src0{.swap0}, src1{.swap1}`
- Fixed: mode[11:1]=1; opcode2[13:1]=0; opcode[14:9]=415; opcode4[6:1]=1; unsigned[7:1]=1; opcode3[8:1]=0
- Fields: src0[0:3] regblock_fma_01_t; swap0[10:1] swap_m, default h01; round[12:1] hadd_round_m, default round_down; src1[3:3]
  regblock_fma_01_t; swap1[9:1] swap_m, default h01

#### HADD.v4s8

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC440` under mask `0xFEFC0`.
- Syntax: `HADD.v4s8 {.round} : src0, src1`
- Fixed: opcode2[13:1]=0; opcode[14:6]=47; opcode4[6:1]=1; unsigned[7:1]=0; opcode3[8:1]=0; mode[9:3]=2
- Fields: src0[0:3] regblock_add_t; round[12:1] hadd_round_m, default round_down; src1[3:3] regblock_add_t

#### HADD.v4s8

Unit `fma.32`, architecture 6.1. Match `0x67C440` under mask `0x7FEFC0`.
- Syntax: `HADD.v4s8 {.round} : src0, src1`
- Fixed: opcode2[13:1]=0; opcode[14:9]=415; opcode4[6:1]=1; unsigned[7:1]=0; opcode3[8:1]=0; mode[9:3]=2
- Fields: src0[0:3] regblock_fma_01_t; round[12:1] hadd_round_m, default round_down; src1[3:3] regblock_fma_01_t

#### HADD.v4u8

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC4C0` under mask `0xFEFC0`.
- Syntax: `HADD.v4u8 {.round} : src0, src1`
- Fixed: opcode2[13:1]=0; opcode[14:6]=47; opcode4[6:1]=1; unsigned[7:1]=1; opcode3[8:1]=0; mode[9:3]=2
- Fields: src0[0:3] regblock_add_t; round[12:1] hadd_round_m, default round_down; src1[3:3] regblock_add_t

#### HADD.v4u8

Unit `fma.32`, architecture 6.1. Match `0x67C4C0` under mask `0x7FEFC0`.
- Syntax: `HADD.v4u8 {.round} : src0, src1`
- Fixed: opcode2[13:1]=0; opcode[14:9]=415; opcode4[6:1]=1; unsigned[7:1]=1; opcode3[8:1]=0; mode[9:3]=2
- Fields: src0[0:3] regblock_fma_01_t; round[12:1] hadd_round_m, default round_down; src1[3:3] regblock_fma_01_t

#### IABS.s32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3DEA0` under mask `0xFFFF8`.
- Syntax: `IABS.s32 : src0`
- Fixed: opcode[13:7]=30; opcode3[3:3]=4; opcode2[6:7]=122
- Fields: src0[0:3] regblock_add_t

#### IABS.s32

Unit `fma.32`, architecture 6.1. Match `0x701EA0` under mask `0x7FFFF8`.
- Syntax: `IABS.s32 : src0`
- Fixed: opcode[13:10]=896; opcode3[3:3]=4; opcode2[6:7]=122
- Fields: src0[0:3] regblock_fma_01_t

#### IABS.v2s16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3DE88` under mask `0xFFFC8`.
- Syntax: `IABS.v2s16 : src0{.swz}`
- Fixed: opcode[13:7]=30; opcode3[3:1]=1; opcode2[6:7]=122
- Fields: src0[0:3] regblock_add_t; swz[4:2] swiz_m, default h01

#### IABS.v2s16

Unit `fma.32`, architecture 6.1. Match `0x701E88` under mask `0x7FFFC8`.
- Syntax: `IABS.v2s16 : src0{.swz}`
- Fixed: opcode[13:10]=896; opcode3[3:1]=1; opcode2[6:7]=122
- Fields: src0[0:3] regblock_fma_01_t; swz[4:2] swiz_m, default h01

#### IABS.v4s8

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3DEB0` under mask `0xFFFF8`.
- Syntax: `IABS.v4s8 : src0`
- Fixed: opcode[13:7]=30; opcode3[3:3]=6; opcode2[6:7]=122
- Fields: src0[0:3] regblock_add_t

#### IABS.v4s8

Unit `fma.32`, architecture 6.1. Match `0x701EB0` under mask `0x7FFFF8`.
- Syntax: `IABS.v4s8 : src0`
- Fixed: opcode[13:10]=896; opcode3[3:3]=6; opcode2[6:7]=122
- Fields: src0[0:3] regblock_fma_01_t

#### IADD.i32 (alias of IADDC)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x27FCC0` under mask `0x7FFFC0`.
- Syntax: `IADD.i32 : src0, src1`
- Fixed: src2[6:3]=3; opcode[9:14]=5118
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t

#### IADD.i32 (alias of IADD.s32)

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC600` under mask `0xFFFC0`.
- Syntax: `IADD.i32 : src0, src1`
- Fixed: subtract[12:1]=0; widen_or_replicate_none[13:1]=0; opcode[14:6]=47; replicate_none[6:1]=0; unsigned[7:1]=0; saturate[8:1]=0;
  opcode2[9:3]=3
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t

#### IADD.s32

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC000` under mask `0xFD0C0`.
- Syntax: `IADD.s32 {.saturate} : src0, src1{.lanes1}`
- Fixed: subtract[12:1]=0; opcode[14:6]=47; replicate_none[6:1]=0; unsigned[7:1]=0
- Fields: lanes1 (virtual) widen_imad_iadd32_m, default none; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; saturate[8:1] saturate_m
- Computed: mode_widen_16[9:1] = first of [0 if (lanes1 == h0); 1 if (lanes1 == h1)] when widen_16; mode_widen_8[9:2] = first of [0 if
  (lanes1 == b0); 1 if (lanes1 == b1); 2 if (lanes1 == b2); 3 if (lanes1 == b3)] when widen_8
- States: widen_16: (lanes1 == h0) || (lanes1 == h1); widen_8: (lanes1 == b0) || (lanes1 == b1) || (lanes1 == b2) || (lanes1 == b3);
  widen_none: lanes1 == none
- Per state: opcode2_widen_16[10:2]=3 when widen_16; opcode2_widen_8[11:1]=0 when widen_8; widen_or_replicate[13:1]=1 when widen_8
  widen_16; widen_or_replicate_none[13:1]=0 when widen_none; opcode2_widen_none[9:3]=3 when widen_none

#### IADD.s32

Unit `fma.32`, architecture 6.1. Match `0x67C000` under mask `0x7FD0C0`.
- Syntax: `IADD.s32 {.saturate} : src0, src1{.lanes1}`
- Fixed: subtract[12:1]=0; opcode[14:9]=415; replicate_none[6:1]=0; unsigned[7:1]=0
- Fields: lanes1 (virtual) widen_imad_iadd32_m, default none; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; saturate[8:1]
  saturate_m
- Computed: mode_widen_16[9:1] = first of [0 if (lanes1 == h0); 1 if (lanes1 == h1)] when widen_16; mode_widen_8[9:2] = first of [0 if
  (lanes1 == b0); 1 if (lanes1 == b1); 2 if (lanes1 == b2); 3 if (lanes1 == b3)] when widen_8
- States: widen_16: (lanes1 == h0) || (lanes1 == h1); widen_8: (lanes1 == b0) || (lanes1 == b1) || (lanes1 == b2) || (lanes1 == b3);
  widen_none: lanes1 == none
- Per state: opcode2_widen_16[10:2]=3 when widen_16; opcode2_widen_8[11:1]=0 when widen_8; widen_or_replicate[13:1]=1 when widen_8
  widen_16; widen_or_replicate_none[13:1]=0 when widen_none; opcode2_widen_none[9:3]=3 when widen_none

#### IADD.u32

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC000` under mask `0xFD040`.
- Syntax: `IADD.u32 {.saturate} : src0, src1{.lanes1}`
- Fixed: subtract[12:1]=0; opcode[14:6]=47; replicate_none[6:1]=0
- Fields: lanes1 (virtual) widen_imad_iadd32_m, default none; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; saturate[8:1] saturate_m
- Computed: unsigned[7:1] = first of [0 if ((saturate == none) && (lanes1 == none)); 1 if ((saturate == sat) || (lanes1 != none))];
  mode_widen_16[9:1] = first of [0 if (lanes1 == h0); 1 if (lanes1 == h1)] when widen_16; mode_widen_8[9:2] = first of [0 if (lanes1 ==
  b0); 1 if (lanes1 == b1); 2 if (lanes1 == b2); 3 if (lanes1 == b3)] when widen_8
- States: widen_16: (lanes1 == h0) || (lanes1 == h1); widen_8: (lanes1 == b0) || (lanes1 == b1) || (lanes1 == b2) || (lanes1 == b3);
  widen_none: lanes1 == none
- Per state: opcode2_widen_16[10:2]=3 when widen_16; opcode2_widen_8[11:1]=0 when widen_8; widen_or_replicate[13:1]=1 when widen_8
  widen_16; widen_or_replicate_none[13:1]=0 when widen_none; opcode2_widen_none[9:3]=3 when widen_none

#### IADD.u32

Unit `fma.32`, architecture 6.1. Match `0x67C080` under mask `0x7FD0C0`.
- Syntax: `IADD.u32 {.saturate} : src0, src1{.lanes1}`
- Fixed: subtract[12:1]=0; opcode[14:9]=415; replicate_none[6:1]=0; unsigned[7:1]=1
- Fields: lanes1 (virtual) widen_imad_iadd32_m, default none; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; saturate[8:1]
  saturate_m
- Computed: mode_widen_16[9:1] = first of [0 if (lanes1 == h0); 1 if (lanes1 == h1)] when widen_16; mode_widen_8[9:2] = first of [0 if
  (lanes1 == b0); 1 if (lanes1 == b1); 2 if (lanes1 == b2); 3 if (lanes1 == b3)] when widen_8
- States: widen_16: (lanes1 == h0) || (lanes1 == h1); widen_8: (lanes1 == b0) || (lanes1 == b1) || (lanes1 == b2) || (lanes1 == b3);
  widen_none: lanes1 == none
- Per state: opcode2_widen_16[10:2]=3 when widen_16; opcode2_widen_8[11:1]=0 when widen_8; widen_or_replicate[13:1]=1 when widen_8
  widen_16; widen_or_replicate_none[13:1]=0 when widen_none; opcode2_widen_none[9:3]=3 when widen_none

#### IADD.v2i16 (alias of IADD.v2s16)

Unit `fma.32`, architecture 6.1. Match `0x67C800` under mask `0x7FF9C0`.
- Syntax: `IADD.v2i16 : src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[11:1]=1; subtract[12:1]=0; widen_or_replicate_none[13:1]=0; opcode[14:9]=415; replicate_none[6:1]=0; unsigned[7:1]=0;
  saturate[8:1]=0
- Fields: src0[0:3] regblock_fma_01_t; lanes0[10:1] swap_m, default h01; src1[3:3] regblock_fma_01_t; lanes1[9:1] swap_m, default h01

#### IADD.v2i16 (alias of IADD.v2s16)

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC800` under mask `0xFF9C0`.
- Syntax: `IADD.v2i16 : src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[11:1]=1; subtract[12:1]=0; widen_or_replicate_none[13:1]=0; opcode[14:6]=47; replicate_none[6:1]=0; unsigned[7:1]=0;
  saturate[8:1]=0
- Fields: src0[0:3] regblock_add_t; lanes0[10:1] swap_m, default h01; src1[3:3] regblock_add_t; lanes1[9:1] swap_m, default h01

#### IADD.v2s16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC000` under mask `0xFD080`.
- Syntax: `IADD.v2s16 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: subtract[12:1]=0; opcode[14:6]=47; unsigned[7:1]=0
- Fields: lanes0 (virtual) swap_m, default h01; lanes1 (virtual) swiz_widen_16_m, default h01; src0[0:3] regblock_add_t; src1[3:3]
  regblock_add_t; saturate[8:1] saturate_m
- Computed: mode0_swizzle[10:1] = first of [0 if (lanes0 == h01); 1 if (lanes0 == h10)] when swizzling; mode1_swizzle[9:1] = first of [0
  if (lanes1 == h01); 1 if (lanes1 == h10)] when swizzling; mode_replicate[9:1] = first of [0 if (lanes1 == h00); 1 if (lanes1 == h11)]
  when replicating; mode_widen[9:1] = first of [0 if (lanes1 == b01); 1 if (lanes1 == b23)] when widening
- States: replicating: (lanes0 == h01) && ((lanes1 == h00) || (lanes1 == h11)); swizzling: ((lanes0 == h01) || (lanes0 == h10)) &&
  ((lanes1 == h01) || (lanes1 == h10)); widening: (lanes0 == h01) && ((lanes1 == b01) || (lanes1 == b23))
- Per state: opcode2_replicate[10:2]=3 when replicating; opcode2_widen[10:2]=2 when widening; opcode2_swizzle[11:1]=1 when swizzling;
  widen_or_replicate[13:1]=1 when widening replicating; widen_or_replicate_none[13:1]=0 when swizzling; replicate[6:1]=1 when replicating;
  replicate_none[6:1]=0 when swizzling widening

#### IADD.v2s16

Unit `fma.32`, architecture 6.1. Match `0x67C000` under mask `0x7FD080`.
- Syntax: `IADD.v2s16 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: subtract[12:1]=0; opcode[14:9]=415; unsigned[7:1]=0
- Fields: lanes0 (virtual) swap_m, default h01; lanes1 (virtual) swiz_widen_16_m, default h01; src0[0:3] regblock_fma_01_t; src1[3:3]
  regblock_fma_01_t; saturate[8:1] saturate_m
- Computed: mode0_swizzle[10:1] = first of [0 if (lanes0 == h01); 1 if (lanes0 == h10)] when swizzling; mode1_swizzle[9:1] = first of [0
  if (lanes1 == h01); 1 if (lanes1 == h10)] when swizzling; mode_replicate[9:1] = first of [0 if (lanes1 == h00); 1 if (lanes1 == h11)]
  when replicating; mode_widen[9:1] = first of [0 if (lanes1 == b01); 1 if (lanes1 == b23)] when widening
- States: replicating: (lanes0 == h01) && ((lanes1 == h00) || (lanes1 == h11)); swizzling: ((lanes0 == h01) || (lanes0 == h10)) &&
  ((lanes1 == h01) || (lanes1 == h10)); widening: (lanes0 == h01) && ((lanes1 == b01) || (lanes1 == b23))
- Per state: opcode2_replicate[10:2]=3 when replicating; opcode2_widen[10:2]=2 when widening; opcode2_swizzle[11:1]=1 when swizzling;
  widen_or_replicate[13:1]=1 when widening replicating; widen_or_replicate_none[13:1]=0 when swizzling; replicate[6:1]=1 when replicating;
  replicate_none[6:1]=0 when swizzling widening

#### IADD.v2u16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC000` under mask `0xFD000`.
- Syntax: `IADD.v2u16 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: subtract[12:1]=0; opcode[14:6]=47
- Fields: lanes0 (virtual) swap_m, default h01; lanes1 (virtual) swiz_widen_16_m, default h01; src0[0:3] regblock_add_t; src1[3:3]
  regblock_add_t; saturate[8:1] saturate_m
- Computed: mode0_swizzle[10:1] = first of [0 if (lanes0 == h01); 1 if (lanes0 == h10)] when swizzling; unsigned[7:1] = first of [0 if
  ((saturate == none) && (lanes1 != b01) && (lanes1 != b23)); 1 if ((saturate == sat) || (lanes1 == b01) || (lanes1 == b23))];
  mode1_swizzle[9:1] = first of [0 if (lanes1 == h01); 1 if (lanes1 == h10)] when swizzling; mode_replicate[9:1] = first of [0 if (lanes1
  == h00); 1 if (lanes1 == h11)] when replicating; mode_widen[9:1] = first of [0 if (lanes1 == b01); 1 if (lanes1 == b23)] when widening
- States: replicating: (lanes0 == h01) && ((lanes1 == h00) || (lanes1 == h11)); swizzling: ((lanes0 == h01) || (lanes0 == h10)) &&
  ((lanes1 == h01) || (lanes1 == h10)); widening: (lanes0 == h01) && ((lanes1 == b01) || (lanes1 == b23))
- Per state: opcode2_replicate[10:2]=3 when replicating; opcode2_widen[10:2]=2 when widening; opcode2_swizzle[11:1]=1 when swizzling;
  widen_or_replicate[13:1]=1 when widening replicating; widen_or_replicate_none[13:1]=0 when swizzling; replicate[6:1]=1 when replicating;
  replicate_none[6:1]=0 when swizzling widening

#### IADD.v2u16

Unit `fma.32`, architecture 6.1. Match `0x67C000` under mask `0x7FD000`.
- Syntax: `IADD.v2u16 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: subtract[12:1]=0; opcode[14:9]=415
- Fields: lanes0 (virtual) swap_m, default h01; lanes1 (virtual) swiz_widen_16_m, default h01; src0[0:3] regblock_fma_01_t; src1[3:3]
  regblock_fma_01_t; saturate[8:1] saturate_m
- Computed: mode0_swizzle[10:1] = first of [0 if (lanes0 == h01); 1 if (lanes0 == h10)] when swizzling; unsigned[7:1] = first of [0 if
  ((saturate == none) && (lanes1 != b01) && (lanes1 != b23)); 1 if ((saturate == sat) || (lanes1 == b01) || (lanes1 == b23))];
  mode1_swizzle[9:1] = first of [0 if (lanes1 == h01); 1 if (lanes1 == h10)] when swizzling; mode_replicate[9:1] = first of [0 if (lanes1
  == h00); 1 if (lanes1 == h11)] when replicating; mode_widen[9:1] = first of [0 if (lanes1 == b01); 1 if (lanes1 == b23)] when widening
- States: replicating: (lanes0 == h01) && ((lanes1 == h00) || (lanes1 == h11)); swizzling: ((lanes0 == h01) || (lanes0 == h10)) &&
  ((lanes1 == h01) || (lanes1 == h10)); widening: (lanes0 == h01) && ((lanes1 == b01) || (lanes1 == b23))
- Per state: opcode2_replicate[10:2]=3 when replicating; opcode2_widen[10:2]=2 when widening; opcode2_swizzle[11:1]=1 when swizzling;
  widen_or_replicate[13:1]=1 when widening replicating; widen_or_replicate_none[13:1]=0 when swizzling; replicate[6:1]=1 when replicating;
  replicate_none[6:1]=0 when swizzling widening

#### IADD.v4i8 (alias of IADD.v4s8)

Unit `fma.32`, architecture 6.1. Match `0x67C000` under mask `0x7FF1C0`.
- Syntax: `IADD.v4i8 : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); lanes1 (virtual)=b0123(0); subtract[12:1]=0; widen_or_replicate_none[13:1]=0; opcode[14:9]=415;
  replicate_none[6:1]=0; unsigned[7:1]=0; saturate[8:1]=0
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t
- Computed: mode[9:3] = first of [0b010 if ((lanes0 == b0123) && (lanes1 == b0123))]

#### IADD.v4i8 (alias of IADD.v4s8)

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC000` under mask `0xFF1C0`.
- Syntax: `IADD.v4i8 : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); lanes1 (virtual)=b0123(0); subtract[12:1]=0; widen_or_replicate_none[13:1]=0; opcode[14:6]=47;
  replicate_none[6:1]=0; unsigned[7:1]=0; saturate[8:1]=0
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t
- Computed: mode[9:3] = first of [0b010 if ((lanes0 == b0123) && (lanes1 == b0123))]

#### IADD.v4s8

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC000` under mask `0xFD080`.
- Syntax: `IADD.v4s8 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); subtract[12:1]=0; opcode[14:6]=47; unsigned[7:1]=0
- Fields: lanes1 (virtual) swiz8_iadd_m, default b0123; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; saturate[8:1] saturate_m
- Computed: mode_replicate_double[9:1] = first of [0 if (lanes1 == b0101); 1 if (lanes1 == b2323)] when double_lane_replication;
  mode_replicate_single[9:2] = first of [0 if (lanes1 == b0000); 1 if (lanes1 == b1111); 2 if (lanes1 == b2222); 3 if (lanes1 == b3333)]
  when single_lane_replication
- States: double_lane_replication: (lanes0 == b0123) && ((lanes1 == b0101) || (lanes1 == b2323)); no_replication: (lanes0 == b0123) &&
  (lanes1 == b0123); single_lane_replication: (lanes0 == b0123) && ((lanes1 == b0000) || (lanes1 == b1111) || (lanes1 == b2222) || (lanes1
  == b3333))
- Per state: opcode2_replicate_double[10:2]=2 when double_lane_replication; opcode2_replicate_single[11:1]=0 when single_lane_replication;
  widen_or_replicate[13:1]=1 when single_lane_replication double_lane_replication; widen_or_replicate_none[13:1]=0 when no_replication;
  replicate[6:1]=1 when single_lane_replication double_lane_replication; replicate_none[6:1]=0 when no_replication;
  opcode2_replicate_none[9:3]=2 when no_replication

#### IADD.v4s8

Unit `fma.32`, architecture 6.1. Match `0x67C000` under mask `0x7FD080`.
- Syntax: `IADD.v4s8 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); subtract[12:1]=0; opcode[14:9]=415; unsigned[7:1]=0
- Fields: lanes1 (virtual) swiz8_iadd_m, default b0123; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; saturate[8:1] saturate_m
- Computed: mode_replicate_double[9:1] = first of [0 if (lanes1 == b0101); 1 if (lanes1 == b2323)] when double_lane_replication;
  mode_replicate_single[9:2] = first of [0 if (lanes1 == b0000); 1 if (lanes1 == b1111); 2 if (lanes1 == b2222); 3 if (lanes1 == b3333)]
  when single_lane_replication
- States: double_lane_replication: (lanes0 == b0123) && ((lanes1 == b0101) || (lanes1 == b2323)); no_replication: (lanes0 == b0123) &&
  (lanes1 == b0123); single_lane_replication: (lanes0 == b0123) && ((lanes1 == b0000) || (lanes1 == b1111) || (lanes1 == b2222) || (lanes1
  == b3333))
- Per state: opcode2_replicate_double[10:2]=2 when double_lane_replication; opcode2_replicate_single[11:1]=0 when single_lane_replication;
  widen_or_replicate[13:1]=1 when single_lane_replication double_lane_replication; widen_or_replicate_none[13:1]=0 when no_replication;
  replicate[6:1]=1 when single_lane_replication double_lane_replication; replicate_none[6:1]=0 when no_replication;
  opcode2_replicate_none[9:3]=2 when no_replication

#### IADD.v4u8

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBC000` under mask `0xFD000`.
- Syntax: `IADD.v4u8 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); subtract[12:1]=0; opcode[14:6]=47
- Fields: lanes1 (virtual) swiz8_iadd_m, default b0123; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; saturate[8:1] saturate_m
- Computed: unsigned[7:1] = first of [0 if (saturate == none); 1 if (saturate == sat)]; mode_replicate_double[9:1] = first of [0 if
  (lanes1 == b0101); 1 if (lanes1 == b2323)] when double_lane_replication; mode_replicate_single[9:2] = first of [0 if (lanes1 == b0000);
  1 if (lanes1 == b1111); 2 if (lanes1 == b2222); 3 if (lanes1 == b3333)] when single_lane_replication
- States: double_lane_replication: (lanes0 == b0123) && ((lanes1 == b0101) || (lanes1 == b2323)); no_replication: (lanes0 == b0123) &&
  (lanes1 == b0123); single_lane_replication: (lanes0 == b0123) && ((lanes1 == b0000) || (lanes1 == b1111) || (lanes1 == b2222) || (lanes1
  == b3333))
- Per state: opcode2_replicate_double[10:2]=2 when double_lane_replication; opcode2_replicate_single[11:1]=0 when single_lane_replication;
  widen_or_replicate[13:1]=1 when single_lane_replication double_lane_replication; widen_or_replicate_none[13:1]=0 when no_replication;
  replicate[6:1]=1 when single_lane_replication double_lane_replication; replicate_none[6:1]=0 when no_replication;
  opcode2_replicate_none[9:3]=2 when no_replication

#### IADD.v4u8

Unit `fma.32`, architecture 6.1. Match `0x67C000` under mask `0x7FD000`.
- Syntax: `IADD.v4u8 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); subtract[12:1]=0; opcode[14:9]=415
- Fields: lanes1 (virtual) swiz8_iadd_m, default b0123; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; saturate[8:1] saturate_m
- Computed: unsigned[7:1] = first of [0 if (saturate == none); 1 if (saturate == sat)]; mode_replicate_double[9:1] = first of [0 if
  (lanes1 == b0101); 1 if (lanes1 == b2323)] when double_lane_replication; mode_replicate_single[9:2] = first of [0 if (lanes1 == b0000);
  1 if (lanes1 == b1111); 2 if (lanes1 == b2222); 3 if (lanes1 == b3333)] when single_lane_replication
- States: double_lane_replication: (lanes0 == b0123) && ((lanes1 == b0101) || (lanes1 == b2323)); no_replication: (lanes0 == b0123) &&
  (lanes1 == b0123); single_lane_replication: (lanes0 == b0123) && ((lanes1 == b0000) || (lanes1 == b1111) || (lanes1 == b2222) || (lanes1
  == b3333))
- Per state: opcode2_replicate_double[10:2]=2 when double_lane_replication; opcode2_replicate_single[11:1]=0 when single_lane_replication;
  widen_or_replicate[13:1]=1 when single_lane_replication double_lane_replication; widen_or_replicate_none[13:1]=0 when no_replication;
  replicate[6:1]=1 when single_lane_replication double_lane_replication; replicate_none[6:1]=0 when no_replication;
  opcode2_replicate_none[9:3]=2 when no_replication

#### IADDC.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x27FC00` under mask `0x7FFE00`.
- Syntax: `IADDC.i32 : src0, src1, src2`
- Fixed: opcode[9:14]=5118
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t

#### ICMP.i32

Unit `fma.32`, architecture 6.1. Match `0x2EF300` under mask `0x7FFB80`.
- Syntax: `ICMP.i32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:9]=187; opcode3[7:3]=6
- Fields: src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_fma_01_t; cmpf[6:1] cmpf_eq_ne_m

#### ICMP.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B300` under mask `0xFFB80`.
- Syntax: `ICMP.i32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:6]=30; opcode3[7:3]=6
- Fields: src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_add_t; cmpf[6:1] cmpf_eq_ne_m

#### ICMP.s32

Unit `fma.32`, architecture 6.1. Match `0x2EF200` under mask `0x7FFB80`.
- Syntax: `ICMP.s32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:9]=187; opcode3[7:3]=4
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_fma_01_t
- Computed: encoded_cmpf[6:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.s32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B200` under mask `0xFFB80`.
- Syntax: `ICMP.s32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:6]=30; opcode3[7:3]=4
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_add_t
- Computed: encoded_cmpf[6:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.u32

Unit `fma.32`, architecture 6.1. Match `0x2EF280` under mask `0x7FFB80`.
- Syntax: `ICMP.u32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:9]=187; opcode3[7:3]=5
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_fma_01_t
- Computed: encoded_cmpf[6:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.u32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B280` under mask `0xFFB80`.
- Syntax: `ICMP.u32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:6]=30; opcode3[7:3]=5
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_add_t
- Computed: encoded_cmpf[6:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.v2i16

Unit `fma.32`, architecture 6.1. Match `0x2EE000` under mask `0x7FF000`.
- Syntax: `ICMP.v2i16 {.result_type} {.cmpf} : src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[12:2]=2; opcode[14:9]=187
- Fields: src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; cmpf[11:1] cmpf_eq_ne_m; src1[3:3] regblock_fma_01_t;
  swz0[6:2] swiz_m, default h01; swz1[8:2] swiz_m, default h01

#### ICMP.v2i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7A000` under mask `0xFF000`.
- Syntax: `ICMP.v2i16 {.result_type} {.cmpf} : src0{.swz0}, src1{.swz1}`
- Fixed: opcode2[12:2]=2; opcode[14:6]=30
- Fields: src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; cmpf[11:1] cmpf_eq_ne_m; src1[3:3] regblock_add_t;
  swz0[6:2] swiz_m, default h01; swz1[8:2] swiz_m, default h01

#### ICMP.v2s16

Unit `fma.32`, architecture 6.1. Match `0x2EC000` under mask `0x7FE800`.
- Syntax: `ICMP.v2s16 {.result_type} {.cmpf} : src0{.swz0}, src1{.swz1}`
- Fixed: opcode3[11:1]=0; opcode2[13:1]=0; opcode[14:9]=187
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_fma_01_t; swz0[6:2] swiz_m, default h01; swz1[8:2] swiz_m, default h01
- Computed: encoded_cmpf[12:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.v2s16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x78000` under mask `0xFE800`.
- Syntax: `ICMP.v2s16 {.result_type} {.cmpf} : src0{.swz0}, src1{.swz1}`
- Fixed: opcode3[11:1]=0; opcode2[13:1]=0; opcode[14:6]=30
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_add_t; swz0[6:2] swiz_m, default h01; swz1[8:2] swiz_m, default h01
- Computed: encoded_cmpf[12:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.v2u16

Unit `fma.32`, architecture 6.1. Match `0x2EC800` under mask `0x7FE800`.
- Syntax: `ICMP.v2u16 {.result_type} {.cmpf} : src0{.swz0}, src1{.swz1}`
- Fixed: opcode3[11:1]=1; opcode2[13:1]=0; opcode[14:9]=187
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_fma_01_t; swz0[6:2] swiz_m, default h01; swz1[8:2] swiz_m, default h01
- Computed: encoded_cmpf[12:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.v2u16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x78800` under mask `0xFE800`.
- Syntax: `ICMP.v2u16 {.result_type} {.cmpf} : src0{.swz0}, src1{.swz1}`
- Fixed: opcode3[11:1]=1; opcode2[13:1]=0; opcode[14:6]=30
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_add_t; swz0[6:2] swiz_m, default h01; swz1[8:2] swiz_m, default h01
- Computed: encoded_cmpf[12:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.v4i8

Unit `fma.32`, architecture 6.1. Match `0x2EF100` under mask `0x7FFB80`.
- Syntax: `ICMP.v4i8 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:9]=187; opcode3[7:3]=2
- Fields: src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_fma_01_t; cmpf[6:1] cmpf_eq_ne_m

#### ICMP.v4i8

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B100` under mask `0xFFB80`.
- Syntax: `ICMP.v4i8 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:6]=30; opcode3[7:3]=2
- Fields: src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_add_t; cmpf[6:1] cmpf_eq_ne_m

#### ICMP.v4s8

Unit `fma.32`, architecture 6.1. Match `0x2EF000` under mask `0x7FFB80`.
- Syntax: `ICMP.v4s8 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:9]=187; opcode3[7:3]=0
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_fma_01_t
- Computed: encoded_cmpf[6:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.v4s8

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B000` under mask `0xFFB80`.
- Syntax: `ICMP.v4s8 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:6]=30; opcode3[7:3]=0
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_add_t
- Computed: encoded_cmpf[6:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.v4u8

Unit `fma.32`, architecture 6.1. Match `0x2EF080` under mask `0x7FFB80`.
- Syntax: `ICMP.v4u8 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:9]=187; opcode3[7:3]=1
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_fma_01_t
- Computed: encoded_cmpf[6:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMP.v4u8

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B080` under mask `0xFFB80`.
- Syntax: `ICMP.v4u8 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=6; opcode[14:6]=30; opcode3[7:3]=1
- Fields: cmpf (virtual) cmpf_less_greater_m; src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3]
  regblock_add_t
- Computed: encoded_cmpf[6:1] = first of [0 if (cmpf == gt); 1 if (cmpf == ge)]

#### ICMPF.i32

Unit `fma.32`, architecture 6.1. Match `0x2EFE00` under mask `0x7FFE00`.
- Syntax: `ICMPF.i32 : src0, src1, src2`
- Fixed: opcode[14:9]=187; opcode2[9:5]=31
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t

#### ICMPF.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7BE00` under mask `0xFFE00`.
- Syntax: `ICMPF.i32 : src0, src1, src2`
- Fixed: opcode[14:6]=30; opcode2[9:5]=31
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t

#### ICMPI.i32

Unit `fma.32`, architecture 6.1. Match `0x2EF900` under mask `0x7FFB80`.
- Syntax: `ICMPI.i32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=7; opcode[14:9]=187; opcode3[7:3]=2
- Fields: src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_fma_01_t; cmpf[6:1] cmpf_eq_ne_m

#### ICMPI.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B900` under mask `0xFFB80`.
- Syntax: `ICMPI.i32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=7; opcode[14:6]=30; opcode3[7:3]=2
- Fields: src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_add_t; cmpf[6:1] cmpf_eq_ne_m

#### ICMPI.s32

Unit `fma.32`, architecture 6.1. Match `0x2EF800` under mask `0x7FFB80`.
- Syntax: `ICMPI.s32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=7; opcode[14:9]=187; opcode3[7:3]=0
- Fields: src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_fma_01_t; cmpf[6:1] cmpf_gt_ge_m

#### ICMPI.s32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B800` under mask `0xFFB80`.
- Syntax: `ICMPI.s32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=7; opcode[14:6]=30; opcode3[7:3]=0
- Fields: src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_add_t; cmpf[6:1] cmpf_gt_ge_m

#### ICMPI.u32

Unit `fma.32`, architecture 6.1. Match `0x2EF880` under mask `0x7FFB80`.
- Syntax: `ICMPI.u32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=7; opcode[14:9]=187; opcode3[7:3]=1
- Fields: src0[0:3] regblock_fma_01_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_fma_01_t; cmpf[6:1] cmpf_gt_ge_m

#### ICMPI.u32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7B880` under mask `0xFFB80`.
- Syntax: `ICMPI.u32 {.result_type} {.cmpf} : src0, src1`
- Fixed: opcode2[11:3]=7; opcode[14:6]=30; opcode3[7:3]=1
- Fields: src0[0:3] regblock_add_t; result_type[10:1] icmp_result_m, default i1; src1[3:3] regblock_add_t; cmpf[6:1] cmpf_gt_ge_m

#### ICMPM.i32

Unit `fma.32`, architecture 6.1. Match `0x2EFA00` under mask `0x7FFE00`.
- Syntax: `ICMPM.i32 : src0, src1, src2`
- Fixed: opcode[14:9]=187; opcode2[9:5]=29
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t

#### ICMPM.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x7BA00` under mask `0xFFE00`.
- Syntax: `ICMPM.i32 : src0, src1, src2`
- Fixed: opcode[14:6]=30; opcode2[9:5]=29
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t

#### IDP.v4i8

Unit `fma.32`, architecture 7.2 to 7.4. Match `0x73E8C0` under mask `0x7FF9C0`.
- Syntax: `IDP.v4i8 : src0{.sign0}, src1{.sign1}`
- Fixed: opcode2[11:6]=61; opcode[17:6]=57; src2[6:3]=3
- Fields: src0[0:3] regblock_fma_01_t; sign1[10:1] extend_z0_s1_m; src1[3:3] regblock_fma_01_t; sign0[9:1] extend_z0_s1_m

#### IDPADD.v2i16

Unit `fma.32`, architecture 6.1. Match `0x73F000` under mask `0x7FF800`.
- Syntax: `IDPADD.v2i16 : src0{.sign0}, src1{.sign1}, src2`
- Fixed: opcode2[11:6]=62; opcode[17:6]=57
- Fields: src0[0:3] regblock_fma_01_t; sign1[10:1] extend_z0_s1_m; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; sign0[9:1]
  extend_z0_s1_m

#### IDPADD.v4i8

Unit `fma.32`, architecture 6.1. Match `0x73E800` under mask `0x7FF800`.
- Syntax: `IDPADD.v4i8 : src0{.sign0}, src1{.sign1}, src2`
- Fixed: opcode2[11:6]=61; opcode[17:6]=57
- Fields: src0[0:3] regblock_fma_01_t; sign1[10:1] extend_z0_s1_m; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; sign0[9:1]
  extend_z0_s1_m

#### ILOGB.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D9E0` under mask `0xFFFE0`.
- Syntax: `ILOGB.f32 : src0{.widen}`
- Fixed: opcode[13:7]=30; opcode3[5:1]=1; opcode2[6:7]=103
- Fields: src0[0:3] regblock_add_t; widen[3:2] widen_f_enc123_m, default none

#### ILOGB.f32

Unit `fma.32`, architecture 6.1. Match `0x7019E0` under mask `0x7FFFE0`.
- Syntax: `ILOGB.f32 : src0{.widen}`
- Fixed: opcode[13:10]=896; opcode3[5:1]=1; opcode2[6:7]=103
- Fields: src0[0:3] regblock_fma_01_t; widen[3:2] widen_f_enc123_m, default none

#### ILOGB.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D9C0` under mask `0xFFFE0`.
- Syntax: `ILOGB.v2f16 : src0{.swz}`
- Fixed: opcode[13:7]=30; opcode3[5:1]=0; opcode2[6:7]=103
- Fields: src0[0:3] regblock_add_t; swz[3:2] swiz_m, default h01

#### ILOGB.v2f16

Unit `fma.32`, architecture 6.1. Match `0x7019C0` under mask `0x7FFFE0`.
- Syntax: `ILOGB.v2f16 : src0{.swz}`
- Fixed: opcode[13:10]=896; opcode3[5:1]=0; opcode2[6:7]=103
- Fields: src0[0:3] regblock_fma_01_t; swz[3:2] swiz_m, default h01

#### IMAD.i27

Unit `fma.32`, architecture 6.1. Match `0x73F800` under mask `0x7FF800`.
- Syntax: `IMAD.i27 : src0{.sign0}, src1{.sign1}, src2`
- Fixed: opcode2[11:6]=63; opcode[17:6]=57
- Fields: src0[0:3] regblock_fma_01_t; sign1[10:1] extend_z0_s1_m; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; sign0[9:1]
  extend_z0_s1_m

#### IMAD.i32

Unit `fma.32`, architecture 6.1. Match `0x720000` under mask `0x7E0000`.
- Syntax: `IMAD.i32 : src0, src1{.widen}{.extend}, src2`
- Fixed: opcode[17:6]=57
- Fields: extend (virtual) extend_or_none_m, default none; src0[0:3] regblock_fma_01_t; widen (virtual) widen_imad_iadd32_m, default none;
  src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: signed[10:1] = first of [0 if (extend == zext); 1 if (extend == sext)] when widen_16; signed[11:1] = first of [0 if (extend ==
  zext); 1 if (extend == sext)] when widen_8; lane_16[9:1] = first of [0 if (widen == h0); 1 if (widen == h1)] when widen_16; lane_8[9:2]
  = first of [0b00 if (widen == b0); 0b01 if (widen == b1); 0b10 if (widen == b2); 0b11 if (widen == b3)] when widen_8
- States: widen_16: (extend != none) && ((widen == h0) || (widen == h1)); widen_8: (extend != none) && ((widen == b0) || (widen == b1) ||
  (widen == b2) || (widen == b3)); widen_none: (extend == none) && (widen == none)
- Per state: opcode2_16[11:6]=57 when widen_16; opcode2_8[12:5]=27 when widen_8; opcode2_32[9:8]=224 when widen_none

#### IMAD.v2i16

Unit `fma.32`, architecture 6.1. Match `0x720000` under mask `0x7F8000`.
- Syntax: `IMAD.v2i16 : src0{.swz0}, src1{.swz1}, src2{.swz2}`
- Fixed: opcode2[15:2]=0; opcode[17:6]=57
- Fields: src0[0:3] regblock_fma_01_t; swz1[11:2] swiz_m, default h01; swz2[13:2] swiz_m, default h01; src1[3:3] regblock_fma_01_t;
  src2[6:3] regblock_fma_23_t; swz0[9:2] swiz_m, default h01

#### IMAD.v4i8

Unit `fma.32`, architecture 6.1. Match `0x720000` under mask `0x7E0000`.
- Syntax: `IMAD.v4i8 : src0{.replicate0}, src1{.replicate1}, src2{.replicate2}`
- Fixed: replicate0 (virtual)=b0123(0); opcode[17:6]=57
- Fields: replicate1 (virtual) replicate8_optional_m, default b0123; replicate2 (virtual) replicate8_optional_m, default b0123; src0[0:3]
  regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: arg[11:1] = first of [0 if (replicate1 != b0123); 1 if (replicate2 != b0123)] when replicate_one_arg; replicate[9:2] = first
  of [0b00 if ((replicate1 == b0000) || (replicate2 == b0000)); 0b01 if ((replicate1 == b1111) || (replicate2 == b1111)); 0b10 if
  ((replicate1 == b2222) || (replicate2 == b2222)); 0b11 if ((replicate1 == b3333) || (replicate2 == b3333))] when replicate_one_arg
- States: no_replication: (replicate0 == b0123) && (replicate1 == b0123) && (replicate2 == b0123); replicate_one_arg: (replicate0 ==
  b0123) && (((replicate1 == b0123) && (replicate2 != b0123)) || ((replicate1 != b0123) && (replicate2 == b0123)))
- Per state: opcode2_replicate[12:5]=24 when replicate_one_arg; opcode2_no_replication[9:8]=240 when no_replication

#### IMOV_FMA

Unit `add.32`, architecture 7.2 to 7.4. Match `0xD7820` under mask `0xFFFF7`.
- Syntax: `IMOV_FMA {.threads} : `
- Fixed: opcode2[0:3]=0; opcode[4:16]=55170
- Fields: threads[3:1] imuld_thread_m, default odd

#### IMUL.i27 (alias of IMAD)

Unit `fma.32`, architecture 6.1. Match `0x73F8C0` under mask `0x7FF9C0`.
- Syntax: `IMUL.i27 : src0{.sign0}, src1{.sign1}`
- Fixed: opcode2[11:6]=63; opcode[17:6]=57; src2[6:3]=3
- Fields: src0[0:3] regblock_fma_01_t; sign1[10:1] extend_z0_s1_m; src1[3:3] regblock_fma_01_t; sign0[9:1] extend_z0_s1_m

#### IMUL.i32 (alias of IMAD)

Unit `fma.32`, architecture 6.1. Match `0x7200C0` under mask `0x7E01C0`.
- Syntax: `IMUL.i32 : src0, src1{.widen}{.extend}`
- Fixed: opcode[17:6]=57; src2[6:3]=3
- Fields: extend (virtual) extend_or_none_m, default none; src0[0:3] regblock_fma_01_t; widen (virtual) widen_imad_iadd32_m, default none;
  src1[3:3] regblock_fma_01_t
- Computed: signed[10:1] = first of [0 if (extend == zext); 1 if (extend == sext)] when widen_16; signed[11:1] = first of [0 if (extend ==
  zext); 1 if (extend == sext)] when widen_8; lane_16[9:1] = first of [0 if (widen == h0); 1 if (widen == h1)] when widen_16; lane_8[9:2]
  = first of [0b00 if (widen == b0); 0b01 if (widen == b1); 0b10 if (widen == b2); 0b11 if (widen == b3)] when widen_8
- States: widen_16: (extend != none) && ((widen == h0) || (widen == h1)); widen_8: (extend != none) && ((widen == b0) || (widen == b1) ||
  (widen == b2) || (widen == b3)); widen_none: (extend == none) && (widen == none)
- Per state: opcode2_16[11:6]=57 when widen_16; opcode2_8[12:5]=27 when widen_8; opcode2_32[9:8]=224 when widen_none

#### IMUL.i32

Unit `fma.32`, architecture 6.2 to 7.4. Match `0x7200C0` under mask `0x7E01C0`.
- Syntax: `IMUL.i32 : src0, src1{.widen}{.extend}`
- Fixed: opcode[17:6]=57; src2[6:3]=3
- Fields: extend (virtual) extend_or_none_m, default none; src0[0:3] regblock_fma_01_t; widen (virtual) widen_imad_iadd32_m, default none;
  src1[3:3] regblock_fma_01_t
- Computed: signed[10:1] = first of [0 if (extend == zext); 1 if (extend == sext)] when widen_16; signed[11:1] = first of [0 if (extend ==
  zext); 1 if (extend == sext)] when widen_8; lane_16[9:1] = first of [0 if (widen == h0); 1 if (widen == h1)] when widen_16; lane_8[9:2]
  = first of [0b00 if (widen == b0); 0b01 if (widen == b1); 0b10 if (widen == b2); 0b11 if (widen == b3)] when widen_8
- States: widen_16: (extend != none) && ((widen == h0) || (widen == h1)); widen_8: (extend != none) && ((widen == b0) || (widen == b1) ||
  (widen == b2) || (widen == b3)); widen_none: (extend == none) && (widen == none)
- Per state: opcode2_16[11:6]=57 when widen_16; opcode2_8[12:5]=27 when widen_8; opcode2_32[9:8]=224 when widen_none

#### IMUL.v2i16 (alias of IMAD)

Unit `fma.32`, architecture 6.1. Match `0x7240C0` under mask `0x7FE1C0`.
- Syntax: `IMUL.v2i16 : src0{.swz0}, src1{.swz1}`
- Fixed: swz2[13:2]=2; opcode2[15:2]=0; opcode[17:6]=57; src2[6:3]=3
- Fields: src0[0:3] regblock_fma_01_t; swz1[11:2] swiz_m, default h01; src1[3:3] regblock_fma_01_t; swz0[9:2] swiz_m, default h01

#### IMUL.v2i16

Unit `fma.32`, architecture 6.2 to 7.4. Match `0x7240C0` under mask `0x7FE1C0`.
- Syntax: `IMUL.v2i16 : src0{.swz0}, src1{.swz1}`
- Fixed: swz2[13:2]=2; opcode2[15:2]=0; opcode[17:6]=57; src2[6:3]=3
- Fields: src0[0:3] regblock_fma_01_t; swz1[11:2] swiz_m, default h01; src1[3:3] regblock_fma_01_t; swz0[9:2] swiz_m, default h01

#### IMUL.v4i8 (alias of IMAD)

Unit `fma.32`, architecture 6.1. Match `0x7200C0` under mask `0x7E01C0`.
- Syntax: `IMUL.v4i8 : src0{.replicate0}, src1{.replicate1}`
- Fixed: replicate0 (virtual)=b0123(0); opcode[17:6]=57; src2[6:3]=3
- Fields: replicate1 (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t
- Computed: replicate[9:2] = first of [0b00 if (replicate1 == b0000); 0b01 if (replicate1 == b1111); 0b10 if (replicate1 == b2222); 0b11
  if (replicate1 == b3333)] when replicate_one_arg
- States: no_replication: (replicate0 == b0123) && (replicate1 == b0123); replicate_one_arg: (replicate0 == b0123) && (replicate1 !=
  b0123)
- Per state: arg[11:1]=0 when replicate_one_arg; opcode2_replicate[12:5]=24 when replicate_one_arg; opcode2_no_replication[9:8]=240 when
  no_replication

#### IMUL.v4i8

Unit `fma.32`, architecture 6.2 to 7.4. Match `0x7200C0` under mask `0x7E01C0`.
- Syntax: `IMUL.v4i8 : src0{.replicate0}, src1{.replicate1}`
- Fixed: replicate0 (virtual)=b0123(0); opcode[17:6]=57; src2[6:3]=3
- Fields: replicate1 (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t
- Computed: replicate[9:2] = first of [0b00 if (replicate1 == b0000); 0b01 if (replicate1 == b1111); 0b10 if (replicate1 == b2222); 0b11
  if (replicate1 == b3333)] when replicate_one_arg
- States: no_replication: (replicate0 == b0123) && (replicate1 == b0123); replicate_one_arg: (replicate0 == b0123) && (replicate1 !=
  b0123)
- Per state: arg[11:1]=0 when replicate_one_arg; opcode2_replicate[12:5]=24 when replicate_one_arg; opcode2_no_replication[9:8]=240 when
  no_replication

#### IMULD

Unit `fma.32`, architecture 7.2 to 7.4. Match `0x70F100` under mask `0x7FFF80`.
- Syntax: `IMULD {.threads} : src0, src1`
- Fixed: opcode[7:16]=57826
- Fields: src0[0:3] regblock_fma_01_notemps_t; src1[3:3] regblock_fma_01_notemps_t; threads[6:1] imuld_thread_m, default odd

#### ISUB.i32 (alias of ISUBB)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x27FEC0` under mask `0x7FFFC0`.
- Syntax: `ISUB.i32 : src0, src1`
- Fixed: src2[6:3]=3; opcode[9:14]=5119
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t

#### ISUB.i32 (alias of ISUB.s32)

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD600` under mask `0xFFFC0`.
- Syntax: `ISUB.i32 : src0, src1`
- Fixed: subtract[12:1]=1; widen_or_replicate_none[13:1]=0; opcode[14:6]=47; replicate_none[6:1]=0; unsigned[7:1]=0; saturate[8:1]=0;
  opcode2[9:3]=3
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t

#### ISUB.s32

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD000` under mask `0xFD0C0`.
- Syntax: `ISUB.s32 {.saturate} : src0, src1{.lanes1}`
- Fixed: subtract[12:1]=1; opcode[14:6]=47; replicate_none[6:1]=0; unsigned[7:1]=0
- Fields: lanes1 (virtual) widen_imad_iadd32_m, default none; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; saturate[8:1] saturate_m
- Computed: mode_widen_16[9:1] = first of [0 if (lanes1 == h0); 1 if (lanes1 == h1)] when widen_16; mode_widen_8[9:2] = first of [0 if
  (lanes1 == b0); 1 if (lanes1 == b1); 2 if (lanes1 == b2); 3 if (lanes1 == b3)] when widen_8
- States: widen_16: (lanes1 == h0) || (lanes1 == h1); widen_8: (lanes1 == b0) || (lanes1 == b1) || (lanes1 == b2) || (lanes1 == b3);
  widen_none: lanes1 == none
- Per state: opcode2_widen_16[10:2]=3 when widen_16; opcode2_widen_8[11:1]=0 when widen_8; widen_or_replicate[13:1]=1 when widen_8
  widen_16; widen_or_replicate_none[13:1]=0 when widen_none; opcode2_widen_none[9:3]=3 when widen_none

#### ISUB.s32

Unit `fma.32`, architecture 6.1. Match `0x67D000` under mask `0x7FD0C0`.
- Syntax: `ISUB.s32 {.saturate} : src0, src1{.lanes1}`
- Fixed: subtract[12:1]=1; opcode[14:9]=415; replicate_none[6:1]=0; unsigned[7:1]=0
- Fields: lanes1 (virtual) widen_imad_iadd32_m, default none; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; saturate[8:1]
  saturate_m
- Computed: mode_widen_16[9:1] = first of [0 if (lanes1 == h0); 1 if (lanes1 == h1)] when widen_16; mode_widen_8[9:2] = first of [0 if
  (lanes1 == b0); 1 if (lanes1 == b1); 2 if (lanes1 == b2); 3 if (lanes1 == b3)] when widen_8
- States: widen_16: (lanes1 == h0) || (lanes1 == h1); widen_8: (lanes1 == b0) || (lanes1 == b1) || (lanes1 == b2) || (lanes1 == b3);
  widen_none: lanes1 == none
- Per state: opcode2_widen_16[10:2]=3 when widen_16; opcode2_widen_8[11:1]=0 when widen_8; widen_or_replicate[13:1]=1 when widen_8
  widen_16; widen_or_replicate_none[13:1]=0 when widen_none; opcode2_widen_none[9:3]=3 when widen_none

#### ISUB.u32

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD000` under mask `0xFD040`.
- Syntax: `ISUB.u32 {.saturate} : src0, src1{.lanes1}`
- Fixed: subtract[12:1]=1; opcode[14:6]=47; replicate_none[6:1]=0
- Fields: lanes1 (virtual) widen_imad_iadd32_m, default none; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; saturate[8:1] saturate_m
- Computed: unsigned[7:1] = first of [0 if ((saturate == none) && (lanes1 == none)); 1 if ((saturate == sat) || (lanes1 != none))];
  mode_widen_16[9:1] = first of [0 if (lanes1 == h0); 1 if (lanes1 == h1)] when widen_16; mode_widen_8[9:2] = first of [0 if (lanes1 ==
  b0); 1 if (lanes1 == b1); 2 if (lanes1 == b2); 3 if (lanes1 == b3)] when widen_8
- States: widen_16: (lanes1 == h0) || (lanes1 == h1); widen_8: (lanes1 == b0) || (lanes1 == b1) || (lanes1 == b2) || (lanes1 == b3);
  widen_none: lanes1 == none
- Per state: opcode2_widen_16[10:2]=3 when widen_16; opcode2_widen_8[11:1]=0 when widen_8; widen_or_replicate[13:1]=1 when widen_8
  widen_16; widen_or_replicate_none[13:1]=0 when widen_none; opcode2_widen_none[9:3]=3 when widen_none

#### ISUB.u32

Unit `fma.32`, architecture 6.1. Match `0x67D080` under mask `0x7FD0C0`.
- Syntax: `ISUB.u32 {.saturate} : src0, src1{.lanes1}`
- Fixed: subtract[12:1]=1; opcode[14:9]=415; replicate_none[6:1]=0; unsigned[7:1]=1
- Fields: lanes1 (virtual) widen_imad_iadd32_m, default none; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; saturate[8:1]
  saturate_m
- Computed: mode_widen_16[9:1] = first of [0 if (lanes1 == h0); 1 if (lanes1 == h1)] when widen_16; mode_widen_8[9:2] = first of [0 if
  (lanes1 == b0); 1 if (lanes1 == b1); 2 if (lanes1 == b2); 3 if (lanes1 == b3)] when widen_8
- States: widen_16: (lanes1 == h0) || (lanes1 == h1); widen_8: (lanes1 == b0) || (lanes1 == b1) || (lanes1 == b2) || (lanes1 == b3);
  widen_none: lanes1 == none
- Per state: opcode2_widen_16[10:2]=3 when widen_16; opcode2_widen_8[11:1]=0 when widen_8; widen_or_replicate[13:1]=1 when widen_8
  widen_16; widen_or_replicate_none[13:1]=0 when widen_none; opcode2_widen_none[9:3]=3 when widen_none

#### ISUB.v2i16 (alias of ISUB.v2s16)

Unit `fma.32`, architecture 6.1. Match `0x67D800` under mask `0x7FF9C0`.
- Syntax: `ISUB.v2i16 : src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[11:1]=1; subtract[12:1]=1; widen_or_replicate_none[13:1]=0; opcode[14:9]=415; replicate_none[6:1]=0; unsigned[7:1]=0;
  saturate[8:1]=0
- Fields: src0[0:3] regblock_fma_01_t; lanes0[10:1] swap_m, default h01; src1[3:3] regblock_fma_01_t; lanes1[9:1] swap_m, default h01

#### ISUB.v2i16 (alias of ISUB.v2s16)

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD800` under mask `0xFF9C0`.
- Syntax: `ISUB.v2i16 : src0{.lanes0}, src1{.lanes1}`
- Fixed: opcode2[11:1]=1; subtract[12:1]=1; widen_or_replicate_none[13:1]=0; opcode[14:6]=47; replicate_none[6:1]=0; unsigned[7:1]=0;
  saturate[8:1]=0
- Fields: src0[0:3] regblock_add_t; lanes0[10:1] swap_m, default h01; src1[3:3] regblock_add_t; lanes1[9:1] swap_m, default h01

#### ISUB.v2s16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD000` under mask `0xFD080`.
- Syntax: `ISUB.v2s16 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: subtract[12:1]=1; opcode[14:6]=47; unsigned[7:1]=0
- Fields: lanes0 (virtual) swap_m, default h01; lanes1 (virtual) swiz_widen_16_m, default h01; src0[0:3] regblock_add_t; src1[3:3]
  regblock_add_t; saturate[8:1] saturate_m
- Computed: mode0_swizzle[10:1] = first of [0 if (lanes0 == h01); 1 if (lanes0 == h10)] when swizzling; mode1_swizzle[9:1] = first of [0
  if (lanes1 == h01); 1 if (lanes1 == h10)] when swizzling; mode_replicate[9:1] = first of [0 if (lanes1 == h00); 1 if (lanes1 == h11)]
  when replicating; mode_widen[9:1] = first of [0 if (lanes1 == b01); 1 if (lanes1 == b23)] when widening
- States: replicating: (lanes0 == h01) && ((lanes1 == h00) || (lanes1 == h11)); swizzling: ((lanes0 == h01) || (lanes0 == h10)) &&
  ((lanes1 == h01) || (lanes1 == h10)); widening: (lanes0 == h01) && ((lanes1 == b01) || (lanes1 == b23))
- Per state: opcode2_replicate[10:2]=3 when replicating; opcode2_widen[10:2]=2 when widening; opcode2_swizzle[11:1]=1 when swizzling;
  widen_or_replicate[13:1]=1 when widening replicating; widen_or_replicate_none[13:1]=0 when swizzling; replicate[6:1]=1 when replicating;
  replicate_none[6:1]=0 when swizzling widening

#### ISUB.v2s16

Unit `fma.32`, architecture 6.1. Match `0x67D000` under mask `0x7FD080`.
- Syntax: `ISUB.v2s16 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: subtract[12:1]=1; opcode[14:9]=415; unsigned[7:1]=0
- Fields: lanes0 (virtual) swap_m, default h01; lanes1 (virtual) swiz_widen_16_m, default h01; src0[0:3] regblock_fma_01_t; src1[3:3]
  regblock_fma_01_t; saturate[8:1] saturate_m
- Computed: mode0_swizzle[10:1] = first of [0 if (lanes0 == h01); 1 if (lanes0 == h10)] when swizzling; mode1_swizzle[9:1] = first of [0
  if (lanes1 == h01); 1 if (lanes1 == h10)] when swizzling; mode_replicate[9:1] = first of [0 if (lanes1 == h00); 1 if (lanes1 == h11)]
  when replicating; mode_widen[9:1] = first of [0 if (lanes1 == b01); 1 if (lanes1 == b23)] when widening
- States: replicating: (lanes0 == h01) && ((lanes1 == h00) || (lanes1 == h11)); swizzling: ((lanes0 == h01) || (lanes0 == h10)) &&
  ((lanes1 == h01) || (lanes1 == h10)); widening: (lanes0 == h01) && ((lanes1 == b01) || (lanes1 == b23))
- Per state: opcode2_replicate[10:2]=3 when replicating; opcode2_widen[10:2]=2 when widening; opcode2_swizzle[11:1]=1 when swizzling;
  widen_or_replicate[13:1]=1 when widening replicating; widen_or_replicate_none[13:1]=0 when swizzling; replicate[6:1]=1 when replicating;
  replicate_none[6:1]=0 when swizzling widening

#### ISUB.v2u16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD000` under mask `0xFD000`.
- Syntax: `ISUB.v2u16 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: subtract[12:1]=1; opcode[14:6]=47
- Fields: lanes0 (virtual) swap_m, default h01; lanes1 (virtual) swiz_widen_16_m, default h01; src0[0:3] regblock_add_t; src1[3:3]
  regblock_add_t; saturate[8:1] saturate_m
- Computed: mode0_swizzle[10:1] = first of [0 if (lanes0 == h01); 1 if (lanes0 == h10)] when swizzling; unsigned[7:1] = first of [0 if
  ((saturate == none) && (lanes1 != b01) && (lanes1 != b23)); 1 if ((saturate == sat) || (lanes1 == b01) || (lanes1 == b23))];
  mode1_swizzle[9:1] = first of [0 if (lanes1 == h01); 1 if (lanes1 == h10)] when swizzling; mode_replicate[9:1] = first of [0 if (lanes1
  == h00); 1 if (lanes1 == h11)] when replicating; mode_widen[9:1] = first of [0 if (lanes1 == b01); 1 if (lanes1 == b23)] when widening
- States: replicating: (lanes0 == h01) && ((lanes1 == h00) || (lanes1 == h11)); swizzling: ((lanes0 == h01) || (lanes0 == h10)) &&
  ((lanes1 == h01) || (lanes1 == h10)); widening: (lanes0 == h01) && ((lanes1 == b01) || (lanes1 == b23))
- Per state: opcode2_replicate[10:2]=3 when replicating; opcode2_widen[10:2]=2 when widening; opcode2_swizzle[11:1]=1 when swizzling;
  widen_or_replicate[13:1]=1 when widening replicating; widen_or_replicate_none[13:1]=0 when swizzling; replicate[6:1]=1 when replicating;
  replicate_none[6:1]=0 when swizzling widening

#### ISUB.v2u16

Unit `fma.32`, architecture 6.1. Match `0x67D000` under mask `0x7FD000`.
- Syntax: `ISUB.v2u16 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: subtract[12:1]=1; opcode[14:9]=415
- Fields: lanes0 (virtual) swap_m, default h01; lanes1 (virtual) swiz_widen_16_m, default h01; src0[0:3] regblock_fma_01_t; src1[3:3]
  regblock_fma_01_t; saturate[8:1] saturate_m
- Computed: mode0_swizzle[10:1] = first of [0 if (lanes0 == h01); 1 if (lanes0 == h10)] when swizzling; unsigned[7:1] = first of [0 if
  ((saturate == none) && (lanes1 != b01) && (lanes1 != b23)); 1 if ((saturate == sat) || (lanes1 == b01) || (lanes1 == b23))];
  mode1_swizzle[9:1] = first of [0 if (lanes1 == h01); 1 if (lanes1 == h10)] when swizzling; mode_replicate[9:1] = first of [0 if (lanes1
  == h00); 1 if (lanes1 == h11)] when replicating; mode_widen[9:1] = first of [0 if (lanes1 == b01); 1 if (lanes1 == b23)] when widening
- States: replicating: (lanes0 == h01) && ((lanes1 == h00) || (lanes1 == h11)); swizzling: ((lanes0 == h01) || (lanes0 == h10)) &&
  ((lanes1 == h01) || (lanes1 == h10)); widening: (lanes0 == h01) && ((lanes1 == b01) || (lanes1 == b23))
- Per state: opcode2_replicate[10:2]=3 when replicating; opcode2_widen[10:2]=2 when widening; opcode2_swizzle[11:1]=1 when swizzling;
  widen_or_replicate[13:1]=1 when widening replicating; widen_or_replicate_none[13:1]=0 when swizzling; replicate[6:1]=1 when replicating;
  replicate_none[6:1]=0 when swizzling widening

#### ISUB.v4i8 (alias of ISUB.v4s8)

Unit `fma.32`, architecture 6.1. Match `0x67D000` under mask `0x7FF1C0`.
- Syntax: `ISUB.v4i8 : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); lanes1 (virtual)=b0123(0); subtract[12:1]=1; widen_or_replicate_none[13:1]=0; opcode[14:9]=415;
  replicate_none[6:1]=0; unsigned[7:1]=0; saturate[8:1]=0
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t
- Computed: mode[9:3] = first of [0b010 if ((lanes0 == b0123) && (lanes1 == b0123))]

#### ISUB.v4i8 (alias of ISUB.v4s8)

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD000` under mask `0xFF1C0`.
- Syntax: `ISUB.v4i8 : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); lanes1 (virtual)=b0123(0); subtract[12:1]=1; widen_or_replicate_none[13:1]=0; opcode[14:6]=47;
  replicate_none[6:1]=0; unsigned[7:1]=0; saturate[8:1]=0
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t
- Computed: mode[9:3] = first of [0b010 if ((lanes0 == b0123) && (lanes1 == b0123))]

#### ISUB.v4s8

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD000` under mask `0xFD080`.
- Syntax: `ISUB.v4s8 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); subtract[12:1]=1; opcode[14:6]=47; unsigned[7:1]=0
- Fields: lanes1 (virtual) swiz8_iadd_m, default b0123; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; saturate[8:1] saturate_m
- Computed: mode_replicate_double[9:1] = first of [0 if (lanes1 == b0101); 1 if (lanes1 == b2323)] when double_lane_replication;
  mode_replicate_single[9:2] = first of [0 if (lanes1 == b0000); 1 if (lanes1 == b1111); 2 if (lanes1 == b2222); 3 if (lanes1 == b3333)]
  when single_lane_replication
- States: double_lane_replication: (lanes0 == b0123) && ((lanes1 == b0101) || (lanes1 == b2323)); no_replication: (lanes0 == b0123) &&
  (lanes1 == b0123); single_lane_replication: (lanes0 == b0123) && ((lanes1 == b0000) || (lanes1 == b1111) || (lanes1 == b2222) || (lanes1
  == b3333))
- Per state: opcode2_replicate_double[10:2]=2 when double_lane_replication; opcode2_replicate_single[11:1]=0 when single_lane_replication;
  widen_or_replicate[13:1]=1 when single_lane_replication double_lane_replication; widen_or_replicate_none[13:1]=0 when no_replication;
  replicate[6:1]=1 when single_lane_replication double_lane_replication; replicate_none[6:1]=0 when no_replication;
  opcode2_replicate_none[9:3]=2 when no_replication

#### ISUB.v4s8

Unit `fma.32`, architecture 6.1. Match `0x67D000` under mask `0x7FD080`.
- Syntax: `ISUB.v4s8 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); subtract[12:1]=1; opcode[14:9]=415; unsigned[7:1]=0
- Fields: lanes1 (virtual) swiz8_iadd_m, default b0123; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; saturate[8:1] saturate_m
- Computed: mode_replicate_double[9:1] = first of [0 if (lanes1 == b0101); 1 if (lanes1 == b2323)] when double_lane_replication;
  mode_replicate_single[9:2] = first of [0 if (lanes1 == b0000); 1 if (lanes1 == b1111); 2 if (lanes1 == b2222); 3 if (lanes1 == b3333)]
  when single_lane_replication
- States: double_lane_replication: (lanes0 == b0123) && ((lanes1 == b0101) || (lanes1 == b2323)); no_replication: (lanes0 == b0123) &&
  (lanes1 == b0123); single_lane_replication: (lanes0 == b0123) && ((lanes1 == b0000) || (lanes1 == b1111) || (lanes1 == b2222) || (lanes1
  == b3333))
- Per state: opcode2_replicate_double[10:2]=2 when double_lane_replication; opcode2_replicate_single[11:1]=0 when single_lane_replication;
  widen_or_replicate[13:1]=1 when single_lane_replication double_lane_replication; widen_or_replicate_none[13:1]=0 when no_replication;
  replicate[6:1]=1 when single_lane_replication double_lane_replication; replicate_none[6:1]=0 when no_replication;
  opcode2_replicate_none[9:3]=2 when no_replication

#### ISUB.v4u8

Unit `add.32`, architecture 6.1 to 7.4. Match `0xBD000` under mask `0xFD000`.
- Syntax: `ISUB.v4u8 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); subtract[12:1]=1; opcode[14:6]=47
- Fields: lanes1 (virtual) swiz8_iadd_m, default b0123; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; saturate[8:1] saturate_m
- Computed: unsigned[7:1] = first of [0 if (saturate == none); 1 if (saturate == sat)]; mode_replicate_double[9:1] = first of [0 if
  (lanes1 == b0101); 1 if (lanes1 == b2323)] when double_lane_replication; mode_replicate_single[9:2] = first of [0 if (lanes1 == b0000);
  1 if (lanes1 == b1111); 2 if (lanes1 == b2222); 3 if (lanes1 == b3333)] when single_lane_replication
- States: double_lane_replication: (lanes0 == b0123) && ((lanes1 == b0101) || (lanes1 == b2323)); no_replication: (lanes0 == b0123) &&
  (lanes1 == b0123); single_lane_replication: (lanes0 == b0123) && ((lanes1 == b0000) || (lanes1 == b1111) || (lanes1 == b2222) || (lanes1
  == b3333))
- Per state: opcode2_replicate_double[10:2]=2 when double_lane_replication; opcode2_replicate_single[11:1]=0 when single_lane_replication;
  widen_or_replicate[13:1]=1 when single_lane_replication double_lane_replication; widen_or_replicate_none[13:1]=0 when no_replication;
  replicate[6:1]=1 when single_lane_replication double_lane_replication; replicate_none[6:1]=0 when no_replication;
  opcode2_replicate_none[9:3]=2 when no_replication

#### ISUB.v4u8

Unit `fma.32`, architecture 6.1. Match `0x67D000` under mask `0x7FD000`.
- Syntax: `ISUB.v4u8 {.saturate} : src0{.lanes0}, src1{.lanes1}`
- Fixed: lanes0 (virtual)=b0123(0); subtract[12:1]=1; opcode[14:9]=415
- Fields: lanes1 (virtual) swiz8_iadd_m, default b0123; src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; saturate[8:1] saturate_m
- Computed: unsigned[7:1] = first of [0 if (saturate == none); 1 if (saturate == sat)]; mode_replicate_double[9:1] = first of [0 if
  (lanes1 == b0101); 1 if (lanes1 == b2323)] when double_lane_replication; mode_replicate_single[9:2] = first of [0 if (lanes1 == b0000);
  1 if (lanes1 == b1111); 2 if (lanes1 == b2222); 3 if (lanes1 == b3333)] when single_lane_replication
- States: double_lane_replication: (lanes0 == b0123) && ((lanes1 == b0101) || (lanes1 == b2323)); no_replication: (lanes0 == b0123) &&
  (lanes1 == b0123); single_lane_replication: (lanes0 == b0123) && ((lanes1 == b0000) || (lanes1 == b1111) || (lanes1 == b2222) || (lanes1
  == b3333))
- Per state: opcode2_replicate_double[10:2]=2 when double_lane_replication; opcode2_replicate_single[11:1]=0 when single_lane_replication;
  widen_or_replicate[13:1]=1 when single_lane_replication double_lane_replication; widen_or_replicate_none[13:1]=0 when no_replication;
  replicate[6:1]=1 when single_lane_replication double_lane_replication; replicate_none[6:1]=0 when no_replication;
  opcode2_replicate_none[9:3]=2 when no_replication

#### ISUBB.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x27FE00` under mask `0x7FFE00`.
- Syntax: `ISUBB.i32 : src0, src1, src2`
- Fixed: opcode[9:14]=5119
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t

#### JUMP

Unit `add.32`, architecture 6.1 to 7.4. Match `0x6FE34` under mask `0xFFE3F`.
- Syntax: `JUMP : src2`
- Fixed: src0[0:3]=4; opcode[12:8]=111; opcode4[3:1]=0; opcode3[4:2]=3; opcode2[9:3]=7
- Fields: src2[6:3] regblock_tbl_t

#### JUMP_EX

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x2EB000` under mask `0x7FF000`.
- Syntax: `JUMP_EX {.stack_mode} {.test_mode} : src0, src1, src2`
- Fixed: opcode[12:11]=747
- Fields: src0[0:3] regblock_fma_01_t; stack_mode[10:2] jump_ex_stack_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t; test_mode[9:1] jump_ex_test_m, default z

#### KABOOM

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD7858` under mask `0xFFFF8`.
- Syntax: `KABOOM : src0`
- Fixed: opcode[3:17]=110347
- Fields: src0[0:3] regblock_add_t

#### LDEXP.f32

Unit `fma.32`, architecture 6.1. Match `0x70CC00` under mask `0x7FFE00`.
- Syntax: `LDEXP.f32 {.round} : src0, src1`
- Fixed: opcode[9:14]=14438
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; round[6:3] ldexp_round_m, default none

#### LDEXP.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x74C00` under mask `0xFFE00`.
- Syntax: `LDEXP.f32 {.round} : src0, src1`
- Fixed: opcode[9:11]=934
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; round[6:3] ldexp_round_m, default none

#### LDEXP.v2f16

Unit `fma.32`, architecture 6.1. Match `0x70CE00` under mask `0x7FFE00`.
- Syntax: `LDEXP.v2f16 {.round} : src0, src1`
- Fixed: opcode[9:14]=14439
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; round[6:3] ldexp_round_m, default none

#### LDEXP.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x74E00` under mask `0xFFE00`.
- Syntax: `LDEXP.v2f16 {.round} : src0, src1`
- Fixed: opcode[9:11]=935
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; round[6:3] ldexp_round_m, default none

#### LD_ATTR

Unit `add.32`, architecture 6.1 to 7.4. Match `0x00400` under mask `0x00600`.
- Syntax: `LD_ATTR {.vecsize} {.register_format} : sr(out), src0, src1, src2`
- Fixed: register_index_enable[10:1]=1; texture_enable[9:1]=0
- Fields: register_format (virtual) register_file_format_attr_m; src0[0:3] regblock_add_t; vecsize[11:2] vecsize_ldattr_m; src1[3:3]
  regblock_add_t; src2[6:3] regblock_add_t
- Computed: encoded_register_format[13:3] = first of [0 if (register_format == f16); 1 if (register_format == f32); 2 if (register_format
  == s32); 3 if (register_format == u32); 4 if (register_format == s16); 5 if (register_format == u16); 6 if (register_format == f64); 7
  if (register_format == i64)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[13:7]=98 when format_auto; opcode_not_auto[16:4]=4 when format_not_auto

#### LD_ATTR_IMM

Unit `add.32`, architecture 6.1 to 7.4. Match `0x00000` under mask `0x00400`.
- Syntax: `LD_ATTR_IMM {.vecsize} {.register_format} : sr(out), src0, src1, #attribute_index:uint`
- Fixed: register_index_enable[10:1]=0
- Fields: register_format (virtual) register_file_format_attr_m; src0[0:3] regblock_add_t; vecsize[11:2] vecsize_ldattr_m; src1[3:3]
  regblock_add_t; attribute_index[6:4] uint, max 15
- Computed: encoded_register_format[13:3] = first of [0 if (register_format == f16); 1 if (register_format == f32); 2 if (register_format
  == s32); 3 if (register_format == u32); 4 if (register_format == s16); 5 if (register_format == u16); 6 if (register_format == f64); 7
  if (register_format == i64)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[13:7]=98 when format_auto; opcode_not_auto[16:4]=4 when format_not_auto

#### LD_ATTR_TEX

Unit `add.32`, architecture 6.1 to 7.4. Match `0x00600` under mask `0x00600`.
- Syntax: `LD_ATTR_TEX {.vecsize} {.register_format} : sr(out), src0, src1, src2`
- Fixed: register_index_enable[10:1]=1; texture_enable[9:1]=1
- Fields: register_format (virtual) register_file_format_attr_m; src0[0:3] regblock_add_t; vecsize[11:2] vecsize_ldattr_m; src1[3:3]
  regblock_add_t; src2[6:3] regblock_add_t
- Computed: encoded_register_format[13:3] = first of [0 if (register_format == f16); 1 if (register_format == f32); 2 if (register_format
  == s32); 3 if (register_format == u32); 4 if (register_format == s16); 5 if (register_format == u16); 6 if (register_format == f64); 7
  if (register_format == i64)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[13:7]=98 when format_auto; opcode_not_auto[16:4]=4 when format_not_auto

#### LD_CVT

Unit `add.32`, architecture 6.1 to 7.4. Match `0xC9000` under mask `0xFF800`.
- Syntax: `LD_CVT {.vecsize} : sr(out), src0, src1, src2`
- Fixed: opcode[11:9]=402
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t; vecsize[9:2] vecsize_m, default none

#### LD_GCLK.u64

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD7800` under mask `0xFFFF8`.
- Syntax: `LD_GCLK.u64 {.source} : sr(out)`
- Fixed: opcode[3:17]=110336
- Fields: source[0:3] ld_gclk_source_m

#### LD_TILE

Unit `add.32`, architecture 6.1 to 7.4. Match `0xCB000` under mask `0xFF800`.
- Syntax: `LD_TILE {.vecsize} {.z_stencil} : sr(out), src0, src1, src2`
- Fixed: opcode[11:9]=406
- Fields: src0[0:3] regblock_add_t; z_stencil (virtual) ls_z_stencil_m; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t; vecsize[9:2]
  vecsize_m

#### LD_VAR

Unit `add.32`, architecture 6.1 to 7.0. Match `0x000C0` under mask `0x000C0`.
- Syntax: `LD_VAR {.vecsize} {.register_format} {.sample} {.update} : sr(out), src0, src1`
- Fixed: opcode2[6:2]=3
- Fields: register_format (virtual) ld_var_not_flat_register_file_format_m; sample (virtual) sample_pos_m; src0[0:3] regblock_add_t;
  update (virtual) update_mode_m; src1[3:3] regblock_add_t; vecsize[8:2] vecsize_varying_m, default none
- Computed: mode[10:4] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == centroid) && (update == store)); 2 if
  ((sample == sample) && (update == store)); 3 if ((sample == explicit) && (update == store)); 4 if ((sample == center) && (update ==
  retrieve)); 5 if ((sample == centroid) && (update == retrieve)); 6 if ((sample == sample) && (update == retrieve)); 7 if ((sample ==
  explicit) && (update == retrieve)); 8 if ((sample == center) && (update == conditional)); 9 if ((sample == centroid) && (update ==
  conditional)); 10 if ((sample == center) && (update == clobber)); 11 if ((sample == centroid) && (update == clobber)); 12 if ((sample ==
  sample) && (update == clobber)); 13 if ((sample == explicit) && (update == clobber))]; encoded_register_format[19:1] = first of [0 if
  (register_format == f32); 1 if (register_format == f16)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[14:6]=51 when format_auto; opcode_not_auto[14:5]=20 when format_not_auto

#### LD_VAR

Unit `add.32`, architecture 7.2 to 7.4. Match `0x000C0` under mask `0x000C0`.
- Syntax: `LD_VAR {.vecsize} {.register_format} {.sample} {.update} : sr(out), src0, src1`
- Fixed: opcode2[6:2]=3
- Fields: register_format (virtual) ld_var_not_flat_register_file_format_m; sample (virtual) sample_pos_with_preloads_m; src0[0:3]
  regblock_add_t; update (virtual) update_mode_m; src1[3:3] regblock_add_t; vecsize[8:2] vecsize_varying_m, default none
- Computed: mode[10:4] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == centroid) && (update == store)); 2 if
  ((sample == sample) && (update == store)); 3 if ((sample == explicit) && (update == store)); 4 if ((sample == none) && (update ==
  retrieve)); 8 if ((sample == center) && (update == conditional)); 9 if ((sample == centroid) && (update == conditional)); 10 if ((sample
  == center) && (update == clobber)); 11 if ((sample == centroid) && (update == clobber)); 12 if ((sample == sample) && (update ==
  clobber)); 13 if ((sample == explicit) && (update == clobber))]; encoded_register_format[19:1] = first of [0 if (register_format ==
  f32); 1 if (register_format == f16)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[14:6]=51 when format_auto; opcode_not_auto[14:5]=20 when format_not_auto

#### LD_VAR_FLAT

Unit `add.32`, architecture 6.1 to 7.4. Match `0x000C0` under mask `0x000C0`.
- Syntax: `LD_VAR_FLAT {.vecsize} {.register_format} {.function} : sr(out), src1`
- Fixed: opcode2[6:2]=3
- Fields: function[0:3] flat_fnc_m, default none; register_format (virtual) ld_var_flat_register_file_format_m; src1[3:3] regblock_add_t;
  vecsize[8:2] vecsize_varying_m, default none
- Computed: integer_enable[10:1] = first of [0 if ((register_format == f32) || (register_format == f16)); 1 if ((register_format == u32)
  || (register_format == s32))] when format_not_auto; encoded_register_format[19:1] = first of [0 if ((register_format == f32) ||
  (register_format == u32)); 1 if ((register_format == f16) || (register_format == s32))] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: mode_auto[10:4]=14 when format_auto; mode_not_auto[11:3]=7 when format_not_auto; opcode_auto[14:6]=51 when format_auto;
  opcode_not_auto[14:5]=20 when format_not_auto

#### LD_VAR_FLAT_IMM

Unit `add.32`, architecture 6.1 to 7.4. Match `0x00000` under mask `0x00000`.
- Syntax: `LD_VAR_FLAT_IMM {.vecsize} {.register_format} {.function} : sr(out), #index:uint`
- Fields: function[0:3] flat_fnc_m, default none; register_format (virtual) ld_var_flat_register_file_format_m; index[3:5] uint, max 19;
  vecsize[8:2] vecsize_varying_m, default none
- Computed: integer_enable[10:1] = first of [0 if ((register_format == f32) || (register_format == f16)); 1 if ((register_format == u32)
  || (register_format == s32))] when format_not_auto; encoded_register_format[19:1] = first of [0 if ((register_format == f32) ||
  (register_format == u32)); 1 if ((register_format == f16) || (register_format == s32))] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: mode_auto[10:4]=14 when format_auto; mode_not_auto[11:3]=7 when format_not_auto; opcode_auto[14:6]=51 when format_auto;
  opcode_not_auto[14:5]=20 when format_not_auto

#### LD_VAR_IMM

Unit `add.32`, architecture 6.1 to 7.0. Match `0x00000` under mask `0x00000`.
- Syntax: `LD_VAR_IMM {.vecsize} {.register_format} {.sample} {.update} : sr(out), src0, #index:uint`
- Fields: register_format (virtual) ld_var_not_flat_register_file_format_m; sample (virtual) sample_pos_m; src0[0:3] regblock_add_t;
  update (virtual) update_mode_m; index[3:5] uint, max 19; vecsize[8:2] vecsize_varying_m, default none
- Computed: mode[10:4] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == centroid) && (update == store)); 2 if
  ((sample == sample) && (update == store)); 3 if ((sample == explicit) && (update == store)); 4 if ((sample == center) && (update ==
  retrieve)); 5 if ((sample == centroid) && (update == retrieve)); 6 if ((sample == sample) && (update == retrieve)); 7 if ((sample ==
  explicit) && (update == retrieve)); 8 if ((sample == center) && (update == conditional)); 9 if ((sample == centroid) && (update ==
  conditional)); 10 if ((sample == center) && (update == clobber)); 11 if ((sample == centroid) && (update == clobber)); 12 if ((sample ==
  sample) && (update == clobber)); 13 if ((sample == explicit) && (update == clobber))]; encoded_register_format[19:1] = first of [0 if
  (register_format == f32); 1 if (register_format == f16)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[14:6]=51 when format_auto; opcode_not_auto[14:5]=20 when format_not_auto

#### LD_VAR_IMM

Unit `add.32`, architecture 7.2 to 7.4. Match `0x00000` under mask `0x00000`.
- Syntax: `LD_VAR_IMM {.vecsize} {.register_format} {.sample} {.update} : sr(out), src0, #index:uint`
- Fields: register_format (virtual) ld_var_not_flat_register_file_format_m; sample (virtual) sample_pos_with_preloads_m; src0[0:3]
  regblock_add_t; update (virtual) update_mode_m; index[3:5] uint, max 19; vecsize[8:2] vecsize_varying_m, default none
- Computed: mode[10:4] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == centroid) && (update == store)); 2 if
  ((sample == sample) && (update == store)); 3 if ((sample == explicit) && (update == store)); 4 if ((sample == none) && (update ==
  retrieve)); 8 if ((sample == center) && (update == conditional)); 9 if ((sample == centroid) && (update == conditional)); 10 if ((sample
  == center) && (update == clobber)); 11 if ((sample == centroid) && (update == clobber)); 12 if ((sample == sample) && (update ==
  clobber)); 13 if ((sample == explicit) && (update == clobber))]; encoded_register_format[19:1] = first of [0 if (register_format ==
  f32); 1 if (register_format == f16)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[14:6]=51 when format_auto; opcode_not_auto[14:5]=20 when format_not_auto

#### LD_VAR_SPECIAL

Unit `add.32`, architecture 6.1 to 7.0. Match `0x000A0` under mask `0x003E0`.
- Syntax: `LD_VAR_SPECIAL {.vecsize} {.register_format} {.varying_name} {.sample} {.update} : sr(out), src0`
- Fixed: opcode2[5:3]=5; reserved[8:2]=0
- Fields: register_format (virtual) ld_var_not_flat_register_file_format_m; sample (virtual) sample_pos_m; src0[0:3] regblock_add_t;
  update (virtual) update_mode_m; varying_name (virtual) varying_name_m; vecsize (virtual) vecsize_varying_m, default none
- Computed: mode[10:4] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == centroid) && (update == store)); 2 if
  ((sample == sample) && (update == store)); 3 if ((sample == explicit) && (update == store)); 4 if ((sample == center) && (update ==
  retrieve)); 5 if ((sample == centroid) && (update == retrieve)); 6 if ((sample == sample) && (update == retrieve)); 7 if ((sample ==
  explicit) && (update == retrieve)); 8 if ((sample == center) && (update == conditional)); 9 if ((sample == centroid) && (update ==
  conditional)); 10 if ((sample == center) && (update == clobber)); 11 if ((sample == centroid) && (update == clobber)); 12 if ((sample ==
  sample) && (update == clobber)); 13 if ((sample == explicit) && (update == clobber))]; encoded_register_format[19:1] = first of [0 if
  (register_format == f32); 1 if (register_format == f16)] when format_not_auto; checked_varying_name[3:2] = first of [0 if ((varying_name
  == point) && (vecsize == v2) && (update == clobber)); 2 if ((varying_name == frag_w) && (vecsize == none) && (update == clobber)); 3 if
  ((varying_name == frag_z) && (vecsize == none) && (update == clobber) && (sample != explicit) && (register_format != auto))]
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[14:6]=51 when format_auto; opcode_not_auto[14:5]=20 when format_not_auto

#### LD_VAR_SPECIAL

Unit `add.32`, architecture 7.2 to 7.4. Match `0x000A0` under mask `0x003E0`.
- Syntax: `LD_VAR_SPECIAL {.vecsize} {.register_format} {.varying_name} {.sample} {.update} : sr(out), src0`
- Fixed: opcode2[5:3]=5; reserved[8:2]=0
- Fields: register_format (virtual) ld_var_not_flat_register_file_format_m; sample (virtual) sample_pos_with_preloads_m; src0[0:3]
  regblock_add_t; update (virtual) update_mode_m; varying_name (virtual) varying_name_m; vecsize (virtual) vecsize_varying_m, default none
- Computed: mode[10:4] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == centroid) && (update == store)); 2 if
  ((sample == sample) && (update == store)); 3 if ((sample == explicit) && (update == store)); 4 if ((sample == none) && (update ==
  retrieve)); 8 if ((sample == center) && (update == conditional)); 9 if ((sample == centroid) && (update == conditional)); 10 if ((sample
  == center) && (update == clobber)); 11 if ((sample == centroid) && (update == clobber)); 12 if ((sample == sample) && (update ==
  clobber)); 13 if ((sample == explicit) && (update == clobber))]; encoded_register_format[19:1] = first of [0 if (register_format ==
  f32); 1 if (register_format == f16)] when format_not_auto; checked_varying_name[3:2] = first of [0 if ((varying_name == point) &&
  (vecsize == v2) && (update == clobber)); 2 if ((varying_name == frag_w) && (vecsize == none) && (update == clobber)); 3 if
  ((varying_name == frag_z) && (vecsize == none) && (update == clobber) && (sample != explicit) && (register_format != auto))]
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode_auto[14:6]=51 when format_auto; opcode_not_auto[14:5]=20 when format_not_auto

#### LEA_ATTR

Unit `add.32`, architecture 6.1 to 7.4. Match `0xC0400` under mask `0xF0600`.
- Syntax: `LEA_ATTR {.register_format} : sr(out), src0, src1, src2`
- Fixed: register_index_enable[10:1]=1; opcode[16:4]=12; texture_enable[9:1]=0
- Fields: register_format (virtual) register_file_format_attr_m; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3]
  regblock_add_t
- Computed: encoded_register_format[11:3] = first of [0 if (register_format == f16); 1 if (register_format == f32); 2 if (register_format
  == s32); 3 if (register_format == u32); 4 if (register_format == s16); 5 if (register_format == u16); 6 if (register_format == f64); 7
  if (register_format == i64)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode2_auto[11:5]=16 when format_auto; opcode2_not_auto[14:2]=0 when format_not_auto

#### LEA_ATTR_IMM

Unit `add.32`, architecture 6.1 to 7.4. Match `0xC0000` under mask `0xF0400`.
- Syntax: `LEA_ATTR_IMM {.register_format} : sr(out), src0, src1, #attribute_index:uint`
- Fixed: register_index_enable[10:1]=0; opcode[16:4]=12
- Fields: register_format (virtual) register_file_format_attr_m; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; attribute_index[6:4]
  uint, max 15
- Computed: encoded_register_format[11:3] = first of [0 if (register_format == f16); 1 if (register_format == f32); 2 if (register_format
  == s32); 3 if (register_format == u32); 4 if (register_format == s16); 5 if (register_format == u16); 6 if (register_format == f64); 7
  if (register_format == i64)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode2_auto[11:5]=16 when format_auto; opcode2_not_auto[14:2]=0 when format_not_auto

#### LEA_ATTR_TEX

Unit `add.32`, architecture 6.1 to 7.4. Match `0xC0600` under mask `0xF0600`.
- Syntax: `LEA_ATTR_TEX {.register_format} : sr(out), src0, src1, src2`
- Fixed: register_index_enable[10:1]=1; opcode[16:4]=12; texture_enable[9:1]=1
- Fields: register_format (virtual) register_file_format_attr_m; src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3]
  regblock_add_t
- Computed: encoded_register_format[11:3] = first of [0 if (register_format == f16); 1 if (register_format == f32); 2 if (register_format
  == s32); 3 if (register_format == u32); 4 if (register_format == s16); 5 if (register_format == u16); 6 if (register_format == f64); 7
  if (register_format == i64)] when format_not_auto
- States: format_auto: register_format == auto; format_not_auto: register_format != auto
- Per state: opcode2_auto[11:5]=16 when format_auto; opcode2_not_auto[14:2]=0 when format_not_auto

#### LEA_TEX

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD6600` under mask `0xFF600`.
- Syntax: `LEA_TEX {.format} : sr(out), src0, src1, src2`
- Fixed: opcode[12:8]=214; register_index_enable[9:2]=3
- Fields: src0[0:3] regblock_add_t; format[11:1] lea_tex_format_m; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t

#### LEA_TEX_IMM

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD6000` under mask `0xFF000`.
- Syntax: `LEA_TEX_IMM {.format} : sr(out), src0, src1, #image_index:uint`
- Fixed: opcode[12:8]=214
- Fields: src0[0:3] regblock_add_t; format[11:1] lea_tex_format_m; src1[3:3] regblock_add_t; image_index[6:5] uint, max 23

#### LOAD.i128

Unit `add.32`, architecture 6.1 to 7.4. Match `0x61000` under mask `0xFFE00`.
- Syntax: `LOAD.i128 {.seg} : sr(out), src0, src1`
- Fixed: opcode[14:6]=24; opcode2[9:5]=8
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_load, default none

#### LOAD.i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x60000` under mask `0xFC000`.
- Syntax: `LOAD.i16 {.seg} {.lane} {.extend} : sr(out), src0, src1`
- Fixed: opcode[14:6]=24
- Fields: extend (virtual) extend_or_none_m, default none; lane (virtual) load_lane_16_m, default h0; src0[0:3] regblock_add_t; src1[3:3]
  regblock_add_t; seg[6:3] segment_m_load, default none
- Computed: encoded_lane[9:1] = first of [0 if (lane == h0); 1 if (lane == h1)] when widen_none; unsigned[9:1] = first of [0 if (extend ==
  sext); 1 if (extend == zext)] when widen_32 widen_64
- States: widen_32: (extend != none) && (lane == w0); widen_64: (extend != none) && (lane == d0); widen_none: (extend == none) && ((lane
  == h0) || (lane == h1))
- Per state: opcode2_widen_32[10:4]=12 when widen_32; opcode2_widen_64[10:4]=6 when widen_64; opcode2_widen_none[10:4]=2 when widen_none

#### LOAD.i24

Unit `add.32`, architecture 6.1 to 7.4. Match `0x65000` under mask `0xFFE00`.
- Syntax: `LOAD.i24 {.seg} : sr(out), src0, src1`
- Fixed: opcode[12:8]=101; opcode2[9:3]=0
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_load, default none

#### LOAD.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x60000` under mask `0xFC000`.
- Syntax: `LOAD.i32 {.seg} {.lane} {.extend} : sr(out), src0, src1`
- Fixed: opcode[14:6]=24
- Fields: extend (virtual) extend_or_none_m, default none; lane (virtual) load_lane_32_m, default none; src0[0:3] regblock_add_t;
  src1[3:3] regblock_add_t; seg[6:3] segment_m_load, default none
- Computed: unsigned[9:1] = first of [0 if (extend == sext); 1 if (extend == zext)] when widen_64
- States: widen_64: (extend != none) && (lane == d0); widen_none: (extend == none) && (lane == none)
- Per state: opcode2_widen_64[10:4]=7 when widen_64; opcode2_widen_none[9:5]=6 when widen_none

#### LOAD.i48

Unit `add.32`, architecture 6.1 to 7.4. Match `0x65200` under mask `0xFFE00`.
- Syntax: `LOAD.i48 {.seg} : sr(out), src0, src1`
- Fixed: opcode[12:8]=101; opcode2[9:3]=1
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_load, default none

#### LOAD.i64

Unit `add.32`, architecture 6.1 to 7.4. Match `0x60E00` under mask `0xFFE00`.
- Syntax: `LOAD.i64 {.seg} : sr(out), src0, src1`
- Fixed: opcode[14:6]=24; opcode2[9:5]=7
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_load, default none

#### LOAD.i8

Unit `add.32`, architecture 6.1 to 7.4. Match `0x60000` under mask `0xFC000`.
- Syntax: `LOAD.i8 {.seg} {.lane} {.extend} : sr(out), src0, src1`
- Fixed: opcode[14:6]=24
- Fields: extend (virtual) extend_or_none_m, default none; lane (virtual) load_lane_8_m, default b0; src0[0:3] regblock_add_t; src1[3:3]
  regblock_add_t; seg[6:3] segment_m_load, default none
- Computed: encoded_lane_widen_16[10:1] = first of [0 if (lane == h0); 1 if (lane == h1)] when widen_16; encoded_lane_widen_none[9:2] =
  first of [0 if (lane == b0); 1 if (lane == b1); 2 if (lane == b2); 3 if (lane == b3)] when widen_none; unsigned[9:1] = first of [0 if
  (extend == sext); 1 if (extend == zext)] when widen_16 widen_32 widen_64
- States: widen_16: (extend != none) && ((lane == h0) || (lane == h1)); widen_32: (extend != none) && (lane == w0); widen_64: (extend !=
  none) && (lane == d0); widen_none: (extend == none) && ((lane == b0) || (lane == b1) || (lane == b2) || (lane == b3))
- Per state: opcode2_widen_32[10:4]=13 when widen_32; opcode2_widen_64[10:4]=5 when widen_64; opcode2_widen_16[11:3]=7 when widen_16;
  opcode2_widen_none[11:3]=0 when widen_none

#### LOAD.i96

Unit `add.32`, architecture 6.1 to 7.4. Match `0x65400` under mask `0xFFE00`.
- Syntax: `LOAD.i96 {.seg} : sr(out), src0, src1`
- Fixed: opcode[12:8]=101; opcode2[9:3]=2
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_load, default none

#### LOGB.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D9A0` under mask `0xFFFE0`.
- Syntax: `LOGB.f32 : src0{.widen}`
- Fixed: opcode[13:7]=30; opcode3[5:1]=1; opcode2[6:7]=102
- Fields: src0[0:3] regblock_add_t; widen[3:2] widen_f_enc123_m, default none

#### LOGB.f32

Unit `fma.32`, architecture 6.1. Match `0x7019A0` under mask `0x7FFFE0`.
- Syntax: `LOGB.f32 : src0{.widen}`
- Fixed: opcode[13:10]=896; opcode3[5:1]=1; opcode2[6:7]=102
- Fields: src0[0:3] regblock_fma_01_t; widen[3:2] widen_f_enc123_m, default none

#### LOGB.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D980` under mask `0xFFFE0`.
- Syntax: `LOGB.v2f16 : src0{.swz}`
- Fixed: opcode[13:7]=30; opcode3[5:1]=0; opcode2[6:7]=102
- Fields: src0[0:3] regblock_add_t; swz[3:2] swiz_m, default h01

#### LOGB.v2f16

Unit `fma.32`, architecture 6.1. Match `0x701980` under mask `0x7FFFE0`.
- Syntax: `LOGB.v2f16 : src0{.swz}`
- Fixed: opcode[13:10]=896; opcode3[5:1]=0; opcode2[6:7]=102
- Fields: src0[0:3] regblock_fma_01_t; swz[3:2] swiz_m, default h01

#### LROT.i32 (alias of LROT_DOUBLE)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33B000` under mask `0x7FF800`.
- Syntax: `LROT.i32 : src0, src2{.lane}{.bytes}`
- Fixed: result_word[11:1]=0; opcode2[12:6]=59; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### LROT.i32

Unit `add.32`, architecture 6.1. Match `0xEEF00` under mask `0xFFF00`.
- Syntax: `LROT.i32 : src0, src1{.lane}`
- Fixed: opcode[16:4]=14; opcode2[8:8]=239
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; lane[6:2] lane8_m, default b0

#### LROT_DOUBLE.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33B000` under mask `0x7FF000`.
- Syntax: `LROT_DOUBLE.i32 {.result_word} : src0, src1, src2{.lane}{.bytes}`
- Fixed: opcode2[12:6]=59; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; result_word[11:1] lane32_m, default w0; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### LSHIFT.i32 (alias of LSHIFT_OR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x317018` under mask `0x7F7838`.
- Syntax: `LSHIFT.i32 {.not_result} : src0, src2{.lane}`
- Fixed: opcode3[11:2]=2; operation[13:1]=1; not1[14:1]=1; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12; src1[3:3]=3
- Fields: src0[0:3] regblock_fma_01_t; not_result[15:1] not_result_m, default none; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m,
  default b0

#### LSHIFT.v2i16 (alias of LSHIFT_OR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x316018` under mask `0x7F6038`.
- Syntax: `LSHIFT.v2i16 {.not_result} : src0, src2{.lanes}`
- Fixed: operation[13:1]=1; not1[14:1]=1; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12; src1[3:3]=3
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; not_result[15:1] not_result_m, default none;
  src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### LSHIFT.v4i8 (alias of LSHIFT_OR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x316018` under mask `0x7F6038`.
- Syntax: `LSHIFT.v4i8 {.not_result} : src0, src2{.lanes}`
- Fixed: operation[13:1]=1; not1[14:1]=1; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12; src1[3:3]=3
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; not_result[15:1] not_result_m, default none;
  src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### LSHIFT_AND.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x311000` under mask `0x7F3800`.
- Syntax: `LSHIFT_AND.i32 {.not_result} : src0, src1{.not1}, src2{.lane}`
- Fixed: opcode3[11:2]=2; operation[13:1]=0; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; not1[14:1] not_m, default none; not_result[15:1] not_result_enc10_m, default none; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### LSHIFT_AND.i32

Unit `add.32`, architecture 6.1. Match `0xE4000` under mask `0xFC800`.
- Syntax: `LSHIFT_AND.i32 {.not_result} : src0, src1{.not1}, src2{.lane}`
- Fixed: operation[11:1]=0; shift_dir[14:1]=1; opcode2[15:1]=0; opcode[16:4]=14
- Fields: src0[0:3] regblock_add_t; not1[12:1] not_m, default none; not_result[13:1] not_result_enc10_m, default none; src1[3:3]
  regblock_add_t; src2[6:3] regblock_add_t; lane[9:2] lane8_m, default b0

#### LSHIFT_AND.v2i16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x310000` under mask `0x7F2000`.
- Syntax: `LSHIFT_AND.v2i16 {.not_result} : src0, src1{.not1}, src2{.lanes}`
- Fixed: operation[13:1]=0; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; not1[14:1] not_m, default none; not_result[15:1]
  not_result_enc10_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### LSHIFT_AND.v4i8

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x310000` under mask `0x7F2000`.
- Syntax: `LSHIFT_AND.v4i8 {.not_result} : src0, src1{.not1}, src2{.lanes}`
- Fixed: operation[13:1]=0; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; not1[14:1] not_m, default none;
  not_result[15:1] not_result_enc10_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### LSHIFT_DOUBLE.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33C000` under mask `0x7FF000`.
- Syntax: `LSHIFT_DOUBLE.i32 {.result_word} : src0, src1, src2{.lane}{.bytes}`
- Fixed: opcode2[12:6]=60; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; result_word[11:1] lane32_m, default w0; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### LSHIFT_OR.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x313000` under mask `0x7F3800`.
- Syntax: `LSHIFT_OR.i32 {.not_result} : src0, src1{.not1}, src2{.lane}`
- Fixed: opcode3[11:2]=2; operation[13:1]=1; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; not1[14:1] not_enc10_m, default none; not_result[15:1] not_result_m, default none; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### LSHIFT_OR.i32

Unit `add.32`, architecture 6.1. Match `0xE4800` under mask `0xFC800`.
- Syntax: `LSHIFT_OR.i32 {.not_result} : src0, src1{.not1}, src2{.lane}`
- Fixed: operation[11:1]=1; shift_dir[14:1]=1; opcode2[15:1]=0; opcode[16:4]=14
- Fields: src0[0:3] regblock_add_t; not1[12:1] not_enc10_m, default none; not_result[13:1] not_result_m, default none; src1[3:3]
  regblock_add_t; src2[6:3] regblock_add_t; lane[9:2] lane8_m, default b0

#### LSHIFT_OR.v2i16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x312000` under mask `0x7F2000`.
- Syntax: `LSHIFT_OR.v2i16 {.not_result} : src0, src1{.not1}, src2{.lanes}`
- Fixed: operation[13:1]=1; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; not1[14:1] not_enc10_m, default none;
  not_result[15:1] not_result_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### LSHIFT_OR.v4i8

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x312000` under mask `0x7F2000`.
- Syntax: `LSHIFT_OR.v4i8 {.not_result} : src0, src1{.not1}, src2{.lanes}`
- Fixed: operation[13:1]=1; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; not1[14:1] not_enc10_m, default none;
  not_result[15:1] not_result_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### LSHIFT_XOR.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x325000` under mask `0x7FD800`.
- Syntax: `LSHIFT_XOR.i32 {.not_result} : src0, src1, src2{.lane}`
- Fixed: opcode3[11:2]=2; shift_dir[14:1]=1; opcode2[15:3]=4; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; not_result[13:1] not_result_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### LSHIFT_XOR.i32

Unit `add.32`, architecture 6.1. Match `0xE9000` under mask `0xFF000`.
- Syntax: `LSHIFT_XOR.i32 {.not_result} : src0, src1, src2{.lane}`
- Fixed: shift_dir[12:1]=1; opcode2[13:3]=4; opcode[16:4]=14
- Fields: src0[0:3] regblock_add_t; not_result[11:1] not_result_m, default none; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t;
  lane[9:2] lane8_m, default b0

#### LSHIFT_XOR.v2i16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x324000` under mask `0x7FC000`.
- Syntax: `LSHIFT_XOR.v2i16 {.not_result} : src0, src1, src2{.lanes}`
- Fixed: shift_dir[14:1]=1; opcode2[15:3]=4; opcode[18:5]=12
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; not_result[13:1] not_result_m, default none;
  src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### LSHIFT_XOR.v4i8

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x324000` under mask `0x7FC000`.
- Syntax: `LSHIFT_XOR.v4i8 {.not_result} : src0, src1, src2{.lanes}`
- Fixed: shift_dir[14:1]=1; opcode2[15:3]=4; opcode[18:5]=12
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; not_result[13:1] not_result_m, default none;
  src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### MKVEC.v2i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x75300` under mask `0xFFF00`.
- Syntax: `MKVEC.v2i16 : src0{.lane0}, src1{.lane1}`
- Fixed: opcode[8:12]=1875
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; lane0[6:1] lane16_m, default h0; lane1[7:1] lane16_m, default h0

#### MKVEC.v2i16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x70F000` under mask `0x7FFF00`.
- Syntax: `MKVEC.v2i16 : src0{.lane0}, src1{.lane1}`
- Fixed: opcode[8:15]=28912
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; lane0[6:1] lane16_m, default h0; lane1[7:1] lane16_m, default h0

#### MKVEC.v4i8

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x710000` under mask `0x7F0000`.
- Syntax: `MKVEC.v4i8 : src0{.lane0}, src1{.lane1}, src2{.lane2}, src3{.lane3}`
- Fixed: opcode[16:7]=113
- Fields: src0[0:3] regblock_fma_01_t; lane0[12:1] lane8_m_restrict_02, default b0; lane1[13:1] lane8_m_restrict_02, default b0;
  lane2[14:1] lane8_m_restrict_02, default b0; lane3[15:1] lane8_m_restrict_02, default b0; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t; src3[9:3] regblock_fma_23_t

#### MOV.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D968` under mask `0xFFFF8`.
- Syntax: `MOV.i32 : src0`
- Fixed: opcode[13:7]=30; opcode3[3:1]=1; swz[4:2]=2; opcode2[6:7]=101
- Fields: src0[0:3] regblock_add_t

#### MOV.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701968` under mask `0x7FFFF8`.
- Syntax: `MOV.i32 : src0`
- Fixed: opcode[13:10]=896; opcode3[3:1]=1; swz[4:2]=2; opcode2[6:7]=101
- Fields: src0[0:3] regblock_fma_01_t

#### MUX.i32

Unit `fma.32`, architecture 6.1. Match `0x707800` under mask `0x7FF800`.
- Syntax: `MUX.i32 {.cmpf} : src0, src1, src2`
- Fixed: opcode[11:12]=3599
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; cmpf[9:2] mux_cmpf_m, default int_zero

#### MUX.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x74000` under mask `0xFF800`.
- Syntax: `MUX.i32 {.cmpf} : src0, src1, src2`
- Fixed: opcode[11:9]=232
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t; cmpf[9:2] mux_cmpf_m, default int_zero

#### MUX.v2i16

Unit `fma.32`, architecture 6.1. Match `0x708000` under mask `0x7FC000`.
- Syntax: `MUX.v2i16 {.cmpf} : src0{.swap0}, src1{.swap1}, src2{.swap2}`
- Fixed: opcode[14:9]=450
- Fields: src0[0:3] regblock_fma_01_t; swap2[11:1] swap_m, default h01; swap1[12:1] swap_m, default h01; swap0[13:1] swap_m, default h01;
  src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; cmpf[9:2] mux_cmpf_m, default int_zero

#### MUX.v2i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x70000` under mask `0xFC000`.
- Syntax: `MUX.v2i16 {.cmpf} : src0{.swap0}, src1{.swap1}, src2{.swap2}`
- Fixed: opcode[14:6]=28
- Fields: src0[0:3] regblock_add_t; swap2[11:1] swap_m, default h01; swap1[12:1] swap_m, default h01; swap0[13:1] swap_m, default h01;
  src1[3:3] regblock_add_t; src2[6:3] regblock_add_t; cmpf[9:2] mux_cmpf_m, default int_zero

#### MUX.v4i8

Unit `fma.32`, architecture 6.1. Match `0x707000` under mask `0x7FFC00`.
- Syntax: `MUX.v4i8 {.cmpf} : src0, src1, src2`
- Fixed: opcode[10:13]=7196
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; cmpf[9:1] mux_cmpf8_m, default int_zero

#### MUX.v4i8

Unit `add.32`, architecture 6.1 to 7.4. Match `0x74800` under mask `0xFFC00`.
- Syntax: `MUX.v4i8 {.cmpf} : src0, src1, src2`
- Fixed: opcode[10:10]=466
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t; cmpf[9:1] mux_cmpf8_m, default int_zero

#### NOP.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D964` under mask `0xFFFFF`.
- Syntax: `NOP.i32 : `
- Fixed: src0[0:3]=4; opcode[13:7]=30; opcode2[3:10]=812

#### NOP.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701963` under mask `0x7FFFFF`.
- Syntax: `NOP.i32 : `
- Fixed: src0[0:3]=3; opcode[13:10]=896; opcode2[3:10]=812

#### NOT.i32 (alias of LSHIFT_OR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x31F0C0` under mask `0x7FFFC0`.
- Syntax: `NOT.i32 : src0`
- Fixed: opcode3[11:2]=2; operation[13:1]=1; not1[14:1]=1; not_result[15:1]=1; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12;
  src2[6:3]=3; lane[9:2]=0
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t

#### OR.i32 (alias of LSHIFT_OR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x3130C0` under mask `0x7F3FC0`.
- Syntax: `OR.i32 {.not_result} : src0, src1{.not1}`
- Fixed: opcode3[11:2]=2; operation[13:1]=1; shift_dir[16:1]=1; opcode2[17:1]=0; opcode[18:5]=12; src2[6:3]=3; lane[9:2]=0
- Fields: src0[0:3] regblock_fma_01_t; not1[14:1] not_enc10_m, default none; not_result[15:1] not_result_m, default none; src1[3:3]
  regblock_fma_01_t

#### POPCOUNT.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x73C6D8` under mask `0x7FFFF8`.
- Syntax: `POPCOUNT.i32 : src0`
- Fixed: src1[3:3]=3; src2[6:3]=3; opcode[9:14]=14819
- Fields: src0[0:3] regblock_fma_01_t

#### QUIET.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D970` under mask `0xFFFF8`.
- Syntax: `QUIET.f32 : src0`
- Fixed: opcode[13:7]=30; opcode2[3:10]=814
- Fields: src0[0:3] regblock_add_t

#### QUIET.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701970` under mask `0x7FFFF8`.
- Syntax: `QUIET.f32 : src0`
- Fixed: opcode[13:10]=896; opcode2[3:10]=814
- Fields: src0[0:3] regblock_fma_01_t

#### QUIET.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D900` under mask `0xFFFC8`.
- Syntax: `QUIET.v2f16 : src0{.swz}`
- Fixed: opcode[13:7]=30; opcode3[3:1]=0; opcode2[6:7]=100
- Fields: src0[0:3] regblock_add_t; swz[4:2] swiz_m, default h01

#### QUIET.v2f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701900` under mask `0x7FFFC8`.
- Syntax: `QUIET.v2f16 : src0{.swz}`
- Fixed: opcode[13:10]=896; opcode3[3:1]=0; opcode2[6:7]=100
- Fields: src0[0:3] regblock_fma_01_t; swz[4:2] swiz_m, default h01

#### RROT.i32 (alias of RROT_DOUBLE)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33A000` under mask `0x7FF800`.
- Syntax: `RROT.i32 : src0, src2{.lane}{.bytes}`
- Fixed: result_word[11:1]=0; opcode2[12:6]=58; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### RROT.i32

Unit `add.32`, architecture 6.1. Match `0xEEE00` under mask `0xFFF00`.
- Syntax: `RROT.i32 : src0, src1{.lane}`
- Fixed: opcode[16:4]=14; opcode2[8:8]=238
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; lane[6:2] lane8_m, default b0

#### RROT_DOUBLE.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33A000` under mask `0x7FF000`.
- Syntax: `RROT_DOUBLE.i32 {.result_word} : src0, src1, src2{.lane}{.bytes}`
- Fixed: opcode2[12:6]=58; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; result_word[11:1] lane32_m, default w0; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### RSHIFT.i32 (alias of RSHIFT_OR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x307018` under mask `0x7F7838`.
- Syntax: `RSHIFT.i32 {.not_result} : src0, src2{.lane}`
- Fixed: opcode3[11:2]=2; operation[13:1]=1; not1[14:1]=1; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12; src1[3:3]=3
- Fields: src0[0:3] regblock_fma_01_t; not_result[15:1] not_result_m, default none; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m,
  default b0

#### RSHIFT.v2i16 (alias of RSHIFT_OR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x306018` under mask `0x7F6038`.
- Syntax: `RSHIFT.v2i16 {.not_result} : src0, src2{.lanes}`
- Fixed: operation[13:1]=1; not1[14:1]=1; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12; src1[3:3]=3
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; not_result[15:1] not_result_m, default none;
  src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### RSHIFT.v4i8 (alias of RSHIFT_OR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x306018` under mask `0x7F6038`.
- Syntax: `RSHIFT.v4i8 {.not_result} : src0, src2{.lanes}`
- Fixed: operation[13:1]=1; not1[14:1]=1; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12; src1[3:3]=3
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; not_result[15:1] not_result_m, default none;
  src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### RSHIFT_AND.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x301000` under mask `0x7F3800`.
- Syntax: `RSHIFT_AND.i32 {.not_result} : src0, src1{.not1}, src2{.lane}`
- Fixed: opcode3[11:2]=2; operation[13:1]=0; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; not1[14:1] not_m, default none; not_result[15:1] not_result_enc10_m, default none; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### RSHIFT_AND.i32

Unit `add.32`, architecture 6.1. Match `0xE0000` under mask `0xFC800`.
- Syntax: `RSHIFT_AND.i32 {.not_result} : src0, src1{.not1}, src2{.lane}`
- Fixed: operation[11:1]=0; shift_dir[14:1]=0; opcode2[15:1]=0; opcode[16:4]=14
- Fields: src0[0:3] regblock_add_t; not1[12:1] not_m, default none; not_result[13:1] not_result_enc10_m, default none; src1[3:3]
  regblock_add_t; src2[6:3] regblock_add_t; lane[9:2] lane8_m, default b0

#### RSHIFT_AND.v2i16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x300000` under mask `0x7F2000`.
- Syntax: `RSHIFT_AND.v2i16 {.not_result} : src0, src1{.not1}, src2{.lanes}`
- Fixed: operation[13:1]=0; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; not1[14:1] not_m, default none; not_result[15:1]
  not_result_enc10_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### RSHIFT_AND.v4i8

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x300000` under mask `0x7F2000`.
- Syntax: `RSHIFT_AND.v4i8 {.not_result} : src0, src1{.not1}, src2{.lanes}`
- Fixed: operation[13:1]=0; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; not1[14:1] not_m, default none;
  not_result[15:1] not_result_enc10_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### RSHIFT_DOUBLE.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x33D000` under mask `0x7FF000`.
- Syntax: `RSHIFT_DOUBLE.i32 {.result_word} : src0, src1, src2{.lane}{.bytes}`
- Fixed: opcode2[12:6]=61; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; lane[10:1] lane8_m_restrict_02, default b0; result_word[11:1] lane32_m, default w0; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; bytes[9:1] bytes_m, default none

#### RSHIFT_OR.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x303000` under mask `0x7F3800`.
- Syntax: `RSHIFT_OR.i32 {.not_result} : src0, src1{.not1}, src2{.lane}`
- Fixed: opcode3[11:2]=2; operation[13:1]=1; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; not1[14:1] not_enc10_m, default none; not_result[15:1] not_result_m, default none; src1[3:3]
  regblock_fma_01_t; src2[6:3] regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### RSHIFT_OR.i32

Unit `add.32`, architecture 6.1. Match `0xE0800` under mask `0xFC800`.
- Syntax: `RSHIFT_OR.i32 {.not_result} : src0, src1{.not1}, src2{.lane}`
- Fixed: operation[11:1]=1; shift_dir[14:1]=0; opcode2[15:1]=0; opcode[16:4]=14
- Fields: src0[0:3] regblock_add_t; not1[12:1] not_enc10_m, default none; not_result[13:1] not_result_m, default none; src1[3:3]
  regblock_add_t; src2[6:3] regblock_add_t; lane[9:2] lane8_m, default b0

#### RSHIFT_OR.v2i16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x302000` under mask `0x7F2000`.
- Syntax: `RSHIFT_OR.v2i16 {.not_result} : src0, src1{.not1}, src2{.lanes}`
- Fixed: operation[13:1]=1; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; not1[14:1] not_enc10_m, default none;
  not_result[15:1] not_result_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### RSHIFT_OR.v4i8

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x302000` under mask `0x7F2000`.
- Syntax: `RSHIFT_OR.v4i8 {.not_result} : src0, src1{.not1}, src2{.lanes}`
- Fixed: operation[13:1]=1; shift_dir[16:1]=0; opcode2[17:1]=0; opcode[18:5]=12
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; not1[14:1] not_enc10_m, default none;
  not_result[15:1] not_result_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### RSHIFT_XOR.i32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x321000` under mask `0x7FD800`.
- Syntax: `RSHIFT_XOR.i32 {.not_result} : src0, src1, src2{.lane}`
- Fixed: opcode3[11:2]=2; shift_dir[14:1]=0; opcode2[15:3]=4; opcode[18:5]=12
- Fields: src0[0:3] regblock_fma_01_t; not_result[13:1] not_result_m, default none; src1[3:3] regblock_fma_01_t; src2[6:3]
  regblock_fma_23_t; lane[9:2] lane8_m, default b0

#### RSHIFT_XOR.i32

Unit `add.32`, architecture 6.1. Match `0xE8000` under mask `0xFF000`.
- Syntax: `RSHIFT_XOR.i32 {.not_result} : src0, src1, src2{.lane}`
- Fixed: shift_dir[12:1]=0; opcode2[13:3]=4; opcode[16:4]=14
- Fields: src0[0:3] regblock_add_t; not_result[11:1] not_result_m, default none; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t;
  lane[9:2] lane8_m, default b0

#### RSHIFT_XOR.v2i16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x320000` under mask `0x7FC000`.
- Syntax: `RSHIFT_XOR.v2i16 {.not_result} : src0, src1, src2{.lanes}`
- Fixed: shift_dir[14:1]=0; opcode2[15:3]=4; opcode[18:5]=12
- Fields: lanes (virtual) swiz8_2_shift_m, default b02; src0[0:3] regblock_fma_01_t; not_result[13:1] not_result_m, default none;
  src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane_not_replicated[9:2] = first of [1 if (lanes == b01); 2 if (lanes == b23); 3 if (lanes == b02)] when
  shift_not_replicated; shift_lane_replicated[9:2] = first of [0 if (lanes == b00); 1 if (lanes == b11); 2 if (lanes == b22); 3 if (lanes
  == b33)] when shift_replicated
- States: shift_not_replicated: (lanes == b01) || (lanes == b23) || (lanes == b02); shift_replicated: (lanes == b00) || (lanes == b11) ||
  (lanes == b22) || (lanes == b33)
- Per state: opcode3_not_replicated[11:2]=3 when shift_not_replicated; opcode3_replicated[11:2]=1 when shift_replicated

#### RSHIFT_XOR.v4i8

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x320000` under mask `0x7FC000`.
- Syntax: `RSHIFT_XOR.v4i8 {.not_result} : src0, src1, src2{.lanes}`
- Fixed: shift_dir[14:1]=0; opcode2[15:3]=4; opcode[18:5]=12
- Fields: lanes (virtual) replicate8_optional_m, default b0123; src0[0:3] regblock_fma_01_t; not_result[13:1] not_result_m, default none;
  src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t
- Computed: shift_lane[9:2] = first of [0 if (lanes == b0000); 1 if (lanes == b1111); 2 if (lanes == b2222); 3 if (lanes == b3333)] when
  shift_replicated
- States: shift_not_replicated: lanes == b0123; shift_replicated: lanes != b0123
- Per state: opcode3_replicated[11:2]=0 when shift_replicated; opcode3_not_replicated[9:4]=12 when shift_not_replicated

#### S16_TO_F32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CCE0` under mask `0xFFFE8`.
- Syntax: `S16_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0; opcode2[5:8]=103
- Fields: src0[0:3] regblock_add_t; lane0[4:1] lane16_m, default h0

#### S16_TO_F32

Unit `fma.32`, architecture 6.1. Match `0x700CE0` under mask `0x7FFFE8`.
- Syntax: `S16_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0; opcode2[5:8]=103
- Fields: src0[0:3] regblock_fma_01_t; lane0[4:1] lane16_m, default h0

#### S16_TO_S32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CCC0` under mask `0xFFFE8`.
- Syntax: `S16_TO_S32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0; opcode2[5:8]=102
- Fields: src0[0:3] regblock_add_t; lane0[4:1] lane16_m, default h0

#### S16_TO_S32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700CC0` under mask `0x7FFFE8`.
- Syntax: `S16_TO_S32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0; opcode2[5:8]=102
- Fields: src0[0:3] regblock_fma_01_t; lane0[4:1] lane16_m, default h0

#### S32_TO_F32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C000` under mask `0xFE008`.
- Syntax: `S32_TO_F32 {.round} : src0`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode2_rtna[4:9]=208 when rtna; opcode2_not_rtna[6:7]=47 when not_rtna

#### S32_TO_F32

Unit `fma.32`, architecture 6.1. Match `0x700000` under mask `0x7FE008`.
- Syntax: `S32_TO_F32 {.round} : src0`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode2_rtna[4:9]=208 when rtna; opcode2_not_rtna[6:7]=47 when not_rtna

#### S8_TO_F32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CB80` under mask `0xFFFC8`.
- Syntax: `S8_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0; opcode2[6:7]=46
- Fields: src0[0:3] regblock_add_t; lane0[4:2] lane8_m, default b0

#### S8_TO_F32

Unit `fma.32`, architecture 6.1. Match `0x700B80` under mask `0x7FFFC8`.
- Syntax: `S8_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0; opcode2[6:7]=46
- Fields: src0[0:3] regblock_fma_01_t; lane0[4:2] lane8_m, default b0

#### S8_TO_S32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CB40` under mask `0xFFFC8`.
- Syntax: `S8_TO_S32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0; opcode2[6:7]=45
- Fields: src0[0:3] regblock_add_t; lane0[4:2] lane8_m, default b0

#### S8_TO_S32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700B40` under mask `0x7FFFC8`.
- Syntax: `S8_TO_S32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0; opcode2[6:7]=45
- Fields: src0[0:3] regblock_fma_01_t; lane0[4:2] lane8_m, default b0

#### SEG_ADD

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D500` under mask `0xFFF40`.
- Syntax: `SEG_ADD {.seg} {.preserve_null} : src0`
- Fixed: opcode[13:7]=30; subtract[6:1]=0; opcode2[8:5]=21
- Fields: src0[0:3] regblock_add_t; seg[3:3] seg_add_sub_seg_m; preserve_null[7:1] seg_add_sub_null_m, default none

#### SEG_ADD

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701500` under mask `0x7FFF40`.
- Syntax: `SEG_ADD {.seg} {.preserve_null} : src0`
- Fixed: opcode[13:10]=896; subtract[6:1]=0; opcode2[8:5]=21
- Fields: src0[0:3] regblock_fma_01_t; seg[3:3] seg_add_sub_seg_m; preserve_null[7:1] seg_add_sub_null_m, default none

#### SEG_SUB

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D540` under mask `0xFFF40`.
- Syntax: `SEG_SUB {.seg} {.preserve_null} : src0`
- Fixed: opcode[13:7]=30; subtract[6:1]=1; opcode2[8:5]=21
- Fields: src0[0:3] regblock_add_t; seg[3:3] seg_add_sub_seg_m; preserve_null[7:1] seg_add_sub_null_m, default none

#### SEG_SUB

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x701540` under mask `0x7FFF40`.
- Syntax: `SEG_SUB {.seg} {.preserve_null} : src0`
- Fixed: opcode[13:10]=896; subtract[6:1]=1; opcode2[8:5]=21
- Fields: src0[0:3] regblock_fma_01_t; seg[3:3] seg_add_sub_seg_m; preserve_null[7:1] seg_add_sub_null_m, default none

#### SHADDXH.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3F8C0` under mask `0xFFFC0`.
- Syntax: `SHADDXH.i32 : src0, src1`
- Fixed: opcode[12:8]=63; opcode2[6:6]=35
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t

#### SHADDXL.i64

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x70E600` under mask `0x7FFE00`.
- Syntax: `SHADDXL.i64 : src0, src1, #shift:uint`
- Fixed: opcode[12:11]=1806; opcode2[9:3]=3
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; shift[6:3] uint, max 7

#### SHADDXL.s32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x70E800` under mask `0x7FF800`.
- Syntax: `SHADDXL.s32 : src0, src1{.lane}, #shift:uint`
- Fixed: opcode2[11:1]=1; opcode[12:11]=1806
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; shift[6:3] uint, max 7; lane[9:2] widen_shaddxl_m

#### SHADDXL.u32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x70E000` under mask `0x7FF800`.
- Syntax: `SHADDXL.u32 : src0, src1{.lane}, #shift:uint`
- Fixed: opcode2[11:1]=0; opcode[12:11]=1806
- Fields: src0[0:3] regblock_fma_01_t; src1[3:3] regblock_fma_01_t; shift[6:3] uint, max 7; lane[9:2] widen_shaddxl_m

#### SHIFT_DOUBLE.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0xEFE00` under mask `0xFFE00`.
- Syntax: `SHIFT_DOUBLE.i32 : src0, src1, src2`
- Fixed: opcode[16:4]=14; opcode2[9:7]=127
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_add_t

#### STORE.i128

Unit `add.32`, architecture 6.1 to 7.4. Match `0x61200` under mask `0xFFE00`.
- Syntax: `STORE.i128 {.seg} : sr(out), src0, src1`
- Fixed: opcode[14:6]=24; opcode2[9:5]=9
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_store, default none

#### STORE.i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x62800` under mask `0xFFE00`.
- Syntax: `STORE.i16 {.seg} {.lane} : sr(out), src0, src1`
- Fixed: opcode2[10:4]=10; opcode[14:6]=24; lane[9:1]=h0(0)
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_store, default none

#### STORE.i24

Unit `add.32`, architecture 6.1 to 7.4. Match `0x65800` under mask `0xFFE00`.
- Syntax: `STORE.i24 {.seg} : sr(out), src0, src1`
- Fixed: opcode[12:8]=101; opcode2[9:3]=4
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_store, default none

#### STORE.i32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x62C00` under mask `0xFFE00`.
- Syntax: `STORE.i32 {.seg} : sr(out), src0, src1`
- Fixed: opcode[14:6]=24; opcode2[9:5]=22
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_store, default none

#### STORE.i48

Unit `add.32`, architecture 6.1 to 7.4. Match `0x65A00` under mask `0xFFE00`.
- Syntax: `STORE.i48 {.seg} : sr(out), src0, src1`
- Fixed: opcode[12:8]=101; opcode2[9:3]=5
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_store, default none

#### STORE.i64

Unit `add.32`, architecture 6.1 to 7.4. Match `0x62E00` under mask `0xFFE00`.
- Syntax: `STORE.i64 {.seg} : sr(out), src0, src1`
- Fixed: opcode[14:6]=24; opcode2[9:5]=23
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_store, default none

#### STORE.i8

Unit `add.32`, architecture 6.1 to 7.4. Match `0x62000` under mask `0xFFE00`.
- Syntax: `STORE.i8 {.seg} {.lane} : sr(out), src0, src1`
- Fixed: opcode2[11:3]=4; opcode[14:6]=24; lane[9:2]=b0(0)
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_store, default none

#### STORE.i96

Unit `add.32`, architecture 6.1 to 7.4. Match `0x65C00` under mask `0xFFE00`.
- Syntax: `STORE.i96 {.seg} : sr(out), src0, src1`
- Fixed: opcode[12:8]=101; opcode2[9:3]=6
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; seg[6:3] segment_m_store, default none

#### ST_CVT

Unit `add.32`, architecture 6.1 to 7.4. Match `0xC9800` under mask `0xFF800`.
- Syntax: `ST_CVT {.vecsize} : sr(out), src0, src1, src2`
- Fixed: opcode[11:9]=403
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t; vecsize[9:2] vecsize_m, default none

#### ST_TILE

Unit `add.32`, architecture 6.1. Match `0xCB800` under mask `0xFF800`.
- Syntax: `ST_TILE {.vecsize} {.z_stencil} : sr(out), src0, src1, src2`
- Fixed: opcode[11:9]=407
- Fields: src0[0:3] regblock_add_t; z_stencil (virtual) ls_z_stencil_m; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t; vecsize[9:2]
  vecsize_m

#### ST_TILE

Unit `add.32`, architecture 6.2 to 7.4. Match `0xCB800` under mask `0xFF800`.
- Syntax: `ST_TILE {.vecsize} : sr(out), src0, src1, src2`
- Fixed: opcode[11:9]=407
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t; vecsize[9:2] vecsize_m

#### SWZ.v2i16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3D948` under mask `0xFFFC8`.
- Syntax: `SWZ.v2i16 : src0{.swz}`
- Fixed: opcode[13:7]=30; opcode3[3:1]=1; opcode2[6:7]=101
- Fields: src0[0:3] regblock_add_t; swz[4:2] swiz_no_identity_m

#### SWZ.v2i16

Unit `fma.32`, architecture 6.1. Match `0x701948` under mask `0x7FFFC8`.
- Syntax: `SWZ.v2i16 : src0{.swz}`
- Fixed: opcode[13:10]=896; opcode3[3:1]=1; opcode2[6:7]=101
- Fields: src0[0:3] regblock_fma_01_t; swz[4:2] swiz_no_identity_m

#### SWZ.v4i8

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3DF40` under mask `0xFFFC0`.
- Syntax: `SWZ.v4i8 : src0{.swz}`
- Fixed: opcode[13:7]=30; opcode2[6:7]=125
- Fields: src0[0:3] regblock_add_t; swz[3:3] swiz8_m

#### SWZ.v4i8

Unit `fma.32`, architecture 6.1. Match `0x701F40` under mask `0x7FFFC0`.
- Syntax: `SWZ.v4i8 : src0{.swz}`
- Fixed: opcode[13:10]=896; opcode2[6:7]=125
- Fields: src0[0:3] regblock_fma_01_t; swz[3:3] swiz8_m

#### TEXC

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD7000` under mask `0xFFC00`.
- Syntax: `TEXC {.skip} : sr(out), src0, src1, src2`
- Fixed: opcode[10:10]=860
- Fields: src0[0:3] regblock_add_t; src1[3:3] regblock_add_t; src2[6:3] regblock_tbl_t; skip[9:1] texture_skip_m, default none

#### TEXS_2D.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD8000` under mask `0xFC000`.
- Syntax: `TEXS_2D.f16 {.skip} {.lod_mode} : sr(out), src0, src1, #image_index:uint, #sampler_index:uint`
- Fixed: opcode[14:5]=22; format[19:1]=1
- Fields: src0[0:3] regblock_add_t; sampler_index[10:3] uint, max 7; lod_mode[13:1] texs_lod_mode_m, default zero_lod; src1[3:3]
  regblock_add_t; image_index[6:3] uint, max 7; skip[9:1] texture_skip_m, default none

#### TEXS_2D.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x58000` under mask `0xFC000`.
- Syntax: `TEXS_2D.f32 {.skip} {.lod_mode} : sr(out), src0, src1, #image_index:uint, #sampler_index:uint`
- Fixed: opcode[14:5]=22; format[19:1]=0
- Fields: src0[0:3] regblock_add_t; sampler_index[10:3] uint, max 7; lod_mode[13:1] texs_lod_mode_m, default zero_lod; src1[3:3]
  regblock_add_t; image_index[6:3] uint, max 7; skip[9:1] texture_skip_m, default none

#### TEXS_CUBE.f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0xDC000` under mask `0xFC000`.
- Syntax: `TEXS_CUBE.f16 {.skip} : sr(out), src0, src1, src2, #image_index:uint, #sampler_index:uint`
- Fixed: opcode[14:5]=23; format[19:1]=1
- Fields: src0[0:3] regblock_add_t; sampler_index[10:2] uint, max 3; image_index[12:2] uint, max 3; src1[3:3] regblock_add_t; src2[6:3]
  regblock_add_t; skip[9:1] texture_skip_m, default none

#### TEXS_CUBE.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x5C000` under mask `0xFC000`.
- Syntax: `TEXS_CUBE.f32 {.skip} : sr(out), src0, src1, src2, #image_index:uint, #sampler_index:uint`
- Fixed: opcode[14:5]=23; format[19:1]=0
- Fields: src0[0:3] regblock_add_t; sampler_index[10:2] uint, max 3; image_index[12:2] uint, max 3; src1[3:3] regblock_add_t; src2[6:3]
  regblock_add_t; skip[9:1] texture_skip_m, default none

#### U16_TO_F32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CCE8` under mask `0xFFFE8`.
- Syntax: `U16_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1; opcode2[5:8]=103
- Fields: src0[0:3] regblock_add_t; lane0[4:1] lane16_m, default h0

#### U16_TO_F32

Unit `fma.32`, architecture 6.1. Match `0x700CE8` under mask `0x7FFFE8`.
- Syntax: `U16_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1; opcode2[5:8]=103
- Fields: src0[0:3] regblock_fma_01_t; lane0[4:1] lane16_m, default h0

#### U16_TO_U32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CCC8` under mask `0xFFFE8`.
- Syntax: `U16_TO_U32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1; opcode2[5:8]=102
- Fields: src0[0:3] regblock_add_t; lane0[4:1] lane16_m, default h0

#### U16_TO_U32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700CC8` under mask `0x7FFFE8`.
- Syntax: `U16_TO_U32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1; opcode2[5:8]=102
- Fields: src0[0:3] regblock_fma_01_t; lane0[4:1] lane16_m, default h0

#### U32_TO_F32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C008` under mask `0xFE008`.
- Syntax: `U32_TO_F32 {.round} : src0`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode2_rtna[4:9]=208 when rtna; opcode2_not_rtna[6:7]=47 when not_rtna

#### U32_TO_F32

Unit `fma.32`, architecture 6.1. Match `0x700008` under mask `0x7FE008`.
- Syntax: `U32_TO_F32 {.round} : src0`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode2_rtna[4:9]=208 when rtna; opcode2_not_rtna[6:7]=47 when not_rtna

#### U8_TO_F32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CB88` under mask `0xFFFC8`.
- Syntax: `U8_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1; opcode2[6:7]=46
- Fields: src0[0:3] regblock_add_t; lane0[4:2] lane8_m, default b0

#### U8_TO_F32

Unit `fma.32`, architecture 6.1. Match `0x700B88` under mask `0x7FFFC8`.
- Syntax: `U8_TO_F32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1; opcode2[6:7]=46
- Fields: src0[0:3] regblock_fma_01_t; lane0[4:2] lane8_m, default b0

#### U8_TO_U32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3CB48` under mask `0xFFFC8`.
- Syntax: `U8_TO_U32 : src0{.lane0}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1; opcode2[6:7]=45
- Fields: src0[0:3] regblock_add_t; lane0[4:2] lane8_m, default b0

#### U8_TO_U32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x700B48` under mask `0x7FFFC8`.
- Syntax: `U8_TO_U32 : src0{.lane0}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1; opcode2[6:7]=45
- Fields: src0[0:3] regblock_fma_01_t; lane0[4:2] lane8_m, default b0

#### V2F16_TO_V2S16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C000` under mask `0xFE008`.
- Syntax: `V2F16_TO_V2S16 {.range} {.exact} {.round} : src0{.swz}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode2_not_rtna[10:3]=0 when not_rtna; swz[4:2] swiz_m, default h01 when rtna; exact[6:1]=none(0) when rtna; swz[6:2]
  swiz_m, default h01 when not_rtna; range[7:1]=none(1) when rtna; exact[8:1]=none(0) when not_rtna; opcode2_rtna[8:5]=10 when rtna;
  range[9:1]=none(1) when not_rtna

#### V2F16_TO_V2S16

Unit `fma.32`, architecture 6.1. Match `0x700000` under mask `0x7FE008`.
- Syntax: `V2F16_TO_V2S16 {.range} {.exact} {.round} : src0{.swz}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode2_not_rtna[10:3]=0 when not_rtna; swz[4:2] swiz_m, default h01 when rtna; exact[6:1]=none(0) when rtna; swz[6:2]
  swiz_m, default h01 when not_rtna; range[7:1]=none(1) when rtna; exact[8:1]=none(0) when not_rtna; opcode2_rtna[8:5]=10 when rtna;
  range[9:1]=none(1) when not_rtna

#### V2F16_TO_V2U16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C008` under mask `0xFE008`.
- Syntax: `V2F16_TO_V2U16 {.range} {.exact} {.round} : src0{.swz}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode2_not_rtna[10:3]=0 when not_rtna; swz[4:2] swiz_m, default h01 when rtna; exact[6:1]=none(0) when rtna; swz[6:2]
  swiz_m, default h01 when not_rtna; range[7:1]=none(1) when rtna; exact[8:1]=none(0) when not_rtna; opcode2_rtna[8:5]=10 when rtna;
  range[9:1]=none(1) when not_rtna

#### V2F16_TO_V2U16

Unit `fma.32`, architecture 6.1. Match `0x700008` under mask `0x7FE008`.
- Syntax: `V2F16_TO_V2U16 {.range} {.exact} {.round} : src0{.swz}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: opcode2_not_rtna[10:3]=0 when not_rtna; swz[4:2] swiz_m, default h01 when rtna; exact[6:1]=none(0) when rtna; swz[6:2]
  swiz_m, default h01 when not_rtna; range[7:1]=none(1) when rtna; exact[8:1]=none(0) when not_rtna; opcode2_rtna[8:5]=10 when rtna;
  range[9:1]=none(1) when not_rtna

#### V2F32_TO_V2F16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x76000` under mask `0xFE000`.
- Syntax: `V2F32_TO_V2F16 {.round} {.clamp} : src0{.abs0}{.neg0}, src1{.abs1}{.neg1}`
- Fixed: opcode[13:7]=59
- Fields: abs0 (virtual) abs_m, default none; abs1 (virtual) abs_m, default none; neg0 (virtual) negate_m, default none; neg1 (virtual)
  negate_m, default none; src0[0:3] regblock_add_t; round[10:3] round_with_na_m, default none; src1[3:3] regblock_add_t; clamp[8:2]
  clamp_m, default none
- Computed: abs_combined[6:1] = first of [0 if ((abs0 == none) && (abs1 == none)); 1 if ((abs0 == abs) && (abs1 == abs))];
  neg_combined[7:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 1 if ((neg0 == neg) && (neg1 == neg))]

#### V2F32_TO_V2F16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6E8000` under mask `0x7FE000`.
- Syntax: `V2F32_TO_V2F16 {.round} {.clamp} : src0{.abs0}{.neg0}, src1{.abs1}{.neg1}`
- Fixed: opcode[13:10]=884
- Fields: abs0 (virtual) abs_m, default none; abs1 (virtual) abs_m, default none; neg0 (virtual) negate_m, default none; neg1 (virtual)
  negate_m, default none; src0[0:3] regblock_fma_01_t; round[10:3] round_with_na_m, default none; src1[3:3] regblock_fma_01_t; clamp[8:2]
  clamp_m, default none
- Computed: abs_combined[6:1] = first of [0 if ((abs0 == none) && (abs1 == none)); 1 if ((abs0 == abs) && (abs1 == abs))];
  neg_combined[7:1] = first of [0 if ((neg0 == none) && (neg1 == none)); 1 if ((neg0 == neg) && (neg1 == neg))]

#### V2S16_TO_V2F16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C000` under mask `0xFE008`.
- Syntax: `V2S16_TO_V2F16 {.round} : src0{.swz}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: swz[4:2] swiz_m, default h01 when rtna; opcode2_rtna[6:7]=44 when rtna; swz[6:2] swiz_m, default h01 when not_rtna;
  opcode2_not_rtna[8:5]=6 when not_rtna

#### V2S16_TO_V2F16

Unit `fma.32`, architecture 6.1. Match `0x700000` under mask `0x7FE008`.
- Syntax: `V2S16_TO_V2F16 {.round} : src0{.swz}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: swz[4:2] swiz_m, default h01 when rtna; opcode2_rtna[6:7]=44 when rtna; swz[6:2] swiz_m, default h01 when not_rtna;
  opcode2_not_rtna[8:5]=6 when not_rtna

#### V2S8_TO_V2F16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C800` under mask `0xFFF08`.
- Syntax: `V2S8_TO_V2F16 : src0{.swz}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0; opcode2[8:5]=8
- Fields: src0[0:3] regblock_add_t; swz[4:4] swiz8_2_m, default b01

#### V2S8_TO_V2F16

Unit `fma.32`, architecture 6.1. Match `0x700800` under mask `0x7FFF08`.
- Syntax: `V2S8_TO_V2F16 : src0{.swz}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0; opcode2[8:5]=8
- Fields: src0[0:3] regblock_fma_01_t; swz[4:4] swiz8_2_m, default b01

#### V2S8_TO_V2S16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C700` under mask `0xFFF08`.
- Syntax: `V2S8_TO_V2S16 : src0{.swz}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=0; opcode2[8:5]=7
- Fields: src0[0:3] regblock_add_t; swz[4:4] swiz8_2_m, default b01

#### V2S8_TO_V2S16

Unit `fma.32`, architecture 6.1. Match `0x700700` under mask `0x7FFF08`.
- Syntax: `V2S8_TO_V2S16 : src0{.swz}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=0; opcode2[8:5]=7
- Fields: src0[0:3] regblock_fma_01_t; swz[4:4] swiz8_2_m, default b01

#### V2U16_TO_V2F16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C008` under mask `0xFE008`.
- Syntax: `V2U16_TO_V2F16 {.round} : src0{.swz}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_add_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: swz[4:2] swiz_m, default h01 when rtna; opcode2_rtna[6:7]=44 when rtna; swz[6:2] swiz_m, default h01 when not_rtna;
  opcode2_not_rtna[8:5]=6 when not_rtna

#### V2U16_TO_V2F16

Unit `fma.32`, architecture 6.1. Match `0x700008` under mask `0x7FE008`.
- Syntax: `V2U16_TO_V2F16 {.round} : src0{.swz}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1
- Fields: round (virtual) round_with_na_m, default none; src0[0:3] regblock_fma_01_t
- Computed: encoded_round[4:2] = first of [0 if (round == none); 1 if (round == round_up); 2 if (round == round_down); 3 if (round ==
  round_zero)] when not_rtna
- States: not_rtna: round != round_na; rtna: round == round_na
- Per state: swz[4:2] swiz_m, default h01 when rtna; opcode2_rtna[6:7]=44 when rtna; swz[6:2] swiz_m, default h01 when not_rtna;
  opcode2_not_rtna[8:5]=6 when not_rtna

#### V2U8_TO_V2F16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C808` under mask `0xFFF08`.
- Syntax: `V2U8_TO_V2F16 : src0{.swz}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1; opcode2[8:5]=8
- Fields: src0[0:3] regblock_add_t; swz[4:4] swiz8_2_m, default b01

#### V2U8_TO_V2F16

Unit `fma.32`, architecture 6.1. Match `0x700808` under mask `0x7FFF08`.
- Syntax: `V2U8_TO_V2F16 : src0{.swz}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1; opcode2[8:5]=8
- Fields: src0[0:3] regblock_fma_01_t; swz[4:4] swiz8_2_m, default b01

#### V2U8_TO_V2U16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3C708` under mask `0xFFF08`.
- Syntax: `V2U8_TO_V2U16 : src0{.swz}`
- Fixed: opcode[13:7]=30; unsigned[3:1]=1; opcode2[8:5]=7
- Fields: src0[0:3] regblock_add_t; swz[4:4] swiz8_2_m, default b01

#### V2U8_TO_V2U16

Unit `fma.32`, architecture 6.1. Match `0x700708` under mask `0x7FFF08`.
- Syntax: `V2U8_TO_V2U16 : src0{.swz}`
- Fixed: opcode[13:10]=896; unsigned[3:1]=1; opcode2[8:5]=7
- Fields: src0[0:3] regblock_fma_01_t; swz[4:4] swiz8_2_m, default b01

#### VAR_TEX.f16

Unit `add.32`, architecture 6.1 to 7.0. Match `0xCA100` under mask `0xFFD00`.
- Syntax: `VAR_TEX.f16 {.sample} {.update} {.skip} {.lod_mode} : sr(out), #varying_index:uint, #image_index:uint`
- Fixed: opcode[10:10]=808; format[8:1]=1
- Fields: sample (virtual) var_tex_sample_pos_m; update (virtual) var_tex_update_mode_m; varying_index[0:3] uint, max 7; image_index[3:2]
  uint, max 3; skip[7:1] texture_skip_m, default none; lod_mode[9:1] texs_lod_mode_m, default zero_lod
- Computed: operation[5:2] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == center) && (update == retrieve))]

#### VAR_TEX.f16

Unit `add.32`, architecture 7.2 to 7.4. Match `0xCA100` under mask `0xFFD00`.
- Syntax: `VAR_TEX.f16 {.sample} {.update} {.skip} {.lod_mode} : sr(out), #varying_index:uint, #image_index:uint`
- Fixed: opcode[10:10]=808; format[8:1]=1
- Fields: sample (virtual) var_tex_sample_pos_with_preloads_m; update (virtual) var_tex_update_mode_m; varying_index[0:3] uint, max 7;
  image_index[3:2] uint, max 3; skip[7:1] texture_skip_m, default none; lod_mode[9:1] texs_lod_mode_m, default zero_lod
- Computed: operation[5:2] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == none) && (update == retrieve))]

#### VAR_TEX.f32

Unit `add.32`, architecture 6.1 to 7.0. Match `0xCA000` under mask `0xFFD00`.
- Syntax: `VAR_TEX.f32 {.sample} {.update} {.skip} {.lod_mode} : sr(out), #varying_index:uint, #image_index:uint`
- Fixed: opcode[10:10]=808; format[8:1]=0
- Fields: sample (virtual) var_tex_sample_pos_m; update (virtual) var_tex_update_mode_m; varying_index[0:3] uint, max 7; image_index[3:2]
  uint, max 3; skip[7:1] texture_skip_m, default none; lod_mode[9:1] texs_lod_mode_m, default zero_lod
- Computed: operation[5:2] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == center) && (update == retrieve))]

#### VAR_TEX.f32

Unit `add.32`, architecture 7.2 to 7.4. Match `0xCA000` under mask `0xFFD00`.
- Syntax: `VAR_TEX.f32 {.sample} {.update} {.skip} {.lod_mode} : sr(out), #varying_index:uint, #image_index:uint`
- Fixed: opcode[10:10]=808; format[8:1]=0
- Fields: sample (virtual) var_tex_sample_pos_with_preloads_m; update (virtual) var_tex_update_mode_m; varying_index[0:3] uint, max 7;
  image_index[3:2] uint, max 3; skip[7:1] texture_skip_m, default none; lod_mode[9:1] texs_lod_mode_m, default zero_lod
- Computed: operation[5:2] = first of [0 if ((sample == center) && (update == store)); 1 if ((sample == none) && (update == retrieve))]

#### VN_ASST1.f16

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x6EB000` under mask `0x7FF000`.
- Syntax: `VN_ASST1.f16 : src0{.h3}, src1{.l3}, src2{.neg}`
- Fixed: opcode[12:11]=1771
- Fields: src0[0:3] regblock_fma_01_t; l3[10:1] l3_m, default none; neg[11:1] negate_m, default none; src1[3:3] regblock_fma_01_t;
  src2[6:3] regblock_fma_23_t; h3[9:1] h3_m, default none

#### VN_ASST1.f32

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x27C000` under mask `0x7FE000`.
- Syntax: `VN_ASST1.f32 : src0, src1, src2{.neg}, src3`
- Fixed: opcode[13:10]=318
- Fields: src0[0:3] regblock_fma_01_t; neg[12:1] negate_m; src1[3:3] regblock_fma_01_t; src2[6:3] regblock_fma_23_t; src3[9:3]
  regblock_fma_23_t

#### VN_ASST2.f32

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3DE00` under mask `0xFFE00`.
- Syntax: `VN_ASST2.f32 {.scale} : src0{.neg}`
- Fixed: opcode[13:7]=30; opcode2[9:4]=15
- Fields: scale (virtual) vn_asst2_scale_m, default none; src0[0:3] regblock_add_t
- States: normal: scale == none; return_scale: scale == scale
- Per state: neg[3:1] vn_asst2_negate_m, default none when normal; opcode4_scale[3:1]=0 when return_scale; neg[4:1] vn_asst2_negate_m,
  default none when return_scale; opcode3_normal[4:5]=24 when normal; opcode3_scale[5:4]=4 when return_scale

#### VN_ASST2.v2f16

Unit `add.32`, architecture 6.1 to 7.4. Match `0x3DFA0` under mask `0xFFFF0`.
- Syntax: `VN_ASST2.v2f16 : src0{.neg}`
- Fixed: opcode[13:7]=30; opcode3[4:5]=26; opcode2[9:4]=15
- Fields: src0[0:3] regblock_add_t; neg[3:1] vn_asst2_negate_m, default none

#### WMASK

Unit `add.32`, architecture 6.1 to 7.0. Match `0x3D750` under mask `0xFFFF0`.
- Syntax: `WMASK : src0, #fill:uint`
- Fixed: opcode[13:7]=30; opcode2[4:9]=373
- Fields: src0[0:3] regblock_add_t; fill[3:1] uint, max 1

#### WMASK

Unit `add.32`, architecture 7.2 to 7.4. Match `0x3D700` under mask `0xFFFC0`.
- Syntax: `WMASK {.subgroup} : src0, #fill:uint`
- Fixed: opcode[13:7]=30; opcode2[6:7]=92
- Fields: src0[0:3] regblock_add_t; fill[3:1] uint, max 1; subgroup[4:2] clper_subgroup_size_m

#### XOR.i32 (alias of LSHIFT_XOR)

Unit `fma.32`, architecture 6.1 to 7.4. Match `0x3250C0` under mask `0x7FDFC0`.
- Syntax: `XOR.i32 {.not_result} : src0, src1`
- Fixed: opcode3[11:2]=2; shift_dir[14:1]=1; opcode2[15:3]=4; opcode[18:5]=12; src2[6:3]=3; lane[9:2]=0
- Fields: src0[0:3] regblock_fma_01_t; not_result[13:1] not_result_m, default none; src1[3:3] regblock_fma_01_t

#### ZS_EMIT

Unit `add.32`, architecture 6.1 to 7.4. Match `0xD7800` under mask `0xFF800`.
- Syntax: `ZS_EMIT {.z} {.stencil} : sr(out), src0, src1, src2`
- Fixed: opcode[11:9]=431
- Fields: src0[0:3] regblock_add_t; stencil (virtual) stencil_m, default none; z (virtual) z_m, default none; src1[3:3] regblock_add_t;
  src2[6:3] regblock_add_t
- Computed: origin[9:2] = first of [0b01 if ((stencil == stencil) && (z == none)); 0b10 if ((stencil == none) && (z == z)); 0b11 if
  ((stencil == stencil) && (z == z))]
